using System.Formats.Cbor;
using System.Net;
using System.Net.Http.Json;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Microsoft.AspNetCore.Mvc.Testing;
using Xunit;

namespace TankGame.Central.Tests;

// A passkey in software, standing in for the admin's authenticator: P-256,
// "none" attestation, user verification done.
public sealed class SoftPasskey : IDisposable
{
    public const string Origin = "http://localhost:5081";
    private readonly ECDsa _key = ECDsa.Create(ECCurve.NamedCurves.nistP256);
    public byte[] Id { get; } = RandomNumberGenerator.GetBytes(32);
    public byte[] UserHandle { get; private set; } = [];
    private uint _count;

    public void Dispose() => _key.Dispose();

    private static string B64u(byte[] b) => Tokens.Base64Url(b);

    private static byte[] FromB64u(string s)
    {
        s = s.Replace('-', '+').Replace('_', '/');
        return Convert.FromBase64String(s.PadRight(s.Length + (4 - s.Length % 4) % 4, '='));
    }

    private static byte[] RpIdHash() => SHA256.HashData("localhost"u8);

    private static byte[] ClientData(string type, string challenge) =>
        Encoding.UTF8.GetBytes(JsonSerializer.Serialize(new { type, challenge, origin = Origin, crossOrigin = false }));

    // navigator.credentials.create, from the options the page was given.
    public object Create(JsonElement options)
    {
        UserHandle = FromB64u(options.GetProperty("user").GetProperty("id").GetString()!);
        var p = _key.ExportParameters(false);
        var cose = new CborWriter();
        cose.WriteStartMap(5);
        cose.WriteInt32(1); cose.WriteInt32(2);     // kty: EC2
        cose.WriteInt32(3); cose.WriteInt32(-7);    // alg: ES256
        cose.WriteInt32(-1); cose.WriteInt32(1);    // crv: P-256
        cose.WriteInt32(-2); cose.WriteByteString(p.Q.X!);
        cose.WriteInt32(-3); cose.WriteByteString(p.Q.Y!);
        cose.WriteEndMap();
        var authData = new List<byte>(RpIdHash()) { 0x45 }; // UP, UV, AT
        authData.AddRange(BigEndian(_count));
        authData.AddRange(new byte[16]);                    // aaguid
        authData.Add((byte)(Id.Length >> 8));
        authData.Add((byte)Id.Length);
        authData.AddRange(Id);
        authData.AddRange(cose.Encode());
        var att = new CborWriter();
        att.WriteStartMap(3);
        att.WriteTextString("fmt"); att.WriteTextString("none");
        att.WriteTextString("attStmt"); att.WriteStartMap(0); att.WriteEndMap();
        att.WriteTextString("authData"); att.WriteByteString(authData.ToArray());
        att.WriteEndMap();
        return new
        {
            id = B64u(Id), rawId = B64u(Id), type = "public-key",
            response = new
            {
                attestationObject = B64u(att.Encode()),
                clientDataJSON = B64u(ClientData("webauthn.create", options.GetProperty("challenge").GetString()!)),
                transports = new[] { "internal" },
            },
            clientExtensionResults = new { },
        };
    }

    // navigator.credentials.get. `tamper` spoils the signature.
    public object Get(JsonElement options, bool tamper = false)
    {
        ++_count;
        var authData = new List<byte>(RpIdHash()) { 0x05 }; // UP, UV
        authData.AddRange(BigEndian(_count));
        var clientData = ClientData("webauthn.get", options.GetProperty("challenge").GetString()!);
        var signed = authData.Concat(SHA256.HashData(clientData)).ToArray();
        var signature = _key.SignData(signed, HashAlgorithmName.SHA256, DSASignatureFormat.Rfc3279DerSequence);
        if (tamper)
            signature[^1] ^= 1;
        return new
        {
            id = B64u(Id), rawId = B64u(Id), type = "public-key",
            response = new
            {
                authenticatorData = B64u(authData.ToArray()),
                clientDataJSON = B64u(clientData),
                signature = B64u(signature),
                userHandle = B64u(UserHandle),
            },
            clientExtensionResults = new { },
        };
    }

