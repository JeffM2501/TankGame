using System.Net;
using System.Net.Http.Json;
using System.Security.Cryptography;
using System.Text.Json;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Logging.Abstractions;
using Xunit;

namespace TankGame.Central.Tests;

// Match results, season stats and ranks (Phase 9 milestone 6).
public sealed class ResultsTests(CentralFixture fixture)
{
    private readonly HttpClient _http = fixture.Client();
    private static readonly string ClientKey = Convert.ToHexStringLower(RandomNumberGenerator.GetBytes(32));

    // An approved server that has proved its address.
    private async Task<(GameServerSim Server, long Id)> ServerAsync(string name = "Ranked Server")
    {
        var owner = await Player.SignInAsync(fixture, "owner");
        var server = new GameServerSim(fixture.Client());
        var id = await server.RegisterAsync(fixture, owner.Access, name);
        Assert.Equal(HttpStatusCode.OK, (await server.HeartbeatAsync()).StatusCode);
        return (server, id);
    }

    // A player's ticket id for a server, as the game server sees it.
    private static async Task<string> TicketAsync(Player p, long serverId)
    {
        var response = await GameServerSim.JoinAsync(p.Http, p.Access, new { server_id = serverId, client_key = ClientKey });
        Assert.Equal(HttpStatusCode.OK, response.StatusCode);
        var ticket = Convert.FromBase64String((await response.Content.ReadFromJsonAsync<JsonElement>())
                                                  .GetProperty("ticket").GetString()!);
        return Convert.ToHexStringLower(TicketFormat.Parse(ticket)!.Id);
    }

    private sealed record Seat(Player Player, string Ticket, int Team = 0, int Score = 0, int Kills = 0,
                               int Deaths = 0, int Captures = 0, double Seconds = 300);

    private static object Report(IEnumerable<Seat> seats, string mode = "ffa", int teams = 1, int[]? teamScores = null,
                                 double duration = 300, string? reportId = null, long? ended = null) => new
    {
        report_id = reportId ?? Convert.ToHexStringLower(RandomNumberGenerator.GetBytes(16)),
        room = "Proving Ground FFA",
        map = "proving_ground",
        mode,
        teams,
        duration,
        ended = ended ?? DateTimeOffset.UtcNow.ToUnixTimeSeconds(),
        team_scores = teamScores ?? new int[teams],
        players = seats.Select(s => new
        {
            account_id = s.Player.Id, ticket_id = s.Ticket, team = s.Team, score = s.Score, kills = s.Kills,
            deaths = s.Deaths, captures = s.Captures, seconds = s.Seconds,
        }),
    };

    private static async Task<string> ResultOf(HttpResponseMessage response, HttpStatusCode expected = HttpStatusCode.OK)
    {
        var text = await response.Content.ReadAsStringAsync();
        Assert.True(response.StatusCode == expected, $"{(int)response.StatusCode} {text}");
        var json = JsonDocument.Parse(text).RootElement;
        return json.TryGetProperty("result", out var r) ? r.GetString()! : json.GetProperty("error").GetString()!;
    }

    private static async Task<JsonElement> MeAsync(Player p, string? season = null)
    {
        var response = await p.SendAsync(HttpMethod.Get, "/stats/me" + (season is null ? "" : "?season=" + season));
        Assert.Equal(HttpStatusCode.OK, response.StatusCode);
        return JsonDocument.Parse(await response.Content.ReadAsStringAsync()).RootElement.Clone();
    }

    // One free-for-all match, `a` beating `b`.
    private static async Task<string> BeatAsync(GameServerSim server, long serverId, Player a, Player b) =>
        await ResultOf(await server.PostAsync("/servers/results",
                                              Report([new Seat(a, await TicketAsync(a, serverId), Score: 10, Kills: 10),
                                                      new Seat(b, await TicketAsync(b, serverId), Score: 3, Kills: 3)])));

