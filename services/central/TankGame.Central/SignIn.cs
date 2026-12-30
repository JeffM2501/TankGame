using Microsoft.AspNetCore.Mvc;

namespace TankGame.Central;

// The sign-in flow (docs/CENTRAL_SERVICES.md, "Signing in"):
//
//   GET  /auth/start?provider=&state=&code_challenge=&code_challenge_method=S256&redirect_uri=
//        The game client opens this in the player's browser. We keep the
//        client's values and send the browser to the provider with our own
//        state (and PKCE, where the provider takes it).
//   GET  /auth/callback/{provider}?code=&state=
//        The provider sends the browser back. We exchange its code, find or
//        make the account, and send the browser to the client's loopback
//        address with a one-time code and the client's state.
//   POST /auth/token  grant_type=authorization_code&code=&code_verifier=&redirect_uri=
//                     grant_type=refresh_token&refresh_token=
//        Tokens for the game client.
//   POST /auth/sign-out  refresh_token=
//   GET  /auth/providers  {"providers": ["github", ...]}
//
// The browser version (Central:WebUrl, docs/WEB.md) uses the same flow, but its
// sign-ins come back to its own page and it never sees its refresh token, which
// lives in a cookie only these two get. Both take requests from that page alone:
//
//   POST /auth/web/token     grant_type=authorization_code&code=&code_verifier=
//                            grant_type=refresh_token
//   POST /auth/web/sign-out
public static class SignIn
{
    public sealed record TokenResponse(string AccessToken, string RefreshToken, int ExpiresIn, string TokenType = "Bearer");
    public sealed record WebTokenResponse(string AccessToken, int ExpiresIn, string TokenType = "Bearer");
    public sealed record ErrorResponse(string Error);
    public sealed record BannedResponse(string Error, string Reason, long Until);

    public const string WebCookie = "tankgame_session";
    private const string WebPath = "/auth/web";