    private static byte[] BigEndian(uint n) => [(byte)(n >> 24), (byte)(n >> 16), (byte)(n >> 8), (byte)n];
}

// Reports, mutes and bans, abuse limits, and the passkey admin page
// (Phase 9 milestone 7).
public sealed class ModerationTests(CentralFixture fixture)
{
    // A browser on the admin page: keeps its cookie, and its posts carry
    // the page's origin.
    private HttpClient AdminBrowser()
    {
        var http = fixture.Factory.CreateClient(new WebApplicationFactoryClientOptions
        {
            AllowAutoRedirect = false, HandleCookies = true, BaseAddress = new Uri("http://localhost"),
        });
        http.DefaultRequestHeaders.Add("Origin", SoftPasskey.Origin);
        return http;
    }

    private static async Task<JsonElement> JsonOf(HttpResponseMessage response, HttpStatusCode expected)
    {
        var text = await response.Content.ReadAsStringAsync();
        Assert.True(response.StatusCode == expected, $"{(int)response.StatusCode} {text}");
        return text.Length == 0 ? default : JsonDocument.Parse(text).RootElement.Clone();
    }

    private static string? Error(JsonElement json) =>
        json.TryGetProperty("error", out var e) ? e.GetString() : null;

    // A new admin with a passkey, signed in on its own browser.
    private async Task<(HttpClient Browser, SoftPasskey Passkey, string Name)> AdminAsync()
    {
        var name = "mod" + Random.Shared.Next(100000, 999999);
        Assert.NotNull(await AdminStore.AddAsync(fixture.Db.Source, name, "cli:test", CancellationToken.None));
        var code = await AdminStore.EnrolmentAsync(fixture.Db.Source, name, "cli:test", CancellationToken.None);
        var browser = AdminBrowser();
        var passkey = new SoftPasskey();
        await EnrolAsync(browser, passkey, code!, HttpStatusCode.OK);
        return (browser, passkey, name);
    }

    private static async Task<JsonElement> EnrolAsync(HttpClient browser, SoftPasskey passkey, string code,
                                                      HttpStatusCode expected)
    {
        var begin = await JsonOf(await browser.PostAsJsonAsync("/admin/api/enrol/begin", new { code }),
                                 HttpStatusCode.OK);
        return await JsonOf(await browser.PostAsJsonAsync("/admin/api/enrol/finish", new
        {
            ceremony = begin.GetProperty("ceremony").GetString(), code,
            credential = passkey.Create(begin.GetProperty("options")),
        }), expected);
    }

    private static async Task<JsonElement> SignInAsync(HttpClient browser, SoftPasskey passkey, HttpStatusCode expected,
                                                       bool tamper = false)
    {
        var begin = await JsonOf(await browser.PostAsJsonAsync("/admin/api/sign-in/begin", new { }), HttpStatusCode.OK);
        return await JsonOf(await browser.PostAsJsonAsync("/admin/api/sign-in/finish", new
        {
            ceremony = begin.GetProperty("ceremony").GetString(),
            credential = passkey.Get(begin.GetProperty("options"), tamper),
        }), expected);
    }

    private async Task<List<(string Actor, string Action, string? Target)>> AuditAsync()
    {
        var entries = await AuditLog.ReadAsync(fixture.Db.Source, 0, 200, CancellationToken.None);
        return entries.Select(e => (e.Actor, e.Action, e.Target)).ToList();
    }

    private static async Task<JsonElement> SanctionAsync(HttpClient admin, long account, string kind, double? minutes,
                                                         string reason = "Abusive chat")
    {
        var json = await JsonOf(await admin.PostAsJsonAsync("/admin/api/sanctions",
                                                            new { account_id = account, kind, reason, minutes }),
                                HttpStatusCode.OK);
        return json.GetProperty("sanction");
    }

