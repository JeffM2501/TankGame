using Npgsql;

namespace TankGame.Central;

public sealed record Person(long AccountId, string Name);

// Friends, friend requests and blocks, in the database. The hub (SocialHub)
// tells the people involved when any of it changes.
public sealed class SocialStore(Database db, CentralOptions options, ILogger<SocialStore> logger)
{
    public sealed record Lists(List<Person> Friends, List<Person> Incoming, List<Person> Outgoing,
                               List<Person> Blocked, bool AppearOffline);

    public enum RequestResult { Sent, NowFriends, AlreadyFriends, AlreadySent, UnknownName, Self, TooMany }

    private static (long Low, long High) Pair(long a, long b) => a < b ? (a, b) : (b, a);

    private async Task<List<Person>> PeopleAsync(string sql, long id, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(sql);
        cmd.Parameters.AddWithValue(id);
        await using var reader = await cmd.ExecuteReaderAsync(cancel);
        var list = new List<Person>();
        while (await reader.ReadAsync(cancel))
            list.Add(new Person(reader.GetInt64(0), reader.GetString(1)));
        return list;
    }

    public Task<List<Person>> FriendsAsync(long id, CancellationToken cancel) => PeopleAsync(
        """
        SELECT a.id, a.display_name FROM friendships f
        JOIN accounts a ON a.id = CASE WHEN f.low_id = $1 THEN f.high_id ELSE f.low_id END
        WHERE (f.low_id = $1 OR f.high_id = $1) AND NOT a.disabled ORDER BY lower(a.display_name)
        """, id, cancel);

    public async Task<Lists> ListsAsync(long id, CancellationToken cancel)
    {
        var friends = await FriendsAsync(id, cancel);
        var incoming = await PeopleAsync(
            """
            SELECT a.id, a.display_name FROM friend_requests r JOIN accounts a ON a.id = r.from_id
            WHERE r.to_id = $1 AND NOT a.disabled ORDER BY r.created_at
            """, id, cancel);
        var outgoing = await PeopleAsync(
            """
            SELECT a.id, a.display_name FROM friend_requests r JOIN accounts a ON a.id = r.to_id
            WHERE r.from_id = $1 AND NOT a.disabled ORDER BY r.created_at
            """, id, cancel);
        var blocked = await PeopleAsync(
            """
            SELECT a.id, a.display_name FROM blocks b JOIN accounts a ON a.id = b.blocked_id
            WHERE b.account_id = $1 ORDER BY lower(a.display_name)
            """, id, cancel);
        return new Lists(friends, incoming, outgoing, blocked, await AppearOfflineAsync(id, cancel));
    }

    public async Task<bool> AppearOfflineAsync(long id, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand("SELECT appear_offline FROM accounts WHERE id = $1");
        cmd.Parameters.AddWithValue(id);
        return await cmd.ExecuteScalarAsync(cancel) is true;
    }

    public async Task SetAppearOfflineAsync(long id, bool value, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand("UPDATE accounts SET appear_offline = $2 WHERE id = $1");
        cmd.Parameters.AddWithValue(id);
        cmd.Parameters.AddWithValue(value);
        await cmd.ExecuteNonQueryAsync(cancel);
    }

    public async Task<bool> AreFriendsAsync(long a, long b, CancellationToken cancel)
    {
        var (low, high) = Pair(a, b);
        await using var cmd = db.Source.CreateCommand(
            "SELECT 1 FROM friendships WHERE low_id = $1 AND high_id = $2");
        cmd.Parameters.AddWithValue(low);
        cmd.Parameters.AddWithValue(high);
        return await cmd.ExecuteScalarAsync(cancel) is not null;
    }