    public static void Map(WebApplication app, bool fakeProvider)
    {
        var auth = app.MapGroup("/auth").RequireRateLimiting("sign-in");

        // Which providers this service offers, for the game's sign-in buttons.
        app.MapGet("/auth/providers", (Dictionary<string, IIdentityProvider> providers) =>
            Results.Json(new { providers = providers.Keys.Order(StringComparer.Ordinal).ToArray() }));

        auth.MapGet("/start", async (HttpContext http, AccountStore store, CentralOptions options,
                                     Dictionary<string, IIdentityProvider> providers, CancellationToken cancel) =>
        {
            var q = http.Request.Query;
            string? provider = q["provider"], state = q["state"], challenge = q["code_challenge"],
                    method = q["code_challenge_method"], redirect = q["redirect_uri"];
            if (provider is null || !providers.TryGetValue(provider, out var idp))
                return Page(400, "Unknown sign-in provider.");
            if (!Tokens.IsState(state) || !Tokens.IsChallenge(challenge) || method != "S256" ||
                !(Tokens.IsLoopbackRedirect(redirect) || IsWebRedirect(redirect, options)))
                return Page(400, "This sign-in link is malformed. Start again from the game.");

            var providerState = Tokens.New();
            string? pkce = idp.UsesPkce ? Tokens.New() : null;
            await store.SavePendingAsync(providerState,
                                         new PendingSignIn(provider, pkce, state!, challenge!, redirect!), cancel);
            var callback = $"{options.PublicUrl}/auth/callback/{provider}";
            return Results.Redirect(idp.AuthorizeUrl(providerState, callback,
                                                     pkce is null ? null : Tokens.Challenge(pkce)));
        });

        auth.MapGet("/callback/{provider}", async (string provider, HttpContext http, AccountStore store,
                                                   ModerationStore moderation, AbuseLimits limits,
                                                   CentralOptions options,
                                                   Dictionary<string, IIdentityProvider> providers,
                                                   ILogger<AccountStore> logger, CancellationToken cancel) =>
        {
            var q = http.Request.Query;
            string? code = q["code"], state = q["state"];
            if (state is null || state.Length > 128)
                return Page(400, "This sign-in has no state. Start again from the game.");
            var pending = await store.TakePendingAsync(state, cancel);
            if (pending is null || pending.Provider != provider || !providers.TryGetValue(provider, out var idp))
                return Page(400, "This sign-in has expired or was already used. Start again from the game.");
            var back = pending.RedirectUri + "?state=" + Uri.EscapeDataString(pending.ClientState);
            if (code is null || code.Length > 2048)
                return Results.Redirect(back + "&error=access_denied"); // the player said no at the provider

            var who = await idp.ExchangeAsync(code, $"{options.PublicUrl}/auth/callback/{provider}",
                                              pending.ProviderPkce, cancel);
            if (who is null)
                return Results.Redirect(back + "&error=provider_refused");
            var address = AbuseLimits.Address(http);
            var (account, signUpRefused) = await store.FindOrCreateAsync(
                provider, who.Subject, who.SuggestedName,
                () => limits.TryTake("sign-up", address, options.SignUpsPerAddressPerDay, TimeSpan.FromDays(1)),
                cancel);
            if (signUpRefused)
            {
                logger.LogWarning("Too many new accounts from one address today: refused another");
                return Results.Redirect(back + "&error=too_many_accounts");
            }
            if (account is null)
                return Results.Redirect(back + "&error=account_unavailable");
            // Banned: the game shows why, and until when (0: until lifted).
            if (await moderation.LiveAsync(account.Id, "ban", cancel) is { } ban)
            {
                logger.LogInformation("Account {Account} is banned: sign-in refused", account.Id);
                return Results.Redirect(back + "&error=banned&until=" + ban.Until + "&reason=" +
                                        Uri.EscapeDataString(ban.Reason));
            }
            var oneTime = await store.CreateSignInCodeAsync(account.Id, pending.CodeChallenge, pending.RedirectUri,
                                                            cancel);
            logger.LogInformation("Account {Account} signed in with {Provider}", account.Id, provider);
            return Results.Redirect(back + "&code=" + Uri.EscapeDataString(oneTime));
        });

        auth.MapPost("/token", async (IFormCollection form, AccountStore store, ModerationStore moderation,
                                      CancellationToken cancel) =>
        {
            string? code = Field(form, "code"), verifier = Field(form, "code_verifier"),
                    redirect = Field(form, "redirect_uri"), refresh = Field(form, "refresh_token");
            TokenPair? tokens = Field(form, "grant_type") switch
            {
                "authorization_code" when code is { Length: > 0 and <= 128 } && verifier is not null &&
                                          Tokens.IsLoopbackRedirect(redirect) => // the web's go to /auth/web/token
                    await store.RedeemSignInCodeAsync(code, verifier, redirect!, cancel),
                "refresh_token" when refresh is { Length: > 0 and <= 128 } =>
                    await store.RefreshAsync(refresh, cancel),
                _ => null,
            };
            if (tokens is not null)
                return Results.Json(new TokenResponse(tokens.AccessToken, tokens.RefreshToken, tokens.ExpiresIn));
            return await BannedAsync(refresh, store, moderation, cancel) ??
                   Results.Json(new ErrorResponse("invalid_grant"), statusCode: 400);
        }).DisableAntiforgery();

        auth.MapPost("/sign-out", async (IFormCollection form, AccountStore store, CancellationToken cancel) =>
        {
            if (Field(form, "refresh_token") is { Length: > 0 and <= 128 } refresh)
                await store.SignOutAsync(refresh, cancel);
            return Results.NoContent();
        }).DisableAntiforgery();

        if (app.Services.GetRequiredService<CentralOptions>().WebUrl.Length > 0)
            MapWeb(auth);

        if (!fakeProvider)
            return;

        // The fake provider's sign-in page (tests and local development).
        app.MapGet("/fake-provider/authorize", (HttpContext http) =>
        {
            var q = http.Request.Query;
            return Results.Content(FakeProvider.Page(q["state"].ToString(), q["redirect_uri"].ToString(),
                                                     q["code_challenge"].ToString()), "text/html");
        });
        app.MapPost("/fake-provider/authorize", (IFormCollection form,
                                                 Dictionary<string, IIdentityProvider> providers) =>
        {
            var fake = (FakeProvider)providers["fake"];
            var login = (Field(form, "login") ?? "").Trim();
            string? redirect = Field(form, "redirect_uri"), state = Field(form, "state");
            if (login.Length is 0 or > 64 || redirect is null || state is null)
                return Results.BadRequest();
            var code = fake.Approve(login, redirect, Field(form, "code_challenge"));
            return Results.Redirect(redirect + "?code=" + Uri.EscapeDataString(code) + "&state=" +
                                    Uri.EscapeDataString(state));
        }).DisableAntiforgery();
    }

    private static bool IsWebRedirect(string? redirect, CentralOptions options) =>
        options.WebRedirect.Length > 0 && redirect == options.WebRedirect;