    [Theory]
    [InlineData(5081, false, true)]
    [InlineData(5080, false, false)] // the public port
    [InlineData(5081, true, false)]  // through the public proxy
    public void TheAdminPageAnswersOnlyOnItsOwnPort(int port, bool forwarded, bool allowed)
    {
        var options = new CentralOptions { AdminOrigin = SoftPasskey.Origin, AdminPort = 5081 };
        Assert.Equal(allowed, AdminApi.Allowed(port, forwarded, options));
        Assert.False(AdminApi.Allowed(5081, false, new CentralOptions { AdminPort = 5081 })); // switched off
    }

    [Fact]
    public async Task AdminsSignInOnlyWithTheirPasskey()
    {
        var browser = AdminBrowser();
        Assert.Equal("signed_out", Error(await JsonOf(await browser.GetAsync("/admin/api/me"), HttpStatusCode.Unauthorized)));
        // The page itself loads, with a strict content security policy.
        var page = await browser.GetAsync("/admin");
        Assert.Equal(HttpStatusCode.OK, page.StatusCode);
        Assert.Contains("script-src 'self'", page.Headers.GetValues("Content-Security-Policy").Single());

        var (admin, passkey, name) = await AdminAsync();
        Assert.Equal(name, (await JsonOf(await admin.GetAsync("/admin/api/me"), HttpStatusCode.OK))
                               .GetProperty("name").GetString());

        // A code works once, and a made-up one not at all.
        var code = await AdminStore.EnrolmentAsync(fixture.Db.Source, name, "cli:test", CancellationToken.None);
        using var second = new SoftPasskey();
        await EnrolAsync(AdminBrowser(), second, code!, HttpStatusCode.OK);
        Assert.Equal("bad_code", Error(await JsonOf(await browser.PostAsJsonAsync("/admin/api/enrol/begin", new { code }),
                                                    HttpStatusCode.NotFound)));
        Assert.Equal("bad_code", Error(await JsonOf(await browser.PostAsJsonAsync("/admin/api/enrol/begin",
                                                                                  new { code = Tokens.New() }),
                                                    HttpStatusCode.NotFound)));

        // Signing out ends the session; the passkey signs back in.
        await JsonOf(await admin.PostAsync("/admin/api/sign-out", null), HttpStatusCode.OK);
        await JsonOf(await admin.GetAsync("/admin/api/me"), HttpStatusCode.Unauthorized);
        Assert.Equal(name, (await SignInAsync(admin, passkey, HttpStatusCode.OK)).GetProperty("name").GetString());
        await JsonOf(await admin.GetAsync("/admin/api/me"), HttpStatusCode.OK);

        // A bad signature, or a passkey nobody registered, is refused and logged.
        Assert.Equal("passkey_refused", Error(await SignInAsync(AdminBrowser(), passkey, HttpStatusCode.Unauthorized,
                                                                tamper: true)));
        using var stranger = new SoftPasskey();
        stranger.Create(JsonDocument.Parse("""{"user":{"id":"AA"},"challenge":"AA"}""").RootElement);
        Assert.Equal("passkey_refused", Error(await SignInAsync(AdminBrowser(), stranger, HttpStatusCode.Unauthorized)));
        var audit = await AuditAsync();
        Assert.Contains(("system", "sign_in_refused", $"admin:{name}"), audit);
        Assert.Contains(($"admin:{name}", "sign_in", (string?)null), audit);
        Assert.Contains(($"admin:{name}", "passkey_added", audit.First(a => a.Action == "passkey_added" &&
                                                                         a.Actor == $"admin:{name}").Target), audit);

        // Posts from anywhere but the page are refused, signed in or not.
        using var elsewhere = new HttpRequestMessage(HttpMethod.Post, "/admin/api/sign-out");
        elsewhere.Headers.Add("Origin", "http://evil.example");
        Assert.Equal(HttpStatusCode.Forbidden, (await admin.SendAsync(elsewhere)).StatusCode);

        // A disabled admin is signed out and can't sign in.
        Assert.True(await AdminStore.SetDisabledAsync(fixture.Db.Source, name, true, "cli:test", CancellationToken.None));
        await JsonOf(await admin.GetAsync("/admin/api/me"), HttpStatusCode.Unauthorized);
        Assert.Equal("passkey_refused", Error(await SignInAsync(admin, passkey, HttpStatusCode.Unauthorized)));
    }