    [Fact]
    public void PairwiseEloWinsDrawsAndTeams()
    {
        // Two equal players: the winner gains K/2, the loser loses it.
        var duel = Ranking.Changes([new Ranking.Entry(0, 10, 1000), new Ranking.Entry(0, 5, 1000)], false, [0]);
        Assert.Equal(16, duel[0], 6);
        Assert.Equal(-16, duel[1], 6);
        // A draw between equals changes nothing; an upset moves more.
        Assert.All(Ranking.Changes([new(0, 5, 1000), new(0, 5, 1000)], false, [0]), c => Assert.Equal(0, c, 6));
        var upset = Ranking.Changes([new(0, 9, 800), new(0, 1, 1200)], false, [0]);
        Assert.True(upset[0] > 29 && upset[1] < -29);
        // Free-for-all: everyone against everyone, and it adds up to nothing.
        var ffa = Ranking.Changes([new(0, 20, 1000), new(0, 10, 1100), new(0, 5, 900), new(0, 5, 1000)], false, [0]);
        Assert.Equal(0, ffa.Sum(), 6);
        Assert.True(ffa[0] > 0 && ffa[2] < 0);
        Assert.Equal(["win", "loss", "loss", "loss"],
                     Ranking.Outcomes([new(0, 20, 1000), new(0, 10, 1100), new(0, 5, 900), new(0, 5, 1000)], false, [0]));
        Assert.Equal(["draw", "draw", "loss"],
                     Ranking.Outcomes([new(0, 7, 1000), new(0, 7, 1000), new(0, 1, 1000)], false, [0]));
        // Teams: only the teams' scores matter, and teammates aren't opponents.
        var team = Ranking.Changes([new(0, 0, 1000), new(0, 50, 1000), new(1, 99, 1000)], true, [3, 1]);
        Assert.Equal(16, team[0], 6);
        Assert.Equal(16, team[1], 6);
        Assert.Equal(-16, team[2], 6);
        Assert.Equal(["win", "win", "loss"],
                     Ranking.Outcomes([new(0, 0, 1000), new(0, 50, 1000), new(1, 99, 1000)], true, [3, 1]));
        Assert.Equal(["draw", "draw"], Ranking.Outcomes([new(0, 0, 1000), new(1, 0, 1000)], true, [2, 2]));
        // Alone (or only teammates): nothing to compare with.
        Assert.Equal(0, Ranking.Changes([new(0, 5, 1000), new(0, 9, 1000)], true, [1, 0])[0]);
    }

    [Theory]
    [InlineData(10, 0, 10, 10)]       // under the limit: all of it
    [InlineData(10, 195, 6.25, 205)]  // 5 in full, then 5 at a quarter
    [InlineData(10, 300, 2.5, 310)]   // past it: a quarter
    [InlineData(-10, 300, -10, 300)]  // losses count in full, and don't lower the total
    public void ThePerServerLimit(double change, double before, double counted, double after)
    {
        var (c, g) = Ranking.Limit(change, before, Ranking.ServerGainFull, Ranking.ServerGainRest);
        Assert.Equal(counted, c, 6);
        Assert.Equal(after, g, 6);
    }

    [Theory]
    [InlineData(1200, 4, Ranking.Tier.Unranked)]
    [InlineData(900, 5, Ranking.Tier.Bronze)]
    [InlineData(1000, 5, Ranking.Tier.Silver)]
    [InlineData(1100, 9, Ranking.Tier.Gold)]
    [InlineData(1300, 9, Ranking.Tier.Platinum)]
    [InlineData(1450, 9, Ranking.Tier.Diamond)]
    public void Tiers(double rating, int matches, Ranking.Tier tier) =>
        Assert.Equal(tier, Ranking.TierOf(rating, matches, 5));

