using System.Net;
using System.Net.Http.Json;
using System.Net.WebSockets;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using Xunit;

namespace TankGame.Central.Tests;

// A signed-in player for the friends tests: their tokens, the REST calls,
// and the friends socket.
public sealed class Player
{
    public required string Name { get; init; }
    public required long Id { get; init; }
    public required string Access { get; init; }
    public required HttpClient Http { get; init; }

    public static async Task<Player> SignInAsync(CentralFixture central, string prefix)
    {
        var http = central.Client();
        var game = new GameClient(http);
        var name = prefix + Random.Shared.Next(100000, 999999);
        var tokens = await game.SignInAsync(name);
        var me = await game.GetMeAsync(tokens.Access);
        var json = JsonDocument.Parse(await me.Content.ReadAsStringAsync()).RootElement;
        return new Player
        {
            Name = json.GetProperty("display_name").GetString()!, Id = json.GetProperty("id").GetInt64(),
            Access = tokens.Access, Http = http,
        };
    }

    public async Task<HttpResponseMessage> SendAsync(HttpMethod method, string path, object? body = null)
    {
        using var request = new HttpRequestMessage(method, path);
        request.Headers.Authorization = new("Bearer", Access);
        if (body is not null)
            request.Content = JsonContent.Create(body);
        return await Http.SendAsync(request);
    }

    public async Task<JsonElement> FriendsAsync()
    {
        var response = await SendAsync(HttpMethod.Get, "/friends");
        Assert.Equal(HttpStatusCode.OK, response.StatusCode);
        return JsonDocument.Parse(await response.Content.ReadAsStringAsync()).RootElement;
    }

    public static List<long> Ids(JsonElement lists, string list) =>
        lists.GetProperty(list).EnumerateArray().Select(e => e.GetProperty("account_id").GetInt64()).ToList();

    public async Task<string> RequestAsync(string name, HttpStatusCode expected = HttpStatusCode.OK)
    {
        var response = await SendAsync(HttpMethod.Post, "/friends/requests", new { name });
        Assert.Equal(expected, response.StatusCode);
        var body = await response.Content.ReadAsStringAsync();
        return expected == HttpStatusCode.OK ? JsonDocument.Parse(body).RootElement.GetProperty("status").GetString()!
                                             : body;
    }

    public async Task BefriendAsync(Player other)
    {
        Assert.Equal("sent", await RequestAsync(other.Name));
        Assert.Equal(HttpStatusCode.OK,
                     (await other.SendAsync(HttpMethod.Post, "/friends/accept", new { account_id = Id })).StatusCode);
    }

    public async Task<SocialSocket> ConnectAsync(CentralFixture central)
    {
        var client = central.Factory.Server.CreateWebSocketClient();
        client.ConfigureRequest = r => r.Headers.Authorization = "Bearer " + Access;
        var socket = await client.ConnectAsync(new Uri("ws://localhost/social"), CancellationToken.None);
        return new SocialSocket(socket);
    }
}

public sealed class SocialSocket(WebSocket socket) : IAsyncDisposable
{
    public WebSocket Socket { get; } = socket;
    private readonly List<JsonObject> _seen = [];

    public Task SendAsync(object message) =>
        Socket.SendAsync(Encoding.UTF8.GetBytes(JsonSerializer.Serialize(message)), WebSocketMessageType.Text, true,
                         CancellationToken.None);

    // The first message (seen or still to come) that matches, taken off the list.
    public async Task<JsonObject> WaitForAsync(Func<JsonObject, bool> match, double seconds = 5)
    {
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(seconds));
        while (true)
        {
            var found = _seen.FirstOrDefault(match);
            if (found is not null)
            {
                _seen.Remove(found);
                return found;
            }
            var buffer = new byte[8192];
            var result = await Socket.ReceiveAsync(buffer, timeout.Token);
            if (result.MessageType == WebSocketMessageType.Close)
                throw new InvalidOperationException("closed: " + result.CloseStatus);
            if (JsonNode.Parse(buffer.AsSpan(0, result.Count)) is JsonObject o)
                _seen.Add(o);
        }
    }

    // True if no matching message comes within the time.
    public async Task<bool> NothingLikeAsync(Func<JsonObject, bool> match, double seconds = 0.5)
    {
        try
        {
            await WaitForAsync(match, seconds);
            return false;
        }
        catch (OperationCanceledException)
        {
            return true;
        }
    }

    public static Func<JsonObject, bool> Type(string type) => o => (string?)o["type"] == type;

    public static Func<JsonObject, bool> PresenceOf(long id, bool online) => o =>
        (string?)o["type"] == "presence" && (long?)o["account_id"] == id && (bool?)o["online"] == online;

    public async ValueTask DisposeAsync()
    {
        try
        {
            if (Socket.State == WebSocketState.Open)
                await Socket.CloseAsync(WebSocketCloseStatus.NormalClosure, "bye", CancellationToken.None);
        }
        catch (WebSocketException)
        {
        }
        Socket.Dispose();
    }
}

