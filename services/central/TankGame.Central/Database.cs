using System.Reflection;
using Npgsql;

namespace TankGame.Central;

// The PostgreSQL connection pool, and the schema migrations: numbered SQL
// files embedded from Migrations/, applied in order, each in its own
// transaction, under an advisory lock so two instances never race.
public sealed class Database : IAsyncDisposable
{
    private const long MigrationLockId = 0x54414E4B47414D45; // "TANKGAME"

    public NpgsqlDataSource Source { get; }

    public Database(string connectionString)
    {
        Source = NpgsqlDataSource.Create(connectionString);
    }

    public ValueTask DisposeAsync() => Source.DisposeAsync();

    public static IReadOnlyList<(int Version, string Name, string Sql)> Migrations()
    {
        var assembly = typeof(Database).Assembly;
        var list = new List<(int, string, string)>();
        foreach (var resource in assembly.GetManifestResourceNames())
        {
            const string marker = ".Migrations.";
            var at = resource.IndexOf(marker, StringComparison.Ordinal);
            if (at < 0 || !resource.EndsWith(".sql", StringComparison.Ordinal))
                continue;
            var name = resource[(at + marker.Length)..];
            // Embedded names of files starting with a digit get a leading '_'.
            var digits = new string(name.TrimStart('_').TakeWhile(char.IsDigit).ToArray());
            if (digits.Length == 0)
                throw new InvalidOperationException($"migration {name} has no number");
            using var stream = assembly.GetManifestResourceStream(resource)!;
            using var reader = new StreamReader(stream);
            list.Add((int.Parse(digits), name, reader.ReadToEnd()));
        }
        list.Sort((a, b) => a.Item1.CompareTo(b.Item1));
        for (var i = 1; i < list.Count; ++i)
            if (list[i].Item1 == list[i - 1].Item1)
                throw new InvalidOperationException($"two migrations numbered {list[i].Item1}");
        return list;
    }

    // Applies the migrations not yet applied; returns how many ran.
    public async Task<int> MigrateAsync(ILogger logger, CancellationToken cancel = default)
    {
        await using var connection = await Source.OpenConnectionAsync(cancel);
        await using (var lockCommand = new NpgsqlCommand("SELECT pg_advisory_lock(@id)", connection))
        {
            lockCommand.Parameters.AddWithValue("id", MigrationLockId);
            await lockCommand.ExecuteNonQueryAsync(cancel);
        }
        try
        {
            await using (var create = new NpgsqlCommand(
                "CREATE TABLE IF NOT EXISTS schema_migrations (version integer PRIMARY KEY, " +
                "name text NOT NULL, applied_at timestamptz NOT NULL DEFAULT now())", connection))
                await create.ExecuteNonQueryAsync(cancel);

            var applied = new HashSet<int>();
            await using (var query = new NpgsqlCommand("SELECT version FROM schema_migrations", connection))
            await using (var reader = await query.ExecuteReaderAsync(cancel))
                while (await reader.ReadAsync(cancel))
                    applied.Add(reader.GetInt32(0));

            var ran = 0;
            foreach (var (version, name, sql) in Migrations())
            {
                if (applied.Contains(version))
                    continue;
                await using var transaction = await connection.BeginTransactionAsync(cancel);
                await using (var step = new NpgsqlCommand(sql, connection, transaction))
                    await step.ExecuteNonQueryAsync(cancel);
                await using (var record = new NpgsqlCommand(
                    "INSERT INTO schema_migrations (version, name) VALUES (@v, @n)", connection, transaction))
                {
                    record.Parameters.AddWithValue("v", version);
                    record.Parameters.AddWithValue("n", name);
                    await record.ExecuteNonQueryAsync(cancel);
                }
                await transaction.CommitAsync(cancel);
                logger.LogInformation("Applied migration {Version} {Name}", version, name);
                ++ran;
            }
            return ran;
        }
        finally
        {
            await using var unlock = new NpgsqlCommand("SELECT pg_advisory_unlock(@id)", connection);
            unlock.Parameters.AddWithValue("id", MigrationLockId);
            await unlock.ExecuteNonQueryAsync(CancellationToken.None);
        }
    }

    public async Task<bool> HealthyAsync(CancellationToken cancel)
    {
        try
        {
            await using var command = Source.CreateCommand("SELECT 1");
            return (int?)await command.ExecuteScalarAsync(cancel) == 1;
        }
        catch (NpgsqlException)
        {
            return false;
        }
    }
}