    [Fact]
    public void ImplausibleReportsAreNamed()
    {
        var now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        var ticket = new string('a', 32);
        MatchReport Good() => new(new string('0', 32), "Room", "map", "ffa", 1, 300, now, [0],
                                  [new ReportedPlayer(1, ticket, 0, 10, 10, 5, 0, 300),
                                   new ReportedPlayer(2, ticket, 0, 5, 5, 10, 0, 300)]);
        Assert.Null(ResultStore.Implausible(Good(), now));
        var player = Good().Players![0];
        Assert.Equal("report_id", ResultStore.Implausible(Good() with { ReportId = "xyz" }, now));
        Assert.Equal("room", ResultStore.Implausible(Good() with { Room = " " }, now));
        Assert.Equal("mode", ResultStore.Implausible(Good() with { Mode = "golf" }, now));
        Assert.Equal("mode", ResultStore.Implausible(Good() with { Mode = "tdm", Teams = 1 }, now));
        Assert.Equal("mode", ResultStore.Implausible(Good() with { Teams = 2 }, now));
        Assert.Equal("team_scores", ResultStore.Implausible(Good() with { Mode = "tdm", Teams = 2 }, now));
        Assert.Equal("duration", ResultStore.Implausible(Good() with { Duration = 5 }, now));
        Assert.Equal("duration", ResultStore.Implausible(Good() with { Duration = double.NaN }, now));
        Assert.Equal("ended", ResultStore.Implausible(Good() with { Ended = now - 3600 }, now));
        Assert.Equal("ended", ResultStore.Implausible(Good() with { Ended = now + 3600 }, now));
        Assert.Equal("players", ResultStore.Implausible(Good() with { Players = [player, player] }, now));
        Assert.Equal("players", ResultStore.Implausible(
                                    Good() with { Players = Enumerable.Range(1, 65).Select(i => player with { AccountId = i }).ToList() },
                                    now));
        Assert.Equal("player", ResultStore.Implausible(Good() with { Players = [player with { Team = 1 }] }, now));
        Assert.Equal("player", ResultStore.Implausible(Good() with { Players = [player with { Seconds = 400 }] }, now));
        Assert.Equal("player", ResultStore.Implausible(Good() with { Players = [player with { TicketId = "zz" }] }, now));
        Assert.Equal("player_stats", ResultStore.Implausible(Good() with { Players = [player with { Kills = 500 }] }, now));
        Assert.Equal("player_stats", ResultStore.Implausible(Good() with { Players = [player with { Deaths = 200 }] }, now));
        Assert.Equal("player_stats", ResultStore.Implausible(Good() with { Players = [player with { Captures = 1 }] }, now));
        Assert.Equal("player_stats", ResultStore.Implausible(Good() with { Players = [player with { Score = 99999 }] }, now));
    }

    [Fact]
    public async Task AResultCountsOnceAndMovesRatings()
    {
        var (server, serverId) = await ServerAsync();
        using var _ = server;
        var a = await Player.SignInAsync(fixture, "ann");
        var b = await Player.SignInAsync(fixture, "bob");
        var report = Report([new Seat(a, await TicketAsync(a, serverId), Score: 12, Kills: 12, Deaths: 4),
                             new Seat(b, await TicketAsync(b, serverId), Score: 4, Kills: 4, Deaths: 12)]);
        Assert.Equal("counted", await ResultOf(await server.PostAsync("/servers/results", report)));
        Assert.Equal("duplicate", await ResultOf(await server.PostAsync("/servers/results", report)));

        var me = await MeAsync(a);
        Assert.Equal(1016, me.GetProperty("rating").GetInt32());
        Assert.Equal(1, me.GetProperty("matches").GetInt32());
        Assert.Equal(1, me.GetProperty("wins").GetInt32());
        Assert.Equal(12, me.GetProperty("kills").GetInt32());
        Assert.Equal(5, me.GetProperty("minutes").GetInt32());
        Assert.Equal("unranked", me.GetProperty("tier").GetString());
        Assert.Equal(4, me.GetProperty("placement_left").GetInt32());
        Assert.Equal(JsonValueKind.Null, me.TryGetProperty("place", out var place) ? place.ValueKind : JsonValueKind.Null);
        var them = await MeAsync(b);
        Assert.Equal(984, them.GetProperty("rating").GetInt32());
        Assert.Equal(1, them.GetProperty("losses").GetInt32());

        // Nothing yet in another season; signed out, no stats.
        Assert.Equal(0, (await MeAsync(a, "2001-Q1")).GetProperty("matches").GetInt32());
        Assert.Equal(HttpStatusCode.Unauthorized, (await _http.GetAsync("/stats/me")).StatusCode);
        Assert.Equal(HttpStatusCode.BadRequest, (await a.SendAsync(HttpMethod.Get, "/stats/me?season=2026-Q5")).StatusCode);
    }

