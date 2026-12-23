namespace TankGame.Central;

// Settings, from appsettings.json, environment variables (Central__PublicUrl,
// Central__GitHub__ClientSecret, ...) or files. Secrets never go in the repo:
// the checked-in appsettings files hold none.
public sealed class CentralOptions
{
    public const string Section = "Central";

    // Where browsers reach this service (behind the proxy), e.g.
    // https://central.example.org. Provider redirect addresses are built from it.
    public string PublicUrl { get; set; } = "http://127.0.0.1:5080";

    public int AccessTokenMinutes { get; set; } = 15;
    public int RefreshTokenDays { get; set; } = 30;
    public int SignInMinutes { get; set; } = 10;     // browser time with the provider
    public int SignInCodeSeconds { get; set; } = 60; // the one-time code's life

    public ProviderOptions GitHub { get; set; } = new();
    public ProviderOptions Google { get; set; } = new();

    // A stand-in provider for tests and local development. Refused outside
    // the Development and Testing environments.
    public bool FakeProvider { get; set; }

    // The word list display names are checked against (data/chat/filter.json).
    public string FilterFile { get; set; } = "";

    // Proxies whose X-Forwarded-For is believed (addresses or CIDR ranges).
    public List<string> TrustedProxies { get; set; } = [];

    // Sign-in requests per minute from one address.
    public int SignInPerMinute { get; set; } = 30;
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
