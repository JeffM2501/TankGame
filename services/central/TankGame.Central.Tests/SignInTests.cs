using System.Net;
using Xunit;

namespace TankGame.Central.Tests;

public sealed class SignInTests(CentralFixture central)
{
    private static string Unique(string name) => name + Random.Shared.Next(100000, 999999);

    [Fact]
    public async Task HealthCheckSaysOk()
    {
        var response = await central.Client().GetAsync("/health");
        Assert.Equal(HttpStatusCode.OK, response.StatusCode);
    }

    [Fact]
    public async Task OnlyConfiguredProvidersAreOffered()
    {
        var body = await central.Client().GetStringAsync("/auth/providers");
        Assert.Equal("{\"providers\":[\"fake\"]}", body);
    }

    [Fact]
    public async Task TheWholeFlowSignsInRefreshesAndSignsOut()
    {
        var http = central.Client();
        var game = new GameClient(http);
        var login = Unique("Alice");
        var tokens = await game.SignInAsync(login);

        var me = await game.GetMeAsync(tokens.Access);
        Assert.Equal(login, await GameClient.NameOf(me)); // the provider's name, as it was free and clean

        // Signing in again with the same provider account finds the same account.
        var again = await new GameClient(http).SignInAsync(login);
        Assert.Equal(login, await GameClient.NameOf(await game.GetMeAsync(again.Access)));

        // A refresh swaps both tokens; the old access token stops working.
        var refreshed = await GameClient.TokensFrom(await game.RefreshAsync(tokens.Refresh));
        Assert.NotEqual(tokens.Refresh, refreshed.Refresh);
        Assert.Equal(HttpStatusCode.Unauthorized, (await game.GetMeAsync(tokens.Access)).StatusCode);
        Assert.Equal(HttpStatusCode.OK, (await game.GetMeAsync(refreshed.Access)).StatusCode);

        // Signing out ends that session at once, and only that one.
        var signOut = await http.PostAsync("/auth/sign-out", new FormUrlEncodedContent(
            new Dictionary<string, string> { ["refresh_token"] = refreshed.Refresh }));
        Assert.Equal(HttpStatusCode.NoContent, signOut.StatusCode);
        Assert.Equal(HttpStatusCode.Unauthorized, (await game.GetMeAsync(refreshed.Access)).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RefreshAsync(refreshed.Refresh)).StatusCode);
        Assert.Equal(HttpStatusCode.OK, (await game.GetMeAsync(again.Access)).StatusCode);
    }

    [Fact]
    public async Task ACallbackWithAnUnknownOrReusedStateIsRefused()
    {
        var http = central.Client();
        var game = new GameClient(http);
        var unknown = await http.GetAsync("/auth/callback/fake?code=abc&state=" + Tokens.New());
        Assert.Equal(HttpStatusCode.BadRequest, unknown.StatusCode);
        var missing = await http.GetAsync("/auth/callback/fake?code=abc");
        Assert.Equal(HttpStatusCode.BadRequest, missing.StatusCode);

        // Replaying the provider's redirect after it has been used.
        var start = await http.GetAsync(game.StartUrl());
        var query = System.Web.HttpUtility.ParseQueryString(start.Headers.Location!.Query);
        var approve = await http.PostAsync("/fake-provider/authorize", new FormUrlEncodedContent(
            new Dictionary<string, string>
            {
                ["login"] = Unique("Replay"),
                ["state"] = query["state"]!,
                ["redirect_uri"] = query["redirect_uri"]!,
                ["code_challenge"] = query["code_challenge"]!,
            }));
        var callback = approve.Headers.Location!.PathAndQuery;
        Assert.Equal(HttpStatusCode.Redirect, (await http.GetAsync(callback)).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await http.GetAsync(callback)).StatusCode);

        // A state from one provider's sign-in can't finish another's.
        var start2 = await http.GetAsync(new GameClient(http).StartUrl());
        var state2 = System.Web.HttpUtility.ParseQueryString(start2.Headers.Location!.Query)["state"]!;
        Assert.Equal(HttpStatusCode.BadRequest,
                     (await http.GetAsync("/auth/callback/github?code=x&state=" + state2)).StatusCode);
    }

    [Fact]
    public async Task TheGameClientGetsItsOwnStateBack()
    {
        var game = new GameClient(central.Client());
        var landed = await game.BrowserSignInAsync(Unique("State"));
        Assert.Equal(GameClient.Redirect, landed.GetLeftPart(UriPartial.Path));
        Assert.Equal(game.State, GameClient.Param(landed, "state"));
        Assert.NotNull(GameClient.Param(landed, "code"));
    }

    [Fact]
    public async Task ASignInCodeWorksOnceAndComingBackRevokesItsTokens()
    {
        var game = new GameClient(central.Client());
        var landed = await game.BrowserSignInAsync(Unique("Reuse"));
        var code = GameClient.Param(landed, "code")!;
        var tokens = await GameClient.TokensFrom(await game.RedeemAsync(code));
        Assert.Equal(HttpStatusCode.OK, (await game.GetMeAsync(tokens.Access)).StatusCode);

        Assert.Equal(HttpStatusCode.BadRequest, (await game.RedeemAsync(code)).StatusCode);
        Assert.Equal(HttpStatusCode.Unauthorized, (await game.GetMeAsync(tokens.Access)).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RefreshAsync(tokens.Refresh)).StatusCode);
    }

    [Fact]
    public async Task AWrongVerifierOrRedirectBurnsTheCode()
    {
        var game = new GameClient(central.Client());
        var code = GameClient.Param(await game.BrowserSignInAsync(Unique("Verifier")), "code")!;
        var other = new GameClient(central.Client());
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RedeemAsync(code, verifier: other.Verifier)).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RedeemAsync(code)).StatusCode); // burnt

        var code2 = GameClient.Param(await game.BrowserSignInAsync(Unique("Redirect")), "code")!;
        Assert.Equal(HttpStatusCode.BadRequest,
                     (await game.RedeemAsync(code2, redirect: "http://127.0.0.1:43211/callback")).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RedeemAsync(code2)).StatusCode);

        var code3 = GameClient.Param(await game.BrowserSignInAsync(Unique("Short")), "code")!;
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RedeemAsync(code3, verifier: "short")).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RedeemAsync("not-a-code")).StatusCode);
    }

    [Fact]
    public async Task AnExpiredCodeIsRefused()
    {
        var game = new GameClient(central.Client());
        var code = GameClient.Param(await game.BrowserSignInAsync(Unique("Late")), "code")!;
        await central.SqlAsync("UPDATE sign_in_codes SET expires_at = now() - interval '1 second' WHERE code_hash = @h",
                               ("h", Tokens.Hash(code)));
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RedeemAsync(code)).StatusCode);
    }

    [Fact]
    public async Task ARefreshTokenWorksOnceAndComingBackRevokesTheSession()
    {
        var game = new GameClient(central.Client());
        var first = await game.SignInAsync(Unique("Rotate"));
        var second = await GameClient.TokensFrom(await game.RefreshAsync(first.Refresh));

        // The old one comes back (copied by someone): the whole session goes.
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RefreshAsync(first.Refresh)).StatusCode);
        Assert.Equal(HttpStatusCode.Unauthorized, (await game.GetMeAsync(second.Access)).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RefreshAsync(second.Refresh)).StatusCode);
    }

    [Fact]
    public async Task ExpiredTokensAreRefused()
    {
        var game = new GameClient(central.Client());
        var tokens = await game.SignInAsync(Unique("Expiry"));
        await central.SqlAsync("UPDATE access_tokens SET expires_at = now() - interval '1 second' WHERE token_hash = @h",
                               ("h", Tokens.Hash(tokens.Access)));
        Assert.Equal(HttpStatusCode.Unauthorized, (await game.GetMeAsync(tokens.Access)).StatusCode);
        await central.SqlAsync("UPDATE refresh_tokens SET expires_at = now() - interval '1 second' WHERE token_hash = @h",
                               ("h", Tokens.Hash(tokens.Refresh)));
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RefreshAsync(tokens.Refresh)).StatusCode);
    }

    [Fact]
    public async Task ADisabledAccountCanNeitherSignInNorRefresh()
    {
        var game = new GameClient(central.Client());
        var login = Unique("Banned");
        var tokens = await game.SignInAsync(login);
        await central.SqlAsync("UPDATE accounts SET disabled = true WHERE display_name = @n", ("n", login));
        Assert.Equal(HttpStatusCode.Unauthorized, (await game.GetMeAsync(tokens.Access)).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RefreshAsync(tokens.Refresh)).StatusCode);
        var landed = await new GameClient(central.Client()).BrowserSignInAsync(login);
        Assert.Equal("account_unavailable", GameClient.Param(landed, "error"));
    }

    [Theory]
    [InlineData("http://localhost:43210/callback")]     // a name, not the loopback address
    [InlineData("https://127.0.0.1:43210/callback")]
    [InlineData("http://127.0.0.1/callback")]           // no port
    [InlineData("http://127.0.0.1:43210/other")]
    [InlineData("http://127.0.0.1:43210/callback?x=1")]
    [InlineData("http://127.0.0.1:43210/callback#x")]
    [InlineData("http://user@127.0.0.1:43210/callback")]
    [InlineData("http://evil.example/callback")]
    [InlineData("http://127.0.0.1:43210/callback/../callback")]
    public async Task OnlyALoopbackCallbackIsAccepted(string redirect)
    {
        var game = new GameClient(central.Client());
        var response = await central.Client().GetAsync(game.StartUrl(redirect: redirect));
        Assert.Equal(HttpStatusCode.BadRequest, response.StatusCode);
    }

    [Fact]
    public async Task MalformedStartsAreRefused()
    {
        var http = central.Client();
        var game = new GameClient(http);
        Assert.Equal(HttpStatusCode.BadRequest, (await http.GetAsync(game.StartUrl(provider: "nobody"))).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await http.GetAsync(game.StartUrl(provider: "github"))).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await http.GetAsync(game.StartUrl(method: "plain"))).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await http.GetAsync(game.StartUrl(state: "short"))).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest,
                     (await http.GetAsync(game.StartUrl(challenge: game.Verifier))).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await http.GetAsync("/auth/start")).StatusCode);
    }

    [Fact]
    public async Task TheProviderSayingNoReachesTheGameClient()
    {
        var http = central.Client();
        var game = new GameClient(http);
        var start = await http.GetAsync(game.StartUrl());
        var state = System.Web.HttpUtility.ParseQueryString(start.Headers.Location!.Query)["state"]!;
        var back = await http.GetAsync("/auth/callback/fake?error=access_denied&state=" + state);
        Assert.Equal(HttpStatusCode.Redirect, back.StatusCode);
        Assert.Equal("access_denied", GameClient.Param(back.Headers.Location!, "error"));
        Assert.Null(GameClient.Param(back.Headers.Location!, "code"));
    }

    [Fact]
    public async Task UnknownGrantsAreRefused()
    {
        var http = central.Client();
        var response = await http.PostAsync("/auth/token", new FormUrlEncodedContent(
            new Dictionary<string, string> { ["grant_type"] = "password", ["username"] = "a", ["password"] = "b" }));
        Assert.Equal(HttpStatusCode.BadRequest, response.StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest,
                     (await new GameClient(http).RefreshAsync(Tokens.New())).StatusCode);
    }
}
