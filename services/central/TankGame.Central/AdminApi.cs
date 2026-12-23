using System.Collections.Concurrent;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Fido2NetLib;
using Fido2NetLib.Objects;

namespace TankGame.Central;

// The admin page (Phase 9 milestone 7): reports, mutes and bans, servers and
// the audit log, for admins signed in with a passkey. It answers only on the
// admin port (bound to loopback or a VPN, reached through an SSH tunnel) and
// only when Central:AdminOrigin is set; anywhere else /admin is a 404.
//
//   GET  /admin, /admin/admin.js, /admin/admin.css     the page
//   POST /admin/api/enrol/begin  {code}                 passkey options for a new passkey
//   POST /admin/api/enrol/finish {ceremony, code, credential}
//   POST /admin/api/sign-in/begin                       passkey options for signing in
//   POST /admin/api/sign-in/finish {ceremony, credential}
//   POST /admin/api/sign-out
//   GET  /admin/api/me
//   GET  /admin/api/reports?status=open|closed           POST /admin/api/reports/{id} {status, note}
//   GET  /admin/api/accounts?q=ID|NAME                   an account, its sanctions and reports
//   POST /admin/api/sanctions {account_id, kind, reason, minutes, report_id}
//   POST /admin/api/sanctions/{id}/lift
//   GET  /admin/api/servers?status=                      POST /admin/api/servers/{id} {action}
//   GET  /admin/api/audit?before=ID
//
// Sessions are a cookie (HttpOnly, SameSite=Strict, Secure on https) that
// lasts AdminSessionHours and ends after AdminIdleMinutes unused. Every POST
// must come from the page itself (its Origin header). Everything admins do
// goes in the audit log.
public static class AdminApi
{
    public const string Cookie = "tg_admin";
    private static readonly TimeSpan CeremonyLife = TimeSpan.FromMinutes(5);

    private sealed record Ceremony(string OptionsJson, long? AdminId, DateTimeOffset Expires);
    private static readonly ConcurrentDictionary<string, Ceremony> Ceremonies = new();

    public sealed record CodeRequest(string? Code);
    public sealed record StatusRequest(string? Status, string? Note);
    public sealed record SanctionRequest(long AccountId, string? Kind, string? Reason, double? Minutes, long? ReportId);
    public sealed record ServerAction(string? Action);

    // Whether a request may reach the admin page: on the admin port, not
    // through the public proxy, and with the page switched on.
    public static bool Allowed(int localPort, bool forwarded, CentralOptions options) =>
        options.AdminOrigin.Length > 0 && localPort == options.AdminPort && !forwarded;

    public static Fido2 Fido(CentralOptions options)
    {
        var origin = new Uri(options.AdminOrigin);
        return new Fido2(new Fido2Configuration
        {
            RPID = origin.Host,
            RPName = "TankGame admin",
            Origins = new HashSet<string> { options.AdminOrigin.TrimEnd('/') },
            TimestampDriftTolerance = 300000,
        }, null!);
    }

    private static IResult Error(string error, int status) =>
        Results.Json(new SignIn.ErrorResponse(error), statusCode: status);

