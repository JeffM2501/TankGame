using System.Text.RegularExpressions;
using Npgsql;

namespace TankGame.Central;

public sealed record Admin(long Id, string Name);

public sealed record AdminCredential(byte[] Id, long AdminId, string AdminName, bool Disabled, byte[] PublicKey,
                                     uint SignCount);

// Admins, their passkeys and their signed-in sessions. Admins are added with
// the admin tool, which prints a one-time code; the admin page uses it to
// register a passkey. Codes and session tokens are kept as hashes.
public sealed partial class AdminStore(Database db, CentralOptions options)
{
    public static readonly TimeSpan EnrolmentLife = TimeSpan.FromMinutes(30);

    [GeneratedRegex("^[a-z0-9_-]{2,32}$")]
    private static partial Regex NamePattern();

    public static bool IsName(string? name) => name is not null && NamePattern().IsMatch(name);

    public static string Actor(Admin admin) => "admin:" + admin.Name;

    // --- The admin tool -----------------------------------------------------------------------------

    public static async Task<Admin?> AddAsync(NpgsqlDataSource source, string name, string actor,
                                              CancellationToken cancel)
    {
        if (!IsName(name))
            return null;
        await using var connection = await source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        await using var insert = new NpgsqlCommand(
            "INSERT INTO admins (name) VALUES ($1) ON CONFLICT DO NOTHING RETURNING id", connection, transaction);
        insert.Parameters.AddWithValue(name);
        if (await insert.ExecuteScalarAsync(cancel) is not long id)
            return null;
        await AuditLog.WriteAsync(connection, transaction, null, actor, "admin_added", $"admin:{name}", null, cancel);
        await transaction.CommitAsync(cancel);
        return new Admin(id, name);
    }

    public static async Task<List<(Admin Admin, bool Disabled, int Passkeys)>> ListAsync(NpgsqlDataSource source,
                                                                                         CancellationToken cancel)
    {
        await using var command = source.CreateCommand(
            "SELECT a.id, a.name, a.disabled, (SELECT count(*) FROM admin_credentials c WHERE c.admin_id = a.id) " +
            "FROM admins a ORDER BY a.name");
        var list = new List<(Admin, bool, int)>();
        await using var reader = await command.ExecuteReaderAsync(cancel);
        while (await reader.ReadAsync(cancel))
            list.Add((new Admin(reader.GetInt64(0), reader.GetString(1)), reader.GetBoolean(2),
                      (int)reader.GetInt64(3)));
        return list;
    }

    // A one-time code (valid 30 minutes) for adding a passkey to an admin; null
    // if there is no such admin, or it is disabled.
    public static async Task<string?> EnrolmentAsync(NpgsqlDataSource source, string name, string actor,
                                                     CancellationToken cancel)
    {
        var code = Tokens.New();
        await using var connection = await source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        await using var insert = new NpgsqlCommand(
            "INSERT INTO admin_enrolments (code_hash, admin_id, expires_at) " +
            "SELECT $1, id, now() + $3 FROM admins WHERE name = $2 AND NOT disabled", connection, transaction);
        insert.Parameters.AddWithValue(Tokens.Hash(code));
        insert.Parameters.AddWithValue(name);
        insert.Parameters.AddWithValue(EnrolmentLife);
        if (await insert.ExecuteNonQueryAsync(cancel) == 0)
            return null;
        await AuditLog.WriteAsync(connection, transaction, null, actor, "enrolment_code", $"admin:{name}", null,
                                  cancel);
        await transaction.CommitAsync(cancel);
        return code;
    }

    // Disables an admin (or enables it again): a disabled admin's sessions
    // end and its passkeys stop working.
    public static async Task<bool> SetDisabledAsync(NpgsqlDataSource source, string name, bool disabled, string actor,
                                                    CancellationToken cancel)
    {
        await using var connection = await source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        await using (var update = new NpgsqlCommand(
            "UPDATE admins SET disabled = $2 WHERE name = $1 RETURNING id", connection, transaction))
        {
            update.Parameters.AddWithValue(name);
            update.Parameters.AddWithValue(disabled);
            if (await update.ExecuteScalarAsync(cancel) is not long id)
                return false;
            if (disabled)
                foreach (var table in new[] { "admin_sessions", "admin_enrolments" })
                {
                    await using var end = new NpgsqlCommand($"DELETE FROM {table} WHERE admin_id = $1", connection,
                                                            transaction);
                    end.Parameters.AddWithValue(id);
                    await end.ExecuteNonQueryAsync(cancel);
                }
        }
        await AuditLog.WriteAsync(connection, transaction, null, actor, disabled ? "admin_disabled" : "admin_enabled",
                                  $"admin:{name}", null, cancel);
        await transaction.CommitAsync(cancel);
        return true;
    }

    // --- Passkeys -------------------------------------------------------------------------------------

