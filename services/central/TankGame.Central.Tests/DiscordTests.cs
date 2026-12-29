using System.Net;
using System.Text;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Mvc.Testing;
using Microsoft.AspNetCore.WebUtilities;
using Microsoft.Extensions.Logging.Abstractions;
using Xunit;

namespace TankGame.Central.Tests;

// Discord sign-in, against canned answers in Discord's place.
public sealed class DiscordTests(CentralFixture central)
{
    private const string Redirect = "https://central.example.org/auth/callback/discord";

    private sealed class FakeDiscord(params (HttpStatusCode Status, string Body)[] answers) : HttpMessageHandler
    {
        private readonly Queue<(HttpStatusCode Status, string Body)> _answers = new(answers);
        public List<(HttpRequestMessage Request, string Body)> Requests { get; } = [];

        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request,
                                                                     CancellationToken cancel)
        {
            Requests.Add((request, request.Content is null ? "" : await request.Content.ReadAsStringAsync(cancel)));
            var (status, body) = _answers.Dequeue();
            return new HttpResponseMessage(status) { Content = new StringContent(body, Encoding.UTF8) };
        }
    }

    private static DiscordProvider Provider(HttpMessageHandler discord) =>
        new(new ProviderOptions { ClientId = "1234", ClientSecret = "shh" }, new HttpClient(discord),
            NullLogger<DiscordProvider>.Instance);

    [Fact]
    public async Task ACodeBecomesTheDiscordAccount()
    {
        var discord = new FakeDiscord(
            (HttpStatusCode.OK, """{"access_token":"at","token_type":"Bearer","expires_in":604800,"scope":"identify"}"""),
            (HttpStatusCode.OK, """{"id":"80351110224678912","username":"nelly","global_name":"Nelly ✨"}"""));
        var who = await Provider(discord).ExchangeAsync("the code", Redirect, "the verifier", default);
        Assert.Equal(new ProviderAccount("80351110224678912", "nelly"), who);

        Assert.Equal(2, discord.Requests.Count);
        var (token, form) = discord.Requests[0];
        Assert.Equal(HttpMethod.Post, token.Method);
        Assert.Equal("https://discord.com/api/oauth2/token", token.RequestUri!.ToString());
        var fields = QueryHelpers.ParseQuery(form);
        Assert.Equal("authorization_code", fields["grant_type"]);
        Assert.Equal("the code", fields["code"]);
        Assert.Equal("the verifier", fields["code_verifier"]);
        Assert.Equal(Redirect, fields["redirect_uri"]);
        Assert.Equal("1234", fields["client_id"]);
        Assert.Equal("shh", fields["client_secret"]);
        var user = discord.Requests[1].Request;
        Assert.Equal("https://discord.com/api/v10/users/@me", user.RequestUri!.ToString());
        Assert.Equal("Bearer at", user.Headers.Authorization!.ToString());
        Assert.All(discord.Requests, r => Assert.StartsWith("DiscordBot (", r.Request.Headers.UserAgent.ToString()));
    }

    [Theory]
    [InlineData(HttpStatusCode.BadRequest, """{"error":"invalid_grant"}""")]
    [InlineData(HttpStatusCode.TooManyRequests, "<html>error code: 1015</html>")]
    [InlineData(HttpStatusCode.OK, "{}")]
    [InlineData(HttpStatusCode.OK, "[]")]
    public async Task ARefusedCodeIsNobody(HttpStatusCode status, string body)
    {
        var discord = new FakeDiscord((status, body));
        Assert.Null(await Provider(discord).ExchangeAsync("bad", Redirect, "v", default));
        Assert.Single(discord.Requests);
    }

    [Theory]
    [InlineData(HttpStatusCode.Unauthorized, """{"message":"401: Unauthorized","code":0}""")]
    [InlineData(HttpStatusCode.OK, """{"username":"no id"}""")]
    public async Task ARefusedProfileIsNobody(HttpStatusCode status, string body)
    {
        var discord = new FakeDiscord((HttpStatusCode.OK, """{"access_token":"at"}"""), (status, body));
        Assert.Null(await Provider(discord).ExchangeAsync("code", Redirect, "v", default));
    }

    // Set up as on the server, the service offers Discord and sends the
    // browser there with what Discord needs.
    [Fact]
    public async Task OnceConfiguredItIsOfferedAndStarts()
    {
        await using var factory = central.Factory.WithWebHostBuilder(web =>
        {
            web.UseSetting("Central:Discord:ClientId", "1234");
            web.UseSetting("Central:Discord:ClientSecret", "shh");
        });
        var http = factory.CreateClient(new WebApplicationFactoryClientOptions { AllowAutoRedirect = false });
        Assert.Equal("{\"providers\":[\"discord\",\"fake\"]}", await http.GetStringAsync("/auth/providers"));

        var start = await http.GetAsync(new GameClient(http).StartUrl(provider: "discord"));
        Assert.Equal(HttpStatusCode.Redirect, start.StatusCode);
        var to = start.Headers.Location!;
        Assert.Equal("https://discord.com/oauth2/authorize", to.GetLeftPart(UriPartial.Path));
        var q = QueryHelpers.ParseQuery(to.Query);
        Assert.Equal("1234", q["client_id"]);
        Assert.Equal("code", q["response_type"]);
        Assert.Equal("identify", q["scope"]);
        Assert.Equal("http://localhost/auth/callback/discord", q["redirect_uri"]);
        Assert.Equal("S256", q["code_challenge_method"]);
        Assert.Equal(43, q["code_challenge"].ToString().Length);
        Assert.NotEmpty(q["state"].ToString());
    }
}
