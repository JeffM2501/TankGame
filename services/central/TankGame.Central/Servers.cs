using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using NSec.Cryptography;
using Npgsql;
using NpgsqlTypes;

namespace TankGame.Central;

public sealed record ServerRow(long Id, byte[] PublicKey, long? OwnerAccountId, string Name, string Host, int Port,
                               string Status, bool Official, IPAddress? VerifiedAddress, DateTimeOffset? HeartbeatAt,
                               string? Heartbeat, DateTimeOffset CreatedAt);

// What a game server says about itself in a heartbeat.
public sealed record RoomInfo(string? Name, string? Map, string? Mode, int Players, int MaxPlayers);
public sealed record Heartbeat(int Players, int MaxPlayers, List<RoomInfo>? Rooms, List<long>? Accounts = null,
                               string? WebUrl = null);

public sealed class ServerStore(Database db, CentralOptions options)
{
    public static class Status
    {
        public const string Unclaimed = "unclaimed", Pending = "pending", Approved = "approved",
                            Refused = "refused", Revoked = "revoked";
    }

    private const string Columns =
        "id, public_key, owner_account_id, name, host, port, status, official, verified_address, heartbeat_at, " +
        "heartbeat::text, created_at";

    private static ServerRow Read(NpgsqlDataReader r) =>
        new(r.GetInt64(0), (byte[])r[1], r.IsDBNull(2) ? null : r.GetInt64(2), r.GetString(3), r.GetString(4),
            r.GetInt32(5), r.GetString(6), r.GetBoolean(7), r.IsDBNull(8) ? null : r.GetFieldValue<IPAddress>(8),
            r.IsDBNull(9) ? null : r.GetFieldValue<DateTimeOffset>(9), r.IsDBNull(10) ? null : r.GetString(10),
            r.GetFieldValue<DateTimeOffset>(11));

    private async Task<List<ServerRow>> QueryAsync(string where, Action<NpgsqlCommand>? bind,
                                                   CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand($"SELECT {Columns} FROM servers {where}");
        bind?.Invoke(cmd);
        var rows = new List<ServerRow>();
        await using var reader = await cmd.ExecuteReaderAsync(cancel);
        while (await reader.ReadAsync(cancel))
            rows.Add(Read(reader));
        return rows;
    }

    public async Task<ServerRow?> GetAsync(long id, CancellationToken cancel) =>
        (await QueryAsync("WHERE id = $1", c => c.Parameters.AddWithValue(id), cancel)).FirstOrDefault();

    public async Task<ServerRow?> ByKeyAsync(byte[] key, CancellationToken cancel) =>
        (await QueryAsync("WHERE public_key = $1", c => c.Parameters.AddWithValue(key), cancel)).FirstOrDefault();

    // For the admin tool: every server, or those with one status.
    public Task<List<ServerRow>> ListAsync(string? status, CancellationToken cancel) =>
        status is null
            ? QueryAsync("ORDER BY id", null, cancel)
            : QueryAsync("WHERE status = $1 ORDER BY id", c => c.Parameters.AddWithValue(status), cancel);

    // The server list: approved, at a proved address, and heard from lately.
    public Task<List<ServerRow>> ListedAsync(CancellationToken cancel) =>
        QueryAsync("WHERE status = 'approved' AND verified_address IS NOT NULL AND heartbeat_at > now() - $1 " +
                   "ORDER BY official DESC, name",
                   c => c.Parameters.AddWithValue(TimeSpan.FromSeconds(options.ListedSeconds)), cancel);

    // An approved server with a proved address, by id or by where it is.
    public async Task<ServerRow?> JoinableAsync(long id, CancellationToken cancel) =>
        (await QueryAsync("WHERE id = $1 AND status = 'approved' AND verified_address IS NOT NULL",
                          c => c.Parameters.AddWithValue(id), cancel)).FirstOrDefault();

    public async Task<ServerRow?> JoinableAtAsync(IPAddress[] addresses, int port, CancellationToken cancel) =>
        (await QueryAsync("WHERE verified_address = ANY($1) AND port = $2 AND status = 'approved' ORDER BY id LIMIT 1",
                          c =>
                          {
                              c.Parameters.Add(new NpgsqlParameter { Value = addresses,
                                                                     NpgsqlDbType = NpgsqlDbType.Array | NpgsqlDbType.Inet });
                              c.Parameters.AddWithValue(port);
                          }, cancel)).FirstOrDefault();

