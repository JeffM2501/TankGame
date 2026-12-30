using System.Security.Cryptography;
using Npgsql;

namespace TankGame.Central;

public sealed record Account(long Id, string DisplayName);

public sealed record TokenPair(string AccessToken, string RefreshToken, int ExpiresIn);

public sealed record PendingSignIn(string Provider, string? ProviderPkce, string ClientState, string CodeChallenge,
                                   string RedirectUri);

// Everything about accounts and sessions that touches the database. Every
// query is parameterised; tokens and codes are looked up by their hashes.
public sealed class AccountStore(Database db, CentralOptions options, DisplayNames names, ILogger<AccountStore> logger)
{
    private const string UniqueViolation = "23505";

    // --- Sign-in in progress -------------------------------------------------

    public async Task SavePendingAsync(string providerState, PendingSignIn pending, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            "INSERT INTO pending_sign_ins (provider_state, provider, provider_pkce, client_state, code_challenge, " +
            "redirect_uri, expires_at) VALUES (@s, @p, @k, @cs, @cc, @r, now() + make_interval(mins => @m))");
        command.Parameters.AddWithValue("s", providerState);
        command.Parameters.AddWithValue("p", pending.Provider);
        command.Parameters.AddWithValue("k", (object?)pending.ProviderPkce ?? DBNull.Value);
        command.Parameters.AddWithValue("cs", pending.ClientState);
        command.Parameters.AddWithValue("cc", pending.CodeChallenge);
        command.Parameters.AddWithValue("r", pending.RedirectUri);
        command.Parameters.AddWithValue("m", options.SignInMinutes);
        await command.ExecuteNonQueryAsync(cancel);
    }

    // Takes (deletes) a pending sign-in: each provider answer is used once.
    public async Task<PendingSignIn?> TakePendingAsync(string providerState, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            "DELETE FROM pending_sign_ins WHERE provider_state = @s RETURNING provider, provider_pkce, client_state, " +
            "code_challenge, redirect_uri, expires_at > now()");
        command.Parameters.AddWithValue("s", providerState);
        await using var reader = await command.ExecuteReaderAsync(cancel);
        if (!await reader.ReadAsync(cancel) || !reader.GetBoolean(5))
            return null;
        return new PendingSignIn(reader.GetString(0), reader.IsDBNull(1) ? null : reader.GetString(1),
                                 reader.GetString(2), reader.GetString(3), reader.GetString(4));
    }

    // --- Accounts ---------------------------------------------------------------

    // The account linked to this provider account, made on first sign-in if
    // mayCreate() agrees (the per-address limit on new accounts). Null if the
    // account is disabled or couldn't be made; signUpRefused says it was the limit.
    public async Task<(Account? Account, bool SignUpRefused)> FindOrCreateAsync(
        string provider, string subject, string suggestedName, Func<bool> mayCreate, CancellationToken cancel)
    {
        var asked = false;
        for (var attempt = 0; attempt < 8; ++attempt)
        {
            await using var connection = await db.Source.OpenConnectionAsync(cancel);
            await using var transaction = await connection.BeginTransactionAsync(cancel);
            await using (var find = new NpgsqlCommand(
                "SELECT a.id, a.display_name, a.disabled FROM identities i JOIN accounts a ON a.id = i.account_id " +
                "WHERE i.provider = @p AND i.subject = @s", connection, transaction))
            {
                find.Parameters.AddWithValue("p", provider);
                find.Parameters.AddWithValue("s", subject);
                await using var reader = await find.ExecuteReaderAsync(cancel);
                if (await reader.ReadAsync(cancel))
                    return (reader.GetBoolean(2) ? null : new Account(reader.GetInt64(0), reader.GetString(1)), false);
            }
            if (!asked)
            {
                asked = true;
                if (!mayCreate())
                    return (null, true);
            }

            // A new account: the provider's name if it's allowed and free,
            // else "Tanker" and a number. Players can change it later.
            var name = attempt == 0 ? names.Clean(suggestedName, out _) : null;
            name ??= "Tanker" + RandomNumberGenerator.GetInt32(1000, 1000000);
            try
            {
                long id;
                await using (var create = new NpgsqlCommand(
                    "INSERT INTO accounts (display_name, name_key) VALUES (@n, @k) RETURNING id", connection, transaction))
                {
                    create.Parameters.AddWithValue("n", name);
                    create.Parameters.AddWithValue("k", DisplayNames.Key(name));
                    id = (long)(await create.ExecuteScalarAsync(cancel))!;
                }
                await using (var link = new NpgsqlCommand(
                    "INSERT INTO identities (provider, subject, account_id) VALUES (@p, @s, @a)", connection, transaction))
                {
                    link.Parameters.AddWithValue("p", provider);
                    link.Parameters.AddWithValue("s", subject);
                    link.Parameters.AddWithValue("a", id);
                    await link.ExecuteNonQueryAsync(cancel);
                }
                await transaction.CommitAsync(cancel);
                logger.LogInformation("New account {Account} from {Provider}", id, provider);
                return (new Account(id, name), false);
            }
            catch (PostgresException e) when (e.SqlState == UniqueViolation)
            {
                // The name was taken, or the same person signed in twice at
                // once: try again (the second finds the first's account).
            }
        }
        return (null, false);
    }

    public async Task<Account?> GetAsync(long id, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            "SELECT id, display_name FROM accounts WHERE id = @id AND NOT disabled");
        command.Parameters.AddWithValue("id", id);
        await using var reader = await command.ExecuteReaderAsync(cancel);
        return await reader.ReadAsync(cancel) ? new Account(reader.GetInt64(0), reader.GetString(1)) : null;
    }

    public enum RenameResult { Done, Taken }

    public async Task<RenameResult> RenameAsync(long id, string cleanName, CancellationToken cancel)
    {
        try
        {
            await using var command = db.Source.CreateCommand(
                "UPDATE accounts SET display_name = @n, name_key = @k WHERE id = @id");
            command.Parameters.AddWithValue("n", cleanName);
            command.Parameters.AddWithValue("k", DisplayNames.Key(cleanName));
            command.Parameters.AddWithValue("id", id);
            await command.ExecuteNonQueryAsync(cancel);
            return RenameResult.Done;
        }
        catch (PostgresException e) when (e.SqlState == UniqueViolation)
        {
            return RenameResult.Taken;
        }
    }

    // --- One-time codes and tokens ------------------------------------------------

    public async Task<string> CreateSignInCodeAsync(long accountId, string challenge, string redirectUri,
                                                    CancellationToken cancel)
    {
        var code = Tokens.New();
        await using var command = db.Source.CreateCommand(
            "INSERT INTO sign_in_codes (code_hash, account_id, code_challenge, redirect_uri, expires_at) " +
            "VALUES (@h, @a, @c, @r, now() + make_interval(secs => @s))");
        command.Parameters.AddWithValue("h", Tokens.Hash(code));
        command.Parameters.AddWithValue("a", accountId);
        command.Parameters.AddWithValue("c", challenge);
        command.Parameters.AddWithValue("r", redirectUri);
        command.Parameters.AddWithValue("s", (double)options.SignInCodeSeconds);
        await command.ExecuteNonQueryAsync(cancel);
        return code;
    }

    // The game client's last step. A code is used once: a wrong verifier
    // burns it, and a code that comes back after being exchanged revokes the
    // tokens it was exchanged for (someone else has a copy).
    public async Task<TokenPair?> RedeemSignInCodeAsync(string code, string verifier, string redirectUri,
                                                        CancellationToken cancel)
    {
        await using var connection = await db.Source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        long accountId;
        string challenge, expectedRedirect;
        bool expired;
        Guid? family;
        await using (var find = new NpgsqlCommand(
            "SELECT account_id, code_challenge, redirect_uri, expires_at <= now(), used_at IS NOT NULL, family " +
            "FROM sign_in_codes WHERE code_hash = @h FOR UPDATE", connection, transaction))
        {
            find.Parameters.AddWithValue("h", Tokens.Hash(code));
            await using var reader = await find.ExecuteReaderAsync(cancel);
            if (!await reader.ReadAsync(cancel))
                return null;
            accountId = reader.GetInt64(0);
            challenge = reader.GetString(1);
            expectedRedirect = reader.GetString(2);
            expired = reader.GetBoolean(3);
            var used = reader.GetBoolean(4);
            family = reader.IsDBNull(5) ? null : reader.GetGuid(5);
            if (used)
            {
                await reader.DisposeAsync();
                if (family is { } f)
                    await RevokeFamilyAsync(connection, transaction, f, cancel);
                await transaction.CommitAsync(cancel);
                logger.LogWarning("A sign-in code came back after use: revoked its tokens (account {Account})",
                                  accountId);
                return null;
            }
        }
        await using (var burn = new NpgsqlCommand("UPDATE sign_in_codes SET used_at = now() WHERE code_hash = @h",
                                                  connection, transaction))
        {
            burn.Parameters.AddWithValue("h", Tokens.Hash(code));
            await burn.ExecuteNonQueryAsync(cancel);
        }
        if (expired || redirectUri != expectedRedirect || !Tokens.VerifierMatches(verifier, challenge) ||
            !await ActiveAsync(connection, transaction, accountId, cancel))
        {
            await transaction.CommitAsync(cancel);
            return null;
        }
        var newFamily = Guid.NewGuid();
        await using (var mark = new NpgsqlCommand("UPDATE sign_in_codes SET family = @f WHERE code_hash = @h",
                                                  connection, transaction))
        {
            mark.Parameters.AddWithValue("f", newFamily);
            mark.Parameters.AddWithValue("h", Tokens.Hash(code));
            await mark.ExecuteNonQueryAsync(cancel);
        }
        var tokens = await IssueAsync(connection, transaction, accountId, newFamily, cancel);
        await transaction.CommitAsync(cancel);
        return tokens;
    }

    // A refresh token is good once: it's swapped for a new pair in the same
    // family. A used or revoked one coming back revokes the family.
    public async Task<TokenPair?> RefreshAsync(string refreshToken, CancellationToken cancel)
    {
        await using var connection = await db.Source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        long accountId;
        Guid family;
        await using (var find = new NpgsqlCommand(
            "SELECT account_id, family, expires_at <= now(), used_at IS NOT NULL, revoked_at IS NOT NULL " +
            "FROM refresh_tokens WHERE token_hash = @h FOR UPDATE", connection, transaction))
        {
            find.Parameters.AddWithValue("h", Tokens.Hash(refreshToken));
            await using var reader = await find.ExecuteReaderAsync(cancel);
            if (!await reader.ReadAsync(cancel))
                return null;
            accountId = reader.GetInt64(0);
            family = reader.GetGuid(1);
            var expired = reader.GetBoolean(2);
            var used = reader.GetBoolean(3);
            var revoked = reader.GetBoolean(4);
            if (used && !revoked)
            {
                await reader.DisposeAsync();
                await RevokeFamilyAsync(connection, transaction, family, cancel);
                await transaction.CommitAsync(cancel);
                logger.LogWarning("A refresh token was used twice: revoked its family (account {Account})", accountId);
                return null;
            }
            if (expired || revoked)
                return null;
        }
        // A banned account keeps its refresh token (unused) for when the ban
        // ends; the token endpoint answers "banned" (see RefreshAccountAsync).
        if (await BannedAsync(connection, transaction, accountId, cancel))
            return null;
        await using (var burn = new NpgsqlCommand("UPDATE refresh_tokens SET used_at = now() WHERE token_hash = @h",
                                                  connection, transaction))
        {
            burn.Parameters.AddWithValue("h", Tokens.Hash(refreshToken));
            await burn.ExecuteNonQueryAsync(cancel);
        }
        if (!await ActiveAsync(connection, transaction, accountId, cancel))
        {
            await RevokeFamilyAsync(connection, transaction, family, cancel);
            await transaction.CommitAsync(cancel);
            return null;
        }
        // The access tokens from before go: one live access token per session.
        await using (var old = new NpgsqlCommand("DELETE FROM access_tokens WHERE family = @f", connection, transaction))
        {
            old.Parameters.AddWithValue("f", family);
            await old.ExecuteNonQueryAsync(cancel);
        }
        var tokens = await IssueAsync(connection, transaction, accountId, family, cancel);
        await transaction.CommitAsync(cancel);
        return tokens;
    }

    // Signing out: the session's tokens stop working at once. Unknown tokens
    // are ignored (the answer is the same either way).
    public async Task SignOutAsync(string refreshToken, CancellationToken cancel)
    {
        await using var connection = await db.Source.OpenConnectionAsync(cancel);
        await using var transaction = await connection.BeginTransactionAsync(cancel);
        await using (var find = new NpgsqlCommand("SELECT family FROM refresh_tokens WHERE token_hash = @h",
                                                  connection, transaction))
        {
            find.Parameters.AddWithValue("h", Tokens.Hash(refreshToken));
            if (await find.ExecuteScalarAsync(cancel) is Guid family)
                await RevokeFamilyAsync(connection, transaction, family, cancel);
        }
        await transaction.CommitAsync(cancel);
    }

    // The account a refresh token belongs to while the token itself is still
    // good (unused, unrevoked, unexpired), else null: for saying why a
    // refresh was refused.
    public async Task<long?> RefreshAccountAsync(string refreshToken, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            "SELECT account_id FROM refresh_tokens WHERE token_hash = @h AND expires_at > now() AND used_at IS NULL " +
            "AND revoked_at IS NULL");
        command.Parameters.AddWithValue("h", Tokens.Hash(refreshToken));
        return await command.ExecuteScalarAsync(cancel) as long?;
    }

    // The account an access token belongs to, if it's live (and not banned).
    public async Task<Account?> AuthenticateAsync(string accessToken, CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            "SELECT a.id, a.display_name FROM access_tokens t JOIN accounts a ON a.id = t.account_id " +
            "WHERE t.token_hash = @h AND t.expires_at > now() AND NOT a.disabled AND NOT " +
            ModerationStore.BannedSql("a.id"));
        command.Parameters.AddWithValue("h", Tokens.Hash(accessToken));
        await using var reader = await command.ExecuteReaderAsync(cancel);
        return await reader.ReadAsync(cancel) ? new Account(reader.GetInt64(0), reader.GetString(1)) : null;
    }

    // Drops what has expired (run now and then).
    public async Task<int> CleanUpAsync(CancellationToken cancel)
    {
        await using var command = db.Source.CreateCommand(
            "DELETE FROM pending_sign_ins WHERE expires_at < now() - interval '1 hour';" +
            "DELETE FROM sign_in_codes WHERE expires_at < now() - interval '1 day';" +
            "DELETE FROM access_tokens WHERE expires_at < now();" +
            "DELETE FROM refresh_tokens WHERE expires_at < now() - interval '1 day'");
        return await command.ExecuteNonQueryAsync(cancel);
    }

    private async Task<TokenPair> IssueAsync(NpgsqlConnection connection, NpgsqlTransaction transaction,
                                             long accountId, Guid family, CancellationToken cancel)
    {
        var access = Tokens.New();
        var refresh = Tokens.New();
        await using (var insertAccess = new NpgsqlCommand(
            "INSERT INTO access_tokens (token_hash, family, account_id, expires_at) " +
            "VALUES (@h, @f, @a, now() + make_interval(mins => @m))", connection, transaction))
        {
            insertAccess.Parameters.AddWithValue("h", Tokens.Hash(access));
            insertAccess.Parameters.AddWithValue("f", family);
            insertAccess.Parameters.AddWithValue("a", accountId);
            insertAccess.Parameters.AddWithValue("m", options.AccessTokenMinutes);
            await insertAccess.ExecuteNonQueryAsync(cancel);
        }
        await using (var insertRefresh = new NpgsqlCommand(
            "INSERT INTO refresh_tokens (token_hash, family, account_id, expires_at) " +
            "VALUES (@h, @f, @a, now() + make_interval(days => @d))", connection, transaction))
        {
            insertRefresh.Parameters.AddWithValue("h", Tokens.Hash(refresh));
            insertRefresh.Parameters.AddWithValue("f", family);
            insertRefresh.Parameters.AddWithValue("a", accountId);
            insertRefresh.Parameters.AddWithValue("d", options.RefreshTokenDays);
            await insertRefresh.ExecuteNonQueryAsync(cancel);
        }
        return new TokenPair(access, refresh, options.AccessTokenMinutes * 60);
    }

    private static async Task RevokeFamilyAsync(NpgsqlConnection connection, NpgsqlTransaction transaction, Guid family,
                                                CancellationToken cancel)
    {
        await using var command = new NpgsqlCommand(
            "UPDATE refresh_tokens SET revoked_at = now() WHERE family = @f AND revoked_at IS NULL;" +
            "DELETE FROM access_tokens WHERE family = @f", connection, transaction);
        command.Parameters.AddWithValue("f", family);
        await command.ExecuteNonQueryAsync(cancel);
    }

    private static async Task<bool> ActiveAsync(NpgsqlConnection connection, NpgsqlTransaction transaction,
                                                long accountId, CancellationToken cancel)
    {
        await using var command = new NpgsqlCommand(
            "SELECT NOT disabled AND NOT " + ModerationStore.BannedSql("accounts.id") + " FROM accounts WHERE id = @a",
            connection, transaction);
        command.Parameters.AddWithValue("a", accountId);
        return await command.ExecuteScalarAsync(cancel) is true;
    }

    private static async Task<bool> BannedAsync(NpgsqlConnection connection, NpgsqlTransaction transaction,
                                                long accountId, CancellationToken cancel)
    {
        await using var command = new NpgsqlCommand("SELECT " + ModerationStore.BannedSql("@a"), connection,
                                                    transaction);
        command.Parameters.AddWithValue("a", accountId);
        return await command.ExecuteScalarAsync(cancel) is true;
    }
}
