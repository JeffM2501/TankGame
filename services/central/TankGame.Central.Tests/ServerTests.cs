using System.Net;
using System.Net.Http.Json;
using System.Text.Json;
using NSec.Cryptography;
using Xunit;

namespace TankGame.Central.Tests;

// Game servers: applying, claiming, approval, the address check, heartbeats,
// the server list and join tickets.
public sealed class ServerTests(CentralFixture fixture)
{
    private readonly HttpClient _http = fixture.Client();
    private static readonly string ClientKey = Convert.ToHexStringLower(new byte[32].Select((_, i) => (byte)i).ToArray());

    private async Task<string> SignInAsync(string login) =>
        (await new GameClient(_http).SignInAsync(login)).Access;

    private async Task<List<JsonElement>> ListedAsync()
    {
        var list = await _http.GetFromJsonAsync<JsonElement>("/servers");
        return [.. list.GetProperty("servers").EnumerateArray()];
    }

    private static async Task<JsonElement> JsonOf(HttpResponseMessage response, HttpStatusCode expected)
    {
        var text = await response.Content.ReadAsStringAsync();
        Assert.True(response.StatusCode == expected, $"{(int)response.StatusCode} {text}");
        return JsonDocument.Parse(text.Length == 0 ? "{}" : text).RootElement.Clone();
    }

    private static string ErrorOf(JsonElement json) => json.GetProperty("error").GetString()!;

    [Fact]
    public async Task ApplyClaimApproveProveListAndJoin()
    {
        using var server = new GameServerSim(_http);
        var owner = await SignInAsync("owner1");

        // Applying gives a claim code; nothing is listed or joinable yet.
        var applied = await JsonOf(await server.ApplyAsync("Owners Arena"), HttpStatusCode.OK);
        Assert.Equal("unclaimed", applied.GetProperty("status").GetString());
        var code = applied.GetProperty("claim_code").GetString()!;
        Assert.Equal(8, code.Length);
        Assert.Equal("unclaimed", ErrorOf(await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.Forbidden)));