    public static void Map(WebApplication app, CentralOptions options)
    {
        var admin = app.MapGroup("/admin");
        admin.AddEndpointFilter(async (context, next) =>
        {
            var http = context.HttpContext;
            // (UseForwardedHeaders moves a trusted proxy's X-Forwarded-For to X-Original-For.)
            var forwarded = http.Request.Headers.ContainsKey("X-Forwarded-For") ||
                            http.Request.Headers.ContainsKey("X-Original-For");
            if (!Allowed(http.Connection.LocalPort, forwarded, options))
                return Results.NotFound();
            http.Response.Headers.CacheControl = "no-store";
            http.Response.Headers["X-Content-Type-Options"] = "nosniff";
            http.Response.Headers["Referrer-Policy"] = "no-referrer";
            http.Response.Headers["X-Frame-Options"] = "DENY";
            http.Response.Headers.ContentSecurityPolicy =
                "default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self'; " +
                "frame-ancestors 'none'; base-uri 'none'; form-action 'none'";
            // No cross-site requests: posts come from the page itself.
            if (HttpMethods.IsPost(http.Request.Method) &&
                http.Request.Headers.Origin.ToString() != options.AdminOrigin.TrimEnd('/'))
                return Error("bad_origin", 403);
            return await next(context);
        });

        admin.MapGet("", () => Asset("admin.html", "text/html; charset=utf-8"));
        admin.MapGet("/admin.js", () => Asset("admin.js", "text/javascript; charset=utf-8"));
        admin.MapGet("/admin.css", () => Asset("admin.css", "text/css; charset=utf-8"));

        var fido = options.AdminOrigin.Length > 0 ? Fido(options) : null;
        var api = admin.MapGroup("/api");

        // --- Passkeys and signing in ------------------------------------------------------------------

        api.MapPost("/enrol/begin", async (CodeRequest request, AdminStore admins, CancellationToken cancel) =>
        {
            if (request.Code is not { Length: > 0 and <= 128 } code ||
                await admins.PeekEnrolmentAsync(code, cancel) is not { } who)
                return Error("bad_code", 404);
            var exclude = (await admins.CredentialIdsAsync(who.Id, cancel))
                .Select(id => new PublicKeyCredentialDescriptor(id)).ToList();
            var created = fido!.RequestNewCredential(new RequestNewCredentialParams
            {
                User = new Fido2User { Id = UserHandle(who.Id), Name = who.Name, DisplayName = who.Name },
                ExcludeCredentials = exclude,
                AuthenticatorSelection = new AuthenticatorSelection
                {
                    ResidentKey = ResidentKeyRequirement.Required,
                    UserVerification = UserVerificationRequirement.Required,
                },
                AttestationPreference = AttestationConveyancePreference.None,
            });
            return Begin(created.ToJson(), who.Id);
        });

        api.MapPost("/enrol/finish", async (HttpContext http, AdminStore admins, ILogger<AdminStore> logger,
                                            CancellationToken cancel) =>
        {
            var body = await ReadAsync(http, cancel);
            var code = Str(body, "code");
            if (body is null || code is not { Length: > 0 and <= 128 } || TakeCeremony(Str(body, "ceremony")) is not
                { AdminId: { } adminId } ceremony)
                return Error("expired", 400);
            RegisteredPublicKeyCredential credential;
            try
            {
                var response = body.Value.GetProperty("credential").Deserialize<AuthenticatorAttestationRawResponse>()!;
                credential = await fido!.MakeNewCredentialAsync(new MakeNewCredentialParams
                {
                    AttestationResponse = response,
                    OriginalOptions = CredentialCreateOptions.FromJson(ceremony.OptionsJson),
                    IsCredentialIdUniqueToUserCallback = async (p, c) =>
                        await admins.CredentialAsync(p.CredentialId, c) is null,
                }, cancel);
            }
            catch (Exception e) when (e is Fido2VerificationException or JsonException or KeyNotFoundException
                                          or InvalidOperationException or ArgumentException)
            {
                logger.LogWarning("A passkey registration failed: {Why}", e.Message);
                return Error("passkey_refused", 400);
            }
            if (!await admins.AddCredentialAsync(code, adminId, credential.Id, credential.PublicKey,
                                                 credential.SignCount, cancel))
                return Error("bad_code", 404);
            logger.LogInformation("Admin {Admin} added a passkey", adminId);
            await StartSessionAsync(http, admins, adminId, options, cancel);
            return Results.Ok(new { result = "added" });
        });

        api.MapPost("/sign-in/begin", () =>
        {
            var assertion = fido!.GetAssertionOptions(new GetAssertionOptionsParams
            {
                AllowedCredentials = [], // passkeys on the device say who it is
                UserVerification = UserVerificationRequirement.Required,
            });
            return Begin(assertion.ToJson(), null);
        });

        api.MapPost("/sign-in/finish", async (HttpContext http, AdminStore admins, Database db,
                                              ILogger<AdminStore> logger, CancellationToken cancel) =>
        {
            var body = await ReadAsync(http, cancel);
            if (body is null || TakeCeremony(Str(body, "ceremony")) is not { } ceremony)
                return Error("expired", 400);
            AdminCredential? stored = null;
            try
            {
                var response = body.Value.GetProperty("credential").Deserialize<AuthenticatorAssertionRawResponse>()!;
                stored = await admins.CredentialAsync(response.RawId, cancel);
                if (stored is null || stored.Disabled)
                    throw new Fido2VerificationException("unknown or disabled passkey");
                var result = await fido!.MakeAssertionAsync(new MakeAssertionParams
                {
                    AssertionResponse = response,
                    OriginalOptions = AssertionOptions.FromJson(ceremony.OptionsJson),
                    StoredPublicKey = stored.PublicKey,
                    StoredSignatureCounter = stored.SignCount,
                    IsUserHandleOwnerOfCredentialIdCallback = (p, _) =>
                        Task.FromResult(p.UserHandle.AsSpan().SequenceEqual(UserHandle(stored.AdminId))),
                }, cancel);
                await admins.UsedAsync(stored.Id, result.SignCount, cancel);
            }
            catch (Exception e) when (e is Fido2VerificationException or JsonException or KeyNotFoundException
                                          or InvalidOperationException or ArgumentException)
            {
                logger.LogWarning("An admin sign-in was refused: {Why}", e.Message);
                await AuditLog.WriteAsync(db.Source, stored?.AdminId, "system", "sign_in_refused",
                                          stored is null ? null : $"admin:{stored.AdminName}", new { why = e.Message },
                                          cancel);
                return Error("passkey_refused", 401);
            }
            await StartSessionAsync(http, admins, stored.AdminId, options, cancel);
            await AuditLog.WriteAsync(db.Source, stored.AdminId, $"admin:{stored.AdminName}", "sign_in", null, null,
                                      cancel);
            logger.LogInformation("Admin {Admin} signed in", stored.AdminName);
            return Results.Ok(new { name = stored.AdminName });
        });

        // --- Signed in ------------------------------------------------------------------------------------

        var signedIn = api.MapGroup("");
        signedIn.AddEndpointFilter(async (context, next) =>
        {
            var http = context.HttpContext;
            var token = http.Request.Cookies[Cookie];
            var admins = http.RequestServices.GetRequiredService<AdminStore>();
            if (token is not { Length: > 0 and <= 128 } ||
                await admins.SessionAsync(token, http.RequestAborted) is not { } who)
                return Error("signed_out", 401);
            http.Items[typeof(Admin)] = who;
            return await next(context);
        });
        static Admin Me(HttpContext http) => (Admin)http.Items[typeof(Admin)]!;

        signedIn.MapPost("/sign-out", async (HttpContext http, AdminStore admins, Database db,
                                             CancellationToken cancel) =>
        {
            if (http.Request.Cookies[Cookie] is { Length: > 0 and <= 128 } token)
                await admins.EndSessionAsync(token, cancel);
            http.Response.Cookies.Delete(Cookie, CookieOptions(options));
            await AuditLog.WriteAsync(db.Source, Me(http).Id, AdminStore.Actor(Me(http)), "sign_out", null, null, cancel);
            return Results.Ok(new { result = "signed_out" });
        });

        signedIn.MapGet("/me", (HttpContext http) => Results.Ok(new { name = Me(http).Name }));

        signedIn.MapGet("/reports", async (string? status, ModerationStore moderation, CancellationToken cancel) =>
            Results.Ok(new { reports = await moderation.ReportsAsync(status == "closed" ? "closed" : "open", null, 100,
                                                                     cancel) }));

        signedIn.MapPost("/reports/{id:long}", async (long id, StatusRequest request, HttpContext http,
                                                      ModerationStore moderation, CancellationToken cancel) =>
            await moderation.SetReportStatusAsync(id, request.Status ?? "", request.Note, Me(http).Id,
                                                  AdminStore.Actor(Me(http)), cancel)
                ? Results.Ok(new { report = await moderation.GetReportAsync(id, cancel) })
                : Error("no_such_report", 404));

        signedIn.MapGet("/accounts", async (string? q, Database db, ModerationStore moderation,
                                            CancellationToken cancel) =>
        {
            if (string.IsNullOrWhiteSpace(q) || q.Length > 64)
                return Error("no_such_account", 404);
            await using var command = db.Source.CreateCommand(
                "SELECT id, display_name, created_at, disabled FROM accounts WHERE id = $1 OR name_key = $2 LIMIT 1");
            command.Parameters.AddWithValue(long.TryParse(q.Trim(), out var n) ? n : 0L);
            command.Parameters.AddWithValue(DisplayNames.Key(q.Trim()));
            long id;
            object account;
            await using (var reader = await command.ExecuteReaderAsync(cancel))
            {
                if (!await reader.ReadAsync(cancel))
                    return Error("no_such_account", 404);
                id = reader.GetInt64(0);
                account = new
                {
                    id, name = reader.GetString(1), created_at = reader.GetFieldValue<DateTimeOffset>(2),
                    disabled = reader.GetBoolean(3),
                };
            }
            return Results.Ok(new
            {
                account,
                sanctions = await moderation.HistoryAsync(id, cancel),
                reports = await moderation.ReportsAsync(null, id, 100, cancel),
            });
        });

        signedIn.MapPost("/sanctions", async (SanctionRequest request, HttpContext http, ModerationStore moderation,
                                              SocialHub hub, CancellationToken cancel) =>
        {
            if (request.Kind is not ("mute" or "ban"))
                return Error("bad_kind", 400);
            if (request.Minutes is { } m && (m <= 0 || m > 60 * 24 * 3650))
                return Error("bad_length", 400);
            var length = request.Minutes is { } minutes ? TimeSpan.FromMinutes(minutes) : (TimeSpan?)null;
            var sanction = await moderation.ImposeAsync(request.AccountId, request.Kind, request.Reason ?? "", length,
                                                        Me(http).Id, AdminStore.Actor(Me(http)), request.ReportId,
                                                        cancel);
            if (sanction is null)
                return Error("refused", 400); // no such account, or no reason
            if (sanction.Kind == "ban")
                await hub.DisconnectAsync(sanction.AccountId, "banned");
            return Results.Ok(new { sanction });
        });

        signedIn.MapPost("/sanctions/{id:long}/lift", async (long id, HttpContext http, ModerationStore moderation,
                                                             CancellationToken cancel) =>
            await moderation.LiftAsync(id, Me(http).Id, AdminStore.Actor(Me(http)), cancel) is { } sanction
                ? Results.Ok(new { sanction })
                : Error("not_in_force", 404));

        signedIn.MapGet("/servers", async (string? status, ServerStore store, CancellationToken cancel) =>
        {
            var rows = await store.ListAsync(string.IsNullOrEmpty(status) ? null : status, cancel);
            return Results.Ok(new
            {
                servers = rows.Select(s => new
                {
                    s.Id, s.Name, s.Status, s.Official, s.Host, s.Port, verified_address = s.VerifiedAddress?.ToString(),
                    owner = s.OwnerAccountId, applied = s.CreatedAt, heard = s.HeartbeatAt,
                }),
            });
        });

        signedIn.MapPost("/servers/{id:long}", async (long id, ServerAction request, HttpContext http,
                                                      ServerStore store, Database db, ILogger<AdminStore> logger,
                                                      CancellationToken cancel) =>
        {
            var who = Me(http);
            bool done;
            List<string> seasons = [];
            switch (request.Action)
            {
            case "approve" or "refuse" or "revoke":
                var status = request.Action switch
                {
                    "approve" => ServerStore.Status.Approved,
                    "refuse" => ServerStore.Status.Refused,
                    _ => ServerStore.Status.Revoked,
                };
                done = await store.DecideAsync(id, status, cancel);
                if (done && status is ServerStore.Status.Approved or ServerStore.Status.Revoked)
                    seasons = await ResultStore.RecalculateServerAsync(db.Source, logger, id, cancel);
                break;
            case "official" or "unofficial":
                done = await store.SetOfficialAsync(id, request.Action == "official", cancel);
                break;
            default:
                return Error("bad_action", 400);
            }
            if (!done)
                return Error("refused", 409);
            await AuditLog.WriteAsync(db.Source, who.Id, AdminStore.Actor(who), "server_" + request.Action,
                                      $"server:{id}", seasons.Count == 0 ? null : new { recalculated = seasons }, cancel);
            return Results.Ok(new { result = request.Action, recalculated = seasons });
        });

        signedIn.MapGet("/audit", async (long? before, Database db, CancellationToken cancel) =>
            Results.Ok(new { entries = await AuditLog.ReadAsync(db.Source, before ?? 0, 100, cancel) }));
    }

