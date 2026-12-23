using System.Buffers.Binary;
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;
using NSec.Cryptography;
using Npgsql;

namespace TankGame.Central;

// Join tickets: the central service's word, to one game server, that the
// connection holding `client_key` is this account. The game server checks
// them with the public half of the signing key alone (src/net/Ticket.h reads
// the same layout):
//
//   "TGT1" | key id u32 | ticket id [16] | account id i64 | server key [32]
//   | client key [32] | expires (unix seconds) i64 | name length u8 | name
//   | Ed25519 signature [64] over everything before it
//
// Integers are little-endian.
public sealed record Ticket(int KeyId, byte[] Id, long AccountId, byte[] ServerKey, byte[] ClientKey,
                            DateTimeOffset Expires, string Name);

public static class TicketFormat
{
    public static readonly byte[] Magic = "TGT1"u8.ToArray();
    public const int SignatureBytes = 64;

    public static byte[] Body(Ticket t)
    {
        var name = Encoding.UTF8.GetBytes(t.Name);
        if (name.Length > 255 || t.Id.Length != 16 || t.ServerKey.Length != 32 || t.ClientKey.Length != 32)
            throw new ArgumentException("ticket field out of range");
        var body = new byte[4 + 4 + 16 + 8 + 32 + 32 + 8 + 1 + name.Length];
        var span = body.AsSpan();
        Magic.CopyTo(span);
        BinaryPrimitives.WriteUInt32LittleEndian(span[4..], (uint)t.KeyId);
        t.Id.CopyTo(span[8..]);
        BinaryPrimitives.WriteInt64LittleEndian(span[24..], t.AccountId);
        t.ServerKey.CopyTo(span[32..]);
        t.ClientKey.CopyTo(span[64..]);
        BinaryPrimitives.WriteInt64LittleEndian(span[96..], t.Expires.ToUnixTimeSeconds());
        span[104] = (byte)name.Length;
        name.CopyTo(span[105..]);
        return body;
    }

    // The fields of a ticket, without checking the signature (for tests).
    public static Ticket? Parse(ReadOnlySpan<byte> ticket)
    {
        if (ticket.Length < 105 + SignatureBytes || !ticket[..4].SequenceEqual(Magic))
            return null;
        int nameLength = ticket[104];
        if (ticket.Length != 105 + nameLength + SignatureBytes)
            return null;
        return new Ticket((int)BinaryPrimitives.ReadUInt32LittleEndian(ticket[4..]), ticket[8..24].ToArray(),
                          BinaryPrimitives.ReadInt64LittleEndian(ticket[24..]), ticket[32..64].ToArray(),
                          ticket[64..96].ToArray(),
                          DateTimeOffset.FromUnixTimeSeconds(BinaryPrimitives.ReadInt64LittleEndian(ticket[96..])),
                          Encoding.UTF8.GetString(ticket.Slice(105, nameLength)));
    }
}

// The signing keys, kept in the database (whoever can write there could
// approve a server anyway) and rotated with the admin tool.
//
// Kept in memory and reloaded every TicketKeyReloadSeconds, so a rotation is
// picked up. No lock is held across the reload: one load runs at a time, it
// is bounded by LoadTimeout whoever waits on it, a caller's cancellation only
// ends that caller's wait, and while a reload is slow or failing callers keep
// signing with the key already loaded. (A reload that once never returned,
// with a lock held across it, stalled every /join and /tickets/keys until the
// service restarted.)
public sealed class TicketKeys(Database db, CentralOptions options, ILogger<TicketKeys>? logger = null)
{
    private static readonly SignatureAlgorithm Ed25519 = SignatureAlgorithm.Ed25519;
    // Retired keys stay published this long, so tickets made just before a
    // rotation still check out.
    public static readonly TimeSpan RetiredGrace = TimeSpan.FromMinutes(10);

    // The longest a reload may take before it gives up (the next call tries again).
    public TimeSpan LoadTimeout { get; init; } = TimeSpan.FromSeconds(10);
    // How long after a reload starts callers with a loaded key stop waiting
    // for it and use that key.
    public TimeSpan StaleWait { get; init; } = TimeSpan.FromSeconds(2);

    public sealed record PublishedKey(int Id, string PublicKey);

    // What one load read: the key that signs now and the keys published.
    private sealed record Loaded(int SigningId, Key SigningKey, IReadOnlyList<PublishedKey> Published,
                                 DateTimeOffset LoadedAt);

    private readonly Lock _lock = new();
    private Loaded? _loaded;
    private Task<Loaded>? _loading;
    private long _loadingSince; // Stopwatch timestamp

    public async Task<byte[]> IssueAsync(long accountId, string name, byte[] serverKey, byte[] clientKey,
                                         CancellationToken cancel)
    {
        var current = await CurrentAsync(cancel);
        var ticket = new Ticket(current.SigningId, RandomNumberGenerator.GetBytes(16), accountId, serverKey,
                                clientKey, DateTimeOffset.UtcNow.AddSeconds(options.TicketSeconds), name);
        var body = TicketFormat.Body(ticket);
        return [.. body, .. Ed25519.Sign(current.SigningKey, body)];
    }

    // The signing key is always among them: both come from the same load.
    public async Task<List<PublishedKey>> PublishedAsync(CancellationToken cancel) =>
        [.. (await CurrentAsync(cancel)).Published];