    [Fact]
    public async Task PlayersReportEachOtherWithinLimits()
    {
        var anna = await Player.SignInAsync(fixture, "Anna");
        var bert = await Player.SignInAsync(fixture, "Bert");
        async Task<string?> Report(Player from, object body, HttpStatusCode expected) =>
            await JsonOf(await from.SendAsync(HttpMethod.Post, "/reports", body), expected) is var j &&
            j.ValueKind == JsonValueKind.Object
                ? j.TryGetProperty("result", out var r) ? r.GetString() : Error(j)
                : null;

        Assert.Equal("received", await Report(anna, new { name = bert.Name, category = "chat", details = "rude" },
                                              HttpStatusCode.Accepted));
        // Again at once: taken as the same report.
        Assert.Equal("received", await Report(anna, new { account_id = bert.Id, category = "cheating" },
                                              HttpStatusCode.Accepted));
        Assert.Equal("self", await Report(anna, new { account_id = anna.Id, category = "chat" }, HttpStatusCode.BadRequest));
        Assert.Equal("no_such_player", await Report(anna, new { name = "Nobody At All 42", category = "chat" },
                                                    HttpStatusCode.NotFound));
        Assert.Equal("bad_category", await Report(anna, new { account_id = bert.Id, category = "meanness" },
                                                  HttpStatusCode.BadRequest));
        Assert.Equal(HttpStatusCode.Unauthorized,
                     (await fixture.Client().PostAsJsonAsync("/reports", new { account_id = bert.Id, category = "chat" }))
                     .StatusCode);
        var reports = await new ModerationStore(fixture.Db, Microsoft.Extensions.Logging.Abstractions
                                                    .NullLogger<ModerationStore>.Instance)
            .ReportsAsync(null, bert.Id, 10, CancellationToken.None);
        var only = Assert.Single(reports, r => r.ReporterId == anna.Id);
        Assert.Equal(("chat", "rude", (long?)null), (only.Category, only.Details, only.ServerId));

        // At most 10 an hour from one player.
        await fixture.SqlAsync("INSERT INTO reports (reporter_id, reported_id, category) " +
                               "SELECT @a, @b, 'other' FROM generate_series(1, 9)", ("a", anna.Id), ("b", bert.Id));
        var cleo = await Player.SignInAsync(fixture, "Cleo");
        Assert.Equal("too_many_reports", await Report(anna, new { account_id = cleo.Id, category = "chat" },
                                                      (HttpStatusCode)429));
    }

