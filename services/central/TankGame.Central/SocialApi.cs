namespace TankGame.Central;

// Friends, requests, blocks and "appear offline" (bearer token), and the
// friends WebSocket. Changes are pushed to the people involved through the hub.
//
//   GET    /friends                     the lists, with each friend's presence
//   POST   /friends/requests  {name}    ask someone (by display name) to be friends
//   POST   /friends/accept    {account_id}
//   DELETE /friends/requests/{id}       decline theirs, or withdraw ours
//   DELETE /friends/{id}                unfriend
//   POST   /blocks            {account_id} or {name}
//   DELETE /blocks/{id}
//   PUT    /me/presence       {appear_offline}
//   POST   /reports           {account_id} or {name}, {category, details}: report a player
//   GET    /social                      the WebSocket (SocialHub)
//   POST   /social/ticket               for a browser, which can't put the bearer token in a
//                                       WebSocket's handshake: GET /social?ticket=... instead, once, soon
public static class SocialApi
{
    public sealed record FriendEntry(long AccountId, string Name, bool Online, long? ServerId, string? ServerName,
                                     bool InGame, string? Room);
    public sealed record FriendsResponse(List<FriendEntry> Friends, List<Person> Incoming, List<Person> Outgoing,
                                         List<Person> Blocked, bool AppearOffline);
    public sealed record NameRequest(string? Name);
    public sealed record AccountRequest(long? AccountId, string? Name);
    public sealed record PresenceRequest(bool AppearOffline);
    public sealed record RequestResponse(string Status, long AccountId, string Name);
    public sealed record SocketTicketResponse(string Ticket, int ExpiresIn);
    public sealed record ReportRequest(long? AccountId, string? Name, string? Category, string? Details);

    private static IResult Error(string error, int status) =>
        Results.Json(new SignIn.ErrorResponse(error), statusCode: status);