public sealed class SocialTests(CentralFixture central)
{
    [Fact]
    public async Task FriendRequestsCanBeSentAcceptedDeclinedAndUndone()
    {
        var anna = await Player.SignInAsync(central, "Anna");
        var bert = await Player.SignInAsync(central, "Bert");
        var cleo = await Player.SignInAsync(central, "Cleo");

        Assert.Equal("sent", await anna.RequestAsync(bert.Name.ToUpperInvariant())); // names match as accounts do
        Assert.Equal("sent", await anna.RequestAsync(bert.Name)); // again: still just sent
        Assert.Equal([anna.Id], Player.Ids(await bert.FriendsAsync(), "incoming"));
        Assert.Equal([bert.Id], Player.Ids(await anna.FriendsAsync(), "outgoing"));

        Assert.Equal(HttpStatusCode.OK,
                     (await bert.SendAsync(HttpMethod.Post, "/friends/accept", new { account_id = anna.Id })).StatusCode);
        Assert.Equal([bert.Id], Player.Ids(await anna.FriendsAsync(), "friends"));
        Assert.Equal([anna.Id], Player.Ids(await bert.FriendsAsync(), "friends"));
        Assert.Empty(Player.Ids(await bert.FriendsAsync(), "incoming"));
        Assert.Equal("friends", await anna.RequestAsync(bert.Name));

        // Asking someone who already asked you makes you friends.
        Assert.Equal("sent", await cleo.RequestAsync(anna.Name));
        Assert.Equal("friends", await anna.RequestAsync(cleo.Name));
        Assert.Contains(cleo.Id, Player.Ids(await anna.FriendsAsync(), "friends"));

        // Accepting what nobody asked; unknown names; yourself.
        Assert.Equal(HttpStatusCode.NotFound,
                     (await cleo.SendAsync(HttpMethod.Post, "/friends/accept", new { account_id = bert.Id })).StatusCode);
        await anna.RequestAsync("Nobody" + Random.Shared.Next(1000000), HttpStatusCode.NotFound);
        await anna.RequestAsync(anna.Name, HttpStatusCode.BadRequest);

        // Declined, and withdrawn.
        Assert.Equal("sent", await bert.RequestAsync(cleo.Name));
        Assert.Equal(HttpStatusCode.OK, (await cleo.SendAsync(HttpMethod.Delete, $"/friends/requests/{bert.Id}")).StatusCode);
        Assert.Empty(Player.Ids(await bert.FriendsAsync(), "outgoing"));
        Assert.Equal("sent", await bert.RequestAsync(cleo.Name));
        Assert.Equal(HttpStatusCode.OK, (await bert.SendAsync(HttpMethod.Delete, $"/friends/requests/{cleo.Id}")).StatusCode);
        Assert.Empty(Player.Ids(await cleo.FriendsAsync(), "incoming"));

        // Unfriended.
        Assert.Equal(HttpStatusCode.OK, (await bert.SendAsync(HttpMethod.Delete, $"/friends/{anna.Id}")).StatusCode);
        Assert.DoesNotContain(bert.Id, Player.Ids(await anna.FriendsAsync(), "friends"));
        Assert.Equal(HttpStatusCode.NotFound, (await bert.SendAsync(HttpMethod.Delete, $"/friends/{anna.Id}")).StatusCode);
    }

    [Fact]
    public async Task EverythingRefusesASignedOutCaller()
    {
        var http = central.Client();
        foreach (var (method, path) in new[]
                 {
                     (HttpMethod.Get, "/friends"), (HttpMethod.Post, "/friends/requests"), (HttpMethod.Post, "/friends/accept"),
                     (HttpMethod.Delete, "/friends/requests/1"), (HttpMethod.Delete, "/friends/1"),
                     (HttpMethod.Post, "/blocks"), (HttpMethod.Delete, "/blocks/1"), (HttpMethod.Put, "/me/presence"),
                     (HttpMethod.Get, "/social"),
                 })
        {
            using var request = new HttpRequestMessage(method, path) { Content = JsonContent.Create(new { }) };
            request.Headers.TryAddWithoutValidation("Authorization", "Bearer not-a-token");
            Assert.Equal(HttpStatusCode.Unauthorized, (await http.SendAsync(request)).StatusCode);
        }
        var client = central.Factory.Server.CreateWebSocketClient();
        await Assert.ThrowsAnyAsync<Exception>(() =>
            client.ConnectAsync(new Uri("ws://localhost/social"), CancellationToken.None));
    }

