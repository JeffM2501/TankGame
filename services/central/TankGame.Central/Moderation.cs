using System.Text.Json;
using System.Text.Json.Nodes;
using Npgsql;
using NpgsqlTypes;

namespace TankGame.Central;

// A mute or a ban in force. EndsAt null: until an admin lifts it.
public sealed record Sanction(long Id, long AccountId, string Kind, string Reason, DateTimeOffset CreatedAt,
                             DateTimeOffset? EndsAt, DateTimeOffset? LiftedAt, string? CreatedBy, string? LiftedBy,
                             long? ReportId)
{
    public bool Live(DateTimeOffset now) => LiftedAt is null && (EndsAt is null || EndsAt > now);

    // Unix seconds the sanction ends, or 0 for "until lifted".
    public long Until => EndsAt?.ToUnixTimeSeconds() ?? 0;
}

// A line of chat a game server saw, attached to a report.
public sealed record ReportedLine(long At, long From, string Name, string Channel, string Text);

public sealed record Report(long Id, long ReporterId, string ReporterName, long ReportedId, string ReportedName,
                            long? ServerId, string? ServerName, string Category, string Details,
                            List<ReportedLine>? Chat, DateTimeOffset CreatedAt, string Status, string? HandledBy,
                            DateTimeOffset? HandledAt, string? Note);

// Writes the audit log: one row per admin action, admin sign-in and refused
// sign-in. The service only ever adds rows.
public static class AuditLog
{
    public static async Task WriteAsync(NpgsqlConnection connection, NpgsqlTransaction? transaction, long? adminId,
                                        string actor, string action, string? target, object? detail,
                                        CancellationToken cancel)
    {
        await using var command = new NpgsqlCommand(
            "INSERT INTO audit_log (admin_id, actor, action, target, detail) VALUES ($1, $2, $3, $4, $5)",
            connection, transaction);
        command.Parameters.AddWithValue((object?)adminId ?? DBNull.Value);
        command.Parameters.AddWithValue(actor);
        command.Parameters.AddWithValue(action);
        command.Parameters.AddWithValue((object?)target ?? DBNull.Value);
        command.Parameters.Add(new NpgsqlParameter
        {
            NpgsqlDbType = NpgsqlDbType.Jsonb,
            Value = detail is null ? DBNull.Value : JsonSerializer.Serialize(detail, ModerationStore.Json),
        });
        await command.ExecuteNonQueryAsync(cancel);
    }

    public static async Task WriteAsync(NpgsqlDataSource source, long? adminId, string actor, string action,
                                        string? target, object? detail, CancellationToken cancel)
    {
        await using var connection = await source.OpenConnectionAsync(cancel);
        await WriteAsync(connection, null, adminId, actor, action, target, detail, cancel);
    }

    public sealed record Entry(long Id, DateTimeOffset At, string Actor, string Action, string? Target,
                               JsonNode? Detail);

    // Newest first, before an id (0: from the newest).
    public static async Task<List<Entry>> ReadAsync(NpgsqlDataSource source, long before, int limit,
                                                    CancellationToken cancel)
    {
        await using var command = source.CreateCommand(
            "SELECT id, at, actor, action, target, detail::text FROM audit_log WHERE $1 = 0 OR id < $1 " +
            "ORDER BY id DESC LIMIT $2");
        command.Parameters.AddWithValue(before);
        command.Parameters.AddWithValue(Math.Clamp(limit, 1, 200));
        var list = new List<Entry>();
        await using var reader = await command.ExecuteReaderAsync(cancel);
        while (await reader.ReadAsync(cancel))
            list.Add(new Entry(reader.GetInt64(0), reader.GetFieldValue<DateTimeOffset>(1), reader.GetString(2),
                               reader.GetString(3), reader.IsDBNull(4) ? null : reader.GetString(4),
                               reader.IsDBNull(5) ? null : JsonNode.Parse(reader.GetString(5))));
        return list;
    }
}

// Reports and sanctions.
public sealed class ModerationStore(Database db, ILogger<ModerationStore> logger)
{
    public static readonly JsonSerializerOptions Json = new() { PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower };

    public static readonly string[] Categories = ["cheating", "chat", "name", "griefing", "other"];
    public const int MaxDetails = 500;
    public const int MaxReason = 300;
    public const int MaxChatLines = 40;
    public const int MaxLineText = 300;
    public const int ReportsPerHour = 10;                       // from one account
    public static readonly TimeSpan SameReportWindow = TimeSpan.FromMinutes(10); // one per pair
    public static readonly TimeSpan ChatKept = TimeSpan.FromDays(90);
    public static readonly TimeSpan ClosedReportsKept = TimeSpan.FromDays(365);

    // SQL: true when the account (a column holding its id) has a ban in force. Name the
    // column with its table: a plain "id" would be the ban's own.
    public static string BannedSql(string accountColumn) =>
        $"EXISTS (SELECT 1 FROM sanctions s WHERE s.account_id = {accountColumn} AND s.kind = 'ban' " +
        "AND s.lifted_at IS NULL AND (s.ends_at IS NULL OR s.ends_at > now()))";

    private const string SanctionColumns =
        "s.id, s.account_id, s.kind, s.reason, s.created_at, s.ends_at, s.lifted_at, c.name, l.name, s.report_id";
    private const string SanctionFrom =
        "sanctions s LEFT JOIN admins c ON c.id = s.created_by LEFT JOIN admins l ON l.id = s.lifted_by";

    private static Sanction ReadSanction(NpgsqlDataReader r) =>
        new(r.GetInt64(0), r.GetInt64(1), r.GetString(2), r.GetString(3), r.GetFieldValue<DateTimeOffset>(4),
            r.IsDBNull(5) ? null : r.GetFieldValue<DateTimeOffset>(5),
            r.IsDBNull(6) ? null : r.GetFieldValue<DateTimeOffset>(6), r.IsDBNull(7) ? null : r.GetString(7),
            r.IsDBNull(8) ? null : r.GetString(8), r.IsDBNull(9) ? null : r.GetInt64(9));

    // --- Sanctions ----------------------------------------------------------------------------------

    // The sanction of this kind in force with the latest end, or null.
    public async Task<Sanction?> LiveAsync(long accountId, string kind, CancellationToken cancel) =>
        (await LiveForAsync([accountId], cancel)).GetValueOrDefault(accountId)?.GetValueOrDefault(kind);

    // For each account with any: its live sanctions by kind (the one ending
    // last when there are several).
    public async Task<Dictionary<long, Dictionary<string, Sanction>>> LiveForAsync(IReadOnlyCollection<long> accounts,
                                                                                  CancellationToken cancel)
    {
        var result = new Dictionary<long, Dictionary<string, Sanction>>();
        if (accounts.Count == 0)
            return result;
        await using var command = db.Source.CreateCommand(
            $"SELECT {SanctionColumns} FROM {SanctionFrom} WHERE s.account_id = ANY($1) AND s.lifted_at IS NULL " +
            "AND (s.ends_at IS NULL OR s.ends_at > now()) ORDER BY s.ends_at NULLS LAST");
        command.Parameters.AddWithValue(accounts.ToArray());
        await using var reader = await command.ExecuteReaderAsync(cancel);
        while (await reader.ReadAsync(cancel))
        {
            var s = ReadSanction(reader);
            if (!result.TryGetValue(s.AccountId, out var byKind))
                result[s.AccountId] = byKind = new Dictionary<string, Sanction>();
            byKind[s.Kind] = s; // later rows end later (or never)
        }
        return result;
    }