    public static void Map(WebApplication app)
    {
        var social = app.MapGroup("").RequireRateLimiting("social");
        social.AddEndpointFilter(async (context, next) =>
        {
            var store = context.HttpContext.RequestServices.GetRequiredService<AccountStore>();
            var account = await AccountApi.BearerAsync(context.HttpContext, store, context.HttpContext.RequestAborted);
            if (account is null && context.HttpContext.Request.Path == "/social" &&
                context.HttpContext.Request.Query["ticket"].ToString() is { Length: > 0 } ticket &&
                context.HttpContext.RequestServices.GetRequiredService<SocketTickets>().Take(ticket) is { } token)
                account = await store.AuthenticateAsync(token, context.HttpContext.RequestAborted);
            if (account is null)
                return AccountApi.Unauthorized();
            context.HttpContext.Items[typeof(Account)] = account;
            return await next(context);
        });
        static Account Me(HttpContext http) => (Account)http.Items[typeof(Account)]!;

        social.MapGet("/friends", async (HttpContext http, SocialStore store, SocialHub hub, CancellationToken cancel) =>
        {
            var lists = await store.ListsAsync(Me(http).Id, cancel);
            var friends = lists.Friends.Select(f =>
            {
                var p = hub.PresenceOf(f.AccountId);
                return new FriendEntry(f.AccountId, f.Name, p.Online, p.ServerId, p.ServerName, p.InGame, p.Room);
            }).ToList();
            return Results.Json(new FriendsResponse(friends, lists.Incoming, lists.Outgoing, lists.Blocked,
                                                    lists.AppearOffline));
        });

        social.MapPost("/friends/requests", async (HttpContext http, NameRequest request, SocialStore store,
                                                   SocialHub hub, CancellationToken cancel) =>
        {
            var me = Me(http);
            if (string.IsNullOrWhiteSpace(request.Name) || request.Name.Length > 64)
                return Error("unknown_name", 404);
            var (result, to) = await store.RequestAsync(me.Id, request.Name, cancel);
            switch (result)
            {
                case SocialStore.RequestResult.UnknownName:
                    return Error("unknown_name", 404);
                case SocialStore.RequestResult.Self:
                    return Error("self", 400);
                case SocialStore.RequestResult.TooMany:
                    return Error("too_many_requests", 429);
                case SocialStore.RequestResult.AlreadyFriends:
                    return Results.Json(new RequestResponse("friends", to!.AccountId, to.Name));
                case SocialStore.RequestResult.NowFriends:
                    await hub.ListsChangedAsync(cancel, me.Id, to!.AccountId);
                    return Results.Json(new RequestResponse("friends", to.AccountId, to.Name));
                default:
                    // Sent, or already sent; also what a block looks like from outside.
                    await hub.ListsChangedAsync(cancel, me.Id, to!.AccountId);
                    return Results.Json(new RequestResponse("sent", to.AccountId, to.Name));
            }
        });

        social.MapPost("/friends/accept", async (HttpContext http, AccountRequest request, SocialStore store,
                                                 SocialHub hub, CancellationToken cancel) =>
        {
            var me = Me(http);
            if (request.AccountId is not { } from || !await store.AcceptAsync(me.Id, from, cancel))
                return Error("no_request", 404);
            await hub.ListsChangedAsync(cancel, me.Id, from);
            return Results.Ok();
        });

        social.MapDelete("/friends/requests/{id:long}", async (HttpContext http, long id, SocialStore store,
                                                               SocialHub hub, CancellationToken cancel) =>
        {
            var me = Me(http);
            if (!await store.RemoveRequestAsync(me.Id, id, cancel))
                return Error("no_request", 404);
            await hub.ListsChangedAsync(cancel, me.Id, id);
            return Results.Ok();
        });

        social.MapDelete("/friends/{id:long}", async (HttpContext http, long id, SocialStore store, SocialHub hub,
                                                      CancellationToken cancel) =>
        {
            var me = Me(http);
            if (!await store.UnfriendAsync(me.Id, id, cancel))
                return Error("not_friends", 404);
            await hub.ListsChangedAsync(cancel, me.Id, id);
            return Results.Ok();
        });

        social.MapPost("/blocks", async (HttpContext http, AccountRequest request, SocialStore store, SocialHub hub,
                                         AccountStore accounts, CancellationToken cancel) =>
        {
            var me = Me(http);
            long? target = request.AccountId;
            if (target is null && !string.IsNullOrWhiteSpace(request.Name) && request.Name.Length <= 64)
                target = (await store.FindByNameAsync(request.Name, cancel))?.AccountId;
            if (target is not { } id || await accounts.GetAsync(id, cancel) is null)
                return Error("unknown_account", 404);
            if (id == me.Id)
                return Error("self", 400);
            await store.BlockAsync(me.Id, id, cancel);
            await hub.ListsChangedAsync(cancel, me.Id, id);
            return Results.Ok();
        });

        // A report straight from a player (from the friends window, say); one
        // made in a game goes through the game server, with the chat it saw.
        social.MapPost("/reports", async (HttpContext http, ReportRequest request, SocialStore store,
                                          ModerationStore moderation, CancellationToken cancel) =>
        {
            var me = Me(http);
            long? target = request.AccountId;
            if (target is null && !string.IsNullOrWhiteSpace(request.Name) && request.Name.Length <= 64)
                target = (await store.FindByNameAsync(request.Name, cancel))?.AccountId;
            if (target is not { } id)
                return Error("no_such_player", 404);
            return ServerApi.ReportAnswer(await moderation.ReportAsync(me.Id, id, null, request.Category,
                                                                       request.Details, null, cancel));
        });

        social.MapDelete("/blocks/{id:long}", async (HttpContext http, long id, SocialStore store, SocialHub hub,
                                                     CancellationToken cancel) =>
        {
            var me = Me(http);
            if (!await store.UnblockAsync(me.Id, id, cancel))
                return Error("not_blocked", 404);
            await hub.ListsChangedAsync(cancel, me.Id);
            return Results.Ok();
        });

        social.MapPut("/me/presence", async (HttpContext http, PresenceRequest request, SocialStore store,
                                             SocialHub hub, CancellationToken cancel) =>
        {
            var me = Me(http);
            await store.SetAppearOfflineAsync(me.Id, request.AppearOffline, cancel);
            await hub.SetAppearOfflineAsync(me.Id, request.AppearOffline, cancel);
            return Results.Ok();
        });

        social.MapPost("/social/ticket", (HttpContext http, SocketTickets tickets, CentralOptions options) =>
            AccountApi.BearerToken(http) is { } token
                ? Results.Json(new SocketTicketResponse(tickets.New(token), options.SocketTicketSeconds))
                : AccountApi.Unauthorized());

        // The WebSocket: authenticated by the same bearer header in its
        // handshake, or by a ticket.
        social.MapGet("/social", async (HttpContext http, SocialHub hub) =>
        {
            if (!http.WebSockets.IsWebSocketRequest)
                return Error("websocket_expected", 400);
            await hub.RunAsync(http, Me(http));
            return Results.Empty;
        });
    }
}