    [Fact]
    public async Task BlocksWorkBothWaysAndStaySecret()
    {
        var anna = await Player.SignInAsync(central, "Anna");
        var bert = await Player.SignInAsync(central, "Bert");
        await anna.BefriendAsync(bert);

        // Bert blocks Anna by name: the friendship ends.
        Assert.Equal(HttpStatusCode.OK, (await bert.SendAsync(HttpMethod.Post, "/blocks", new { name = anna.Name })).StatusCode);
        Assert.Empty(Player.Ids(await anna.FriendsAsync(), "friends"));
        Assert.Equal([anna.Id], Player.Ids(await bert.FriendsAsync(), "blocked"));

        // Anna's request looks sent but never arrives; Bert's to Anna goes nowhere either.
        Assert.Equal("sent", await anna.RequestAsync(bert.Name));
        Assert.Empty(Player.Ids(await bert.FriendsAsync(), "incoming"));
        Assert.Empty(Player.Ids(await anna.FriendsAsync(), "outgoing"));
        Assert.Equal("sent", await bert.RequestAsync(anna.Name));
        Assert.Empty(Player.Ids(await anna.FriendsAsync(), "incoming"));

        // No chat either way.
        await using var annaSocket = await anna.ConnectAsync(central);
        await using var bertSocket = await bert.ConnectAsync(central);
        await annaSocket.SendAsync(new { type = "chat", to = bert.Id, text = "hello?" });
        var refused = await annaSocket.WaitForAsync(SocialSocket.Type("chat_refused"));
        Assert.Equal("not_friends", (string?)refused["reason"]);
        await bertSocket.SendAsync(new { type = "chat", to = anna.Id, text = "hi" });
        Assert.Equal("not_friends", (string?)(await bertSocket.WaitForAsync(SocialSocket.Type("chat_refused")))["reason"]);
        Assert.True(await bertSocket.NothingLikeAsync(SocialSocket.Type("chat")));
        Assert.True(await annaSocket.NothingLikeAsync(SocialSocket.Type("chat")));

        // Unblocked: they can be friends again.
        Assert.Equal(HttpStatusCode.OK, (await bert.SendAsync(HttpMethod.Delete, $"/blocks/{anna.Id}")).StatusCode);
        await anna.BefriendAsync(bert);
        Assert.Equal([bert.Id], Player.Ids(await anna.FriendsAsync(), "friends"));

        Assert.Equal(HttpStatusCode.BadRequest,
                     (await bert.SendAsync(HttpMethod.Post, "/blocks", new { account_id = bert.Id })).StatusCode);
        Assert.Equal(HttpStatusCode.NotFound,
                     (await bert.SendAsync(HttpMethod.Post, "/blocks", new { account_id = 987654321L })).StatusCode);
    }

