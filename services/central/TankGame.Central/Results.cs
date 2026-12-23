using Npgsql;

namespace TankGame.Central;

// Match results, season stats and ranks (Phase 9 milestone 6).
// docs/CENTRAL_SERVICES.md, "Seasons", has the rules.
//
// A game server reports each finished match, signed. The service checks it
// is plausible, keeps the players who joined that server with a ticket, and
// rates those who were in it at least half of it; a match counts only with
// two rated players (on two teams, in team modes). Every rating change goes
// through one lock, and a season can be rebuilt from its results, which is
// how a revoked server's results stop counting.

public sealed record ReportedPlayer(long AccountId, string? TicketId, int Team, int Score, int Kills, int Deaths,
                                    int Captures, double Seconds);

public sealed record MatchReport(string? ReportId, string? Room, string? Map, string? Mode, int Teams,
                                 double Duration, long Ended, List<int>? TeamScores, List<ReportedPlayer>? Players);

public sealed class ResultStore(Database db, CentralOptions options, ILogger<ResultStore> logger)
{
    private const long RatingLockId = 0x54474B52414E4B53; // "TGKRANKS": every rating change, one at a time
    public const int MaxPlayers = 64;

    public enum Outcome { Counted, NotCounted, Duplicate }

    public sealed record Stats(string Season, double Rating, double Peak, Ranking.Tier Tier, long? Place, int Matches,
                               int Wins, int Losses, int Draws, int Kills, int Deaths, int Captures, long Score,
                               double Seconds, int PlacementLeft);

    public sealed record LeaderEntry(long Place, long AccountId, string Name, double Rating, Ranking.Tier Tier,
                                     int Matches, int Wins);

    // Why a report can't be true, or null. `now` in Unix seconds.
    public static string? Implausible(MatchReport r, long now)
    {
        if (r.ReportId is not { Length: 32 } || !IsHex(r.ReportId))
            return "report_id";
        if (string.IsNullOrWhiteSpace(r.Room) || r.Room.Length > 32)
            return "room";
        if (string.IsNullOrWhiteSpace(r.Map) || r.Map.Length > 64)
            return "map";
        var teams = r.Mode switch
        {
            "ffa" => r.Teams == 1,
            "tdm" or "ctf" => r.Teams is >= 2 and <= 4,
            _ => false,
        };
        if (!teams)
            return "mode";
        if (r.TeamScores is null || r.TeamScores.Count != r.Teams || r.TeamScores.Any(s => s is < 0 or > 10000))
            return "team_scores";
        if (double.IsNaN(r.Duration) || r.Duration is < 30 or > 3 * 3600)
            return "duration";
        if (r.Ended > now + 120 || r.Ended < now - 15 * 60)
            return "ended";
        if (r.Players is null || r.Players.Count > MaxPlayers ||
            r.Players.Select(p => p.AccountId).Distinct().Count() != r.Players.Count)
            return "players";
        foreach (var p in r.Players)
        {
            var s = p.Seconds;
            if (p.AccountId <= 0 || p.TicketId is not { Length: 32 } || !IsHex(p.TicketId) || p.Team < 0 ||
                p.Team >= r.Teams || double.IsNaN(s) || s < 0 || s > r.Duration + 5)
                return "player";
            // Generous bounds: a kill a second, a death every two (respawning
            // takes longer), a capture every ten, and points for either.
            if (p.Kills < 0 || p.Kills > s + 5 || p.Deaths < 0 || p.Deaths > s / 2 + 2 || p.Captures < 0 ||
                (r.Mode != "ctf" && p.Captures != 0) || p.Captures > s / 10 + 1 || p.Score < -1000 ||
                p.Score > 50 + 5 * s)
                return "player_stats";
        }
        return null;
    }

    private static bool IsHex(string s) => s.All(char.IsAsciiHexDigit);