    [Fact]
    public async Task OnlyMatchesWithTwoRatedSignedInPlayersCount()
    {
        var (server, serverId) = await ServerAsync();
        using var _ = server;
        var (other, otherId) = await ServerAsync("Another Server");
        using var __ = other;
        var a = await Player.SignInAsync(fixture, "ann");
        var b = await Player.SignInAsync(fixture, "bob");
        var ta = await TicketAsync(a, serverId);
        var tb = await TicketAsync(b, serverId);
        async Task<string> Post(object report) => await ResultOf(await server.PostAsync("/servers/results", report));

        // Alone.
        Assert.Equal("not_counted", await Post(Report([new Seat(a, ta, Score: 5)])));
        // The other there for less than half the match.
        Assert.Equal("not_counted", await Post(Report([new Seat(a, ta, Score: 5), new Seat(b, tb, Seconds: 100)])));
        // A team match with everyone on one team.
        Assert.Equal("not_counted", await Post(Report([new Seat(a, ta), new Seat(b, tb)], "tdm", 2, [5, 0])));
        // A made-up ticket, or one for another server, doesn't count.
        Assert.Equal("not_counted",
                     await Post(Report([new Seat(a, ta), new Seat(b, Convert.ToHexStringLower(RandomNumberGenerator.GetBytes(16)))])));
        Assert.Equal("not_counted", await Post(Report([new Seat(a, ta), new Seat(b, await TicketAsync(b, otherId))])));
        // Someone else's ticket doesn't either.
        Assert.Equal("not_counted", await Post(Report([new Seat(a, ta), new Seat(b, ta)])));
        Assert.Equal(0, (await MeAsync(a)).GetProperty("matches").GetInt32());

        // Teams on both sides count; teammates share the result.
        var c = await Player.SignInAsync(fixture, "cy");
        Assert.Equal("counted", await Post(Report([new Seat(a, ta, 0), new Seat(b, tb, 1), new Seat(c, await TicketAsync(c, serverId), 1)],
                                                  "ctf", 2, [1, 3])));
        Assert.Equal(1, (await MeAsync(a)).GetProperty("losses").GetInt32());
        Assert.Equal(1, (await MeAsync(b)).GetProperty("wins").GetInt32());
        Assert.Equal(1, (await MeAsync(c)).GetProperty("wins").GetInt32());
    }

    [Fact]
    public async Task OnlyApprovedServersReportAndNonsenseIsRefused()
    {
        var owner = await Player.SignInAsync(fixture, "owner");
        using var pending = new GameServerSim(fixture.Client());
        await pending.RegisterAsync(fixture, owner.Access, "Pending Server", approve: false);
        Assert.Equal("pending", await ResultOf(await pending.PostAsync("/servers/results", Report([])),
                                                HttpStatusCode.Forbidden));
        using var stranger = new GameServerSim(fixture.Client());
        Assert.Equal("unknown_server", await ResultOf(await stranger.PostAsync("/servers/results", Report([])),
                                                       HttpStatusCode.NotFound));
        Assert.Equal(HttpStatusCode.Unauthorized,
                     (await stranger.PostAsync("/servers/results", Report([]), sign: false)).StatusCode);

        var (server, _) = await ServerAsync();
        using var __ = server;
        Assert.Equal("implausible: duration",
                     await ResultOf(await server.PostAsync("/servers/results", Report([], duration: 3)),
                                    (HttpStatusCode)422));
        Assert.Equal("implausible: ended",
                     await ResultOf(await server.PostAsync("/servers/results", Report([], ended: 1_000_000)),
                                    (HttpStatusCode)422));
    }

