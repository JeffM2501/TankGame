using System.Net;
using System.Net.Http.Json;
using System.Text.Json;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Mvc.Testing;
using Microsoft.Extensions.Configuration;
using Microsoft.Extensions.DependencyInjection;
using Npgsql;
using Xunit;

[assembly: AssemblyFixture(typeof(TankGame.Central.Tests.CentralFixture))]

namespace TankGame.Central.Tests;

// One central service for the whole test run, on a fresh database that is
// dropped afterwards. The database server comes from TANKGAME_TEST_DB (a
// connection string for a role that may create databases); by default the
// local server as the role tankgame_test, its password from pgpass.
public sealed class CentralFixture : IAsyncLifetime
{
    public const string DefaultAdmin = "Host=127.0.0.1;Port=5432;Username=tankgame_test;Database=postgres";

    private readonly string _admin =
        Environment.GetEnvironmentVariable("TANKGAME_TEST_DB") is { Length: > 0 } s ? s : DefaultAdmin;
    private readonly string _database = "tankgame_test_" + Guid.NewGuid().ToString("N")[..12];

    public WebApplicationFactory<Program> Factory { get; private set; } = null!;
    public string ConnectionString { get; private set; } = "";
    // The service's own stores, for what the admin tool does.
    public ServerStore Servers => Factory.Services.GetRequiredService<ServerStore>();
    public Database Db => Factory.Services.GetRequiredService<Database>();

    public async ValueTask InitializeAsync()
    {
        await using (var admin = new NpgsqlConnection(_admin))
        {
            try
            {
                await admin.OpenAsync();
            }
            catch (Exception e)
            {
                throw new InvalidOperationException(
                    "The central service tests need PostgreSQL: set TANKGAME_TEST_DB to a connection string for a " +
                    "role that may create databases, or create the role tankgame_test (see services/central/README.md). " +
                    e.Message, e);
            }
            await using var create = new NpgsqlCommand($"CREATE DATABASE \"{_database}\"", admin);
            await create.ExecuteNonQueryAsync();
        }
        ConnectionString = new NpgsqlConnectionStringBuilder(_admin) { Database = _database }.ConnectionString;

        var filter = FindUp(Path.Combine("data", "chat", "filter.json"));
        Factory = new WebApplicationFactory<Program>().WithWebHostBuilder(web =>
        {
            web.UseEnvironment("Testing");
            // UseSetting, not ConfigureAppConfiguration: Program reads its
            // settings while the app is built, before that would apply.
            web.UseSetting("ConnectionStrings:Central", ConnectionString);
            web.UseSetting("Central:PublicUrl", "http://localhost");
            web.UseSetting("Central:WebUrl", "http://localhost/play/");
            web.UseSetting("Central:FakeProvider", "true");
            web.UseSetting("Central:FilterFile", filter);
            web.UseSetting("Central:SignInPerMinute", "100000");
            web.UseSetting("Central:ServerRequestsPerMinute", "100000");
            web.UseSetting("Central:JoinsPerMinute", "100000");
            web.UseSetting("Central:SocialRequestsPerMinute", "100000");
            web.UseSetting("Central:StatsRequestsPerMinute", "100000");
            web.UseSetting("Central:SignUpsPerAddressPerDay", "100000");
            web.UseSetting("Central:JoinsPerAccountPerMinute", "100000");
            web.UseSetting("Central:ServerApplicationsPerAddressPerDay", "100000");
            web.UseSetting("Central:ClaimsPerAccountPerDay", "100000");
            web.UseSetting("Central:TicketKeyReloadSeconds", "1");
            // The admin page: the test server's connections have no local port.
            web.UseSetting("Central:AdminOrigin", "http://localhost:5081");
            web.UseSetting("Central:AdminPort", "0");
            web.UseSetting("Central:AllowPrivateAddresses", "true"); // the test game servers are on 127.0.0.1
        });
        _ = Factory.Server; // start it (and run the migrations)
    }

    public async ValueTask DisposeAsync()
    {
        if (Factory is not null)
            await Factory.DisposeAsync();
        NpgsqlConnection.ClearAllPools();
        await using var admin = new NpgsqlConnection(_admin);
        await admin.OpenAsync();
        await using var drop = new NpgsqlCommand($"DROP DATABASE IF EXISTS \"{_database}\" WITH (FORCE)", admin);
        await drop.ExecuteNonQueryAsync();
    }

    public HttpClient Client() =>
        Factory.CreateClient(new WebApplicationFactoryClientOptions { AllowAutoRedirect = false });

    public async Task SqlAsync(string sql, params (string Name, object Value)[] parameters)
    {
        await using var connection = new NpgsqlConnection(ConnectionString);
        await connection.OpenAsync();
        await using var command = new NpgsqlCommand(sql, connection);
        foreach (var (name, value) in parameters)
            command.Parameters.AddWithValue(name, value);
        await command.ExecuteNonQueryAsync();
    }