    [Fact]
    public async Task ServersSendReportsWithTheReportedPlayersChat()
    {
        var owner = await Player.SignInAsync(fixture, "owner");
        using var server = new GameServerSim(fixture.Client());
        var serverId = await server.RegisterAsync(fixture, owner.Access, "Report Server");
        Assert.Equal(HttpStatusCode.OK, (await server.HeartbeatAsync()).StatusCode);
        var anna = await Player.SignInAsync(fixture, "Anna");
        var bert = await Player.SignInAsync(fixture, "Bert");
        var cleo = await Player.SignInAsync(fixture, "Cleo");
        var key = Convert.ToHexStringLower(RandomNumberGenerator.GetBytes(32));
        foreach (var p in new[] { anna, bert })
            Assert.Equal(HttpStatusCode.OK, (await GameServerSim.JoinAsync(p.Http, p.Access,
                                                                          new { server_id = serverId, client_key = key }))
                                            .StatusCode);
        var now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        object Body(long reporter, long reported) => new
        {
            reporter, reported, category = "chat", details = "spamming insults",
            chat = new object[]
            {
                new { at = now - 30, from = bert.Id, name = bert.Name, channel = "room", text = "you are \u0007 trash" },
                new { at = now - 20, from = anna.Id, name = anna.Name, channel = "room", text = "please stop" },
                new { at = now - 10, from = bert.Id, name = bert.Name, channel = "dm", text = "no" },
            },
        };
        var answer = await JsonOf(await server.PostAsync("/servers/reports", Body(anna.Id, bert.Id)),
                                  HttpStatusCode.Accepted);
        Assert.Equal("received", answer.GetProperty("result").GetString());
        // Cleo never joined it: the server can't report for her, or about her.
        Assert.Equal("not_on_server", Error(await JsonOf(await server.PostAsync("/servers/reports",
                                                                                Body(cleo.Id, bert.Id)),
                                                         HttpStatusCode.Conflict)));
        Assert.Equal("not_on_server", Error(await JsonOf(await server.PostAsync("/servers/reports",
                                                                                Body(anna.Id, cleo.Id)),
                                                         HttpStatusCode.Conflict)));

        var (admin, _, _) = await AdminAsync();
        var account = await JsonOf(await admin.GetAsync($"/admin/api/accounts?q={bert.Id}"), HttpStatusCode.OK);
        var report = account.GetProperty("reports").EnumerateArray().Single();
        Assert.Equal("Report Server", report.GetProperty("server_name").GetString());
        // Only Bert's lines, cleaned.
        Assert.Equal(["you are trash", "no"], report.GetProperty("chat").EnumerateArray()
                                                    .Select(l => l.GetProperty("text").GetString()!).ToArray());

        // An admin closes it, with a note; it leaves the open list.
        var id = report.GetProperty("id").GetInt64();
        Assert.Contains((await JsonOf(await admin.GetAsync("/admin/api/reports?status=open"), HttpStatusCode.OK))
                        .GetProperty("reports").EnumerateArray(), r => r.GetProperty("id").GetInt64() == id);
        await JsonOf(await admin.PostAsJsonAsync($"/admin/api/reports/{id}", new { status = "actioned", note = "muted" }),
                     HttpStatusCode.OK);
        Assert.DoesNotContain((await JsonOf(await admin.GetAsync("/admin/api/reports?status=open"), HttpStatusCode.OK))
                              .GetProperty("reports").EnumerateArray(), r => r.GetProperty("id").GetInt64() == id);
        Assert.Contains((await AuditAsync()), a => a.Action == "report_actioned" && a.Target == $"report:{id}");
    }