    // The admin a code belongs to (the code stays usable).
    public async Task<Admin?> PeekEnrolmentAsync(string code, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            "SELECT a.id, a.name FROM admin_enrolments e JOIN admins a ON a.id = e.admin_id " +
            "WHERE e.code_hash = $1 AND e.expires_at > now() AND NOT a.disabled");
        command.Parameters.AddWithValue(Tokens.Hash(code));
        await using var reader = await command.ExecuteReaderAsync(cancel);
        return await reader.ReadAsync(cancel) ? new Admin(reader.GetInt64(0), reader.GetString(1)) : null;
    }

    public async Task<List<byte[]>> CredentialIdsAsync(long adminId, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand("SELECT id FROM admin_credentials WHERE admin_id = $1");
        command.Parameters.AddWithValue(adminId);
        var list = new List<byte[]>();
        await using var reader = await command.ExecuteReaderAsync(cancel);
        while (await reader.ReadAsync(cancel))
            list.Add((byte[])reader[0]);
        return list;
    }

    // Uses up the code and keeps the new passkey; false if the code was
    // used or expired meanwhile, or the passkey is already registered.
    public async Task<bool> AddCredentialAsync(string code, long adminId, byte[] credentialId, byte[] publicKey,
                                               uint signCount, CancellationToken cancel)
    {
        await using var connection = await db.Source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        await using (var take = new NpgsqlCommand(
            "DELETE FROM admin_enrolments WHERE code_hash = $1 AND admin_id = $2 AND expires_at > now()",
            connection, transaction))
        {
            take.Parameters.AddWithValue(Tokens.Hash(code));
            take.Parameters.AddWithValue(adminId);
            if (await take.ExecuteNonQueryAsync(cancel) == 0)
                return false;
        }
        await using (var insert = new NpgsqlCommand(
            "INSERT INTO admin_credentials (id, admin_id, public_key, sign_count) VALUES ($1, $2, $3, $4) " +
            "ON CONFLICT DO NOTHING", connection, transaction))
        {
            insert.Parameters.AddWithValue(credentialId);
            insert.Parameters.AddWithValue(adminId);
            insert.Parameters.AddWithValue(publicKey);
            insert.Parameters.AddWithValue((long)signCount);
            if (await insert.ExecuteNonQueryAsync(cancel) == 0)
                return false;
        }
        await AuditLog.WriteAsync(connection, transaction, adminId, $"admin:{await NameAsync(connection, adminId)}",
                                  "passkey_added", $"admin:{adminId}",
                                  new { credential = Tokens.Base64Url(credentialId)[..12] },
                                  cancel);
        await transaction.CommitAsync(cancel);
        return true;
    }

    private static async Task<string> NameAsync(NpgsqlConnection connection, long adminId)
    {
        await using var command = new NpgsqlCommand("SELECT name FROM admins WHERE id = $1", connection);
        command.Parameters.AddWithValue(adminId);
        return (string)(await command.ExecuteScalarAsync())!;
    }

    public async Task<AdminCredential?> CredentialAsync(byte[] id, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            "SELECT c.id, a.id, a.name, a.disabled, c.public_key, c.sign_count FROM admin_credentials c " +
            "JOIN admins a ON a.id = c.admin_id WHERE c.id = $1");
        command.Parameters.AddWithValue(id);
        await using var reader = await command.ExecuteReaderAsync(cancel);
        return await reader.ReadAsync(cancel)
                   ? new AdminCredential((byte[])reader[0], reader.GetInt64(1), reader.GetString(2),
                                         reader.GetBoolean(3), (byte[])reader[4], (uint)reader.GetInt64(5))
                   : null;
    }

    public async Task UsedAsync(byte[] credentialId, uint signCount, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            "UPDATE admin_credentials SET sign_count = $2, last_used_at = now() WHERE id = $1");
        command.Parameters.AddWithValue(credentialId);
        command.Parameters.AddWithValue((long)signCount);
        await command.ExecuteNonQueryAsync(cancel);
    }

    // --- Sessions -------------------------------------------------------------------------------------

    public async Task<string> StartSessionAsync(long adminId, CancellationToken cancel)
    {
        var token = Tokens.New();
        await using var command = db.Source.CreateCommand(
            "INSERT INTO admin_sessions (token_hash, admin_id, expires_at) VALUES ($1, $2, now() + $3)");
        command.Parameters.AddWithValue(Tokens.Hash(token));
        command.Parameters.AddWithValue(adminId);
        command.Parameters.AddWithValue(TimeSpan.FromHours(options.AdminSessionHours));
        await command.ExecuteNonQueryAsync(cancel);
        return token;
    }

    // The admin a session belongs to, if it is live: not past its end, used
    // within the idle limit, and its admin not disabled. Using it keeps it
    // from going idle.
    public async Task<Admin?> SessionAsync(string token, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            "UPDATE admin_sessions s SET last_seen_at = now() FROM admins a WHERE s.token_hash = $1 " +
            "AND a.id = s.admin_id AND NOT a.disabled AND s.expires_at > now() AND s.last_seen_at > now() - $2 " +
            "RETURNING a.id, a.name");
        command.Parameters.AddWithValue(Tokens.Hash(token));
        command.Parameters.AddWithValue(TimeSpan.FromMinutes(options.AdminIdleMinutes));
        await using var reader = await command.ExecuteReaderAsync(cancel);
        return await reader.ReadAsync(cancel) ? new Admin(reader.GetInt64(0), reader.GetString(1)) : null;
    }

    public async Task EndSessionAsync(string token, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand("DELETE FROM admin_sessions WHERE token_hash = $1");
        command.Parameters.AddWithValue(Tokens.Hash(token));
        await command.ExecuteNonQueryAsync(cancel);
    }

    public async Task CleanUpAsync(CancellationToken cancel)
    {
        await using var batch = db.Source.CreateBatch();
        batch.BatchCommands.Add(new NpgsqlBatchCommand("DELETE FROM admin_sessions WHERE expires_at < now()"));
        batch.BatchCommands.Add(new NpgsqlBatchCommand("DELETE FROM admin_enrolments WHERE expires_at < now()"));
        await batch.ExecuteNonQueryAsync(cancel);
    }
}
