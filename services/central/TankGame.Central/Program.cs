using System.Net;
using System.Text.Json.Serialization;
using System.Threading.RateLimiting;
using Microsoft.AspNetCore.HttpOverrides;
using Microsoft.Extensions.Options;
using TankGame.Central;

// The TankGame central service (Phase 9): accounts and signing in, game
// servers, the server list, join tickets, friends and friends chat, and
// match results, season stats and ranks.
// docs/CENTRAL_SERVICES.md describes the whole design.

var builder = WebApplication.CreateBuilder(args);

builder.Logging.ClearProviders();
builder.Logging.AddJsonConsole(o =>
{
    o.IncludeScopes = true;
    o.TimestampFormat = "yyyy-MM-ddTHH:mm:ss.fffZ";
    o.UseUtcTimestamp = true;
});

builder.Services.Configure<CentralOptions>(builder.Configuration.GetSection(CentralOptions.Section));
var options = builder.Configuration.GetSection(CentralOptions.Section).Get<CentralOptions>() ?? new CentralOptions();
options.PublicUrl = options.PublicUrl.TrimEnd('/');
options.CallbackUrl = options.CallbackUrl.TrimEnd('/');

var fakeAllowed = builder.Environment.IsDevelopment() || builder.Environment.IsEnvironment("Testing");
if (options.FakeProvider && !fakeAllowed)
    throw new InvalidOperationException(
        "Central:FakeProvider is for tests and development; it is refused in " + builder.Environment.EnvironmentName);
if ((options.AutoApproveServers || options.AllowPrivateAddresses) && !fakeAllowed)
    throw new InvalidOperationException(
        "Central:AutoApproveServers and Central:AllowPrivateAddresses are for tests and development; they are " +
        "refused in " + builder.Environment.EnvironmentName);

if (options.CheckCallbackUrl(fakeAllowed) is { } badCallbackUrl)
    throw new InvalidOperationException($"Central:CallbackUrl ({options.CallbackUrl}): {badCallbackUrl}");
if (options.CheckWebUrl(fakeAllowed) is { } badWebUrl)
    throw new InvalidOperationException($"Central:WebUrl ({options.WebUrl}): {badWebUrl}");

var connectionString = builder.Configuration.GetConnectionString("Central")
    ?? throw new InvalidOperationException("ConnectionStrings:Central is not set");

builder.Services.AddSingleton(options);
builder.Services.AddSingleton(_ => new Database(connectionString));
builder.Services.AddSingleton(sp =>
    DisplayNames.FromFile(options.FilterFile, sp.GetRequiredService<ILogger<DisplayNames>>()));
builder.Services.AddSingleton<AccountStore>();
builder.Services.AddSingleton<ServerStore>();
builder.Services.AddSingleton<TicketKeys>();
builder.Services.AddSingleton<SocialStore>();
builder.Services.AddSingleton<SocialHub>();
builder.Services.AddSingleton<SocketTickets>();
builder.Services.AddSingleton<ResultStore>();
builder.Services.AddSingleton<ModerationStore>();
builder.Services.AddSingleton<AdminStore>();
builder.Services.AddSingleton(new AbuseLimits());
builder.Services.AddHttpClient();
builder.Services.AddSingleton(sp =>
{
    var providers = new Dictionary<string, IIdentityProvider>();
    var http = sp.GetRequiredService<IHttpClientFactory>();
    if (options.GitHub.Configured)
        providers["github"] = new GitHubProvider(options.GitHub, http.CreateClient("github"),
                                                 sp.GetRequiredService<ILogger<GitHubProvider>>());
    if (options.Google.Configured)
        providers["google"] = new GoogleProvider(options.Google, http.CreateClient("google"),
                                                 sp.GetRequiredService<ILogger<GoogleProvider>>());
    if (options.Discord.Configured)
        providers["discord"] = new DiscordProvider(options.Discord, http.CreateClient("discord"),
                                                   sp.GetRequiredService<ILogger<DiscordProvider>>());
    if (options.FakeProvider)
        providers["fake"] = new FakeProvider { PublicUrl = options.PublicUrl };
    return providers;
});
builder.Services.AddHostedService<CleanUp>();

builder.Services.ConfigureHttpJsonOptions(o =>
{
    o.SerializerOptions.PropertyNamingPolicy = System.Text.Json.JsonNamingPolicy.SnakeCaseLower;
    o.SerializerOptions.DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull;
});

// Behind Caddy: believe X-Forwarded-For only from the configured proxies.
builder.Services.Configure<ForwardedHeadersOptions>(o =>
{
    o.ForwardedHeaders = ForwardedHeaders.XForwardedFor | ForwardedHeaders.XForwardedProto;
    o.KnownProxies.Clear();
    o.KnownIPNetworks.Clear();
    foreach (var proxy in options.TrustedProxies)
    {
        if (System.Net.IPNetwork.TryParse(proxy, out var network))
            o.KnownIPNetworks.Add(network);
        else if (IPAddress.TryParse(proxy, out var address))
            o.KnownProxies.Add(address);
    }
});