    [Fact]
    public async Task GainsThroughOneServerAreLimited()
    {
        var (server, serverId) = await ServerAsync();
        using var _ = server;
        var a = await Player.SignInAsync(fixture, "ann");
        var b = await Player.SignInAsync(fixture, "bob");
        // Ann beats Bob over and over on one server, well past the limit
        // (each win is worth less as she pulls ahead)...
        double gained = 0;
        for (var i = 0; i < 100 && gained < Ranking.ServerGainFull + 15; ++i)
        {
            Assert.Equal("counted", await BeatAsync(server, serverId, a, b));
            gained = await GainedAsync(a.Id, serverId);
        }
        Assert.True(gained >= Ranking.ServerGainFull + 15, $"gained {gained}");
        // ...and what she gained past 200 counted at a quarter.
        var counted = Ranking.ServerGainFull + (gained - Ranking.ServerGainFull) * Ranking.ServerGainRest;
        Assert.Equal(Ranking.Start + counted, await RatingAsync(a.Id), 0.5);

        // ...and on another server the next win counts in full.
        var (other, otherId) = await ServerAsync("Another Server");
        using var __ = other;
        var before = await RatingAsync(a.Id);
        var expected = Ranking.Changes([new(0, 10, before), new(0, 3, await RatingAsync(b.Id))], false, [0])[0];
        Assert.Equal("counted", await BeatAsync(other, otherId, a, b));
        Assert.Equal(before + expected, await RatingAsync(a.Id), 0.5);
    }

    [Fact]
    public async Task LeaderboardsPlacesAndTiersInHeartbeats()
    {
        var (server, serverId) = await ServerAsync();
        using var _ = server;
        var a = await Player.SignInAsync(fixture, "ann");
        var b = await Player.SignInAsync(fixture, "bob");
        for (var i = 0; i < 5; ++i)
            Assert.Equal("counted", await BeatAsync(server, serverId, a, b));
        var me = await MeAsync(a);
        Assert.Equal(0, me.GetProperty("placement_left").GetInt32());
        var tier = me.GetProperty("tier").GetString()!;
        Assert.NotEqual("unranked", tier);
        var place = me.GetProperty("place").GetInt64();

        var season = Season.Current().Id;
        var board = await _http.GetFromJsonAsync<JsonElement>($"/stats/leaderboard?season={season}&limit=100");
        Assert.Equal(season, board.GetProperty("season").GetString());
        Assert.True(board.GetProperty("total").GetInt64() >= 2);
        if (place <= 100)
        {
            var row = board.GetProperty("entries").EnumerateArray().Single(e => e.GetProperty("account_id").GetInt64() == a.Id);
            Assert.Equal(place, row.GetProperty("place").GetInt64());
            Assert.Equal(a.Name, row.GetProperty("name").GetString());
            Assert.Equal(tier, row.GetProperty("tier").GetString());
        }
        // Paging: one at a time, in order.
        var first = await _http.GetFromJsonAsync<JsonElement>($"/stats/leaderboard?season={season}&limit=1");
        var second = await _http.GetFromJsonAsync<JsonElement>($"/stats/leaderboard?season={season}&offset=1&limit=1");
        Assert.Equal(1, first.GetProperty("entries")[0].GetProperty("place").GetInt64());
        Assert.Equal(2, second.GetProperty("entries")[0].GetProperty("place").GetInt64());
        Assert.True(first.GetProperty("entries")[0].GetProperty("rating").GetInt32() >=
                    second.GetProperty("entries")[0].GetProperty("rating").GetInt32());
        Assert.Equal(HttpStatusCode.BadRequest, (await _http.GetAsync("/stats/leaderboard?season=nonsense")).StatusCode);

        var seasons = await _http.GetFromJsonAsync<JsonElement>("/stats/seasons");
        Assert.Equal(season, seasons.GetProperty("current").GetString());
        Assert.Contains(season, seasons.GetProperty("seasons").EnumerateArray().Select(s => s.GetString()));

        // The game server learns its players' tiers from heartbeat replies.
        var beat = await server.PostAsync("/servers/heartbeat", new
        {
            players = 2, max_players = 32, rooms = Array.Empty<object>(), accounts = new[] { a.Id, b.Id, 999999999L },
        });
        Assert.Equal(HttpStatusCode.OK, beat.StatusCode);
        var tiers = (await beat.Content.ReadFromJsonAsync<JsonElement>()).GetProperty("tiers");
        Assert.Equal((int)Enum.Parse<Ranking.Tier>(tier, true), tiers.GetProperty(a.Id.ToString()).GetInt32());
        Assert.False(tiers.TryGetProperty("999999999", out var _));
    }

