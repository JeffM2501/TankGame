using System.Net;
using System.Net.Http.Json;
using Xunit;

namespace TankGame.Central.Tests;

public sealed class AccountTests(CentralFixture central)
{
    private static string Unique(string name) => name + Random.Shared.Next(100000, 999999);

    [Theory]
    [InlineData(null)]
    [InlineData("")]
    [InlineData("Basic dXNlcjpwYXNz")]
    [InlineData("Bearer ")]
    [InlineData("Bearer not-a-token")]
    public async Task EveryEndpointRefusesASignedOutCaller(string? authorization)
    {
        var http = central.Client();
        using var get = new HttpRequestMessage(HttpMethod.Get, "/me");
        using var put = new HttpRequestMessage(HttpMethod.Put, "/me/name")
        {
            Content = JsonContent.Create(new { display_name = "Intruder" }),
        };
        foreach (var request in new[] { get, put })
        {
            if (authorization is { Length: > 0 })
                request.Headers.TryAddWithoutValidation("Authorization", authorization);
            Assert.Equal(HttpStatusCode.Unauthorized, (await http.SendAsync(request)).StatusCode);
        }
    }

    [Fact]
    public async Task ARenameChangesOnlyTheCallersAccount()
    {
        var http = central.Client();
        var a = new GameClient(http);
        var b = new GameClient(http);
        var aName = Unique("Anna");
        var bName = Unique("Bert");
        var aTokens = await a.SignInAsync(aName);
        var bTokens = await b.SignInAsync(bName);

        var newName = Unique("Annie");
        Assert.Equal(HttpStatusCode.OK, (await a.RenameAsync(aTokens.Access, newName)).StatusCode);
        Assert.Equal(newName, await GameClient.NameOf(await a.GetMeAsync(aTokens.Access)));
        Assert.Equal(bName, await GameClient.NameOf(await b.GetMeAsync(bTokens.Access)));

        // B can't take A's name, or one that looks like it.
        Assert.Equal(HttpStatusCode.Conflict, (await b.RenameAsync(bTokens.Access, newName)).StatusCode);
        Assert.Equal(HttpStatusCode.Conflict, (await b.RenameAsync(bTokens.Access, newName.ToUpperInvariant())).StatusCode);
        var lookalike = newName.Replace("i", "1").Replace("A", "4");
        Assert.Equal(HttpStatusCode.Conflict, (await b.RenameAsync(bTokens.Access, lookalike)).StatusCode);
        Assert.Equal(bName, await GameClient.NameOf(await b.GetMeAsync(bTokens.Access)));

        // A may change the case of its own name.
        Assert.Equal(HttpStatusCode.OK, (await a.RenameAsync(aTokens.Access, newName.ToLowerInvariant())).StatusCode);
    }

    [Theory]
    [InlineData("ab")]                       // too short
    [InlineData("abcdefghijklmnopqrstu")]    // too long
    [InlineData("-dash")]                    // must start with a letter or digit
    [InlineData("nämé")]                     // ASCII only
    [InlineData("tab\tname")]
    [InlineData("Fuck Face")]
    [InlineData("xXshitXx")]
    [InlineData("big ass")]
    [InlineData("F.U.C.K")]
    public async Task BadNamesAreRefused(string name)
    {
        var game = new GameClient(central.Client());
        var tokens = await game.SignInAsync(Unique("Namer"));
        Assert.Equal(HttpStatusCode.BadRequest, (await game.RenameAsync(tokens.Access, name)).StatusCode);
    }

    [Theory]
    [InlineData("Classic")]   // holds "ass" but not as a word
    [InlineData("Tankbuster")]
    [InlineData("Sniper.42")]
    [InlineData("  Spaced   Out  ")]
    public async Task OrdinaryNamesAreAllowed(string name)
    {
        var game = new GameClient(central.Client());
        var tokens = await game.SignInAsync(Unique("Namer"));
        var response = await game.RenameAsync(tokens.Access, name + Random.Shared.Next(10, 99));
        Assert.True(response.StatusCode is HttpStatusCode.OK or HttpStatusCode.Conflict,
                    $"{name}: {response.StatusCode} {await response.Content.ReadAsStringAsync()}");
    }

    [Fact]
    public async Task ANewAccountWithAnUnusableProviderNameGetsAPlaceholder()
    {
        var game = new GameClient(central.Client());
        var tokens = await game.SignInAsync("x"); // too short to be a name
        Assert.StartsWith("Tanker", await GameClient.NameOf(await game.GetMeAsync(tokens.Access)));
    }
}

public sealed class DisplayNameKeyTests
{
    [Theory]
    [InlineData("Alice", "A1ice")]
    [InlineData("Alice", "a l i c e")]
    [InlineData("Alice", "ALLICE")]
    [InlineData("Modern", "Mod3rn")]
    [InlineData("Modern", "Modem")]  // rn looks like m
    [InlineData("Sniper", "5n1per")]
    public void LookalikesShareAKey(string a, string b) => Assert.Equal(DisplayNames.Key(a), DisplayNames.Key(b));

    [Theory]
    [InlineData("Alice", "Alicia")]
    [InlineData("Tank", "Tonk")]
    public void DifferentNamesDont(string a, string b) => Assert.NotEqual(DisplayNames.Key(a), DisplayNames.Key(b));

    [Fact]
    public void TokensAndLoopbackAddressesAreChecked()
    {
        Assert.Equal(43, Tokens.New().Length);
        var verifier = Tokens.New();
        Assert.True(Tokens.VerifierMatches(verifier, Tokens.Challenge(verifier)));
        Assert.False(Tokens.VerifierMatches(Tokens.New(), Tokens.Challenge(verifier)));
        Assert.True(Tokens.IsLoopbackRedirect("http://127.0.0.1:5000/callback"));
        Assert.False(Tokens.IsLoopbackRedirect("http://127.0.0.1:5000/Callback"));
        Assert.False(Tokens.IsLoopbackRedirect("http://127.0.0.1:80/callback"));
    }
}

public sealed class ProductionTests
{
    [Fact]
    public void TheFakeProviderIsRefusedOutsideDevelopmentAndTesting()
    {
        using var factory = new Microsoft.AspNetCore.Mvc.Testing.WebApplicationFactory<Program>().WithWebHostBuilder(web =>
        {
            web.UseSetting("environment", "Production");
            web.UseSetting("ConnectionStrings:Central", "Host=127.0.0.1;Database=unused");
            web.UseSetting("Central:FakeProvider", "true");
        });
        var error = Assert.ThrowsAny<Exception>(() => factory.Server);
        Assert.Contains("FakeProvider", error.ToString());
    }
}