    [Fact]
    public async Task FriendsSeeEachOthersPresence()
    {
        var anna = await Player.SignInAsync(central, "Anna");
        var bert = await Player.SignInAsync(central, "Bert");
        var stranger = await Player.SignInAsync(central, "Cleo");
        await anna.BefriendAsync(bert);
        var owner = await new GameClient(central.Client()).SignInAsync("Owner" + Random.Shared.Next(100000, 999999));
        using var server = new GameServerSim(central.Client());
        var serverId = await server.RegisterAsync(central, owner.Access, "Presence Arena");

        await using var bertSocket = await bert.ConnectAsync(central);
        await using var strangerSocket = await stranger.ConnectAsync(central);
        await bertSocket.WaitForAsync(SocialSocket.PresenceOf(anna.Id, false)); // the snapshot on connecting

        var annaSocket = await anna.ConnectAsync(central);
        await bertSocket.WaitForAsync(SocialSocket.PresenceOf(anna.Id, true));
        await annaSocket.WaitForAsync(SocialSocket.PresenceOf(bert.Id, true));

        // Where Anna plays (the server's name comes from the service, not the client).
        await annaSocket.SendAsync(new { type = "where", server_id = serverId, in_game = true, room = "Gatehouse\u202E TDM" });
        var where = await bertSocket.WaitForAsync(o => SocialSocket.PresenceOf(anna.Id, true)(o) && o["server_id"] is not null);
        Assert.Equal("Presence Arena", (string?)where["server_name"]);
        Assert.Equal("Gatehouse TDM", (string?)where["room"]);
        Assert.True((bool?)where["in_game"]);
        var friends = await bert.FriendsAsync();
        Assert.Equal("Presence Arena", friends.GetProperty("friends")[0].GetProperty("server_name").GetString());

        // A server that isn't approved shows as no server.
        await annaSocket.SendAsync(new { type = "where", server_id = 999999, in_game = true, room = "Lobby" });
        var unknown = await bertSocket.WaitForAsync(o => SocialSocket.PresenceOf(anna.Id, true)(o) && (string?)o["room"] == "Lobby");
        Assert.Null(unknown["server_id"]);

        // Appearing offline.
        Assert.Equal(HttpStatusCode.OK,
                     (await anna.SendAsync(HttpMethod.Put, "/me/presence", new { appear_offline = true })).StatusCode);
        await bertSocket.WaitForAsync(SocialSocket.PresenceOf(anna.Id, false));
        Assert.False((await bert.FriendsAsync()).GetProperty("friends")[0].GetProperty("online").GetBoolean());
        await bertSocket.SendAsync(new { type = "chat", to = anna.Id, text = "there?" });
        Assert.Equal("offline", (string?)(await bertSocket.WaitForAsync(SocialSocket.Type("chat_refused")))["reason"]);
        Assert.True((await anna.FriendsAsync()).GetProperty("appear_offline").GetBoolean());
        await anna.SendAsync(HttpMethod.Put, "/me/presence", new { appear_offline = false });
        await bertSocket.WaitForAsync(SocialSocket.PresenceOf(anna.Id, true));

        // Leaving.
        await annaSocket.DisposeAsync();
        await bertSocket.WaitForAsync(SocialSocket.PresenceOf(anna.Id, false));

        // Someone who isn't a friend heard none of it.
        Assert.True(await strangerSocket.NothingLikeAsync(o => (long?)o["account_id"] == anna.Id));
    }

    [Fact]
    public async Task NewFriendsAreToldAndSeeEachOther()
    {
        var anna = await Player.SignInAsync(central, "Anna");
        var bert = await Player.SignInAsync(central, "Bert");
        await using var annaSocket = await anna.ConnectAsync(central);
        await using var bertSocket = await bert.ConnectAsync(central);
        Assert.Equal("sent", await anna.RequestAsync(bert.Name));
        await bertSocket.WaitForAsync(SocialSocket.Type("friends"));
        await bert.SendAsync(HttpMethod.Post, "/friends/accept", new { account_id = anna.Id });
        await annaSocket.WaitForAsync(SocialSocket.Type("friends"));
        await annaSocket.WaitForAsync(SocialSocket.PresenceOf(bert.Id, true));
        await bertSocket.WaitForAsync(SocialSocket.PresenceOf(anna.Id, true));
    }

    [Fact]
    public async Task FriendsChatIsDeliveredCleanedAndLimited()
    {
        var anna = await Player.SignInAsync(central, "Anna");
        var bert = await Player.SignInAsync(central, "Bert");
        var cleo = await Player.SignInAsync(central, "Cleo");
        await anna.BefriendAsync(bert);
        await anna.BefriendAsync(cleo);
        await using var annaSocket = await anna.ConnectAsync(central);
        await using var bertSocket = await bert.ConnectAsync(central);

        await annaSocket.SendAsync(new { type = "chat", to = bert.Id, text = "  hi\u200B   there\u0007 " });
        var got = await bertSocket.WaitForAsync(SocialSocket.Type("chat"));
        Assert.Equal("hi there", (string?)got["text"]);
        Assert.Equal(anna.Id, (long?)got["from"]);
        Assert.Equal(anna.Name, (string?)got["name"]);
        Assert.Equal("hi there", (string?)(await annaSocket.WaitForAsync(SocialSocket.Type("chat_sent")))["text"]);

        // Too long: cut to 200.
        await bertSocket.SendAsync(new { type = "chat", to = anna.Id, text = new string('x', 500) });
        Assert.Equal(200, ((string?)(await annaSocket.WaitForAsync(SocialSocket.Type("chat")))["text"])!.Length);

        // Cleo is a friend but offline; Bert and Cleo aren't friends; nothing to say; not a number.
        await annaSocket.SendAsync(new { type = "chat", to = cleo.Id, text = "hey" });
        Assert.Equal("offline", (string?)(await annaSocket.WaitForAsync(SocialSocket.Type("chat_refused")))["reason"]);
        await bertSocket.SendAsync(new { type = "chat", to = cleo.Id, text = "hey" });
        Assert.Equal("not_friends", (string?)(await bertSocket.WaitForAsync(SocialSocket.Type("chat_refused")))["reason"]);
        await annaSocket.SendAsync(new { type = "chat", to = bert.Id, text = " \u200B " });
        Assert.Equal("empty", (string?)(await annaSocket.WaitForAsync(SocialSocket.Type("chat_refused")))["reason"]);
        await annaSocket.SendAsync(new { type = "chat", to = "bert", text = "hey" });
        Assert.Equal("not_friends", (string?)(await annaSocket.WaitForAsync(SocialSocket.Type("chat_refused")))["reason"]);

        // A burst, then too fast.
        var refusedFast = false;
        for (var i = 0; i < 8 && !refusedFast; ++i)
        {
            await annaSocket.SendAsync(new { type = "chat", to = bert.Id, text = $"spam {i}" });
            var answer = await annaSocket.WaitForAsync(o => (string?)o["type"] is "chat_sent" or "chat_refused");
            refusedFast = (string?)answer["reason"] == "too_fast";
        }
        Assert.True(refusedFast);
    }

