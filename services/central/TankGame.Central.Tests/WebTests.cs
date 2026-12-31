using System.Net;
using System.Net.Http.Json;
using System.Text.Json;
using Xunit;

namespace TankGame.Central.Tests;

// What the browser version uses: signing in with the refresh token in a
// cookie, tickets for the friends socket, and the servers that take browsers.
public sealed class WebTests(CentralFixture central)
{
    private const string Page = "http://localhost/play/signed-in.html";
    private const string Origin = "http://localhost";

    private static async Task<HttpResponseMessage> PostAsync(HttpClient http, string path, string? cookie,
                                                             Dictionary<string, string> form, string? origin = Origin)
    {
        using var request = new HttpRequestMessage(HttpMethod.Post, path) { Content = new FormUrlEncodedContent(form) };
        if (origin is not null)
            request.Headers.Add("Origin", origin);
        if (cookie is not null)
            request.Headers.Add("Cookie", SignIn.WebCookie + "=" + cookie);
        return await http.SendAsync(request);
    }

    private static Task<HttpResponseMessage> RefreshAsync(HttpClient http, string? cookie, string? origin = Origin) =>
        PostAsync(http, "/auth/web/token", cookie, new() { ["grant_type"] = "refresh_token" }, origin);

    private static Task<HttpResponseMessage> RedeemAsync(HttpClient http, GameClient game, string code,
                                                         string? cookie = null) =>
        PostAsync(http, "/auth/web/token", cookie, new()
        {
            ["grant_type"] = "authorization_code", ["code"] = code, ["code_verifier"] = game.Verifier,
        });

    private static string SetCookie(HttpResponseMessage response) =>
        Assert.Single(response.Headers.GetValues("Set-Cookie"));

    private static async Task<(string Access, string Cookie)> SessionAsync(HttpResponseMessage response)
    {
        var body = await response.Content.ReadAsStringAsync();
        Assert.True(response.StatusCode == HttpStatusCode.OK, body);
        Assert.DoesNotContain("refresh", body); // the page never sees it
        var parts = SetCookie(response).Split("; ");
        Assert.Contains("httponly", parts);
        Assert.Contains("samesite=strict", parts);
        Assert.Contains("path=/auth/web", parts);
        return (JsonDocument.Parse(body).RootElement.GetProperty("access_token").GetString()!, parts[0].Split('=')[1]);
    }

    // The test client would keep and send cookies by itself.
    private HttpClient Client() => central.Factory.CreateClient(new()
    {
        AllowAutoRedirect = false, HandleCookies = false,
    });

    private static async Task<(GameClient Game, string Code)> CodeAsync(HttpClient http)
    {
        var game = new GameClient(http);
        var landed = await game.BrowserSignInAsync("Web" + Random.Shared.Next(100000, 999999), Page);
        Assert.StartsWith(Page + "?", landed.ToString());
        Assert.Equal(game.State, GameClient.Param(landed, "state"));
        return (game, GameClient.Param(landed, "code")!);
    }

    [Fact]
    public async Task ABrowserSignsInRefreshesAndSignsOutByCookie()
    {
        var http = Client();
        var (game, code) = await CodeAsync(http);
        var first = await SessionAsync(await RedeemAsync(http, game, code));
        Assert.Equal(HttpStatusCode.OK, (await game.GetMeAsync(first.Access)).StatusCode);

        var second = await SessionAsync(await RefreshAsync(http, first.Cookie));
        Assert.NotEqual(first.Cookie, second.Cookie);
        Assert.Equal(HttpStatusCode.Unauthorized, (await game.GetMeAsync(first.Access)).StatusCode);
        Assert.Equal(HttpStatusCode.OK, (await game.GetMeAsync(second.Access)).StatusCode);

        // Signing in again replaces the session, whoever it was.
        var (other, otherCode) = await CodeAsync(http);
        var third = await SessionAsync(await RedeemAsync(http, other, otherCode, second.Cookie));
        Assert.Equal(HttpStatusCode.Unauthorized, (await game.GetMeAsync(second.Access)).StatusCode);

        var signOut = await PostAsync(http, "/auth/web/sign-out", third.Cookie, []);
        Assert.Equal(HttpStatusCode.NoContent, signOut.StatusCode);
        Assert.StartsWith(SignIn.WebCookie + "=;", SetCookie(signOut));
        Assert.Equal(HttpStatusCode.Unauthorized, (await game.GetMeAsync(third.Access)).StatusCode);
        var after = await RefreshAsync(http, third.Cookie);
        Assert.Equal(HttpStatusCode.BadRequest, after.StatusCode);
        Assert.StartsWith(SignIn.WebCookie + "=;", SetCookie(after)); // no use keeping it
    }

