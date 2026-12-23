using System.Buffers.Binary;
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
public sealed class TicketKeys(Database db, CentralOptions options)
{
    private static readonly SignatureAlgorithm Ed25519 = SignatureAlgorithm.Ed25519;
    // Retired keys stay published this long, so tickets made just before a
    // rotation still check out.
    public static readonly TimeSpan RetiredGrace = TimeSpan.FromMinutes(10);

    private readonly SemaphoreSlim _lock = new(1, 1);
    private (int Id, Key Key, DateTimeOffset LoadedAt)? _current;

    public sealed record PublishedKey(int Id, string PublicKey);

    public async Task<byte[]> IssueAsync(long accountId, string name, byte[] serverKey, byte[] clientKey,
                                         CancellationToken cancel)
    {
        var (keyId, key) = await CurrentAsync(cancel);
        var ticket = new Ticket(keyId, RandomNumberGenerator.GetBytes(16), accountId, serverKey, clientKey,
                                DateTimeOffset.UtcNow.AddSeconds(options.TicketSeconds), name);
        var body = TicketFormat.Body(ticket);
        return [.. body, .. Ed25519.Sign(key, body)];
    }

    public async Task<List<PublishedKey>> PublishedAsync(CancellationToken cancel)
    {
        await CurrentAsync(cancel); // makes the first key if there is none
        await using var cmd = db.Source.CreateCommand(
            "SELECT id, public_key FROM ticket_keys WHERE retired_at IS NULL OR retired_at > now() - $1 ORDER BY id");
        cmd.Parameters.AddWithValue(RetiredGrace);
        var keys = new List<PublishedKey>();
        await using var reader = await cmd.ExecuteReaderAsync(cancel);
        while (await reader.ReadAsync(cancel))
            keys.Add(new PublishedKey(reader.GetInt32(0), Convert.ToHexStringLower((byte[])reader[1])));
        return keys;
    }

    // A new key signs from now on; the old one is retired (still published
    // for RetiredGrace). Returns the new key's id.
    public static async Task<int> RotateAsync(NpgsqlDataSource source, CancellationToken cancel)
    {
        using var key = Key.Create(Ed25519,
                                   new KeyCreationParameters { ExportPolicy = KeyExportPolicies.AllowPlaintextExport });
        await using var connection = await source.OpenConnectionAsync(cancel);
        await using var tx = await connection.BeginTransactionAsync(cancel);
        await using (var retire = new NpgsqlCommand(
                         "UPDATE ticket_keys SET retired_at = now() WHERE retired_at IS NULL", connection, tx))
            await retire.ExecuteNonQueryAsync(cancel);
        await using var insert = new NpgsqlCommand(
            "INSERT INTO ticket_keys (public_key, secret_key) VALUES ($1, $2) RETURNING id", connection, tx);
        insert.Parameters.AddWithValue(key.PublicKey.Export(KeyBlobFormat.RawPublicKey));
        insert.Parameters.AddWithValue(key.Export(KeyBlobFormat.RawPrivateKey));
        var id = (int)(await insert.ExecuteScalarAsync(cancel))!;
        await tx.CommitAsync(cancel);
        return id;
    }

    // The key that signs now, reloaded every so often so a rotation is picked up.
    private async Task<(int, Key)> CurrentAsync(CancellationToken cancel)
    {
        await _lock.WaitAsync(cancel);
        try
        {
            if (_current is { } c && DateTimeOffset.UtcNow - c.LoadedAt < TimeSpan.FromSeconds(options.TicketKeyReloadSeconds))
                return (c.Id, c.Key);
            for (var attempt = 0; attempt < 2; ++attempt)
            {
                await using var cmd = db.Source.CreateCommand(
                    "SELECT id, secret_key FROM ticket_keys WHERE retired_at IS NULL ORDER BY id DESC LIMIT 1");
                await using var reader = await cmd.ExecuteReaderAsync(cancel);
                if (await reader.ReadAsync(cancel))
                {
                    var key = Key.Import(Ed25519, (byte[])reader[1], KeyBlobFormat.RawPrivateKey);
                    _current?.Key.Dispose();
                    _current = (reader.GetInt32(0), key, DateTimeOffset.UtcNow);
                    return (_current.Value.Id, key);
                }
                await reader.DisposeAsync();
                await RotateAsync(db.Source, cancel); // the first key
            }
            throw new InvalidOperationException("no ticket-signing key");
        }
        finally
        {
            _lock.Release();
        }
    }
}
