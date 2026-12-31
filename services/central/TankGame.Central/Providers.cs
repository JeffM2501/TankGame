using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;

namespace TankGame.Central;

// Who the provider says the person is: its stable id for them, and a name
// to suggest for a new account.
public sealed record ProviderAccount(string Subject, string SuggestedName);

public interface IIdentityProvider
{
    string Name { get; }
    // Whether this provider wants a PKCE verifier of ours (sent as a challenge).
    bool UsesPkce { get; }
    string AuthorizeUrl(string state, string redirectUri, string? pkceChallenge);
    // Null if the code is refused.
    Task<ProviderAccount?> ExchangeAsync(string code, string redirectUri, string? pkceVerifier, CancellationToken cancel);
}

public sealed class GitHubProvider(ProviderOptions options, HttpClient http, ILogger<GitHubProvider> logger)
    : IIdentityProvider
{
    public string Name => "github";
    public bool UsesPkce => false;

    public string AuthorizeUrl(string state, string redirectUri, string? pkceChallenge) =>
        "https://github.com/login/oauth/authorize?client_id=" + Uri.EscapeDataString(options.ClientId) +
        "&redirect_uri=" + Uri.EscapeDataString(redirectUri) + "&state=" + Uri.EscapeDataString(state) +
        "&allow_signup=true&scope=";

    public async Task<ProviderAccount?> ExchangeAsync(string code, string redirectUri, string? pkceVerifier,
                                                      CancellationToken cancel)
    {
        using var tokenRequest = new HttpRequestMessage(HttpMethod.Post, "https://github.com/login/oauth/access_token")
        {
            Content = new FormUrlEncodedContent(new Dictionary<string, string>
            {
                ["client_id"] = options.ClientId,
                ["client_secret"] = options.Secret(),
                ["code"] = code,
                ["redirect_uri"] = redirectUri,
            }),
        };
        tokenRequest.Headers.Accept.Add(new MediaTypeWithQualityHeaderValue("application/json"));
        using var tokenResponse = await http.SendAsync(tokenRequest, cancel);
        using var tokenJson = JsonDocument.Parse(await tokenResponse.Content.ReadAsStringAsync(cancel));
        if (!tokenJson.RootElement.TryGetProperty("access_token", out var accessToken))
        {
            logger.LogWarning("GitHub refused a sign-in code: {Error}",
                              tokenJson.RootElement.TryGetProperty("error", out var e) ? e.GetString() : "?");
            return null;
        }

        using var userRequest = new HttpRequestMessage(HttpMethod.Get, "https://api.github.com/user");
        userRequest.Headers.Authorization = new AuthenticationHeaderValue("Bearer", accessToken.GetString());
        userRequest.Headers.UserAgent.ParseAdd("TankGame-Central");
        userRequest.Headers.Accept.ParseAdd("application/vnd.github+json");
        using var userResponse = await http.SendAsync(userRequest, cancel);
        if (!userResponse.IsSuccessStatusCode)
            return null;
        using var user = JsonDocument.Parse(await userResponse.Content.ReadAsStringAsync(cancel));
        var id = user.RootElement.GetProperty("id").GetInt64();
        var login = user.RootElement.TryGetProperty("login", out var l) ? l.GetString() ?? "" : "";
        return new ProviderAccount(id.ToString(System.Globalization.CultureInfo.InvariantCulture), login);
    }
}