    public async Task<List<Sanction>> HistoryAsync(long accountId, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            $"SELECT {SanctionColumns} FROM {SanctionFrom} WHERE s.account_id = $1 ORDER BY s.id DESC LIMIT 100");
        command.Parameters.AddWithValue(accountId);
        var list = new List<Sanction>();
        await using var reader = await command.ExecuteReaderAsync(cancel);
        while (await reader.ReadAsync(cancel))
            list.Add(ReadSanction(reader));
        return list;
    }

    // A new mute or ban, written to the audit log with it. A ban also ends
    // the account's access tokens at once, so every request it makes is
    // refused and its refresh answers "banned" (with the reason and the end);
    // its refresh tokens stay, so it signs back in by itself once the ban ends.
    public async Task<Sanction?> ImposeAsync(long accountId, string kind, string reason, TimeSpan? length,
                                             long adminId, string actor, long? reportId, CancellationToken cancel)
    {
        if (kind is not ("mute" or "ban"))
            throw new ArgumentException("kind");
        reason = ChatText.Clean(reason, MaxReason);
        if (reason.Length == 0 || length is { } l && l <= TimeSpan.Zero)
            return null;
        await using var connection = await db.Source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        long id;
        await using (var insert = new NpgsqlCommand(
            "INSERT INTO sanctions (account_id, kind, reason, ends_at, created_by, report_id) " +
            "SELECT $1, $2, $3, now() + $4, $5, $6 WHERE EXISTS (SELECT 1 FROM accounts WHERE id = $1) RETURNING id",
            connection, transaction))
        {
            insert.Parameters.AddWithValue(accountId);
            insert.Parameters.AddWithValue(kind);
            insert.Parameters.AddWithValue(reason);
            insert.Parameters.Add(new NpgsqlParameter
                { NpgsqlDbType = NpgsqlDbType.Interval, Value = (object?)length ?? DBNull.Value });
            insert.Parameters.AddWithValue(adminId);
            insert.Parameters.AddWithValue((object?)reportId ?? DBNull.Value);
            if (await insert.ExecuteScalarAsync(cancel) is not long newId)
                return null;
            id = newId;
        }
        if (kind == "ban")
        {
            await using var drop = new NpgsqlCommand("DELETE FROM access_tokens WHERE account_id = $1", connection,
                                                     transaction);
            drop.Parameters.AddWithValue(accountId);
            await drop.ExecuteNonQueryAsync(cancel);
        }
        await AuditLog.WriteAsync(connection, transaction, adminId, actor, kind, $"account:{accountId}",
                                  new { sanction = id, reason, minutes = length?.TotalMinutes, report = reportId },
                                  cancel);
        await transaction.CommitAsync(cancel);
        logger.LogInformation("{Actor}: {Kind} on account {Account} (sanction {Sanction})", actor, kind, accountId, id);
        return (await HistoryAsync(accountId, cancel)).First(s => s.Id == id);
    }

    // Lifts a sanction still in force; false if there is none by that id.
    public async Task<Sanction?> LiftAsync(long sanctionId, long adminId, string actor, CancellationToken cancel)
    {
        await using var connection = await db.Source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        long accountId;
        await using (var lift = new NpgsqlCommand(
            "UPDATE sanctions SET lifted_at = now(), lifted_by = $2 WHERE id = $1 AND lifted_at IS NULL " +
            "AND (ends_at IS NULL OR ends_at > now()) RETURNING account_id", connection, transaction))
        {
            lift.Parameters.AddWithValue(sanctionId);
            lift.Parameters.AddWithValue(adminId);
            if (await lift.ExecuteScalarAsync(cancel) is not long account)
                return null;
            accountId = account;
        }
        await AuditLog.WriteAsync(connection, transaction, adminId, actor, "lift", $"account:{accountId}",
                                  new { sanction = sanctionId }, cancel);
        await transaction.CommitAsync(cancel);
        logger.LogInformation("{Actor}: lifted sanction {Sanction} on account {Account}", actor, sanctionId, accountId);
        return (await HistoryAsync(accountId, cancel)).First(s => s.Id == sanctionId);
    }

    // --- Reports ------------------------------------------------------------------------------------

    // True if every account joined this server with a ticket in the last day.
    public async Task<bool> WereOnServerAsync(long serverId, long[] accounts, CancellationToken cancel)
    {
        var distinct = accounts.Distinct().ToArray();
        await using var command = db.Source.CreateCommand(
            "SELECT count(DISTINCT account_id) FROM issued_tickets WHERE server_id = $1 AND account_id = ANY($2) " +
            "AND issued_at > now() - interval '1 day'");
        command.Parameters.AddWithValue(serverId);
        command.Parameters.AddWithValue(distinct);
        return await command.ExecuteScalarAsync(cancel) is long n && n == distinct.Length;
    }

    public enum ReportOutcome { Received, NoSuchPlayer, Self, TooMany, Invalid }

    // A player's report. The same reporter and player within 10 minutes is
    // taken as one (answered as received); at most 10 an hour from anyone.
    // Chat lines (from a game server) are cleaned and capped.
    public async Task<ReportOutcome> ReportAsync(long reporterId, long reportedId, long? serverId, string? category,
                                                 string? details, List<ReportedLine>? chat, CancellationToken cancel)
    {
        if (category is null || !Categories.Contains(category))
            return ReportOutcome.Invalid;
        if (reporterId == reportedId)
            return ReportOutcome.Self;
        var cleanDetails = ChatText.Clean(details, MaxDetails);
        List<ReportedLine>? cleanChat = null;
        if (chat is { Count: > 0 })
            cleanChat = [.. chat.TakeLast(MaxChatLines).Select(l => l with
            {
                Name = ChatText.Clean(l.Name, 40),
                Channel = l.Channel is "room" or "team" or "dm" ? l.Channel : "room",
                Text = ChatText.Clean(l.Text, MaxLineText),
            })];

        await using var connection = await db.Source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        // One reporter at a time, so the counts below hold.
        await using (var lockReporter = new NpgsqlCommand("SELECT pg_advisory_xact_lock(1380995668, $1)",
                                                          connection, transaction))
        {
            lockReporter.Parameters.AddWithValue((int)(reporterId & 0x7fffffff));
            await lockReporter.ExecuteNonQueryAsync(cancel);
        }
        await using (var check = new NpgsqlCommand(
            """
            SELECT EXISTS (SELECT 1 FROM accounts WHERE id = $2),
                   (SELECT count(*) FROM reports WHERE reporter_id = $1 AND created_at > now() - interval '1 hour'),
                   EXISTS (SELECT 1 FROM reports WHERE reporter_id = $1 AND reported_id = $2 AND created_at > now() - $3)
            """, connection, transaction))
        {
            check.Parameters.AddWithValue(reporterId);
            check.Parameters.AddWithValue(reportedId);
            check.Parameters.AddWithValue(SameReportWindow);
            await using var reader = await check.ExecuteReaderAsync(cancel);
            await reader.ReadAsync(cancel);
            if (!reader.GetBoolean(0))
                return ReportOutcome.NoSuchPlayer;
            if (reader.GetBoolean(2))
                return ReportOutcome.Received; // already reported just now
            if (reader.GetInt64(1) >= ReportsPerHour)
                return ReportOutcome.TooMany;
        }
        await using (var insert = new NpgsqlCommand(
            "INSERT INTO reports (reporter_id, reported_id, server_id, category, details, chat) " +
            "VALUES ($1, $2, $3, $4, $5, $6)", connection, transaction))
        {
            insert.Parameters.AddWithValue(reporterId);
            insert.Parameters.AddWithValue(reportedId);
            insert.Parameters.AddWithValue((object?)serverId ?? DBNull.Value);
            insert.Parameters.AddWithValue(category);
            insert.Parameters.AddWithValue(cleanDetails);
            insert.Parameters.Add(new NpgsqlParameter
            {
                NpgsqlDbType = NpgsqlDbType.Jsonb,
                Value = cleanChat is null ? DBNull.Value : JsonSerializer.Serialize(cleanChat, Json),
            });
            await insert.ExecuteNonQueryAsync(cancel);
        }
        await transaction.CommitAsync(cancel);
        logger.LogInformation("Account {Reporter} reported account {Reported} ({Category}{Server})", reporterId,
                              reportedId, category, serverId is null ? "" : $", server {serverId}");
        return ReportOutcome.Received;
    }

    private const string ReportSelect =
        """
        SELECT r.id, r.reporter_id, a.display_name, r.reported_id, b.display_name, r.server_id, s.name, r.category,
               r.details, r.chat::text, r.created_at, r.status, h.name, r.handled_at, r.note
        FROM reports r JOIN accounts a ON a.id = r.reporter_id JOIN accounts b ON b.id = r.reported_id
        LEFT JOIN servers s ON s.id = r.server_id LEFT JOIN admins h ON h.id = r.handled_by
        """;

    private static Report ReadReport(NpgsqlDataReader r) =>
        new(r.GetInt64(0), r.GetInt64(1), r.GetString(2), r.GetInt64(3), r.GetString(4),
            r.IsDBNull(5) ? null : r.GetInt64(5), r.IsDBNull(6) ? null : r.GetString(6), r.GetString(7),
            r.GetString(8), r.IsDBNull(9) ? null : JsonSerializer.Deserialize<List<ReportedLine>>(r.GetString(9), Json),
            r.GetFieldValue<DateTimeOffset>(10), r.GetString(11), r.IsDBNull(12) ? null : r.GetString(12),
            r.IsDBNull(13) ? null : r.GetFieldValue<DateTimeOffset>(13), r.IsDBNull(14) ? null : r.GetString(14));

    // Open reports oldest first; closed ones newest first. Or every report
    // about (or by) one account, newest first.
    public async Task<List<Report>> ReportsAsync(string? status, long? accountId, int limit, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(accountId is not null
            ? $"{ReportSelect} WHERE r.reported_id = $1 OR r.reporter_id = $1 ORDER BY r.id DESC LIMIT $2"
            : status == "open"
                ? $"{ReportSelect} WHERE r.status = 'open' AND $1 = 0 ORDER BY r.id LIMIT $2"
                : $"{ReportSelect} WHERE r.status <> 'open' AND $1 = 0 ORDER BY r.id DESC LIMIT $2");
        command.Parameters.AddWithValue(accountId ?? 0L);
        command.Parameters.AddWithValue(Math.Clamp(limit, 1, 200));
        var list = new List<Report>();
        await using var reader = await command.ExecuteReaderAsync(cancel);
        while (await reader.ReadAsync(cancel))
            list.Add(ReadReport(reader));
        return list;
    }

    public async Task<Report?> GetReportAsync(long id, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand($"{ReportSelect} WHERE r.id = $1");
        command.Parameters.AddWithValue(id);
        await using var reader = await command.ExecuteReaderAsync(cancel);
        return await reader.ReadAsync(cancel) ? ReadReport(reader) : null;
    }

    // Closes (or reopens) a report, with a note; audited.
    public async Task<bool> SetReportStatusAsync(long id, string status, string? note, long adminId, string actor,
                                                 CancellationToken cancel)
    {
        if (status is not ("open" or "actioned" or "dismissed"))
            return false;
        var cleanNote = ChatText.Clean(note, MaxDetails);
        await using var connection = await db.Source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        await using (var update = new NpgsqlCommand(
            "UPDATE reports SET status = $2, note = $3, handled_by = CASE WHEN $2 = 'open' THEN NULL ELSE $4 END, " +
            "handled_at = CASE WHEN $2 = 'open' THEN NULL ELSE now() END WHERE id = $1", connection, transaction))
        {
            update.Parameters.AddWithValue(id);
            update.Parameters.AddWithValue(status);
            update.Parameters.AddWithValue(cleanNote.Length == 0 ? DBNull.Value : cleanNote);
            update.Parameters.AddWithValue(adminId);
            if (await update.ExecuteNonQueryAsync(cancel) == 0)
                return false;
        }
        await AuditLog.WriteAsync(connection, transaction, adminId, actor, "report_" + status, $"report:{id}",
                                  cleanNote.Length == 0 ? null : new { note = cleanNote }, cancel);
        await transaction.CommitAsync(cancel);
        return true;
    }

    // Chat kept with reports goes after 90 days, closed reports after a year.
    public async Task CleanUpAsync(CancellationToken cancel)
    {
        await using var batch = db.Source.CreateBatch();
        var chat = new NpgsqlBatchCommand("UPDATE reports SET chat = NULL WHERE chat IS NOT NULL AND created_at < now() - $1");
        chat.Parameters.AddWithValue(ChatKept);
        var closed = new NpgsqlBatchCommand("DELETE FROM reports WHERE status <> 'open' AND created_at < now() - $1");
        closed.Parameters.AddWithValue(ClosedReportsKept);
        batch.BatchCommands.Add(chat);
        batch.BatchCommands.Add(closed);
        await batch.ExecuteNonQueryAsync(cancel);
    }
}