    // A new key signs from now on; the old one is retired (still published
    // for RetiredGrace, or, `immediately`, not at all: after a leak). Returns
    // the new key's id.
    public static async Task<int> RotateAsync(NpgsqlDataSource source, CancellationToken cancel,
                                              bool immediately = false)
    {
        using var key = Key.Create(Ed25519,
                                   new KeyCreationParameters { ExportPolicy = KeyExportPolicies.AllowPlaintextExport });
        await using var connection = await source.OpenConnectionAsync(cancel);
        await using var tx = await connection.BeginTransactionAsync(cancel);
        await using (var retire = new NpgsqlCommand(
                         immediately
                             ? "UPDATE ticket_keys SET retired_at = now() - $1 - interval '1 second' " +
                               "WHERE retired_at IS NULL OR retired_at > now() - $1"
                             : "UPDATE ticket_keys SET retired_at = now() WHERE retired_at IS NULL", connection, tx))
        {
            if (immediately)
                retire.Parameters.AddWithValue(RetiredGrace);
            await retire.ExecuteNonQueryAsync(cancel);
        }
        await using var insert = new NpgsqlCommand(
            "INSERT INTO ticket_keys (public_key, secret_key) VALUES ($1, $2) RETURNING id", connection, tx);
        insert.Parameters.AddWithValue(key.PublicKey.Export(KeyBlobFormat.RawPublicKey));
        insert.Parameters.AddWithValue(key.Export(KeyBlobFormat.RawPrivateKey));
        var id = (int)(await insert.ExecuteScalarAsync(cancel))!;
        await tx.CommitAsync(cancel);
        return id;
    }

    private async Task<Loaded> CurrentAsync(CancellationToken cancel)
    {
        var current = Volatile.Read(ref _loaded);
        if (current is not null &&
            DateTimeOffset.UtcNow - current.LoadedAt < TimeSpan.FromSeconds(options.TicketKeyReloadSeconds))
            return current;
        var (loading, since) = StartLoad();
        if (current is null)
            return await loading.WaitAsync(cancel); // nothing to fall back on
        var wait = StaleWait - Stopwatch.GetElapsedTime(since);
        try
        {
            return await loading.WaitAsync(wait > TimeSpan.Zero ? wait : TimeSpan.Zero, cancel);
        }
        catch (Exception e) when (e is not OperationCanceledException || !cancel.IsCancellationRequested)
        {
            return current; // slow or failed (LoadAsync logs it): keep using the key we have
        }
    }

    // The load in progress, or a new one.
    private (Task<Loaded> Task, long Since) StartLoad()
    {
        lock (_lock)
        {
            if (_loading is { IsCompleted: false } running)
                return (running, _loadingSince);
            _loadingSince = Stopwatch.GetTimestamp();
            var task = Task.Run(LoadAsync);
            // Callers that stopped waiting don't observe a failure; LoadAsync logged it.
            _ = task.ContinueWith(static t => _ = t.Exception, CancellationToken.None,
                                  TaskContinuationOptions.OnlyOnFaulted, TaskScheduler.Default);
            _loading = task;
            return (task, _loadingSince);
        }
    }

    private async Task<Loaded> LoadAsync()
    {
        using var timeout = new CancellationTokenSource(LoadTimeout);
        try
        {
            for (var attempt = 0; attempt < 2; ++attempt)
            {
                if (await ReadAsync(timeout.Token) is { } loaded)
                {
                    Volatile.Write(ref _loaded, loaded);
                    return loaded;
                }
                await RotateAsync(db.Source, timeout.Token); // the first key
            }
            throw new InvalidOperationException("no ticket-signing key");
        }
        catch (Exception e)
        {
            logger?.LogWarning(e, "Couldn't load the ticket-signing keys");
            throw;
        }
    }

    private async Task<Loaded?> ReadAsync(CancellationToken cancel)
    {
        await using var cmd = db.Source.CreateCommand(
            "SELECT id, public_key, CASE WHEN retired_at IS NULL THEN secret_key END FROM ticket_keys " +
            "WHERE retired_at IS NULL OR retired_at > now() - $1 ORDER BY id");
        cmd.CommandTimeout = (int)Math.Ceiling(LoadTimeout.TotalSeconds);
        cmd.Parameters.AddWithValue(RetiredGrace);
        var published = new List<PublishedKey>();
        int? signingId = null;
        byte[]? secret = null;
        await using (var reader = await cmd.ExecuteReaderAsync(cancel))
        {
            while (await reader.ReadAsync(cancel))
            {
                var id = reader.GetInt32(0);
                published.Add(new PublishedKey(id, Convert.ToHexStringLower((byte[])reader[1])));
                if (!await reader.IsDBNullAsync(2, cancel))
                {
                    signingId = id; // the newest unretired key signs
                    secret = (byte[])reader[2];
                }
            }
        }
        if (signingId is not { } signing)
            return null;
        // The same key as before keeps its Key. A replaced one isn't disposed:
        // a ticket may be being signed with it; its handle frees it once unused.
        var previous = Volatile.Read(ref _loaded);
        var key = previous is not null && previous.SigningId == signing
            ? previous.SigningKey
            : Key.Import(Ed25519, secret, KeyBlobFormat.RawPrivateKey);
        return new Loaded(signing, key, published, DateTimeOffset.UtcNow);
    }
}