    [Fact]
    public async Task OnlyTheGamesPageMayUseTheCookie()
    {
        var http = Client();
        var (game, code) = await CodeAsync(http);
        var session = await SessionAsync(await RedeemAsync(http, game, code));
        foreach (var origin in new[] { null, "null", "https://localhost", "http://localhost:81", "http://evil.example" })
        {
            Assert.Equal(HttpStatusCode.Forbidden, (await RefreshAsync(http, session.Cookie, origin)).StatusCode);
            Assert.Equal(HttpStatusCode.Forbidden,
                         (await PostAsync(http, "/auth/web/sign-out", session.Cookie, [], origin)).StatusCode);
        }
        Assert.Equal(HttpStatusCode.BadRequest, (await RefreshAsync(http, null)).StatusCode);
        await SessionAsync(await RefreshAsync(http, session.Cookie)); // unharmed by all that
    }

    [Fact]
    public async Task OneWebAddressMaySignInAndItsCodesStayApart()
    {
        var http = Client();
        var game = new GameClient(http);
        foreach (var bad in new[]
                 {
                     "http://localhost/play/", "http://localhost/play/signed-in.html?x=1",
                     "http://localhost/play/signed-in.html#x", "https://localhost/play/signed-in.html",
                     "http://localhost:81/play/signed-in.html", "http://localhost/play/../signed-in.html",
                     "http://evil.example/play/signed-in.html",
                 })
            Assert.Equal(HttpStatusCode.BadRequest, (await http.GetAsync(game.StartUrl(redirect: bad))).StatusCode);

        // A web code is no use to the desktop's endpoint, which would hand over the refresh token...
        var (web, webCode) = await CodeAsync(http);
        Assert.Equal(HttpStatusCode.BadRequest, (await web.RedeemAsync(webCode, redirect: Page)).StatusCode);
        await SessionAsync(await RedeemAsync(http, web, webCode));
        // ...nor a desktop one to the web's.
        var landed = await game.BrowserSignInAsync("Desk" + Random.Shared.Next(100000, 999999));
        Assert.Equal(HttpStatusCode.BadRequest,
                     (await RedeemAsync(http, game, GameClient.Param(landed, "code")!)).StatusCode);
    }

    [Fact]
    public async Task ABannedBrowserIsToldWhyAndKeepsItsCookie()
    {
        var http = Client();
        var (game, code) = await CodeAsync(http);
        var session = await SessionAsync(await RedeemAsync(http, game, code));
        var me = await (await game.GetMeAsync(session.Access)).Content.ReadFromJsonAsync<JsonElement>();
        await central.SqlAsync(
            "INSERT INTO sanctions (account_id, kind, reason) VALUES (@a, 'ban', 'testing')",
            ("a", me.GetProperty("id").GetInt64()));
        var refused = await RefreshAsync(http, session.Cookie);
        Assert.Equal(HttpStatusCode.Forbidden, refused.StatusCode);
        Assert.Contains("\"banned\"", await refused.Content.ReadAsStringAsync());
        Assert.False(refused.Headers.Contains("Set-Cookie"));
    }

    [Fact]
    public async Task ASocketTicketOpensTheFriendsSocketOnce()
    {
        var player = await Player.SignInAsync(central, "Ticket");
        var response = await player.SendAsync(HttpMethod.Post, "/social/ticket");
        Assert.Equal(HttpStatusCode.OK, response.StatusCode);
        var ticket = (await response.Content.ReadFromJsonAsync<JsonElement>()).GetProperty("ticket").GetString()!;
        Assert.DoesNotContain(player.Access, ticket);

        var sockets = central.Factory.Server.CreateWebSocketClient();
        var address = new Uri("ws://localhost/social?ticket=" + ticket);
        await using (var socket = new SocialSocket(await sockets.ConnectAsync(address, CancellationToken.None)))
        {
            var friend = await Player.SignInAsync(central, "Friend");
            await player.BefriendAsync(friend);
            await socket.WaitForAsync(m => (string?)m["type"] == "friends"); // it is the player's
        }
        await Assert.ThrowsAnyAsync<Exception>(() => sockets.ConnectAsync(address, CancellationToken.None)); // once

        // Nor for other requests, nor without signing in.
        var second = (await (await player.SendAsync(HttpMethod.Post, "/social/ticket")).Content
                          .ReadFromJsonAsync<JsonElement>()).GetProperty("ticket").GetString()!;
        Assert.Equal(HttpStatusCode.Unauthorized,
                     (await central.Client().GetAsync("/friends?ticket=" + second)).StatusCode);
        Assert.Equal(HttpStatusCode.Unauthorized,
                     (await central.Client().PostAsync("/social/ticket", null)).StatusCode);
        // Ended with the session it came from.
        await central.SqlAsync("DELETE FROM access_tokens WHERE token_hash = @h", ("h", Tokens.Hash(player.Access)));
        await Assert.ThrowsAnyAsync<Exception>(() => sockets.ConnectAsync(
            new Uri("ws://localhost/social?ticket=" + second), CancellationToken.None));
    }