    [Fact]
    public async Task RevokingAServerTakesItsResultsOutOfTheRanks()
    {
        var (honest, honestId) = await ServerAsync("Honest Server");
        using var _ = honest;
        var (rogue, rogueId) = await ServerAsync("Rogue Server");
        using var __ = rogue;
        var a = await Player.SignInAsync(fixture, "ann");
        var b = await Player.SignInAsync(fixture, "bob");
        Assert.Equal("counted", await BeatAsync(honest, honestId, b, a));
        for (var i = 0; i < 4; ++i)
            Assert.Equal("counted", await BeatAsync(rogue, rogueId, a, b));
        Assert.Equal(5, (await MeAsync(a)).GetProperty("matches").GetInt32());
        Assert.True((await MeAsync(a)).GetProperty("rating").GetInt32() > 1000);

        Assert.True(await fixture.Servers.DecideAsync(rogueId, ServerStore.Status.Revoked, CancellationToken.None));
        var seasons = await ResultStore.RecalculateServerAsync(fixture.Db.Source, NullLogger.Instance, rogueId,
                                                              CancellationToken.None);
        Assert.Equal([Season.Current().Id], seasons);
        var me = await MeAsync(a);
        Assert.Equal(1, me.GetProperty("matches").GetInt32());
        Assert.Equal(984, me.GetProperty("rating").GetInt32());
        Assert.Equal(1016, (await MeAsync(b)).GetProperty("rating").GetInt32());
        Assert.Equal("revoked", await ResultOf(await rogue.PostAsync("/servers/results", Report([])),
                                                HttpStatusCode.Forbidden));

        // Approved again, its results count again.
        Assert.True(await fixture.Servers.DecideAsync(rogueId, ServerStore.Status.Approved, CancellationToken.None));
        await ResultStore.RecalculateServerAsync(fixture.Db.Source, NullLogger.Instance, rogueId, CancellationToken.None);
        Assert.Equal(5, (await MeAsync(a)).GetProperty("matches").GetInt32());
    }

    private async Task<double> GainedAsync(long account, long serverId)
    {
        await using var cmd = fixture.Db.Source.CreateCommand(
            "SELECT gained FROM season_server_gains WHERE season = $1 AND account_id = $2 AND server_id = $3");
        cmd.Parameters.AddWithValue(Season.Current().Id);
        cmd.Parameters.AddWithValue(account);
        cmd.Parameters.AddWithValue(serverId);
        return (float)(await cmd.ExecuteScalarAsync())!;
    }

    private async Task<double> RatingAsync(long account)
    {
        await using var cmd = fixture.Db.Source.CreateCommand(
            "SELECT rating FROM season_stats WHERE season = $1 AND account_id = $2");
        cmd.Parameters.AddWithValue(Season.Current().Id);
        cmd.Parameters.AddWithValue(account);
        return (float)(await cmd.ExecuteScalarAsync())!;
    }
}
