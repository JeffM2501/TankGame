using System.Net.WebSockets;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using Npgsql;

namespace TankGame.Central;

// The friends WebSocket (GET /social, with the access token as a bearer
// header): presence, and chat between friends. One process holds every
// connection in memory; an account may be connected from a few places.
//
// From the client:  {"type":"where","server_id":N,"in_game":bool,"room":"..."}
//                   {"type":"chat","to":ACCOUNT,"text":"..."}
// To the client:    {"type":"presence","account_id":N,"online":bool,"server_id":N,"server_name":"...",
//                    "in_game":bool,"room":"..."}
//                   {"type":"friends"}  (the lists changed: fetch GET /friends again)
//                   {"type":"chat","from":N,"name":"...","text":"..."}
//                   {"type":"chat_sent","to":N,"text":"..."}
//                   {"type":"chat_refused","to":N,"reason":"offline|not_friends|too_fast|empty"}
public sealed class SocialHub(SocialStore store, ServerStore servers, ModerationStore moderation,
                              CentralOptions options, ILogger<SocialHub> logger)
{
    public const int MaxMessageBytes = 4096;
    public const int MaxConnectionsPerAccount = 4;

    public sealed record Where(long ServerId, string? ServerName, bool InGame, string? Room);

    public sealed record Presence(long AccountId, bool Online, long? ServerId, string? ServerName, bool InGame,
                                  string? Room);

    private sealed class Connection(WebSocket socket, Account account)
    {
        public WebSocket Socket { get; } = socket;
        public Account Account { get; } = account;
        public SemaphoreSlim SendLock { get; } = new(1, 1);
        public Where Where { get; set; } = new(0, null, false, null);
        public DateTimeOffset WhereAt { get; set; } = DateTimeOffset.UtcNow;
        // Chat: a burst, then one a second. Every message: a cap per ten seconds.
        public double ChatTokens { get; set; } = -1;
        public DateTimeOffset ChatAt { get; set; } = DateTimeOffset.UtcNow;
        public int MessagesInWindow { get; set; }
        public DateTimeOffset WindowStart { get; set; } = DateTimeOffset.UtcNow;
    }

    private readonly Lock _lock = new();
    private readonly Dictionary<long, List<Connection>> _connections = new();
    private readonly Dictionary<long, bool> _appearOffline = new(); // while connected

    private static readonly JsonSerializerOptions Json = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower,
        DefaultIgnoreCondition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull,
    };

    // --- Presence -------------------------------------------------------------------------------

    public Presence PresenceOf(long accountId)
    {
        lock (_lock)
        {
            if (!_connections.TryGetValue(accountId, out var list) || list.Count == 0 ||
                _appearOffline.GetValueOrDefault(accountId))
                return new Presence(accountId, false, null, null, false, null);
            var latest = list.MaxBy(c => c.WhereAt)!;
            var w = latest.Where;
            return new Presence(accountId, true, w.ServerId == 0 ? null : w.ServerId, w.ServerName, w.InGame, w.Room);
        }
    }

    public bool IsOnline(long accountId) => PresenceOf(accountId).Online;

    // Tells the account's online friends where it is now.
    private async Task AnnounceAsync(long accountId, CancellationToken cancel)
    {
        var presence = PresenceOf(accountId);
        var message = Message("presence", presence);
        foreach (var friend in await store.FriendsAsync(accountId, cancel))
            await SendToAsync(friend.AccountId, message);
    }

    public async Task SetAppearOfflineAsync(long accountId, bool value, CancellationToken cancel)
    {
        lock (_lock)
        {
            if (_connections.ContainsKey(accountId))
                _appearOffline[accountId] = value;
        }
        await AnnounceAsync(accountId, cancel);
    }

    // The friend lists of these accounts changed (a request, a new friend, a
    // block): they fetch them again, and presence goes to new friends.
    public async Task ListsChangedAsync(CancellationToken cancel, params long[] accountIds)
    {
        foreach (var id in accountIds)
            await SendToAsync(id, Message("friends", null));
        foreach (var id in accountIds)
            if (IsOnline(id))
                await AnnounceAsync(id, cancel);
    }

    // --- Connections ----------------------------------------------------------------------------

    public async Task RunAsync(HttpContext http, Account account)
    {
        lock (_lock)
        {
            if (_connections.TryGetValue(account.Id, out var existing) && existing.Count >= MaxConnectionsPerAccount)
            {
                http.Response.StatusCode = StatusCodes.Status429TooManyRequests;
                return;
            }
        }
        var appearOffline = await store.AppearOfflineAsync(account.Id, http.RequestAborted);
        using var socket = await http.WebSockets.AcceptWebSocketAsync();
        var connection = new Connection(socket, account);
        lock (_lock)
        {
            if (!_connections.TryGetValue(account.Id, out var list))
                _connections[account.Id] = list = [];
            list.Add(connection);
            _appearOffline[account.Id] = appearOffline;
        }
        logger.LogInformation("Account {Account} connected to the friends socket", account.Id);
        // The socket's abort ends the wait for its next message, but not the
        // database queries a message started: those are short and bounded by
        // the command timeout, and when many clients drop at once, cancelling
        // each one's queries means a burst of cancel requests to PostgreSQL
        // (each a new connection to it) and Npgsql's cancel-versus-close races.
        var cancel = http.RequestAborted;
        try
        {
            // What the friends are doing now, then tell them we're here.
            foreach (var friend in await store.FriendsAsync(account.Id, CancellationToken.None))
                await SendAsync(connection, Message("presence", PresenceOf(friend.AccountId)));
            await AnnounceAsync(account.Id, CancellationToken.None);
            await ReadAsync(connection, cancel);
        }
        catch (Exception e) when (e is WebSocketException or OperationCanceledException)
        {
            // gone
        }
        catch (Exception e) when (e is NpgsqlException or TimeoutException)
        {
            logger.LogWarning(e, "Friends socket of account {Account} closed by a database error", account.Id);
            await CloseAsync(connection, WebSocketCloseStatus.InternalServerError, "try again");
        }
        finally
        {
            lock (_lock)
            {
                var list = _connections[account.Id];
                list.Remove(connection);
                if (list.Count == 0)
                {
                    _connections.Remove(account.Id);
                    _appearOffline.Remove(account.Id);
                }
            }
            logger.LogInformation("Account {Account} left the friends socket", account.Id);
            try
            {
                await AnnounceAsync(account.Id, CancellationToken.None);
            }
            catch (Exception e)
            {
                logger.LogWarning(e, "Couldn't announce account {Account} going offline", account.Id);
            }
        }
    }

    private async Task ReadAsync(Connection connection, CancellationToken cancel)
    {
        var buffer = new byte[MaxMessageBytes];
        var socket = connection.Socket;
        while (socket.State == WebSocketState.Open)
        {
            var length = 0;
            ValueWebSocketReceiveResult result;
            do
            {
                if (length == buffer.Length)
                {
                    await CloseAsync(connection, WebSocketCloseStatus.MessageTooBig, "too big");
                    return;
                }
                result = await socket.ReceiveAsync(buffer.AsMemory(length), cancel);
                length += result.Count;
            } while (!result.EndOfMessage);

            if (result.MessageType == WebSocketMessageType.Close)
            {
                await CloseAsync(connection, WebSocketCloseStatus.NormalClosure, "bye");
                return;
            }
            if (!TakeMessage(connection))
            {
                await CloseAsync(connection, WebSocketCloseStatus.PolicyViolation, "too many messages");
                return;
            }
            if (result.MessageType != WebSocketMessageType.Text)
                continue;
            JsonObject? message;
            try
            {
                message = JsonNode.Parse(buffer.AsSpan(0, length)) as JsonObject;
            }
            catch (JsonException)
            {
                message = null;
            }
            if (message is null)
                continue;
            switch (Text(message, "type"))
            {
                case "where":
                    await OnWhereAsync(connection, message, CancellationToken.None);
                    break;
                case "chat":
                    await OnChatAsync(connection, message, CancellationToken.None);
                    break;
            }
        }
    }

    private bool TakeMessage(Connection connection)
    {
        var now = DateTimeOffset.UtcNow;
        if (now - connection.WindowStart > TimeSpan.FromSeconds(10))
        {
            connection.WindowStart = now;
            connection.MessagesInWindow = 0;
        }
        return ++connection.MessagesInWindow <= options.SocialMessagesPer10Seconds;
    }

    private bool TakeChat(Connection connection)
    {
        var now = DateTimeOffset.UtcNow;
        var burst = options.FriendChatBurst;
        if (connection.ChatTokens < 0)
            connection.ChatTokens = burst;
        connection.ChatTokens = Math.Min(burst, connection.ChatTokens +
                                                (now - connection.ChatAt).TotalSeconds * options.FriendChatPerSecond);
        connection.ChatAt = now;
        if (connection.ChatTokens < 1)
            return false;
        connection.ChatTokens -= 1;
        return true;
    }

    private static string? Text(JsonObject o, string key) =>
        o[key] is JsonValue v && v.TryGetValue<string>(out var s) ? s : null;

    private static long? Number(JsonObject o, string key) =>
        o[key] is JsonValue v && v.TryGetValue<long>(out var n) ? n : null;

    private static bool Flag(JsonObject o, string key) =>
        o[key] is JsonValue v && v.TryGetValue<bool>(out var b) && b;

    private async Task OnWhereAsync(Connection connection, JsonObject message, CancellationToken cancel)
    {
        var serverId = Number(message, "server_id") ?? 0;
        string? serverName = null;
        if (serverId != 0)
        {
            var server = await servers.GetAsync(serverId, cancel);
            if (server is null || server.Status != "approved")
                serverId = 0;
            else
                serverName = server.Name;
        }
        var inGame = Flag(message, "in_game");
        var room = inGame ? ChatText.Clean(Text(message, "room"), 40) : "";
        var where = new Where(serverId, serverName, inGame, room.Length == 0 ? null : room);
        if (where == connection.Where)
            return;
        connection.Where = where;
        connection.WhereAt = DateTimeOffset.UtcNow;
        await AnnounceAsync(connection.Account.Id, cancel);
    }

    private async Task OnChatAsync(Connection connection, JsonObject message, CancellationToken cancel)
    {
        var to = Number(message, "to") ?? 0;
        string? refused = null;
        var text = ChatText.Clean(Text(message, "text"));
        if (!TakeChat(connection))
            refused = "too_fast";
        else if (text.Length == 0)
            refused = "empty";
        else if (await moderation.LiveAsync(connection.Account.Id, "mute", cancel) is not null)
            refused = "muted";
        else if (to == connection.Account.Id || !await store.AreFriendsAsync(connection.Account.Id, to, cancel))
            refused = "not_friends";
        else if (!IsOnline(to))
            refused = "offline";
        if (refused is not null)
        {
            await SendAsync(connection, Message("chat_refused", new { to, reason = refused }));
            return;
        }
        await SendToAsync(to, Message("chat", new { from = connection.Account.Id, name = connection.Account.DisplayName,
                                                    text }));
        await SendAsync(connection, Message("chat_sent", new { to, text }));
    }

    // --- Sending --------------------------------------------------------------------------------

    private static byte[] Message(string type, object? body)
    {
        var node = body is null ? new JsonObject() : JsonSerializer.SerializeToNode(body, Json)!.AsObject();
        node.Insert(0, "type", type);
        return Encoding.UTF8.GetBytes(node.ToJsonString());
    }

    private async Task SendToAsync(long accountId, byte[] message)
    {
        List<Connection> targets;
        lock (_lock)
        {
            targets = _connections.TryGetValue(accountId, out var list) ? [.. list] : [];
        }
        foreach (var target in targets)
            await SendAsync(target, message);
    }

    private static async Task SendAsync(Connection connection, byte[] message)
    {
        await connection.SendLock.WaitAsync();
        try
        {
            if (connection.Socket.State == WebSocketState.Open)
                await connection.Socket.SendAsync(message, WebSocketMessageType.Text, true, CancellationToken.None);
        }
        catch (Exception e) when (e is WebSocketException or ObjectDisposedException)
        {
            // gone: its reader cleans up
        }
        finally
        {
            connection.SendLock.Release();
        }
    }

    // A ban: the account's sockets close now (its tokens already stopped working).
    public async Task DisconnectAsync(long accountId, string why)
    {
        List<Connection> targets;
        lock (_lock)
        {
            targets = _connections.TryGetValue(accountId, out var list) ? [.. list] : [];
        }
        foreach (var target in targets)
            await CloseAsync(target, WebSocketCloseStatus.PolicyViolation, why, fromOutside: true);
    }

    // Closes a socket, waiting at most five seconds on a slow client. From
    // outside its receive loop (a ban), it only sends the close frame: the
    // loop, still reading, sees the reply and ends.
    private static async Task CloseAsync(Connection connection, WebSocketCloseStatus status, string why,
                                         bool fromOutside = false)
    {
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(5));
        try
        {
            await connection.SendLock.WaitAsync(timeout.Token);
        }
        catch (OperationCanceledException)
        {
            connection.Socket.Abort();
            return;
        }
        try
        {
            if (connection.Socket.State is WebSocketState.Open or WebSocketState.CloseReceived)
                await (fromOutside ? connection.Socket.CloseOutputAsync(status, why, timeout.Token)
                                   : connection.Socket.CloseAsync(status, why, timeout.Token));
        }
        catch (Exception e) when (e is WebSocketException or ObjectDisposedException or OperationCanceledException)
        {
            connection.Socket.Abort();
        }
        finally
        {
            connection.SendLock.Release();
        }
    }
}