    private static void MapWeb(RouteGroupBuilder auth)
    {
        // Browsers name the page a POST comes from, and pages can't change it.
        var web = auth.MapGroup("/web").DisableAntiforgery();
        web.AddEndpointFilter(async (context, next) =>
        {
            var http = context.HttpContext;
            var options = http.RequestServices.GetRequiredService<CentralOptions>();
            http.Response.Headers.CacheControl = "no-store";
            return http.Request.Headers.Origin.ToString() == options.WebOrigin
                       ? await next(context)
                       : Results.Json(new ErrorResponse("wrong_origin"), statusCode: 403);
        });

        web.MapPost("/token", async (HttpContext http, IFormCollection form, AccountStore store,
                                     ModerationStore moderation, CentralOptions options, CancellationToken cancel) =>
        {
            string? code = Field(form, "code"), verifier = Field(form, "code_verifier"),
                    grant = Field(form, "grant_type"), refresh = http.Request.Cookies[WebCookie];
            if (refresh is not { Length: > 0 and <= 128 })
                refresh = null;
            TokenPair? tokens = grant switch
            {
                "authorization_code" when code is { Length: > 0 and <= 128 } && verifier is not null =>
                    await store.RedeemSignInCodeAsync(code, verifier, options.WebRedirect, cancel),
                "refresh_token" when refresh is not null => await store.RefreshAsync(refresh, cancel),
                _ => null,
            };
            if (tokens is not null)
            {
                if (grant == "authorization_code" && refresh is not null)
                    await store.SignOutAsync(refresh, cancel); // the session this one replaces
                http.Response.Cookies.Append(WebCookie, tokens.RefreshToken,
                                             WebCookieOptions(options, TimeSpan.FromDays(options.RefreshTokenDays)));
                return Results.Json(new WebTokenResponse(tokens.AccessToken, tokens.ExpiresIn));
            }
            if (grant == "refresh_token")
            {
                // A banned account keeps its token for when the ban ends.
                if (await BannedAsync(refresh, store, moderation, cancel) is { } banned)
                    return banned;
                if (refresh is not null)
                    http.Response.Cookies.Delete(WebCookie, WebCookieOptions(options, null));
            }
            return Results.Json(new ErrorResponse("invalid_grant"), statusCode: 400);
        });

        web.MapPost("/sign-out", async (HttpContext http, AccountStore store, CentralOptions options,
                                        CancellationToken cancel) =>
        {
            if (http.Request.Cookies[WebCookie] is { Length: > 0 and <= 128 } refresh)
                await store.SignOutAsync(refresh, cancel);
            http.Response.Cookies.Delete(WebCookie, WebCookieOptions(options, null));
            return Results.NoContent();
        });
    }

    private static CookieOptions WebCookieOptions(CentralOptions options, TimeSpan? age) => new()
    {
        HttpOnly = true,
        SameSite = SameSiteMode.Strict,
        Secure = options.WebUrl.StartsWith("https:", StringComparison.Ordinal),
        Path = WebPath,
        MaxAge = age,
        IsEssential = true,
    };

    // The answer to a good refresh token refused because its account is banned,
    // with the reason and the end (0: until lifted); null if that isn't why.
    private static async Task<IResult?> BannedAsync(string? refresh, AccountStore store, ModerationStore moderation,
                                                    CancellationToken cancel) =>
        refresh is { Length: > 0 and <= 128 } && await store.RefreshAccountAsync(refresh, cancel) is { } id &&
                await moderation.LiveAsync(id, "ban", cancel) is { } ban
            ? Results.Json(new BannedResponse("banned", ban.Reason, ban.Until), statusCode: 403)
            : null;

    // A form field given exactly once (a repeated field is treated as missing).
    private static string? Field(IFormCollection form, string name) =>
        form.TryGetValue(name, out var values) && values.Count == 1 ? values[0] : null;

    // A plain page for the browser when something is wrong.
    private static IResult Page(int status, string message) =>
        Results.Content("<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>TankGame sign-in</title></head>" +
                        "<body><h1>Sign-in failed</h1><p>" + System.Net.WebUtility.HtmlEncode(message) +
                        "</p></body></html>", "text/html", statusCode: status);
}

public static class AccountApi
{
    public sealed record MeResponse(long Id, string DisplayName);
    public sealed record RenameRequest(string? DisplayName);

    public static void Map(WebApplication app)
    {
        var me = app.MapGroup("/me").AddEndpointFilter(async (context, next) =>
        {
            var store = context.HttpContext.RequestServices.GetRequiredService<AccountStore>();
            var account = await BearerAsync(context.HttpContext, store, context.HttpContext.RequestAborted);
            if (account is null)
                return Unauthorized();
            context.HttpContext.Items[typeof(Account)] = account;
            return await next(context);
        });

        me.MapGet("", (HttpContext http) =>
        {
            var account = (Account)http.Items[typeof(Account)]!;
            return Results.Json(new MeResponse(account.Id, account.DisplayName));
        });

        me.MapPut("/name", async (HttpContext http, RenameRequest request, AccountStore store, DisplayNames names,
                                  CancellationToken cancel) =>
        {
            var account = (Account)http.Items[typeof(Account)]!;
            var clean = names.Clean(request.DisplayName, out var why);
            if (clean is null)
                return Results.Json(new SignIn.ErrorResponse(why), statusCode: 400);
            if (await store.RenameAsync(account.Id, clean, cancel) == AccountStore.RenameResult.Taken)
                return Results.Json(new SignIn.ErrorResponse("That name, or one too like it, is taken."),
                                    statusCode: 409);
            return Results.Json(new MeResponse(account.Id, clean));
        });
    }

    // The account an "Authorization: Bearer" access token belongs to, or null.
    public static async Task<Account?> BearerAsync(HttpContext http, AccountStore store, CancellationToken cancel)
    {
        return BearerToken(http) is { } token ? await store.AuthenticateAsync(token, cancel) : null;
    }

    public static string? BearerToken(HttpContext http)
    {
        var header = http.Request.Headers.Authorization.ToString();
        const string bearer = "Bearer ";
        return header.StartsWith(bearer, StringComparison.Ordinal) && header.Length <= bearer.Length + 128
                   ? header[bearer.Length..]
                   : null;
    }

    public static IResult Unauthorized() =>
        Results.Json(new SignIn.ErrorResponse("invalid_token"), statusCode: 401);
}
