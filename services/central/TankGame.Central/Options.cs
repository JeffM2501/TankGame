namespace TankGame.Central;

// Settings, from appsettings.json, environment variables (Central__PublicUrl,
// Central__GitHub__ClientSecret, ...) or files. Secrets never go in the repo:
// the checked-in appsettings files hold none.
public sealed class CentralOptions
{
    public const string Section = "Central";

    // Where browsers reach this service (behind the proxy), e.g.
    // https://central.example.org.
    public string PublicUrl { get; set; } = "http://127.0.0.1:5080";

    // The address the sign-in apps' callbacks are registered under, if it isn't
    // PublicUrl: another name of this same service, e.g. the one it had before a
    // move. Players' browsers pass through it on the way back from the provider.
    public string CallbackUrl { get; set; } = "";
    public string Callback(string provider) =>
        (CallbackUrl.Length > 0 ? CallbackUrl : PublicUrl) + "/auth/callback/" + provider;

    // Null if CallbackUrl will do, else what is wrong with it.
    public string? CheckCallbackUrl(bool development)
    {
        if (CallbackUrl.Length == 0)
            return null;
        if (!Uri.TryCreate(CallbackUrl, UriKind.Absolute, out var uri) || uri.UserInfo.Length > 0 ||
            uri.GetLeftPart(UriPartial.Authority) != CallbackUrl)
            return "it must be a plain address with no path";
        if (uri.Scheme != Uri.UriSchemeHttps && !(development && uri.Scheme == Uri.UriSchemeHttp && uri.IsLoopback))
            return "it must be https";
        return null;
    }

    // The address of the browser version's page, e.g. https://central.example.org/play/
    // (docs/WEB.md). Empty: browsers can't sign in. It must be on this service's
    // own origin; sign-ins may come back to signed-in.html beside it, and nowhere else.
    public string WebUrl { get; set; } = "";
    public string WebRedirect => WebUrl.Length == 0 ? "" : WebUrl + "signed-in.html";
    public string WebOrigin => WebUrl.Length == 0 ? "" : new Uri(WebUrl).GetLeftPart(UriPartial.Authority);

    // Null if WebUrl will do, else what is wrong with it.
    public string? CheckWebUrl(bool development)
    {
        if (WebUrl.Length == 0)
            return null;
        if (!Uri.TryCreate(WebUrl, UriKind.Absolute, out var uri) || uri.AbsoluteUri != WebUrl ||
            uri.UserInfo.Length > 0 || uri.Query.Length > 0 || uri.Fragment.Length > 0 || !WebUrl.EndsWith('/'))
            return "it must be a plain address that ends with /";
        if (uri.Scheme != Uri.UriSchemeHttps && !(development && uri.Scheme == Uri.UriSchemeHttp && uri.IsLoopback))
            return "it must be https";
        if (!Uri.TryCreate(PublicUrl, UriKind.Absolute, out var own) ||
            own.GetLeftPart(UriPartial.Authority) != WebOrigin)
            return "it must be on the same origin as Central:PublicUrl";
        return null;
    }

    public int AccessTokenMinutes { get; set; } = 15;
    public int RefreshTokenDays { get; set; } = 30;
    public int SignInMinutes { get; set; } = 10;     // browser time with the provider
    public int SignInCodeSeconds { get; set; } = 60; // the one-time code's life

    public ProviderOptions GitHub { get; set; } = new();
    public ProviderOptions Google { get; set; } = new();
    public ProviderOptions Discord { get; set; } = new();

    // A stand-in provider for tests and local development. Refused outside
    // the Development and Testing environments.
    public bool FakeProvider { get; set; }

    // The word list display names are checked against (data/chat/filter.json).
    public string FilterFile { get; set; } = "";

    // Proxies whose X-Forwarded-For is believed (addresses or CIDR ranges).
    public List<string> TrustedProxies { get; set; } = [];

    // Sign-in requests per minute from one address.
    public int SignInPerMinute { get; set; } = 30;
    // New accounts a day from one address (Phase 9 milestone 7).
    public int SignUpsPerAddressPerDay { get; set; } = 5;

    // Game servers (Phase 9 milestone 4).
    public int TicketSeconds { get; set; } = 60;        // a join ticket's life
    public int TicketKeyReloadSeconds { get; set; } = 60; // how soon a rotated ticket key is used
    public int ClaimMinutes { get; set; } = 30;         // a server's claim code's life
    public int ListedSeconds { get; set; } = 90;        // listed this long after a heartbeat
    public int ServerRequestsPerMinute { get; set; } = 120; // signed server requests from one address
    public int JoinsPerMinute { get; set; } = 60;       // join requests from one address
    public int JoinsPerAccountPerMinute { get; set; } = 20;          // join tickets one account may ask for
    public int ServerApplicationsPerAddressPerDay { get; set; } = 10; // new server keys from one address
    public int ClaimsPerAccountPerDay { get; set; } = 10;            // claim tries (good or bad) from one account
    public int SocialRequestsPerMinute { get; set; } = 120;  // friends requests from one address
    public int FriendRequestsPerHour { get; set; } = 20;     // friend requests one account may send
    public int SocketTicketSeconds { get; set; } = 30;       // a browser's ticket for the friends socket
    public int SocialMessagesPer10Seconds { get; set; } = 40; // anything on the friends socket
    public int FriendChatBurst { get; set; } = 5;             // friends chat: this many at once,
    public double FriendChatPerSecond { get; set; } = 1;      // then this many a second
    // Results and ranks (Phase 9 milestone 6).
    public int PlacementMatches { get; set; } = 5;       // matches before a player is ranked
    public int StatsRequestsPerMinute { get; set; } = 120; // stats and leaderboard requests from one address
    // The admin page (Phase 9 milestone 7). Off unless AdminOrigin is set.
    // It answers only on AdminPort, which must be one of the addresses the
    // service listens on (ASPNETCORE_URLS) and bound to loopback or a VPN,
    // never the internet; admins reach it through an SSH tunnel. AdminOrigin
    // is the address their browser uses (WebAuthn needs a name, not an IP:
    // http://localhost:5081 through a tunnel).
    public string AdminOrigin { get; set; } = "";
    public int AdminPort { get; set; } = 5081;
    public int AdminSessionHours { get; set; } = 8;
    public int AdminIdleMinutes { get; set; } = 30;
    // Development and tests only (refused elsewhere, like FakeProvider):
    // approve servers as soon as they are claimed, and let them be on
    // private or loopback addresses.
    public bool AutoApproveServers { get; set; }
    public bool AllowPrivateAddresses { get; set; }
}

public sealed class ProviderOptions
{
    public string ClientId { get; set; } = "";
    public string ClientSecret { get; set; } = "";
    // Read the secret from this file instead (e.g. a Docker secret).
    public string ClientSecretFile { get; set; } = "";

    public bool Configured => ClientId.Length > 0 && Secret().Length > 0;

    public string Secret() =>
        ClientSecretFile.Length > 0 && File.Exists(ClientSecretFile)
            ? File.ReadAllText(ClientSecretFile).Trim()
            : ClientSecret;
}