    // The user handle a passkey keeps for an admin: its id, 8 bytes.
    public static byte[] UserHandle(long adminId) => BitConverter.GetBytes(adminId);

    private static IResult Begin(string optionsJson, long? adminId)
    {
        var now = DateTimeOffset.UtcNow;
        foreach (var (key, old) in Ceremonies)
            if (old.Expires < now)
                Ceremonies.TryRemove(key, out _);
        var id = Tokens.New();
        Ceremonies[id] = new Ceremony(optionsJson, adminId, now + CeremonyLife);
        return Results.Text($"{{\"ceremony\":\"{id}\",\"options\":{optionsJson}}}", "application/json");
    }

    private static Ceremony? TakeCeremony(string? id) =>
        id is { Length: > 0 and <= 64 } && Ceremonies.TryRemove(id, out var c) && c.Expires > DateTimeOffset.UtcNow
            ? c
            : null;

    private static async Task<JsonElement?> ReadAsync(HttpContext http, CancellationToken cancel)
    {
        if (http.Request.ContentLength is > 64 * 1024)
            return null;
        try
        {
            using var doc = await JsonDocument.ParseAsync(http.Request.Body, cancellationToken: cancel);
            return doc.RootElement.ValueKind == JsonValueKind.Object ? doc.RootElement.Clone() : null;
        }
        catch (JsonException)
        {
            return null;
        }
    }

    private static string? Str(JsonElement? body, string key) =>
        body is { } b && b.TryGetProperty(key, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() : null;

    private static CookieOptions CookieOptions(CentralOptions options) => new()
    {
        HttpOnly = true,
        SameSite = SameSiteMode.Strict,
        Secure = options.AdminOrigin.StartsWith("https:", StringComparison.Ordinal),
        Path = "/admin",
    };

    private static async Task StartSessionAsync(HttpContext http, AdminStore admins, long adminId,
                                                CentralOptions options, CancellationToken cancel)
    {
        var token = await admins.StartSessionAsync(adminId, cancel);
        var cookie = CookieOptions(options);
        cookie.MaxAge = TimeSpan.FromHours(options.AdminSessionHours);
        http.Response.Cookies.Append(Cookie, token, cookie);
    }

    private static IResult Asset(string name, string contentType)
    {
        var assembly = Assembly.GetExecutingAssembly();
        var resource = assembly.GetManifestResourceNames().First(r => r.EndsWith(".AdminPage." + name, StringComparison.Ordinal));
        using var stream = assembly.GetManifestResourceStream(resource)!;
        using var reader = new StreamReader(stream, Encoding.UTF8);
        return Results.Text(reader.ReadToEnd(), contentType);
    }
}