    [Fact]
    public async Task ABanStopsEverythingUntilItEndsOrIsLifted()
    {
        var (admin, _, adminName) = await AdminAsync();
        var game = new GameClient(fixture.Client());
        var login = "Banned" + Random.Shared.Next(100000, 999999);
        var tokens = await game.SignInAsync(login);
        var me = await JsonOf(await game.GetMeAsync(tokens.Access), HttpStatusCode.OK);
        var id = me.GetProperty("id").GetInt64();

        var ban = await SanctionAsync(admin, id, "ban", 60, "Cheating (aimbot)");
        // Its access token stops at once; refreshing says why, and until when.
        await JsonOf(await game.GetMeAsync(tokens.Access), HttpStatusCode.Unauthorized);
        var refused = await JsonOf(await game.RefreshAsync(tokens.Refresh), HttpStatusCode.Forbidden);
        Assert.Equal("banned", Error(refused));
        Assert.Equal("Cheating (aimbot)", refused.GetProperty("reason").GetString());
        Assert.InRange(refused.GetProperty("until").GetInt64() - DateTimeOffset.UtcNow.ToUnixTimeSeconds(), 3500, 3700);
        // Signing in again says so too.
        var landed = await new GameClient(fixture.Client()).BrowserSignInAsync(login);
        Assert.Equal("banned", GameClient.Param(landed, "error"));
        Assert.Equal("Cheating (aimbot)", GameClient.Param(landed, "reason"));

        // Game servers learn of it in heartbeat replies.
        var owner = await Player.SignInAsync(fixture, "owner");
        using var server = new GameServerSim(fixture.Client());
        await server.RegisterAsync(fixture, owner.Access, "Ban Server");
        var beat = await JsonOf(await server.PostAsync("/servers/heartbeat", new
        {
            players = 2, max_players = 32, accounts = new[] { id, owner.Id },
        }), HttpStatusCode.OK);
        var sanctions = beat.GetProperty("sanctions");
        Assert.Equal("Cheating (aimbot)", sanctions.GetProperty(id.ToString()).GetProperty("ban").GetProperty("reason")
                                                   .GetString());
        Assert.False(sanctions.TryGetProperty(owner.Id.ToString(), out _));

        // Lifted: the same refresh token works again.
        await JsonOf(await admin.PostAsync($"/admin/api/sanctions/{ban.GetProperty("id").GetInt64()}/lift", null),
                     HttpStatusCode.OK);
        var back = await GameClient.TokensFrom(await game.RefreshAsync(tokens.Refresh));
        await JsonOf(await game.GetMeAsync(back.Access), HttpStatusCode.OK);
        // Lifting twice is refused; both steps are in the audit log.
        await JsonOf(await admin.PostAsync($"/admin/api/sanctions/{ban.GetProperty("id").GetInt64()}/lift", null),
                     HttpStatusCode.NotFound);
        var audit = await AuditAsync();
        Assert.Contains(($"admin:{adminName}", "ban", $"account:{id}"), audit);
        Assert.Contains(($"admin:{adminName}", "lift", $"account:{id}"), audit);

        // A ban that has run out stops by itself: the refresh token works again.
        var shortBan = await SanctionAsync(admin, id, "ban", 60);
        await JsonOf(await game.RefreshAsync(back.Refresh), HttpStatusCode.Forbidden);
        await fixture.SqlAsync("UPDATE sanctions SET created_at = now() - interval '2 hours', " +
                               "ends_at = now() - interval '1 second' WHERE id = @i",
                               ("i", shortBan.GetProperty("id").GetInt64()));
        var after = await GameClient.TokensFrom(await game.RefreshAsync(back.Refresh));
        await JsonOf(await game.GetMeAsync(after.Access), HttpStatusCode.OK);
    }

    [Fact]
    public async Task AMuteSilencesFriendsChatAndReachesGameServers()
    {
        var (admin, _, _) = await AdminAsync();
        var anna = await Player.SignInAsync(fixture, "Anna");
        var bert = await Player.SignInAsync(fixture, "Bert");
        await anna.BefriendAsync(bert);
        await using var annaSocket = await anna.ConnectAsync(fixture);
        await using var bertSocket = await bert.ConnectAsync(fixture);

        var mute = await SanctionAsync(admin, anna.Id, "mute", null, "Spam");
        Assert.False(mute.TryGetProperty("ends_at", out _)); // until lifted
        await annaSocket.SendAsync(new { type = "chat", to = bert.Id, text = "hello?" });
        Assert.Equal("muted", (string?)(await annaSocket.WaitForAsync(SocialSocket.Type("chat_refused")))["reason"]);
        Assert.True(await bertSocket.NothingLikeAsync(SocialSocket.Type("chat")));
        // Muted, not banned: everything else still works.
        await JsonOf(await anna.SendAsync(HttpMethod.Get, "/friends"), HttpStatusCode.OK);

        var owner = await Player.SignInAsync(fixture, "owner");
        using var server = new GameServerSim(fixture.Client());
        await server.RegisterAsync(fixture, owner.Access, "Mute Server");
        var beat = await JsonOf(await server.PostAsync("/servers/heartbeat", new
        {
            players = 1, max_players = 32, accounts = new[] { anna.Id },
        }), HttpStatusCode.OK);
        var info = beat.GetProperty("sanctions").GetProperty(anna.Id.ToString());
        Assert.Equal("Spam", info.GetProperty("mute").GetProperty("reason").GetString());
        Assert.Equal(0, info.GetProperty("mute").GetProperty("until").GetInt64()); // until lifted
        Assert.False(info.TryGetProperty("ban", out _));

        // No reason, or a made-up account, is refused.
        await JsonOf(await admin.PostAsJsonAsync("/admin/api/sanctions",
                                                 new { account_id = anna.Id, kind = "mute", reason = " " }),
                     HttpStatusCode.BadRequest);
        await JsonOf(await admin.PostAsJsonAsync("/admin/api/sanctions",
                                                 new { account_id = 987654321L, kind = "ban", reason = "x" }),
                     HttpStatusCode.BadRequest);
    }