    // Records a signed request's time; false if it isn't newer than the last
    // one from that key (a replay, or requests out of order).
    public async Task<bool> TakeRequestTimeAsync(byte[] key, long timeMs, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            "UPDATE servers SET last_request_ms = $2 WHERE public_key = $1 AND last_request_ms < $2");
        cmd.Parameters.AddWithValue(key);
        cmd.Parameters.AddWithValue(timeMs);
        return await cmd.ExecuteNonQueryAsync(cancel) == 1;
    }

    public sealed record ApplyResult(string Status, string? ClaimCode, ServerRow? Server);

    // A server applies (or reapplies, at every start) with its key: a new one
    // gets a claim code for its owner; a changed address must be proved again.
    // Refused and revoked keys stay that way.
    public async Task<ApplyResult> ApplyAsync(byte[] key, string name, string host, int port, long timeMs,
                                              CancellationToken cancel)
    {
        await using var connection = await db.Source.OpenConnectionAsync(cancel);
        await using var tx = await connection.BeginTransactionAsync(cancel);
        ServerRow? row = null;
        await using (var find = new NpgsqlCommand($"SELECT {Columns} FROM servers WHERE public_key = $1 FOR UPDATE",
                                                  connection, tx))
        {
            find.Parameters.AddWithValue(key);
            await using var reader = await find.ExecuteReaderAsync(cancel);
            if (await reader.ReadAsync(cancel))
                row = Read(reader);
        }
        string? code = null;
        if (row is null)
        {
            code = ClaimCode();
            await using var insert = new NpgsqlCommand(
                "INSERT INTO servers (public_key, name, host, port, claim_code_hash, claim_expires_at, last_request_ms) " +
                "VALUES ($1, $2, $3, $4, $5, now() + $6, $7)", connection, tx);
            insert.Parameters.AddWithValue(key);
            insert.Parameters.AddWithValue(name);
            insert.Parameters.AddWithValue(host);
            insert.Parameters.AddWithValue(port);
            insert.Parameters.AddWithValue(Tokens.Hash(code));
            insert.Parameters.AddWithValue(TimeSpan.FromMinutes(options.ClaimMinutes));
            insert.Parameters.AddWithValue(timeMs);
            await insert.ExecuteNonQueryAsync(cancel);
            await tx.CommitAsync(cancel);
            return new ApplyResult(Status.Unclaimed, code, null);
        }
        if (row.Status is Status.Refused or Status.Revoked)
            return new ApplyResult(row.Status, null, row);
        var moved = row.Host != host || row.Port != port;
        if (row.Status == Status.Unclaimed)
            code = ClaimCode();
        await using (var update = new NpgsqlCommand(
                         "UPDATE servers SET name = $2, host = $3, port = $4, last_request_ms = GREATEST(last_request_ms, $5), " +
                         "verified_address = CASE WHEN $6 THEN NULL ELSE verified_address END, " +
                         "verified_at = CASE WHEN $6 THEN NULL ELSE verified_at END, " +
                         "claim_code_hash = COALESCE($7, claim_code_hash), " +
                         "claim_expires_at = CASE WHEN $7 IS NULL THEN claim_expires_at ELSE now() + $8 END " +
                         "WHERE id = $1", connection, tx))
        {
            update.Parameters.AddWithValue(row.Id);
            update.Parameters.AddWithValue(name);
            update.Parameters.AddWithValue(host);
            update.Parameters.AddWithValue(port);
            update.Parameters.AddWithValue(timeMs);
            update.Parameters.AddWithValue(moved);
            update.Parameters.Add(new NpgsqlParameter { Value = code is null ? DBNull.Value : Tokens.Hash(code),
                                                        NpgsqlDbType = NpgsqlDbType.Bytea });
            update.Parameters.AddWithValue(TimeSpan.FromMinutes(options.ClaimMinutes));
            await update.ExecuteNonQueryAsync(cancel);
        }
        await tx.CommitAsync(cancel);
        return new ApplyResult(row.Status, code, row with { Name = name, Host = host, Port = port });
    }

    // An account claims a server with the code the server printed: the
    // application then waits for an admin (or, in development, is approved).
    public async Task<ServerRow?> ClaimAsync(string code, long accountId, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            "UPDATE servers SET owner_account_id = $2, status = $3, claim_code_hash = NULL, claim_expires_at = NULL, " +
            "decided_at = CASE WHEN $3 = 'approved' THEN now() ELSE NULL END " +
            "WHERE claim_code_hash = $1 AND claim_expires_at > now() AND status = 'unclaimed' RETURNING id");
        cmd.Parameters.AddWithValue(Tokens.Hash(code.Trim().ToUpperInvariant()));
        cmd.Parameters.AddWithValue(accountId);
        cmd.Parameters.AddWithValue(options.AutoApproveServers ? Status.Approved : Status.Pending);
        var id = await cmd.ExecuteScalarAsync(cancel);
        return id is long serverId ? await GetAsync(serverId, cancel) : null;
    }

    // The admin tool's decisions. Approving needs a claimed application;
    // refusing and revoking work from any state.
    public async Task<bool> DecideAsync(long id, string status, CancellationToken cancel)
    {
        var from = status == Status.Approved ? "status IN ('pending', 'revoked')" : "status <> $2";
        await using var cmd = db.Source.CreateCommand(
            "UPDATE servers SET status = $2, decided_at = now(), " +
            "verified_address = CASE WHEN $2 = 'approved' THEN verified_address ELSE NULL END " +
            $"WHERE id = $1 AND {from} AND (owner_account_id IS NOT NULL OR $2 <> 'approved')");
        cmd.Parameters.AddWithValue(id);
        cmd.Parameters.AddWithValue(status);
        return await cmd.ExecuteNonQueryAsync(cancel) == 1;
    }

    public async Task<bool> SetOfficialAsync(long id, bool official, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand("UPDATE servers SET official = $2 WHERE id = $1");
        cmd.Parameters.AddWithValue(id);
        cmd.Parameters.AddWithValue(official);
        return await cmd.ExecuteNonQueryAsync(cancel) == 1;
    }

    public async Task SetVerifiedAsync(long id, IPAddress address, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            "UPDATE servers SET verified_address = $2, verified_at = now() WHERE id = $1");
        cmd.Parameters.AddWithValue(id);
        cmd.Parameters.AddWithValue(address);
        await cmd.ExecuteNonQueryAsync(cancel);
    }

    public async Task SaveHeartbeatAsync(long id, Heartbeat heartbeat, CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            "UPDATE servers SET heartbeat = $2, heartbeat_at = now() WHERE id = $1");
        cmd.Parameters.AddWithValue(id);
        cmd.Parameters.Add(new NpgsqlParameter { Value = JsonSerializer.Serialize(heartbeat, Json),
                                                 NpgsqlDbType = NpgsqlDbType.Jsonb });
        await cmd.ExecuteNonQueryAsync(cancel);
    }

    public static readonly JsonSerializerOptions Json = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower,
        DefaultIgnoreCondition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull,
    };

    // Eight letters and digits that can't be mistaken for each other.
    private static string ClaimCode()
    {
        const string alphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
        return string.Create(8, 0, (span, _) =>
        {
            for (var i = 0; i < span.Length; ++i)
                span[i] = alphabet[RandomNumberGenerator.GetInt32(alphabet.Length)];
        });
    }
}

