using System.Net;
using System.Text.Json;

namespace TankGame.Central;

// Game servers, the server list and join tickets. docs/CENTRAL_SERVICES.md,
// "Joining a game server" and "Game servers", describes the flow.
public static class ServerApi
{
    public sealed record ApplyRequest(string? Name, string? Host, int Port);
    public sealed record ApplyResponse(long? ServerId, string Status, string? ClaimCode, int? ClaimExpiresIn);
    public sealed record ClaimRequest(string? Code);
    public sealed record ClaimResponse(long ServerId, string Name, string Status);
    public sealed record HeartbeatResponse(long ServerId, string Address, int Port, string Season, long SeasonEnds,
                                           Dictionary<string, int> Tiers,
                                           Dictionary<string, AccountSanctions> Sanctions);
    // A mute or ban in force: its reason, and when it ends (unix seconds; 0:
    // until lifted).
    public sealed record SanctionInfo(string Reason, long Until);
    public sealed record AccountSanctions(SanctionInfo? Ban, SanctionInfo? Mute);
    // A player's report through the game server they're on, with the reported
    // player's recent chat lines the reporter saw.
    public sealed record ServerReport(long Reporter, long Reported, string? Category, string? Details,
                                      List<ReportedLine>? Chat);
    public sealed record ResultResponse(string Result);
    public sealed record ListedServer(long Id, string Name, string Address, int Port, string PublicKey, bool Official,
                                      int Players, int MaxPlayers, List<RoomInfo> Rooms,
                                      string? WebUrl);
    public sealed record ServerList(List<ListedServer> Servers);
    public sealed record KeyList(List<TicketKeys.PublishedKey> Keys);
    public sealed record JoinRequest(long? ServerId, string? Address, string? ClientKey);
    public sealed record JoinResponse(long ServerId, string Name, string Address, int Port, string PublicKey,
                                      string Ticket, int ExpiresIn, string? WebUrl);

    private static IResult Error(string error, int status) =>
        Results.Json(new SignIn.ErrorResponse(error), statusCode: status);

    private static SanctionInfo? Info(Sanction? s) => s is null ? null : new SanctionInfo(s.Reason, s.Until);

    // How a report is answered, from a player or through a server.
    public static IResult ReportAnswer(ModerationStore.ReportOutcome outcome) => outcome switch
    {
        ModerationStore.ReportOutcome.Received => Results.Json(new ResultResponse("received"), statusCode: 202),
        ModerationStore.ReportOutcome.NoSuchPlayer => Error("no_such_player", 404),
        ModerationStore.ReportOutcome.Self => Error("self", 400),
        ModerationStore.ReportOutcome.TooMany => Error("too_many_reports", 429),
        _ => Error("bad_category", 400),
    };