    private static string FindUp(string relative)
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            var candidate = Path.Combine(dir.FullName, relative);
            if (File.Exists(candidate))
                return candidate;
        }
        throw new FileNotFoundException(relative);
    }
}

// What a game client does to sign in, step by step, so tests can break any step.
public sealed class GameClient(HttpClient http)
{
    public const string Redirect = "http://127.0.0.1:43210/callback";

    public string Verifier { get; } = Tokens.New() + Tokens.New()[..20];
    public string State { get; } = Tokens.New();
    public string Challenge => Tokens.Challenge(Verifier);

    public string StartUrl(string provider = "fake", string? redirect = null, string? state = null,
                           string? challenge = null, string method = "S256") =>
        $"/auth/start?provider={provider}&state={Uri.EscapeDataString(state ?? State)}" +
        $"&code_challenge={Uri.EscapeDataString(challenge ?? Challenge)}&code_challenge_method={method}" +
        $"&redirect_uri={Uri.EscapeDataString(redirect ?? Redirect)}";

    // Start, "sign in" at the fake provider as `login`, and follow the
    // browser back; returns where the browser lands on the game client.
    public async Task<Uri> BrowserSignInAsync(string login, string? redirect = null)
    {
        var start = await http.GetAsync(StartUrl(redirect: redirect));
        Assert.Equal(HttpStatusCode.Redirect, start.StatusCode);
        var authorize = start.Headers.Location!;
        Assert.StartsWith("http://localhost/fake-provider/authorize", authorize.ToString());
        var query = System.Web.HttpUtility.ParseQueryString(authorize.Query);

        var approve = await http.PostAsync("/fake-provider/authorize", new FormUrlEncodedContent(
            new Dictionary<string, string>
            {
                ["login"] = login,
                ["state"] = query["state"]!,
                ["redirect_uri"] = query["redirect_uri"]!,
                ["code_challenge"] = query["code_challenge"]!,
            }));
        Assert.Equal(HttpStatusCode.Redirect, approve.StatusCode);
        var callback = approve.Headers.Location!; // our /auth/callback/fake
        var back = await http.GetAsync(callback.PathAndQuery);
        Assert.Equal(HttpStatusCode.Redirect, back.StatusCode);
        return back.Headers.Location!;
    }

    public static string? Param(Uri uri, string name) => System.Web.HttpUtility.ParseQueryString(uri.Query)[name];

    public Task<HttpResponseMessage> RedeemAsync(string code, string? verifier = null, string? redirect = null) =>
        http.PostAsync("/auth/token", new FormUrlEncodedContent(new Dictionary<string, string>
        {
            ["grant_type"] = "authorization_code",
            ["code"] = code,
            ["code_verifier"] = verifier ?? Verifier,
            ["redirect_uri"] = redirect ?? Redirect,
        }));

    public Task<HttpResponseMessage> RefreshAsync(string refreshToken) =>
        http.PostAsync("/auth/token", new FormUrlEncodedContent(new Dictionary<string, string>
        {
            ["grant_type"] = "refresh_token",
            ["refresh_token"] = refreshToken,
        }));

    public sealed record Tokens2(string Access, string Refresh);

    public static async Task<Tokens2> TokensFrom(HttpResponseMessage response)
    {
        Assert.Equal(HttpStatusCode.OK, response.StatusCode);
        using var json = JsonDocument.Parse(await response.Content.ReadAsStringAsync());
        Assert.Equal("Bearer", json.RootElement.GetProperty("token_type").GetString());
        Assert.True(json.RootElement.GetProperty("expires_in").GetInt32() > 0);
        return new Tokens2(json.RootElement.GetProperty("access_token").GetString()!,
                           json.RootElement.GetProperty("refresh_token").GetString()!);
    }

    // The whole flow; returns the tokens.
    public async Task<Tokens2> SignInAsync(string login)
    {
        var landed = await BrowserSignInAsync(login);
        Assert.Equal(State, Param(landed, "state"));
        return await TokensFrom(await RedeemAsync(Param(landed, "code")!));
    }

    public async Task<HttpResponseMessage> GetMeAsync(string? accessToken)
    {
        using var request = new HttpRequestMessage(HttpMethod.Get, "/me");
        if (accessToken is not null)
            request.Headers.Authorization = new("Bearer", accessToken);
        return await http.SendAsync(request);
    }

    public async Task<HttpResponseMessage> RenameAsync(string? accessToken, string name)
    {
        using var request = new HttpRequestMessage(HttpMethod.Put, "/me/name")
        {
            Content = JsonContent.Create(new { display_name = name }),
        };
        if (accessToken is not null)
            request.Headers.Authorization = new("Bearer", accessToken);
        return await http.SendAsync(request);
    }

    public static async Task<string> NameOf(HttpResponseMessage me)
    {
        Assert.Equal(HttpStatusCode.OK, me.StatusCode);
        using var json = JsonDocument.Parse(await me.Content.ReadAsStringAsync());
        return json.RootElement.GetProperty("display_name").GetString()!;
    }
}