// Requests from game servers are signed with the server's access key:
//
//   X-TankGame-Key:       the key (hex)
//   X-TankGame-Time:      milliseconds since 1970 (within two minutes of now,
//                         and later than the server's last request)
//   X-TankGame-Signature: Ed25519 (hex) of "TankGame server request v1\n"
//                         METHOD "\n" PATH "\n" TIME "\n" hex(SHA-256(body))
public static class ServerRequest
{
    public const int MaxBodyBytes = 64 * 1024;
    public static readonly TimeSpan Skew = TimeSpan.FromMinutes(2);

    public sealed record Signed(byte[] Key, long TimeMs, byte[] Body);

    public static string SignedText(string method, string path, long timeMs, ReadOnlySpan<byte> body) =>
        $"TankGame server request v1\n{method}\n{path}\n{timeMs}\n{Convert.ToHexStringLower(SHA256.HashData(body))}";

    // The key, time and body of a well-signed request, or null (and why).
    public static async Task<(Signed? Request, string Error)> ReadAsync(HttpRequest request, CancellationToken cancel)
    {
        if (request.ContentLength > MaxBodyBytes)
            return (null, "too_large");
        using var buffer = new MemoryStream();
        var chunk = new byte[8192];
        int read;
        while ((read = await request.Body.ReadAsync(chunk, cancel)) > 0)
        {
            buffer.Write(chunk, 0, read);
            if (buffer.Length > MaxBodyBytes)
                return (null, "too_large");
        }
        var body = buffer.ToArray();

        var keyHex = request.Headers["X-TankGame-Key"].ToString();
        var timeText = request.Headers["X-TankGame-Time"].ToString();
        var signatureHex = request.Headers["X-TankGame-Signature"].ToString();
        if (keyHex.Length != 64 || signatureHex.Length != 128 || !long.TryParse(timeText, out var timeMs))
            return (null, "unsigned");
        byte[] key, signature;
        try
        {
            key = Convert.FromHexString(keyHex);
            signature = Convert.FromHexString(signatureHex);
        }
        catch (FormatException)
        {
            return (null, "unsigned");
        }
        var now = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
        if (Math.Abs(now - timeMs) > Skew.TotalMilliseconds)
            return (null, "bad_time");
        if (!NSec.Cryptography.PublicKey.TryImport(SignatureAlgorithm.Ed25519, key, KeyBlobFormat.RawPublicKey,
                                                   out var publicKey) || publicKey is null)
            return (null, "bad_signature");
        var text = Encoding.UTF8.GetBytes(SignedText(request.Method, request.Path.Value ?? "", timeMs, body));
        if (!SignatureAlgorithm.Ed25519.Verify(publicKey, text, signature))
            return (null, "bad_signature");
        return (new Signed(key, timeMs, body), "");
    }
}