    public static void Map(WebApplication app)
    {
        var servers = app.MapGroup("/servers");

        // A game server applies with its key (at every start: it may have moved).
        servers.MapPost("/apply", async (HttpContext http, ServerStore store, DisplayNames names,
                                         AbuseLimits limits, CentralOptions options, CancellationToken cancel) =>
        {
            var (signed, why) = await ServerRequest.ReadAsync(http.Request, cancel);
            if (signed is null)
                return Error(why, 401);
            ApplyRequest? request;
            try
            {
                request = JsonSerializer.Deserialize<ApplyRequest>(signed.Body, ServerStore.Json);
            }
            catch (JsonException)
            {
                return Error("bad_request", 400);
            }
            var name = names.Clean(request?.Name, out var nameWhy);
            if (request is null || name is null)
                return Error("bad_name: " + nameWhy, 400);
            var host = string.IsNullOrWhiteSpace(request.Host)
                           ? http.Connection.RemoteIpAddress?.MapToIPv4().ToString() ?? ""
                           : request.Host.Trim().ToLowerInvariant();
            if (!AddressProof.IsHostName(host) || request.Port is < 1 or > 65535)
                return Error("bad_address", 400);
            if (await store.ByKeyAsync(signed.Key, cancel) is not null)
            {
                if (!await store.TakeRequestTimeAsync(signed.Key, signed.TimeMs, cancel))
                    return Error("replayed", 401);
            }
            else if (!limits.TryTake("apply", AbuseLimits.Address(http), options.ServerApplicationsPerAddressPerDay,
                                     TimeSpan.FromDays(1)))
            {
                return Error("too_many_applications", 429); // new keys from one address
            }
            var result = await store.ApplyAsync(signed.Key, name, host, request.Port, signed.TimeMs, cancel);
            if (result.Status is ServerStore.Status.Refused or ServerStore.Status.Revoked)
                return Error(result.Status, 403);
            return Results.Json(new ApplyResponse(result.Server?.Id, result.Status, result.ClaimCode,
                                                  result.ClaimCode is null ? null : options.ClaimMinutes * 60));
        }).RequireRateLimiting("servers");

        // The owner claims the server from their account, with the code it printed.
        servers.MapPost("/claim", async (HttpContext http, ClaimRequest request, AccountStore accounts,
                                         ServerStore store, AbuseLimits limits, CentralOptions options,
                                         ILogger<ServerStore> logger, CancellationToken cancel) =>
        {
            var account = await AccountApi.BearerAsync(http, accounts, cancel);
            if (account is null)
                return AccountApi.Unauthorized();
            // Tries, good or bad, so claim codes can't be guessed from one account.
            if (!limits.TryTake("claim", account.Id.ToString(), options.ClaimsPerAccountPerDay, TimeSpan.FromDays(1)))
                return Error("too_many_claims", 429);
            if (request.Code is not { Length: > 0 and <= 32 })
                return Error("unknown_code", 404);
            var server = await store.ClaimAsync(request.Code, account.Id, cancel);
            if (server is null)
                return Error("unknown_code", 404);
            logger.LogInformation("Account {Account} claimed server {Server} ({Name}); now {Status}", account.Id,
                                  server.Id, server.Name, server.Status);
            return Results.Json(new ClaimResponse(server.Id, server.Name, server.Status));
        }).RequireRateLimiting("sign-in");

        // Keeps a server listed. An approved server whose address isn't proved
        // yet (new, moved or re-approved) is checked first.
        servers.MapPost("/heartbeat", async (HttpContext http, ServerStore store, ResultStore results,
                                             ModerationStore moderation, CentralOptions options, ILogger<ServerStore> logger,
                                             CancellationToken cancel) =>
        {
            var (signed, why) = await ServerRequest.ReadAsync(http.Request, cancel);
            if (signed is null)
                return Error(why, 401);
            var server = await store.ByKeyAsync(signed.Key, cancel);
            if (server is null)
                return Error("unknown_server", 404);
            if (!await store.TakeRequestTimeAsync(signed.Key, signed.TimeMs, cancel))
                return Error("replayed", 401);
            if (server.Status != ServerStore.Status.Approved)
                return Error(server.Status, 403); // unclaimed, pending, refused or revoked
            Heartbeat? beat;
            try
            {
                beat = JsonSerializer.Deserialize<Heartbeat>(signed.Body, ServerStore.Json);
            }
            catch (JsonException)
            {
                return Error("bad_request", 400);
            }
            if (beat is null || beat.Players < 0 || beat.MaxPlayers is < 0 or > 1000 || beat.Players > beat.MaxPlayers ||
                beat.Rooms is { Count: > 64 } || beat.Accounts is { Count: > 1000 })
                return Error("bad_request", 400);
            var rooms = (beat.Rooms ?? [])
                .Select(r => new RoomInfo(Clip(r.Name, 32), Clip(r.Map, 64), Clip(r.Mode, 16),
                                          Math.Clamp(r.Players, 0, 1000), Math.Clamp(r.MaxPlayers, 0, 1000)))
                .ToList();

            var address = server.VerifiedAddress;
            if (address is null)
            {
                address = await ProveAsync(server, options, logger, cancel);
                if (address is null)
                    return Error("address_unproved", 409);
                await store.SetVerifiedAsync(server.Id, address, cancel);
                logger.LogInformation("Server {Server} ({Name}) proved it runs at {Address}:{Port}", server.Id,
                                      server.Name, address, server.Port);
            }
            await store.SaveHeartbeatAsync(server.Id, beat with
            {
                Rooms = rooms, Accounts = null, WebUrl = WebAddress(beat.WebUrl, server.Host, options),
            }, cancel);
            var season = Season.Current();
            // The rank tiers of the signed-in players on it, for its scoreboards.
            var accounts = beat.Accounts?.Distinct().ToList() ?? [];
            var tiers = await results.TiersAsync(accounts, cancel);
            // Their mutes and bans: the server mutes them in its chat, and
            // drops banned players.
            var live = await moderation.LiveForAsync(accounts, cancel);
            var sanctions = live.ToDictionary(
                s => s.Key.ToString(),
                s => new AccountSanctions(Info(s.Value.GetValueOrDefault("ban")), Info(s.Value.GetValueOrDefault("mute"))));
            return Results.Json(new HeartbeatResponse(server.Id, address.ToString(), server.Port, season.Id,
                                                      season.Ends.ToUnixTimeSeconds(),
                                                      tiers.ToDictionary(t => t.Key.ToString(), t => t.Value),
                                                      sanctions));
        }).RequireRateLimiting("servers");

        // A finished match. Only approved servers' results count, and only
        // for players who joined them with a ticket (Results.cs).
        servers.MapPost("/results", async (HttpContext http, ServerStore store, ResultStore results,
                                           CancellationToken cancel) =>
        {
            var (signed, why) = await ServerRequest.ReadAsync(http.Request, cancel);
            if (signed is null)
                return Error(why, 401);
            var server = await store.ByKeyAsync(signed.Key, cancel);
            if (server is null)
                return Error("unknown_server", 404);
            if (!await store.TakeRequestTimeAsync(signed.Key, signed.TimeMs, cancel))
                return Error("replayed", 401);
            if (server.Status != ServerStore.Status.Approved)
                return Error(server.Status, 403);
            MatchReport? report;
            try
            {
                report = JsonSerializer.Deserialize<MatchReport>(signed.Body, ServerStore.Json);
            }
            catch (JsonException)
            {
                return Error("bad_request", 400);
            }
            if (report is null)
                return Error("bad_request", 400);
            if (ResultStore.Implausible(report, DateTimeOffset.UtcNow.ToUnixTimeSeconds()) is { } implausible)
                return Error("implausible: " + implausible, 422);
            var outcome = await results.AcceptAsync(server.Id, report, cancel);
            return Results.Json(new ResultResponse(outcome switch
            {
                ResultStore.Outcome.Counted => "counted",
                ResultStore.Outcome.Duplicate => "duplicate",
                _ => "not_counted",
            }));
        }).RequireRateLimiting("servers");

        // A player's report, through the server both players were on (each
        // joined it with a ticket in the last day). Only the reported
        // player's lines are kept from the chat sent with it.
        servers.MapPost("/reports", async (HttpContext http, ServerStore store, ModerationStore moderation,
                                           CancellationToken cancel) =>
        {
            var (signed, why) = await ServerRequest.ReadAsync(http.Request, cancel);
            if (signed is null)
                return Error(why, 401);
            var server = await store.ByKeyAsync(signed.Key, cancel);
            if (server is null)
                return Error("unknown_server", 404);
            if (!await store.TakeRequestTimeAsync(signed.Key, signed.TimeMs, cancel))
                return Error("replayed", 401);
            if (server.Status != ServerStore.Status.Approved)
                return Error(server.Status, 403);
            ServerReport? report;
            try
            {
                report = JsonSerializer.Deserialize<ServerReport>(signed.Body, ServerStore.Json);
            }
            catch (JsonException)
            {
                return Error("bad_request", 400);
            }
            if (report is null || report.Chat is { Count: > ModerationStore.MaxChatLines * 4 })
                return Error("bad_request", 400);
            if (!await moderation.WereOnServerAsync(server.Id, [report.Reporter, report.Reported], cancel))
                return Error("not_on_server", 409);
            var chat = report.Chat?.Where(l => l.From == report.Reported).ToList();
            return ReportAnswer(await moderation.ReportAsync(report.Reporter, report.Reported, server.Id,
                                                             report.Category, report.Details, chat, cancel));
        }).RequireRateLimiting("servers");

        // The server list, for anyone.
        servers.MapGet("", async (ServerStore store, CentralOptions options, CancellationToken cancel) =>
        {
            var list = new List<ListedServer>();
            foreach (var s in await store.ListedAsync(cancel))
            {
                var beat = s.Heartbeat is null ? null : JsonSerializer.Deserialize<Heartbeat>(s.Heartbeat, ServerStore.Json);
                list.Add(new ListedServer(s.Id, s.Name, s.VerifiedAddress!.ToString(), s.Port,
                                          Convert.ToHexStringLower(s.PublicKey), s.Official, beat?.Players ?? 0,
                                          beat?.MaxPlayers ?? 0, beat?.Rooms ?? [],
                                          WebAddress(beat?.WebUrl, s.Host, options)));
            }
            return Results.Json(new ServerList(list));
        });

        // The public halves of the ticket-signing keys, for game servers.
        app.MapGet("/tickets/keys", async (TicketKeys keys, CancellationToken cancel) =>
            Results.Json(new KeyList(await keys.PublishedAsync(cancel))));

        // A join ticket for one server, named by id or by address, bound to the
        // connection key the client will use.
        app.MapPost("/join", async (HttpContext http, JoinRequest request, AccountStore accounts, ServerStore store,
                                    TicketKeys keys, ResultStore results, AbuseLimits limits,
                                    CentralOptions options, CancellationToken cancel) =>
        {
            var account = await AccountApi.BearerAsync(http, accounts, cancel);
            if (account is null)
                return AccountApi.Unauthorized();
            if (!limits.TryTake("join", account.Id.ToString(), options.JoinsPerAccountPerMinute, TimeSpan.FromMinutes(1)))
                return Error("too_many_joins", 429);
            byte[] clientKey;
            try
            {
                clientKey = Convert.FromHexString(request.ClientKey ?? "");
            }
            catch (FormatException)
            {
                return Error("bad_client_key", 400);
            }
            if (clientKey.Length != 32)
                return Error("bad_client_key", 400);

            ServerRow? server = null;
            if (request.ServerId is { } id)
            {
                server = await store.JoinableAsync(id, cancel);
            }
            else if (ParseAddress(request.Address, out var host, out var port))
            {
                var addresses = await AddressProof.ResolveAsync(host, cancel);
                if (addresses.Length > 0)
                    server = await store.JoinableAtAsync(addresses, port, cancel);
            }
            else
            {
                return Error("bad_address", 400);
            }
            if (server is null)
                return Error("unknown_server", 404); // not registered, not approved, revoked or not proved
            var ticket = await keys.IssueAsync(account.Id, account.DisplayName, server.PublicKey, clientKey, cancel);
            await results.RecordTicketAsync(TicketFormat.Parse(ticket)!.Id, account.Id, server.Id, cancel);
            var beat = server.Heartbeat is null
                           ? null
                           : JsonSerializer.Deserialize<Heartbeat>(server.Heartbeat, ServerStore.Json);
            return Results.Json(new JoinResponse(server.Id, server.Name, server.VerifiedAddress!.ToString(), server.Port,
                                                 Convert.ToHexStringLower(server.PublicKey),
                                                 Convert.ToBase64String(ticket), options.TicketSeconds,
                                                 WebAddress(beat?.WebUrl, server.Host, options)));
        }).RequireRateLimiting("joins");
    }