    [Theory]
    [InlineData("wss://game.example/play/socket", true)]
    [InlineData("wss://game.example:8443/play/socket", true)]
    [InlineData("ws://game.example/play/socket", false)]
    [InlineData("https://game.example/play/socket", false)]
    [InlineData("wss://evil.example/play/socket", false)]
    [InlineData("wss://game.example.evil.example/", false)]
    [InlineData("wss://game.example@evil.example/", false)]
    [InlineData("wss://x@game.example/", false)]
    [InlineData("wss://game.example/a?b", false)]
    [InlineData("wss://game.example/a b", false)]
    [InlineData("nonsense", false)]
    [InlineData("", false)]
    [InlineData(null, false)]
    public void AServersWebAddressIsOnItsOwnHost(string? url, bool taken) =>
        Assert.Equal(taken ? url : null, ServerApi.WebAddress(url, "game.example", new CentralOptions()));

    [Theory]
    [InlineData("", null)]
    [InlineData("https://game.example/play/", null)]
    [InlineData("https://game.example/play", "ends with /")]
    [InlineData("https://game.example/play/?x", "ends with /")]
    [InlineData("http://game.example/play/", "https")]
    [InlineData("https://other.example/play/", "same origin")]
    public void TheWebPageIsHttpsAndOnThisOrigin(string url, string? wrong)
    {
        var why = new CentralOptions { PublicUrl = "https://game.example", WebUrl = url }.CheckWebUrl(false);
        if (wrong is null)
            Assert.Null(why);
        else
            Assert.Contains(wrong, why);
    }

    // A service that moved to a new name, with its sign-in apps still set to the old one.
    [Fact]
    public async Task CallbacksMayStayOnAnOlderAddress()
    {
        await using var moved = central.Factory.WithWebHostBuilder(
            web => web.UseSetting("Central:CallbackUrl", "http://127.0.0.1/"));
        var http = moved.CreateClient(new() { AllowAutoRedirect = false, HandleCookies = false });
        var start = await http.GetAsync(new GameClient(http).StartUrl(redirect: Page));
        Assert.Equal("http://127.0.0.1/auth/callback/fake", GameClient.Param(start.Headers.Location!, "redirect_uri"));

        // Back on the page at the new address, signed in there; the desktop game is too.
        var (game, code) = await CodeAsync(http);
        var session = await SessionAsync(await RedeemAsync(http, game, code));
        Assert.Equal(HttpStatusCode.OK, (await game.GetMeAsync(session.Access)).StatusCode);
        var desktop = new GameClient(http);
        var landed = await desktop.BrowserSignInAsync("Moved" + Random.Shared.Next(100000, 999999));
        Assert.Equal(HttpStatusCode.OK,
                     (await desktop.RedeemAsync(GameClient.Param(landed, "code")!)).StatusCode);
    }

    [Theory]
    [InlineData("", null)]
    [InlineData("https://old.example", null)]
    [InlineData("https://old.example/auth", "no path")]
    [InlineData("https://x@old.example", "no path")]
    [InlineData("old.example", "no path")]
    [InlineData("http://old.example", "https")]
    public void TheCallbackAddressIsAPlainHttpsOne(string url, string? wrong)
    {
        var why = new CentralOptions { CallbackUrl = url }.CheckCallbackUrl(false);
        if (wrong is null)
            Assert.Null(why);
        else
            Assert.Contains(wrong, why);
    }

    [Fact]
    public async Task TheListAndJoiningSayWhereBrowsersConnect()
    {
        var http = central.Client();
        using var server = new GameServerSim(http);
        var owner = await Player.SignInAsync(central, "WebOwner");
        var id = await server.RegisterAsync(central, owner.Access);
        var key = Convert.ToHexStringLower(new byte[32]);
        foreach (var (said, shown) in new[]
                 {
                     (null, null), ("ws://127.0.0.1:27651/", "ws://127.0.0.1:27651/"),
                     ("wss://evil.example/", null),
                 })
        {
            server.WebUrl = said;
            Assert.Equal(HttpStatusCode.OK, (await server.HeartbeatAsync()).StatusCode);
            var list = await http.GetFromJsonAsync<JsonElement>("/servers");
            var listed = list.GetProperty("servers").EnumerateArray().Single(s => s.GetProperty("id").GetInt64() == id);
            var join = await (await GameServerSim.JoinAsync(http, owner.Access, new { server_id = id, client_key = key }))
                           .Content.ReadFromJsonAsync<JsonElement>();
            foreach (var answer in new[] { listed, join })
                Assert.Equal(shown, answer.TryGetProperty("web_url", out var u) ? u.GetString() : null);
        }
    }
}