public sealed class GoogleProvider(ProviderOptions options, HttpClient http, ILogger<GoogleProvider> logger)
    : IIdentityProvider
{
    public string Name => "google";
    public bool UsesPkce => true;

    public string AuthorizeUrl(string state, string redirectUri, string? pkceChallenge) =>
        "https://accounts.google.com/o/oauth2/v2/auth?client_id=" + Uri.EscapeDataString(options.ClientId) +
        "&redirect_uri=" + Uri.EscapeDataString(redirectUri) + "&response_type=code&scope=openid%20profile" +
        "&state=" + Uri.EscapeDataString(state) + "&code_challenge=" + Uri.EscapeDataString(pkceChallenge ?? "") +
        "&code_challenge_method=S256&prompt=select_account";

    public async Task<ProviderAccount?> ExchangeAsync(string code, string redirectUri, string? pkceVerifier,
                                                      CancellationToken cancel)
    {
        using var response = await http.PostAsync("https://oauth2.googleapis.com/token", new FormUrlEncodedContent(
            new Dictionary<string, string>
            {
                ["client_id"] = options.ClientId,
                ["client_secret"] = options.Secret(),
                ["code"] = code,
                ["code_verifier"] = pkceVerifier ?? "",
                ["grant_type"] = "authorization_code",
                ["redirect_uri"] = redirectUri,
            }), cancel);
        using var json = JsonDocument.Parse(await response.Content.ReadAsStringAsync(cancel));
        if (!response.IsSuccessStatusCode || !json.RootElement.TryGetProperty("id_token", out var idToken))
        {
            logger.LogWarning("Google refused a sign-in code: {Error}",
                              json.RootElement.TryGetProperty("error", out var e) ? e.GetString() : "?");
            return null;
        }
        // The ID token came straight from Google's token endpoint over TLS,
        // so its claims are taken as Google's (OpenID Connect Core 3.1.3.7);
        // the audience, issuer and expiry are still checked.
        var parts = (idToken.GetString() ?? "").Split('.');
        if (parts.Length != 3)
            return null;
        using var claims = JsonDocument.Parse(FromBase64Url(parts[1]));
        var root = claims.RootElement;
        var aud = root.TryGetProperty("aud", out var a) ? a.GetString() : null;
        var iss = root.TryGetProperty("iss", out var i) ? i.GetString() : null;
        var exp = root.TryGetProperty("exp", out var x) ? x.GetInt64() : 0;
        if (aud != options.ClientId || (iss != "https://accounts.google.com" && iss != "accounts.google.com") ||
            DateTimeOffset.FromUnixTimeSeconds(exp) < DateTimeOffset.UtcNow)
        {
            logger.LogWarning("Google ID token failed its checks (aud {Aud}, iss {Iss})", aud, iss);
            return null;
        }
        var sub = root.GetProperty("sub").GetString() ?? "";
        var name = root.TryGetProperty("given_name", out var n) ? n.GetString() ?? "" : "";
        return sub.Length == 0 ? null : new ProviderAccount(sub, name);
    }

    private static byte[] FromBase64Url(string s)
    {
        s = s.Replace('-', '+').Replace('_', '/');
        return Convert.FromBase64String(s.PadRight(s.Length + (4 - s.Length % 4) % 4, '='));
    }
}

public sealed class DiscordProvider(ProviderOptions options, HttpClient http, ILogger<DiscordProvider> logger)
    : IIdentityProvider
{
    // Discord's API asks for a user agent of this form, and may block others.
    private const string UserAgent = "DiscordBot (https://tanks.realmsofslop.com, 1.0)";

    public string Name => "discord";
    public bool UsesPkce => true;

    // "identify" is the id and names only: no email address, no servers.
    public string AuthorizeUrl(string state, string redirectUri, string? pkceChallenge) =>
        "https://discord.com/oauth2/authorize?client_id=" + Uri.EscapeDataString(options.ClientId) +
        "&redirect_uri=" + Uri.EscapeDataString(redirectUri) + "&response_type=code&scope=identify" +
        "&state=" + Uri.EscapeDataString(state) + "&code_challenge=" + Uri.EscapeDataString(pkceChallenge ?? "") +
        "&code_challenge_method=S256";

    public async Task<ProviderAccount?> ExchangeAsync(string code, string redirectUri, string? pkceVerifier,
                                                      CancellationToken cancel)
    {
        using var tokenRequest = new HttpRequestMessage(HttpMethod.Post, "https://discord.com/api/oauth2/token")
        {
            Content = new FormUrlEncodedContent(new Dictionary<string, string>
            {
                ["client_id"] = options.ClientId,
                ["client_secret"] = options.Secret(),
                ["code"] = code,
                ["code_verifier"] = pkceVerifier ?? "",
                ["grant_type"] = "authorization_code",
                ["redirect_uri"] = redirectUri,
            }),
        };
        tokenRequest.Headers.UserAgent.ParseAdd(UserAgent);
        using var token = await SendAsync(tokenRequest, "a sign-in code", cancel);
        if (token is null || !token.RootElement.TryGetProperty("access_token", out var accessToken))
            return null;

        using var userRequest = new HttpRequestMessage(HttpMethod.Get, "https://discord.com/api/v10/users/@me");
        userRequest.Headers.Authorization = new AuthenticationHeaderValue("Bearer", accessToken.GetString());
        userRequest.Headers.UserAgent.ParseAdd(UserAgent);
        using var user = await SendAsync(userRequest, "to say who signed in", cancel);
        if (user is null)
            return null;
        // The username: unlike the display name, it's plain letters, digits, '_' and '.'.
        var id = user.RootElement.TryGetProperty("id", out var i) ? i.GetString() ?? "" : "";
        var name = user.RootElement.TryGetProperty("username", out var n) ? n.GetString() ?? "" : "";
        return id.Length == 0 ? null : new ProviderAccount(id, name);
    }

    // The JSON object answered, or null (logged) for a refusal. Some refusals
    // are web pages from the proxy in front of Discord, not JSON.
    private async Task<JsonDocument?> SendAsync(HttpRequestMessage request, string what, CancellationToken cancel)
    {
        using var response = await http.SendAsync(request, cancel);
        JsonDocument? json = null;
        try
        {
            json = JsonDocument.Parse(await response.Content.ReadAsStringAsync(cancel));
        }
        catch (JsonException)
        {
        }
        var isObject = json?.RootElement.ValueKind == JsonValueKind.Object;
        if (response.IsSuccessStatusCode && isObject)
            return json;
        logger.LogWarning("Discord refused {What}: {Status} {Error}", what, (int)response.StatusCode,
                          isObject && json!.RootElement.TryGetProperty("error", out var e) ? e.ToString() : "?");
        json?.Dispose();
        return null;
    }
}