    // Where browsers reach a server, as it says itself, or null: a WebSocket
    // address on the host it applied with, so that a server can't send players'
    // browsers anywhere else. Unencrypted ones only in development.
    public static string? WebAddress(string? url, string host, CentralOptions options) =>
        url is { Length: > 0 and <= 200 } && Uri.TryCreate(url, UriKind.Absolute, out var uri) &&
        (uri.Scheme == Uri.UriSchemeWss || (uri.Scheme == Uri.UriSchemeWs && options.AllowPrivateAddresses)) &&
        uri.Host == host && uri.UserInfo.Length == 0 && uri.Query.Length == 0 && uri.Fragment.Length == 0 &&
        uri.AbsoluteUri == url
            ? url
            : null;

    private static async Task<IPAddress?> ProveAsync(ServerRow server, CentralOptions options, ILogger logger,
                                                     CancellationToken cancel)
    {
        foreach (var address in await AddressProof.ResolveAsync(server.Host, cancel))
        {
            if (!AddressProof.IsPublic(address) && !options.AllowPrivateAddresses)
            {
                logger.LogWarning("Server {Server} names a private or reserved address {Address}; refused", server.Id,
                                  address);
                continue;
            }
            if (await AddressProof.ProveAsync(new IPEndPoint(address, server.Port), server.PublicKey, 3,
                                              TimeSpan.FromSeconds(1.5), cancel))
                return address;
        }
        logger.LogInformation("Server {Server} ({Name}) didn't answer the address check at {Host}:{Port}", server.Id,
                              server.Name, server.Host, server.Port);
        return null;
    }

    // "host" or "host:port" (the game's default port when none is given).
    public static bool ParseAddress(string? text, out string host, out int port)
    {
        host = "";
        port = 27650;
        if (string.IsNullOrWhiteSpace(text) || text.Length > 260)
            return false;
        text = text.Trim();
        var colon = text.LastIndexOf(':');
        if (colon >= 0)
        {
            if (!int.TryParse(text[(colon + 1)..], out port) || port is < 1 or > 65535)
                return false;
            text = text[..colon];
        }
        host = text.ToLowerInvariant();
        return AddressProof.IsHostName(host);
    }

    private static string? Clip(string? s, int max) => s is null ? null : s.Length <= max ? s : s[..max];
}