    // Either way round.
    public async Task<bool> BlockedEitherWayAsync(long a, long b, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            "SELECT 1 FROM blocks WHERE (account_id = $1 AND blocked_id = $2) OR (account_id = $2 AND blocked_id = $1)");
        cmd.Parameters.AddWithValue(a);
        cmd.Parameters.AddWithValue(b);
        return await cmd.ExecuteScalarAsync(cancel) is not null;
    }

    public async Task<Person?> FindByNameAsync(string name, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            "SELECT id, display_name FROM accounts WHERE name_key = $1 AND NOT disabled");
        cmd.Parameters.AddWithValue(DisplayNames.Key(name));
        await using var reader = await cmd.ExecuteReaderAsync(cancel);
        return await reader.ReadAsync(cancel) ? new Person(reader.GetInt64(0), reader.GetString(1)) : null;
    }

    // A request to the account named. If they had asked us first, we are
    // friends now. A request to someone who blocked us (or whom we blocked)
    // looks sent but goes nowhere: a block isn't revealed.
    public async Task<(RequestResult Result, Person? To)> RequestAsync(long fromId, string name, CancellationToken cancel)
    {
        var to = await FindByNameAsync(name, cancel);
        if (to is null)
            return (RequestResult.UnknownName, null);
        if (to.AccountId == fromId)
            return (RequestResult.Self, to);
        if (await AreFriendsAsync(fromId, to.AccountId, cancel))
            return (RequestResult.AlreadyFriends, to);

        await using var conn = await db.Source.OpenConnectionAsync(cancel);
        await using var tx = await conn.BeginTransactionAsync(cancel);
        await using (var count = new NpgsqlCommand(
                         "SELECT count(*) FROM friend_request_log WHERE from_id = $1 AND sent_at > now() - interval '1 hour'",
                         conn, tx))
        {
            count.Parameters.AddWithValue(fromId);
            if ((long)(await count.ExecuteScalarAsync(cancel))! >= options.FriendRequestsPerHour)
                return (RequestResult.TooMany, to);
        }
        await using (var log = new NpgsqlCommand("INSERT INTO friend_request_log (from_id) VALUES ($1)", conn, tx))
        {
            log.Parameters.AddWithValue(fromId);
            await log.ExecuteNonQueryAsync(cancel);
        }
        await using (var blocked = new NpgsqlCommand(
                         "SELECT 1 FROM blocks WHERE (account_id = $1 AND blocked_id = $2) OR (account_id = $2 AND blocked_id = $1)",
                         conn, tx))
        {
            blocked.Parameters.AddWithValue(fromId);
            blocked.Parameters.AddWithValue(to.AccountId);
            if (await blocked.ExecuteScalarAsync(cancel) is not null)
            {
                await tx.CommitAsync(cancel);
                return (RequestResult.Sent, to);
            }
        }
        await using (var theirs = new NpgsqlCommand(
                         "DELETE FROM friend_requests WHERE from_id = $1 AND to_id = $2", conn, tx))
        {
            theirs.Parameters.AddWithValue(to.AccountId);
            theirs.Parameters.AddWithValue(fromId);
            if (await theirs.ExecuteNonQueryAsync(cancel) > 0)
            {
                await BefriendAsync(conn, tx, fromId, to.AccountId, cancel);
                await tx.CommitAsync(cancel);
                logger.LogInformation("Accounts {A} and {B} are friends", fromId, to.AccountId);
                return (RequestResult.NowFriends, to);
            }
        }
        await using (var insert = new NpgsqlCommand(
                         "INSERT INTO friend_requests (from_id, to_id) VALUES ($1, $2) ON CONFLICT DO NOTHING", conn, tx))
        {
            insert.Parameters.AddWithValue(fromId);
            insert.Parameters.AddWithValue(to.AccountId);
            var added = await insert.ExecuteNonQueryAsync(cancel) > 0;
            await tx.CommitAsync(cancel);
            return (added ? RequestResult.Sent : RequestResult.AlreadySent, to);
        }
    }

    private static async Task BefriendAsync(NpgsqlConnection conn, NpgsqlTransaction tx, long a, long b,
                                            CancellationToken cancel)
    {
        var (low, high) = Pair(a, b);
        await using var cmd = new NpgsqlCommand(
            "INSERT INTO friendships (low_id, high_id) VALUES ($1, $2) ON CONFLICT DO NOTHING", conn, tx);
        cmd.Parameters.AddWithValue(low);
        cmd.Parameters.AddWithValue(high);
        await cmd.ExecuteNonQueryAsync(cancel);
    }

    // Accepts the request from `fromId`. False if there is none.
    public async Task<bool> AcceptAsync(long accountId, long fromId, CancellationToken cancel)
    {
        await using var conn = await db.Source.OpenConnectionAsync(cancel);
        await using var tx = await conn.BeginTransactionAsync(cancel);
        await using var take = new NpgsqlCommand("DELETE FROM friend_requests WHERE from_id = $1 AND to_id = $2",
                                                 conn, tx);
        take.Parameters.AddWithValue(fromId);
        take.Parameters.AddWithValue(accountId);
        if (await take.ExecuteNonQueryAsync(cancel) == 0)
            return false;
        await BefriendAsync(conn, tx, accountId, fromId, cancel);
        await tx.CommitAsync(cancel);
        logger.LogInformation("Accounts {A} and {B} are friends", fromId, accountId);
        return true;
    }

    // Declines a request from them, or withdraws ours to them.
    public async Task<bool> RemoveRequestAsync(long accountId, long otherId, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            "DELETE FROM friend_requests WHERE (from_id = $1 AND to_id = $2) OR (from_id = $2 AND to_id = $1)");
        cmd.Parameters.AddWithValue(accountId);
        cmd.Parameters.AddWithValue(otherId);
        return await cmd.ExecuteNonQueryAsync(cancel) > 0;
    }

    public async Task<bool> UnfriendAsync(long accountId, long otherId, CancellationToken cancel)
    {
        var (low, high) = Pair(accountId, otherId);
        await using var cmd = db.Source.CreateCommand("DELETE FROM friendships WHERE low_id = $1 AND high_id = $2");
        cmd.Parameters.AddWithValue(low);
        cmd.Parameters.AddWithValue(high);
        return await cmd.ExecuteNonQueryAsync(cancel) > 0;
    }

    // Blocking ends any friendship and requests between the two.
    public async Task<bool> BlockAsync(long accountId, long otherId, CancellationToken cancel)
    {
        if (accountId == otherId)
            return false;
        await using var conn = await db.Source.OpenConnectionAsync(cancel);
        await using var tx = await conn.BeginTransactionAsync(cancel);
        var (low, high) = Pair(accountId, otherId);
        await using (var unfriend = new NpgsqlCommand("DELETE FROM friendships WHERE low_id = $1 AND high_id = $2",
                                                      conn, tx))
        {
            unfriend.Parameters.AddWithValue(low);
            unfriend.Parameters.AddWithValue(high);
            await unfriend.ExecuteNonQueryAsync(cancel);
        }
        await using (var requests = new NpgsqlCommand(
                         "DELETE FROM friend_requests WHERE (from_id = $1 AND to_id = $2) OR (from_id = $2 AND to_id = $1)",
                         conn, tx))
        {
            requests.Parameters.AddWithValue(accountId);
            requests.Parameters.AddWithValue(otherId);
            await requests.ExecuteNonQueryAsync(cancel);
        }
        await using (var block = new NpgsqlCommand(
                         "INSERT INTO blocks (account_id, blocked_id) VALUES ($1, $2) ON CONFLICT DO NOTHING", conn, tx))
        {
            block.Parameters.AddWithValue(accountId);
            block.Parameters.AddWithValue(otherId);
            await block.ExecuteNonQueryAsync(cancel);
        }
        await tx.CommitAsync(cancel);
        return true;
    }

    public async Task<bool> UnblockAsync(long accountId, long otherId, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand("DELETE FROM blocks WHERE account_id = $1 AND blocked_id = $2");
        cmd.Parameters.AddWithValue(accountId);
        cmd.Parameters.AddWithValue(otherId);
        return await cmd.ExecuteNonQueryAsync(cancel) > 0;
    }

    public async Task<int> CleanUpAsync(CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            "DELETE FROM friend_request_log WHERE sent_at < now() - interval '1 day'");
        return await cmd.ExecuteNonQueryAsync(cancel);
    }
}