// For tests and local development only: its "sign-in page" is a form on this
// service that takes any login name. Codes are one-use and short-lived.
public sealed class FakeProvider : IIdentityProvider
{
    private readonly Dictionary<string, (string Login, string RedirectUri, string? Challenge, DateTimeOffset Expires)>
        _codes = [];
    private readonly Lock _lock = new();

    public string Name => "fake";
    public bool UsesPkce => true;
    public string PublicUrl { get; set; } = "";

    public string AuthorizeUrl(string state, string redirectUri, string? pkceChallenge) =>
        PublicUrl + "/fake-provider/authorize?state=" + Uri.EscapeDataString(state) + "&redirect_uri=" +
        Uri.EscapeDataString(redirectUri) + "&code_challenge=" + Uri.EscapeDataString(pkceChallenge ?? "");

    // The fake provider's own sign-in: the person types a login name.
    public string Approve(string login, string redirectUri, string? challenge)
    {
        var code = Tokens.New();
        lock (_lock)
            _codes[code] = (login, redirectUri, challenge, DateTimeOffset.UtcNow.AddMinutes(1));
        return code;
    }

    public Task<ProviderAccount?> ExchangeAsync(string code, string redirectUri, string? pkceVerifier,
                                                CancellationToken cancel)
    {
        lock (_lock)
        {
            if (!_codes.Remove(code, out var entry) || entry.Expires < DateTimeOffset.UtcNow ||
                entry.RedirectUri != redirectUri || pkceVerifier is null || entry.Challenge is null ||
                !Tokens.VerifierMatches(pkceVerifier, entry.Challenge))
                return Task.FromResult<ProviderAccount?>(null);
            return Task.FromResult<ProviderAccount?>(new ProviderAccount("fake:" + entry.Login, entry.Login));
        }
    }

    public static string Page(string state, string redirectUri, string challenge)
    {
        static string Attr(string s) => System.Net.WebUtility.HtmlEncode(s);
        var html = new StringBuilder();
        html.Append("<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Fake sign-in</title></head><body>");
        html.Append("<h1>Fake identity provider</h1><p>For tests and local development only.</p>");
        html.Append("<form method=\"post\" action=\"/fake-provider/authorize\">");
        html.Append($"<input type=\"hidden\" name=\"state\" value=\"{Attr(state)}\">");
        html.Append($"<input type=\"hidden\" name=\"redirect_uri\" value=\"{Attr(redirectUri)}\">");
        html.Append($"<input type=\"hidden\" name=\"code_challenge\" value=\"{Attr(challenge)}\">");
        html.Append("<label>Sign in as <input name=\"login\" value=\"tester\" autofocus></label> ");
        html.Append("<button>Sign in</button></form></body></html>");
        return html.ToString();
    }
}