// Requests the endpoints can't bind are 400s; in development and tests, say why.
builder.Services.Configure<Microsoft.AspNetCore.Routing.RouteHandlerOptions>(o => o.ThrowOnBadRequest = fakeAllowed);
builder.Services.AddRateLimiter(o =>
{
    o.RejectionStatusCode = StatusCodes.Status429TooManyRequests;
    o.AddPolicy("sign-in", context => RateLimitPartition.GetFixedWindowLimiter(
        context.Connection.RemoteIpAddress?.ToString() ?? "unknown",
        _ => new FixedWindowRateLimiterOptions
        {
            PermitLimit = options.SignInPerMinute,
            Window = TimeSpan.FromMinutes(1),
            QueueLimit = 0,
        }));
    o.AddPolicy("servers", context => RateLimitPartition.GetFixedWindowLimiter(
        context.Connection.RemoteIpAddress?.ToString() ?? "unknown",
        _ => new FixedWindowRateLimiterOptions
        {
            PermitLimit = options.ServerRequestsPerMinute,
            Window = TimeSpan.FromMinutes(1),
            QueueLimit = 0,
        }));
    o.AddPolicy("social", context => RateLimitPartition.GetFixedWindowLimiter(
        context.Connection.RemoteIpAddress?.ToString() ?? "unknown",
        _ => new FixedWindowRateLimiterOptions
        {
            PermitLimit = options.SocialRequestsPerMinute,
            Window = TimeSpan.FromMinutes(1),
            QueueLimit = 0,
        }));
    o.AddPolicy("stats", context => RateLimitPartition.GetFixedWindowLimiter(
        context.Connection.RemoteIpAddress?.ToString() ?? "unknown",
        _ => new FixedWindowRateLimiterOptions
        {
            PermitLimit = options.StatsRequestsPerMinute,
            Window = TimeSpan.FromMinutes(1),
            QueueLimit = 0,
        }));
    o.AddPolicy("joins", context => RateLimitPartition.GetFixedWindowLimiter(
        context.Connection.RemoteIpAddress?.ToString() ?? "unknown",
        _ => new FixedWindowRateLimiterOptions
        {
            PermitLimit = options.JoinsPerMinute,
            Window = TimeSpan.FromMinutes(1),
            QueueLimit = 0,
        }));
});

var app = builder.Build();
app.UseForwardedHeaders();
app.UseRateLimiter();
app.UseWebSockets(new WebSocketOptions { KeepAliveInterval = TimeSpan.FromSeconds(30) });

// The schema is brought up to date before anything is served.
await app.Services.GetRequiredService<Database>().MigrateAsync(app.Logger);
var providerNames = app.Services.GetRequiredService<Dictionary<string, IIdentityProvider>>().Keys;
app.Logger.LogInformation("Central service at {PublicUrl}; sign-in providers: {Providers}", options.PublicUrl,
                          providerNames.Count == 0 ? "none" : string.Join(", ", providerNames));

app.MapGet("/health", async (Database db, CancellationToken cancel) =>
    await db.HealthyAsync(cancel) ? Results.Ok(new { status = "ok" }) : Results.StatusCode(503));

SignIn.Map(app, fakeAllowed && options.FakeProvider);
AccountApi.Map(app);
ServerApi.Map(app);
SocialApi.Map(app);
StatsApi.Map(app);
AdminApi.Map(app, options);
if (options.AdminOrigin.Length > 0)
    app.Logger.LogInformation("Admin page at {Origin}/admin (port {Port} only)", options.AdminOrigin.TrimEnd('/'),
                              options.AdminPort);

app.Run();

// For WebApplicationFactory in the tests.
public partial class Program;

namespace TankGame.Central
{
    // Drops expired sign-ins, codes and tokens every ten minutes.
    internal sealed class CleanUp(AccountStore store, SocialStore social, ResultStore results,
                                  ModerationStore moderation, AdminStore admins, ILogger<CleanUp> logger)
        : BackgroundService
    {
        protected override async Task ExecuteAsync(CancellationToken stoppingToken)
        {
            using var timer = new PeriodicTimer(TimeSpan.FromMinutes(10));
            while (await timer.WaitForNextTickAsync(stoppingToken))
            {
                try
                {
                    await store.CleanUpAsync(stoppingToken);
                    await social.CleanUpAsync(stoppingToken);
                    await results.CleanUpAsync(stoppingToken);
                    await moderation.CleanUpAsync(stoppingToken);
                    await admins.CleanUpAsync(stoppingToken);
                }
                catch (Exception e) when (e is not OperationCanceledException)
                {
                    logger.LogWarning(e, "Clean-up failed");
                }
            }
        }
    }
}