        // Claimed, it waits for an admin.
        var claimed = await JsonOf(await GameServerSim.ClaimAsync(_http, owner, code.ToLowerInvariant()),
                                   HttpStatusCode.OK);
        Assert.Equal("pending", claimed.GetProperty("status").GetString());
        var id = claimed.GetProperty("server_id").GetInt64();
        Assert.Equal("pending", ErrorOf(await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.Forbidden)));
        Assert.Equal("unknown_server",
                     ErrorOf(await JsonOf(await GameServerSim.JoinAsync(_http, owner, new { server_id = id, client_key = ClientKey }),
                                          HttpStatusCode.NotFound)));

        // Approved, its first heartbeat proves its address, and it's listed.
        Assert.True(await fixture.Servers.DecideAsync(id, ServerStore.Status.Approved, CancellationToken.None));
        var beat = await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.OK);
        Assert.Equal("127.0.0.1", beat.GetProperty("address").GetString());
        Assert.Equal(1, server.ChallengesSeen);
        await server.HeartbeatAsync(); // proved once: no more challenges
        Assert.Equal(1, server.ChallengesSeen);
        var listed = (await ListedAsync()).Single(s => s.GetProperty("id").GetInt64() == id);
        Assert.Equal("Owners Arena", listed.GetProperty("name").GetString());
        Assert.Equal(server.PublicKeyHex, listed.GetProperty("public_key").GetString());
        Assert.Equal(server.Port, listed.GetProperty("port").GetInt32());
        Assert.False(listed.GetProperty("official").GetBoolean());
        Assert.Equal(3, listed.GetProperty("players").GetInt32());
        Assert.Equal("gatehouse", listed.GetProperty("rooms")[0].GetProperty("map").GetString());

        // Official, when the admin says so.
        Assert.True(await fixture.Servers.SetOfficialAsync(id, true, CancellationToken.None));
        Assert.True((await ListedAsync()).Single(s => s.GetProperty("id").GetInt64() == id)
                        .GetProperty("official").GetBoolean());

        // A player joins by id and by address, and gets a ticket for this server.
        var player = await SignInAsync("ticketplayer");
        var byId = await JsonOf(await GameServerSim.JoinAsync(_http, player, new { server_id = id, client_key = ClientKey }),
                                HttpStatusCode.OK);
        var byAddress = await JsonOf(await GameServerSim.JoinAsync(_http, player,
                                                                   new { address = $"127.0.0.1:{server.Port}", client_key = ClientKey }),
                                     HttpStatusCode.OK);
        Assert.Equal(id, byAddress.GetProperty("server_id").GetInt64());
        Assert.Equal(server.PublicKeyHex, byId.GetProperty("public_key").GetString());
        var ticketBytes = Convert.FromBase64String(byId.GetProperty("ticket").GetString()!);
        var ticket = TicketFormat.Parse(ticketBytes)!;
        Assert.Equal(server.PublicKey, ticket.ServerKey);
        Assert.Equal(Convert.FromHexString(ClientKey), ticket.ClientKey);
        Assert.Equal("ticketplayer", ticket.Name);
        Assert.InRange((ticket.Expires - DateTimeOffset.UtcNow).TotalSeconds, 30, 61);
        Assert.NotEqual(ticket.Id, TicketFormat.Parse(Convert.FromBase64String(byAddress.GetProperty("ticket").GetString()!))!.Id);

        // ...signed by a published ticket key.
        var keys = await _http.GetFromJsonAsync<JsonElement>("/tickets/keys");
        var keyHex = keys.GetProperty("keys").EnumerateArray()
            .Single(k => k.GetProperty("id").GetInt32() == ticket.KeyId).GetProperty("public_key").GetString()!;
        var publicKey = NSec.Cryptography.PublicKey.Import(SignatureAlgorithm.Ed25519, Convert.FromHexString(keyHex),
                                                           KeyBlobFormat.RawPublicKey);
        var body = ticketBytes.AsSpan(0, ticketBytes.Length - 64);
        Assert.True(SignatureAlgorithm.Ed25519.Verify(publicKey, body, ticketBytes.AsSpan(ticketBytes.Length - 64)));
        ticketBytes[30] ^= 1;
        Assert.False(SignatureAlgorithm.Ed25519.Verify(publicKey, ticketBytes.AsSpan(0, ticketBytes.Length - 64),
                                                       ticketBytes.AsSpan(ticketBytes.Length - 64)));
    }

    [Fact]
    public async Task ARevokedServerIsDroppedAndStaysOut()
    {
        using var server = new GameServerSim(_http);
        var id = await server.RegisterAsync(fixture, await SignInAsync("owner2"));
        await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.OK);
        var player = await SignInAsync("revokeplayer");

        Assert.True(await fixture.Servers.DecideAsync(id, ServerStore.Status.Revoked, CancellationToken.None));
        Assert.Equal("revoked", ErrorOf(await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.Forbidden)));
        Assert.DoesNotContain(await ListedAsync(), s => s.GetProperty("id").GetInt64() == id);
        await JsonOf(await GameServerSim.JoinAsync(_http, player, new { server_id = id, client_key = ClientKey }),
                     HttpStatusCode.NotFound);
        await JsonOf(await GameServerSim.JoinAsync(_http, player, new { address = $"127.0.0.1:{server.Port}", client_key = ClientKey }),
                     HttpStatusCode.NotFound);
        Assert.Equal("revoked", ErrorOf(await JsonOf(await server.ApplyAsync(), HttpStatusCode.Forbidden)));

        // Approved again, it must prove its address again.
        Assert.True(await fixture.Servers.DecideAsync(id, ServerStore.Status.Approved, CancellationToken.None));
        var before = server.ChallengesSeen;
        await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.OK);
        Assert.Equal(before + 1, server.ChallengesSeen);
    }

    [Fact]
    public async Task ARefusedApplicationCantBeApprovedOrReapplied()
    {
        using var server = new GameServerSim(_http);
        var id = await server.RegisterAsync(fixture, await SignInAsync("owner3"), approve: false);
        Assert.True(await fixture.Servers.DecideAsync(id, ServerStore.Status.Refused, CancellationToken.None));
        Assert.False(await fixture.Servers.DecideAsync(id, ServerStore.Status.Approved, CancellationToken.None));
        Assert.Equal("refused", ErrorOf(await JsonOf(await server.ApplyAsync(), HttpStatusCode.Forbidden)));
        Assert.Equal("refused", ErrorOf(await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.Forbidden)));
    }

    [Fact]
    public async Task AnUnclaimedApplicationCantBeApproved()
    {
        using var server = new GameServerSim(_http);
        await JsonOf(await server.ApplyAsync(), HttpStatusCode.OK);
        var row = await fixture.Servers.ByKeyAsync(server.PublicKey, CancellationToken.None);
        Assert.False(await fixture.Servers.DecideAsync(row!.Id, ServerStore.Status.Approved, CancellationToken.None));
    }

    [Fact]
    public async Task ClaimCodesWorkOnceAndOnlyWhenSignedIn()
    {
        using var server = new GameServerSim(_http);
        var code = (await JsonOf(await server.ApplyAsync(), HttpStatusCode.OK)).GetProperty("claim_code").GetString()!;
        await JsonOf(await GameServerSim.ClaimAsync(_http, null, code), HttpStatusCode.Unauthorized);
        await JsonOf(await GameServerSim.ClaimAsync(_http, "not-a-token", code), HttpStatusCode.Unauthorized);
        var owner = await SignInAsync("owner4");
        await JsonOf(await GameServerSim.ClaimAsync(_http, owner, "WRONGONE"), HttpStatusCode.NotFound);
        await JsonOf(await GameServerSim.ClaimAsync(_http, owner, code), HttpStatusCode.OK);
        await JsonOf(await GameServerSim.ClaimAsync(_http, await SignInAsync("thief"), code), HttpStatusCode.NotFound);

        // A code that expired is refused.
        using var late = new GameServerSim(_http);
        var lateCode = (await JsonOf(await late.ApplyAsync(), HttpStatusCode.OK)).GetProperty("claim_code").GetString()!;
        await fixture.SqlAsync("UPDATE servers SET claim_expires_at = now() - interval '1 second' WHERE public_key = @k",
                               ("k", late.PublicKey));
        await JsonOf(await GameServerSim.ClaimAsync(_http, owner, lateCode), HttpStatusCode.NotFound);
    }

    [Fact]
    public async Task BadlySignedRequestsAreRefused()
    {
        using var server = new GameServerSim(_http);
        await server.RegisterAsync(fixture, await SignInAsync("owner5"));
        using var other = Key.Create(SignatureAlgorithm.Ed25519);
        var beat = GameServerSim.Beat();
        var now = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();

        Assert.Equal("unsigned", ErrorOf(await JsonOf(await server.PostAsync("/servers/heartbeat", beat, sign: false),
                                                      HttpStatusCode.Unauthorized)));
        Assert.Equal("bad_signature", ErrorOf(await JsonOf(await server.PostAsync("/servers/heartbeat", beat, signWith: other),
                                                           HttpStatusCode.Unauthorized)));
        Assert.Equal("bad_signature", ErrorOf(await JsonOf(await server.PostAsync("/servers/heartbeat", beat,
                                                                                  signedPath: "/servers/apply"),
                                                           HttpStatusCode.Unauthorized)));
        Assert.Equal("bad_signature", ErrorOf(await JsonOf(await server.PostAsync("/servers/heartbeat", beat,
                                                                                  sentBody: JsonSerializer.SerializeToUtf8Bytes(GameServerSim.Beat(players: 30), ServerStore.Json)),
                                                           HttpStatusCode.Unauthorized)));
        Assert.Equal("bad_time", ErrorOf(await JsonOf(await server.PostAsync("/servers/heartbeat", beat, time: now - 300_000),
                                                      HttpStatusCode.Unauthorized)));
        Assert.Equal("bad_time", ErrorOf(await JsonOf(await server.PostAsync("/servers/heartbeat", beat, time: now + 300_000),
                                                      HttpStatusCode.Unauthorized)));

        // A good request can't be sent twice, nor one older than the last.
        var t = server.NextTime();
        await JsonOf(await server.PostAsync("/servers/heartbeat", beat, time: t), HttpStatusCode.OK);
        Assert.Equal("replayed", ErrorOf(await JsonOf(await server.PostAsync("/servers/heartbeat", beat, time: t),
                                                      HttpStatusCode.Unauthorized)));
        Assert.Equal("replayed", ErrorOf(await JsonOf(await server.PostAsync("/servers/heartbeat", beat, time: t - 1),
                                                      HttpStatusCode.Unauthorized)));
        await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.OK);

        // A key nobody applied with.
        using var stranger = new GameServerSim(_http);
        Assert.Equal("unknown_server", ErrorOf(await JsonOf(await stranger.HeartbeatAsync(), HttpStatusCode.NotFound)));
    }

    [Fact]
    public async Task TheAddressMustBeProvedWithTheServersKey()
    {
        using var server = new GameServerSim(_http) { Mode = GameServerSim.Answering.WithAnotherKey };
        var id = await server.RegisterAsync(fixture, await SignInAsync("owner6"));
        Assert.Equal("address_unproved", ErrorOf(await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.Conflict)));
        Assert.Equal(3, server.ChallengesSeen); // three tries
        server.Mode = GameServerSim.Answering.Never;
        Assert.Equal("address_unproved", ErrorOf(await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.Conflict)));
        Assert.DoesNotContain(await ListedAsync(), s => s.GetProperty("id").GetInt64() == id);
        var player = await SignInAsync("proofplayer");
        await JsonOf(await GameServerSim.JoinAsync(_http, player, new { server_id = id, client_key = ClientKey }),
                     HttpStatusCode.NotFound);

        server.Mode = GameServerSim.Answering.Properly;
        await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.OK);
        Assert.Contains(await ListedAsync(), s => s.GetProperty("id").GetInt64() == id);
    }

    [Fact]
    public async Task MovingToAnotherPortMeansProvingTheAddressAgain()
    {
        using var server = new GameServerSim(_http);
        var id = await server.RegisterAsync(fixture, await SignInAsync("owner7"));
        await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.OK);
        using var elsewhere = new System.Net.Sockets.UdpClient(new IPEndPoint(IPAddress.Loopback, 0)); // nobody answers here
        var newPort = ((IPEndPoint)elsewhere.Client.LocalEndPoint!).Port;
        Assert.Equal("approved",
                     (await JsonOf(await server.ApplyAsync(port: newPort), HttpStatusCode.OK)).GetProperty("status").GetString());
        Assert.DoesNotContain(await ListedAsync(), s => s.GetProperty("id").GetInt64() == id);
        Assert.Equal("address_unproved", ErrorOf(await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.Conflict)));

        await JsonOf(await server.ApplyAsync(), HttpStatusCode.OK); // back where it answers
        await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.OK);
        Assert.Contains(await ListedAsync(), s => s.GetProperty("id").GetInt64() == id);
    }

    [Fact]
    public async Task JoinRefusesTheSignedOutAndWhatCantBeJoined()
    {
        using var server = new GameServerSim(_http);
        var id = await server.RegisterAsync(fixture, await SignInAsync("owner8"));
        await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.OK);
        var body = new { server_id = id, client_key = ClientKey };

        await JsonOf(await GameServerSim.JoinAsync(_http, null, body), HttpStatusCode.Unauthorized);
        await JsonOf(await GameServerSim.JoinAsync(_http, "not-a-token", body), HttpStatusCode.Unauthorized);
        var player = await SignInAsync("joinplayer");
        foreach (var key in new[] { "", "00", ClientKey + "00", "zz" + ClientKey[2..] })
            Assert.Equal("bad_client_key", ErrorOf(await JsonOf(await GameServerSim.JoinAsync(_http, player, new { server_id = id, client_key = key }),
                                                                HttpStatusCode.BadRequest)));
        await JsonOf(await GameServerSim.JoinAsync(_http, player, new { server_id = id + 100000, client_key = ClientKey }),
                     HttpStatusCode.NotFound);
        await JsonOf(await GameServerSim.JoinAsync(_http, player, new { address = "127.0.0.1:1", client_key = ClientKey }),
                     HttpStatusCode.NotFound);
        foreach (var address in new[] { "", "127.0.0.1:0", "127.0.0.1:70000", "bad host:1", "a:b:c" })
            await JsonOf(await GameServerSim.JoinAsync(_http, player, new { address, client_key = ClientKey }),
                         HttpStatusCode.BadRequest);
    }

    [Fact]
    public async Task HeartbeatsWithNonsenseAreRefused()
    {
        using var server = new GameServerSim(_http);
        await server.RegisterAsync(fixture, await SignInAsync("owner9"));
        foreach (var beat in new object[]
                 {
                     new { players = -1, max_players = 10 },
                     new { players = 11, max_players = 10 },
                     new { players = 1, max_players = 5000 },
                     new { players = 1, max_players = 10, rooms = Enumerable.Range(0, 65).Select(_ => new { name = "r" }).ToArray() },
                 })
            await JsonOf(await server.PostAsync("/servers/heartbeat", beat), HttpStatusCode.BadRequest);
    }

    [Fact]
    public async Task BadApplicationsAreRefused()
    {
        using var server = new GameServerSim(_http);
        await JsonOf(await server.PostAsync("/servers/apply", new { name = "ab", host = "127.0.0.1", port = 1 }),
                     HttpStatusCode.BadRequest);
        await JsonOf(await server.PostAsync("/servers/apply", new { name = "Shit Server", host = "127.0.0.1", port = 1 }),
                     HttpStatusCode.BadRequest);
        await JsonOf(await server.PostAsync("/servers/apply", new { name = "Fine Name", host = "127.0.0.1", port = 0 }),
                     HttpStatusCode.BadRequest);
        await JsonOf(await server.PostAsync("/servers/apply", new { name = "Fine Name", host = "not a host", port = 1 }),
                     HttpStatusCode.BadRequest);
        await JsonOf(await server.PostAsync("/servers/apply", new { name = "Fine Name", host = "::1", port = 1 }),
                     HttpStatusCode.BadRequest);
    }

    [Fact]
    public async Task RotatingTheTicketKeyKeepsTheOldOnePublishedForAWhile()
    {
        using var server = new GameServerSim(_http);
        var id = await server.RegisterAsync(fixture, await SignInAsync("owner10"));
        await JsonOf(await server.HeartbeatAsync(), HttpStatusCode.OK);
        var player = await SignInAsync("rotateplayer");
        async Task<int> KeyOfNextTicket()
        {
            var join = await JsonOf(await GameServerSim.JoinAsync(_http, player, new { server_id = id, client_key = ClientKey }),
                                    HttpStatusCode.OK);
            return TicketFormat.Parse(Convert.FromBase64String(join.GetProperty("ticket").GetString()!))!.KeyId;
        }
        var before = await KeyOfNextTicket();
        var rotated = await TicketKeys.RotateAsync(fixture.Db.Source, CancellationToken.None);
        Assert.NotEqual(before, rotated);
        await Task.Delay(TimeSpan.FromSeconds(1.5)); // the tests' service rereads its key every second
        Assert.Equal(rotated, await KeyOfNextTicket());
        var published = (await _http.GetFromJsonAsync<JsonElement>("/tickets/keys")).GetProperty("keys")
            .EnumerateArray().Select(k => k.GetProperty("id").GetInt32()).ToList();
        Assert.Contains(before, published);
        Assert.Contains(rotated, published);

        // After a leak: rotated at once, the old keys (both) are no longer published.
        var fresh = await TicketKeys.RotateAsync(fixture.Db.Source, CancellationToken.None, immediately: true);
        await Task.Delay(TimeSpan.FromSeconds(1.5));
        Assert.Equal(fresh, await KeyOfNextTicket());
        published = (await _http.GetFromJsonAsync<JsonElement>("/tickets/keys")).GetProperty("keys")
            .EnumerateArray().Select(k => k.GetProperty("id").GetInt32()).ToList();
        Assert.Equal([fresh], published);
    }

    [Theory]
    [InlineData("8.8.8.8", true)]
    [InlineData("1.1.1.1", true)]
    [InlineData("100.63.255.255", true)]
    [InlineData("100.128.0.1", true)]
    [InlineData("172.32.0.1", true)]
    [InlineData("0.1.2.3", false)]
    [InlineData("10.0.0.1", false)]
    [InlineData("100.64.0.1", false)]
    [InlineData("127.0.0.1", false)]
    [InlineData("169.254.1.1", false)]
    [InlineData("172.16.0.1", false)]
    [InlineData("172.31.255.255", false)]
    [InlineData("192.0.0.8", false)]
    [InlineData("192.0.2.1", false)]
    [InlineData("192.88.99.1", false)]
    [InlineData("192.168.1.1", false)]
    [InlineData("198.18.0.1", false)]
    [InlineData("198.51.100.1", false)]
    [InlineData("203.0.113.1", false)]
    [InlineData("224.0.0.1", false)]
    [InlineData("255.255.255.255", false)]
    [InlineData("::1", false)]
    [InlineData("2001:4860:4860::8888", false)] // IPv6: the game is IPv4 only
    public void OnlyPublicAddressesAreListed(string address, bool isPublic) =>
        Assert.Equal(isPublic, AddressProof.IsPublic(IPAddress.Parse(address)));
}