    // Remembers a ticket, so a result can show its player joined with one.
    public async Task RecordTicketAsync(byte[] ticketId, long accountId, long serverId, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            "INSERT INTO issued_tickets (id, account_id, server_id) VALUES ($1, $2, $3) ON CONFLICT DO NOTHING");
        cmd.Parameters.AddWithValue(ticketId);
        cmd.Parameters.AddWithValue(accountId);
        cmd.Parameters.AddWithValue(serverId);
        await cmd.ExecuteNonQueryAsync(cancel);
    }

    // Takes a plausible report from an approved server.
    public async Task<Outcome> AcceptAsync(long serverId, MatchReport r, CancellationToken cancel)
    {
        var ended = DateTimeOffset.FromUnixTimeSeconds(r.Ended);
        var season = Season.At(ended).Id;
        await using var connection = await db.Source.OpenConnectionAsync(cancel);
        await using var tx = await connection.BeginTransactionAsync(cancel);
        await LockAsync(connection, tx, cancel);

        await using (var seen = new NpgsqlCommand(
                         "SELECT 1 FROM match_results WHERE server_id = $1 AND report_id = $2", connection, tx))
        {
            seen.Parameters.AddWithValue(serverId);
            seen.Parameters.AddWithValue(Convert.FromHexString(r.ReportId!));
            if (await seen.ExecuteScalarAsync(cancel) is not null)
                return Outcome.Duplicate;
        }

        // Only players with a ticket for this server, issued before the match
        // ended and not long before it began.
        var players = new List<(ReportedPlayer P, bool Rated)>();
        foreach (var p in r.Players!)
        {
            await using var check = new NpgsqlCommand(
                """
                SELECT 1 FROM issued_tickets t JOIN accounts a ON a.id = t.account_id
                WHERE t.id = $1 AND t.account_id = $2 AND t.server_id = $3 AND NOT a.disabled
                  AND t.issued_at <= $4 AND t.issued_at >= $5
                """, connection, tx);
            check.Parameters.AddWithValue(Convert.FromHexString(p.TicketId!));
            check.Parameters.AddWithValue(p.AccountId);
            check.Parameters.AddWithValue(serverId);
            check.Parameters.AddWithValue(ended.AddMinutes(2));
            check.Parameters.AddWithValue(ended.AddSeconds(-r.Duration).AddDays(-1));
            if (await check.ExecuteScalarAsync(cancel) is null)
            {
                logger.LogWarning("Server {Server} reported account {Account} without a ticket for it; left out",
                                  serverId, p.AccountId);
                continue;
            }
            players.Add((p, p.Seconds >= r.Duration / 2));
        }
        var rated = players.Where(x => x.Rated).ToList();
        if (rated.Count < 2 || (r.Teams > 1 && rated.Select(x => x.P.Team).Distinct().Count() < 2))
            return Outcome.NotCounted;

        long resultId;
        await using (var insert = new NpgsqlCommand(
                         """
                         INSERT INTO match_results (server_id, report_id, season, room, map, mode, teams, duration,
                                                    team_scores, ended_at)
                         VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10) RETURNING id
                         """, connection, tx))
        {
            insert.Parameters.AddWithValue(serverId);
            insert.Parameters.AddWithValue(Convert.FromHexString(r.ReportId!));
            insert.Parameters.AddWithValue(season);
            insert.Parameters.AddWithValue(r.Room!.Trim());
            insert.Parameters.AddWithValue(r.Map!.Trim());
            insert.Parameters.AddWithValue(r.Mode!);
            insert.Parameters.AddWithValue(r.Teams);
            insert.Parameters.AddWithValue((float)r.Duration);
            insert.Parameters.AddWithValue(r.TeamScores!.ToArray());
            insert.Parameters.AddWithValue(ended);
            resultId = (long)(await insert.ExecuteScalarAsync(cancel))!;
        }
        foreach (var (p, isRated) in players)
        {
            await using var insert = new NpgsqlCommand(
                """
                INSERT INTO match_players (result_id, account_id, team, score, kills, deaths, captures, seconds, rated)
                VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9)
                """, connection, tx);
            insert.Parameters.AddWithValue(resultId);
            insert.Parameters.AddWithValue(p.AccountId);
            insert.Parameters.AddWithValue(p.Team);
            insert.Parameters.AddWithValue(p.Score);
            insert.Parameters.AddWithValue(p.Kills);
            insert.Parameters.AddWithValue(p.Deaths);
            insert.Parameters.AddWithValue(p.Captures);
            insert.Parameters.AddWithValue((float)p.Seconds);
            insert.Parameters.AddWithValue(isRated);
            await insert.ExecuteNonQueryAsync(cancel);
        }
        await RateAsync(connection, tx, resultId, cancel);
        await tx.CommitAsync(cancel);
        logger.LogInformation("Server {Server}: {Mode} result {Result} in {Season} counted for {Rated} players",
                              serverId, r.Mode, resultId, season, rated.Count);
        return Outcome.Counted;
    }

    private static async Task LockAsync(NpgsqlConnection connection, NpgsqlTransaction tx, CancellationToken cancel)
    {
        await using var cmd = new NpgsqlCommand("SELECT pg_advisory_xact_lock($1)", connection, tx);
        cmd.Parameters.AddWithValue(RatingLockId);
        await cmd.ExecuteNonQueryAsync(cancel);
    }

    // Applies one stored result to its season's ratings and totals.
    private static async Task RateAsync(NpgsqlConnection connection, NpgsqlTransaction tx, long resultId,
                                        CancellationToken cancel)
    {
        string season;
        long serverId;
        int teams;
        int[] teamScores;
        await using (var cmd = new NpgsqlCommand(
                         "SELECT season, server_id, teams, team_scores FROM match_results WHERE id = $1", connection, tx))
        {
            cmd.Parameters.AddWithValue(resultId);
            await using var reader = await cmd.ExecuteReaderAsync(cancel);
            await reader.ReadAsync(cancel);
            season = reader.GetString(0);
            serverId = reader.GetInt64(1);
            teams = reader.GetInt32(2);
            teamScores = (int[])reader[3];
        }
        var players = new List<(long Account, int Team, int Score, int Kills, int Deaths, int Captures, double Seconds,
                                double Rating, double Gained)>();
        await using (var cmd = new NpgsqlCommand(
                         """
                         SELECT p.account_id, p.team, p.score, p.kills, p.deaths, p.captures, p.seconds,
                                coalesce(s.rating, $3), coalesce(g.gained, 0)
                         FROM match_players p
                         LEFT JOIN season_stats s ON s.season = $2 AND s.account_id = p.account_id
                         LEFT JOIN season_server_gains g ON g.season = $2 AND g.account_id = p.account_id
                                                         AND g.server_id = $4
                         WHERE p.result_id = $1 AND p.rated ORDER BY p.account_id
                         """, connection, tx))
        {
            cmd.Parameters.AddWithValue(resultId);
            cmd.Parameters.AddWithValue(season);
            cmd.Parameters.AddWithValue((float)Ranking.Start);
            cmd.Parameters.AddWithValue(serverId);
            await using var reader = await cmd.ExecuteReaderAsync(cancel);
            while (await reader.ReadAsync(cancel))
                players.Add((reader.GetInt64(0), reader.GetInt32(1), reader.GetInt32(2), reader.GetInt32(3),
                             reader.GetInt32(4), reader.GetInt32(5), reader.GetFloat(6), reader.GetFloat(7),
                             reader.GetFloat(8)));
        }
        var entries = players.Select(p => new Ranking.Entry(p.Team, p.Score, p.Rating)).ToList();
        var outcomes = Ranking.Outcomes(entries, teams > 1, teamScores);
        var changes = Ranking.Changes(entries, teams > 1, teamScores);
        for (var i = 0; i < players.Count; ++i)
        {
            var p = players[i];
            var (counted, gained) = Ranking.Limit(changes[i], p.Gained, Ranking.ServerGainFull, Ranking.ServerGainRest);
            var rating = p.Rating + counted;
            await using (var cmd = new NpgsqlCommand(
                             """
                             INSERT INTO season_stats (season, account_id, rating, peak, matches, wins, losses, draws,
                                                       kills, deaths, captures, score, seconds)
                             VALUES ($1, $2, $3, greatest($3, $12), 1, $4, $5, $6, $7, $8, $9, $10, $11)
                             ON CONFLICT (season, account_id) DO UPDATE SET
                                 rating = $3, peak = greatest(season_stats.peak, $3),
                                 matches = season_stats.matches + 1, wins = season_stats.wins + $4,
                                 losses = season_stats.losses + $5, draws = season_stats.draws + $6,
                                 kills = season_stats.kills + $7, deaths = season_stats.deaths + $8,
                                 captures = season_stats.captures + $9, score = season_stats.score + $10,
                                 seconds = season_stats.seconds + $11
                             """, connection, tx))
            {
                cmd.Parameters.AddWithValue(season);
                cmd.Parameters.AddWithValue(p.Account);
                cmd.Parameters.AddWithValue((float)rating);
                cmd.Parameters.AddWithValue(outcomes[i] == "win" ? 1 : 0);
                cmd.Parameters.AddWithValue(outcomes[i] == "loss" ? 1 : 0);
                cmd.Parameters.AddWithValue(outcomes[i] == "draw" ? 1 : 0);
                cmd.Parameters.AddWithValue(p.Kills);
                cmd.Parameters.AddWithValue(p.Deaths);
                cmd.Parameters.AddWithValue(p.Captures);
                cmd.Parameters.AddWithValue((long)p.Score);
                cmd.Parameters.AddWithValue((float)p.Seconds);
                cmd.Parameters.AddWithValue((float)Ranking.Start);
                await cmd.ExecuteNonQueryAsync(cancel);
            }
            if (gained != p.Gained)
            {
                await using var cmd = new NpgsqlCommand(
                    """
                    INSERT INTO season_server_gains (season, account_id, server_id, gained) VALUES ($1, $2, $3, $4)
                    ON CONFLICT (season, account_id, server_id) DO UPDATE SET gained = $4
                    """, connection, tx);
                cmd.Parameters.AddWithValue(season);
                cmd.Parameters.AddWithValue(p.Account);
                cmd.Parameters.AddWithValue(serverId);
                cmd.Parameters.AddWithValue((float)gained);
                await cmd.ExecuteNonQueryAsync(cancel);
            }
            await using (var cmd = new NpgsqlCommand(
                             "UPDATE match_players SET outcome = $3, rating_change = $4 WHERE result_id = $1 AND account_id = $2",
                             connection, tx))
            {
                cmd.Parameters.AddWithValue(resultId);
                cmd.Parameters.AddWithValue(p.Account);
                cmd.Parameters.AddWithValue(outcomes[i]);
                cmd.Parameters.AddWithValue((float)counted);
                await cmd.ExecuteNonQueryAsync(cancel);
            }
        }
    }

    // Rebuilds a season from its results, leaving out revoked servers'.
    // Returns how many results counted.
    public static async Task<int> RecalculateAsync(NpgsqlDataSource source, ILogger logger, string season,
                                                   CancellationToken cancel)
    {
        await using var connection = await source.OpenConnectionAsync(cancel);
        await using var tx = await connection.BeginTransactionAsync(cancel);
        await LockAsync(connection, tx, cancel);
        foreach (var sql in new[]
                 {
                     "DELETE FROM season_stats WHERE season = $1",
                     "DELETE FROM season_server_gains WHERE season = $1",
                     """
                     UPDATE match_players SET outcome = NULL, rating_change = 0
                     WHERE result_id IN (SELECT id FROM match_results WHERE season = $1)
                     """,
                 })
        {
            await using var cmd = new NpgsqlCommand(sql, connection, tx);
            cmd.Parameters.AddWithValue(season);
            await cmd.ExecuteNonQueryAsync(cancel);
        }
        var ids = new List<long>();
        await using (var cmd = new NpgsqlCommand(
                         """
                         SELECT r.id FROM match_results r JOIN servers s ON s.id = r.server_id
                         WHERE r.season = $1 AND s.status <> 'revoked' ORDER BY r.id
                         """, connection, tx))
        {
            cmd.Parameters.AddWithValue(season);
            await using var reader = await cmd.ExecuteReaderAsync(cancel);
            while (await reader.ReadAsync(cancel))
                ids.Add(reader.GetInt64(0));
        }
        foreach (var id in ids)
            await RateAsync(connection, tx, id, cancel);
        await tx.CommitAsync(cancel);
        logger.LogInformation("Season {Season} recalculated from {Results} results", season, ids.Count);
        return ids.Count;
    }

    // Rebuilds every season a server has results in (after it is revoked).
    public static async Task<List<string>> RecalculateServerAsync(NpgsqlDataSource source, ILogger logger,
                                                                  long serverId, CancellationToken cancel)
    {
        var seasons = new List<string>();
        await using (var cmd = source.CreateCommand(
                         "SELECT DISTINCT season FROM match_results WHERE server_id = $1 ORDER BY season"))
        {
            cmd.Parameters.AddWithValue(serverId);
            await using var reader = await cmd.ExecuteReaderAsync(cancel);
            while (await reader.ReadAsync(cancel))
                seasons.Add(reader.GetString(0));
        }
        foreach (var season in seasons)
            await RecalculateAsync(source, logger, season, cancel);
        return seasons;
    }

    public Ranking.Tier TierOf(double rating, int matches) => Ranking.TierOf(rating, matches, options.PlacementMatches);

    public async Task<Stats> StatsAsync(long accountId, string season, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            """
            SELECT s.rating, s.peak, s.matches, s.wins, s.losses, s.draws, s.kills, s.deaths, s.captures, s.score,
                   s.seconds,
                   CASE WHEN s.matches >= $3 THEN
                       (SELECT count(*) + 1 FROM season_stats o JOIN accounts a ON a.id = o.account_id
                        WHERE o.season = $2 AND o.matches >= $3 AND NOT a.disabled
                          AND (o.rating > s.rating OR (o.rating = s.rating AND o.account_id < s.account_id)))
                   END
            FROM season_stats s WHERE s.account_id = $1 AND s.season = $2
            """);
        cmd.Parameters.AddWithValue(accountId);
        cmd.Parameters.AddWithValue(season);
        cmd.Parameters.AddWithValue(options.PlacementMatches);
        await using var reader = await cmd.ExecuteReaderAsync(cancel);
        if (!await reader.ReadAsync(cancel))
            return new Stats(season, Ranking.Start, Ranking.Start, Ranking.Tier.Unranked, null, 0, 0, 0, 0, 0, 0, 0,
                             0, 0, options.PlacementMatches);
        var matches = reader.GetInt32(2);
        var rating = reader.GetFloat(0);
        return new Stats(season, rating, reader.GetFloat(1), TierOf(rating, matches),
                         reader.IsDBNull(11) ? null : reader.GetInt64(11), matches, reader.GetInt32(3),
                         reader.GetInt32(4), reader.GetInt32(5), reader.GetInt32(6), reader.GetInt32(7),
                         reader.GetInt32(8), reader.GetInt64(9), reader.GetFloat(10),
                         Math.Max(0, options.PlacementMatches - matches));
    }

    // Ranked players (placement matches played), best first.
    public async Task<(long Total, List<LeaderEntry> Entries)> LeaderboardAsync(string season, int offset, int limit,
                                                                                CancellationToken cancel)
    {
        long total;
        await using (var count = db.Source.CreateCommand(
                         """
                         SELECT count(*) FROM season_stats s JOIN accounts a ON a.id = s.account_id
                         WHERE s.season = $1 AND s.matches >= $2 AND NOT a.disabled
                         """))
        {
            count.Parameters.AddWithValue(season);
            count.Parameters.AddWithValue(options.PlacementMatches);
            total = (long)(await count.ExecuteScalarAsync(cancel))!;
        }
        await using var cmd = db.Source.CreateCommand(
            """
            SELECT s.account_id, a.display_name, s.rating, s.matches, s.wins FROM season_stats s
            JOIN accounts a ON a.id = s.account_id
            WHERE s.season = $1 AND s.matches >= $2 AND NOT a.disabled
            ORDER BY s.rating DESC, s.account_id OFFSET $3 LIMIT $4
            """);
        cmd.Parameters.AddWithValue(season);
        cmd.Parameters.AddWithValue(options.PlacementMatches);
        cmd.Parameters.AddWithValue(offset);
        cmd.Parameters.AddWithValue(limit);
        var entries = new List<LeaderEntry>();
        await using var reader = await cmd.ExecuteReaderAsync(cancel);
        var place = offset;
        while (await reader.ReadAsync(cancel))
        {
            var rating = reader.GetFloat(2);
            var matches = reader.GetInt32(3);
            entries.Add(new LeaderEntry(++place, reader.GetInt64(0), reader.GetString(1), rating,
                                        TierOf(rating, matches), matches, reader.GetInt32(4)));
        }
        return (total, entries);
    }

    // Seasons with results, newest first, and always the current one.
    public async Task<List<string>> SeasonsAsync(CancellationToken cancel)
    {
        var seasons = new SortedSet<string>(StringComparer.Ordinal) { Season.Current().Id };
        await using var cmd = db.Source.CreateCommand("SELECT DISTINCT season FROM season_stats");
        await using var reader = await cmd.ExecuteReaderAsync(cancel);
        while (await reader.ReadAsync(cancel))
            seasons.Add(reader.GetString(0));
        return seasons.Reverse().ToList();
    }

    // The current season's tiers for these accounts (ranked ones only).
    public async Task<Dictionary<long, int>> TiersAsync(IReadOnlyCollection<long> accounts, CancellationToken cancel)
    {
        var tiers = new Dictionary<long, int>();
        if (accounts.Count == 0)
            return tiers;
        await using var cmd = db.Source.CreateCommand(
            "SELECT account_id, rating, matches FROM season_stats WHERE season = $1 AND account_id = ANY($2)");
        cmd.Parameters.AddWithValue(Season.Current().Id);
        cmd.Parameters.AddWithValue(accounts.ToArray());
        await using var reader = await cmd.ExecuteReaderAsync(cancel);
        while (await reader.ReadAsync(cancel))
        {
            var tier = TierOf(reader.GetFloat(1), reader.GetInt32(2));
            if (tier != Ranking.Tier.Unranked)
                tiers[reader.GetInt64(0)] = (int)tier;
        }
        return tiers;
    }

    public async Task CleanUpAsync(CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand("DELETE FROM issued_tickets WHERE issued_at < now() - interval '2 days'");
        await cmd.ExecuteNonQueryAsync(cancel);
    }
}