    [Fact]
    public async Task TooManyMessagesCloseTheSocket()
    {
        var anna = await Player.SignInAsync(central, "Anna");
        await using var socket = await anna.ConnectAsync(central);
        for (var i = 0; i < 60 && socket.Socket.State == WebSocketState.Open; ++i)
        {
            try
            {
                await socket.SendAsync(new { type = "where", server_id = 0, in_game = true, room = $"r{i}" });
            }
            catch (WebSocketException)
            {
                break;
            }
        }
        var closed = await Assert.ThrowsAsync<InvalidOperationException>(() =>
            socket.WaitForAsync(_ => false, 5));
        Assert.Contains("PolicyViolation", closed.Message);
    }

    [Fact]
    public async Task FriendRequestsAreRateLimited()
    {
        var anna = await Player.SignInAsync(central, "Anna");
        var bert = await Player.SignInAsync(central, "Bert");
        for (var i = 0; i < 20; ++i)
            Assert.Equal("sent", await anna.RequestAsync(bert.Name));
        await anna.RequestAsync(bert.Name, HttpStatusCode.TooManyRequests);
    }

    [Fact]
    public async Task HeartbeatRepliesNameTheSeason()
    {
        var owner = await new GameClient(central.Client()).SignInAsync("Owner" + Random.Shared.Next(100000, 999999));
        using var server = new GameServerSim(central.Client());
        await server.RegisterAsync(central, owner.Access);
        var reply = await server.HeartbeatAsync();
        Assert.Equal(HttpStatusCode.OK, reply.StatusCode);
        var json = JsonDocument.Parse(await reply.Content.ReadAsStringAsync()).RootElement;
        var season = Season.Current();
        Assert.Equal(season.Id, json.GetProperty("season").GetString());
        Assert.Equal(season.Ends.ToUnixTimeSeconds(), json.GetProperty("season_ends").GetInt64());
    }

    [Theory]
    [InlineData("2026-01-01T00:00:00Z", "2026-Q1", "2026-04-01T00:00:00Z")]
    [InlineData("2026-03-31T23:59:59Z", "2026-Q1", "2026-04-01T00:00:00Z")]
    [InlineData("2026-04-01T00:00:00Z", "2026-Q2", "2026-07-01T00:00:00Z")]
    [InlineData("2026-12-31T23:59:59Z", "2026-Q4", "2027-01-01T00:00:00Z")]
    [InlineData("2027-01-01T01:00:00+02:00", "2026-Q4", "2027-01-01T00:00:00Z")] // still 2026 in UTC
    public void SeasonsAreCalendarQuartersInUtc(string when, string id, string ends)
    {
        var season = Season.At(DateTimeOffset.Parse(when, System.Globalization.CultureInfo.InvariantCulture));
        Assert.Equal(id, season.Id);
        Assert.Equal(DateTimeOffset.Parse(ends, System.Globalization.CultureInfo.InvariantCulture), season.Ends);
    }

    [Theory]
    [InlineData("  hello   world ", "hello world")]
    [InlineData("a\u202Eb\u200Dc\u0000d", "abcd")]
    [InlineData("tab\there\nnewline", "tab here newline")]
    [InlineData("e\u0301\u0301\u0301\u0301", "e\u0301\u0301")]
    [InlineData("\uD800lone", "lone")]
    [InlineData("", "")]
    public void ChatTextIsCleanedLikeTheGames(string text, string clean) => Assert.Equal(clean, ChatText.Clean(text));
}