    [Fact]
    public async Task ABannedPlayersFriendsSocketCloses()
    {
        var (admin, _, _) = await AdminAsync();
        var anna = await Player.SignInAsync(fixture, "Anna");
        await using var socket = await anna.ConnectAsync(fixture);
        await SanctionAsync(admin, anna.Id, "ban", 30);
        var deadline = DateTime.UtcNow.AddSeconds(5);
        var buffer = new byte[4096];
        while (socket.Socket.State == System.Net.WebSockets.WebSocketState.Open && DateTime.UtcNow < deadline)
        {
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(5));
            try
            {
                await socket.Socket.ReceiveAsync(buffer, timeout.Token);
            }
            catch (Exception e) when (e is OperationCanceledException or System.Net.WebSockets.WebSocketException)
            {
                break;
            }
        }
        Assert.NotEqual(System.Net.WebSockets.WebSocketState.Open, socket.Socket.State);
    }

    // Bans and accounts are numbered apart, so one's number can be another's.
    [Fact]
    public async Task ABanNumberedLikeItsAccountStopsNobodyElse()
    {
        const long same = 1_000_000_000;
        await fixture.SqlAsync("INSERT INTO accounts (id, display_name, name_key) OVERRIDING SYSTEM VALUE " +
                               "VALUES (@id, 'Same Number', 'samenumber')", ("id", same));
        await fixture.SqlAsync("INSERT INTO sanctions (id, account_id, kind, reason) VALUES (@id, @id, 'ban', 'test')",
                               ("id", same));
        await new GameClient(fixture.Client()).SignInAsync("Bystander" + Random.Shared.Next(100000, 999999));
    }

    [Fact]
    public void AbuseLimitsCountPerKeyOverASlidingWindow()
    {
        var clock = new ManualClock();
        var limits = new AbuseLimits(clock);
        for (var i = 0; i < 3; ++i)
            Assert.True(limits.TryTake("sign-up", "1.2.3.4", 3, TimeSpan.FromDays(1)));
        Assert.False(limits.TryTake("sign-up", "1.2.3.4", 3, TimeSpan.FromDays(1)));
        Assert.True(limits.TryTake("sign-up", "5.6.7.8", 3, TimeSpan.FromDays(1))); // another address
        Assert.True(limits.TryTake("apply", "1.2.3.4", 3, TimeSpan.FromDays(1)));   // another limit
        clock.Advance(TimeSpan.FromHours(23));
        Assert.False(limits.TryTake("sign-up", "1.2.3.4", 3, TimeSpan.FromDays(1)));
        clock.Advance(TimeSpan.FromHours(1));
        Assert.True(limits.TryTake("sign-up", "1.2.3.4", 3, TimeSpan.FromDays(1)));
    }

    private sealed class ManualClock : TimeProvider
    {
        private DateTimeOffset _now = DateTimeOffset.UtcNow;
        public override DateTimeOffset GetUtcNow() => _now;
        public void Advance(TimeSpan by) => _now += by;
    }
}
