using System.Security.Cryptography;
using System.Text;

namespace TankGame.Central;

// Random tokens, their stored hashes, and PKCE.
public static class Tokens
{
    // 32 random bytes, base64url: 43 characters.
    public static string New() => Base64Url(RandomNumberGenerator.GetBytes(32));

    public static byte[] Hash(string token) => SHA256.HashData(Encoding.UTF8.GetBytes(token));

    public static string Base64Url(ReadOnlySpan<byte> bytes) =>
        Convert.ToBase64String(bytes).TrimEnd('=').Replace('+', '-').Replace('/', '_');

    // RFC 7636: verifiers are 43-128 characters of [A-Za-z0-9-._~].
    public static bool IsVerifier(string? s) =>
        s is { Length: >= 43 and <= 128 } && s.All(c => char.IsAsciiLetterOrDigit(c) || c is '-' or '.' or '_' or '~');

    // An S256 challenge is base64url of a SHA-256: exactly 43 characters.
    public static bool IsChallenge(string? s) =>
        s is { Length: 43 } && s.All(c => char.IsAsciiLetterOrDigit(c) || c is '-' or '_');

    public static string Challenge(string verifier) => Base64Url(SHA256.HashData(Encoding.ASCII.GetBytes(verifier)));

    // Compared in constant time.
    public static bool VerifierMatches(string verifier, string challenge) =>
        IsVerifier(verifier) &&
        CryptographicOperations.FixedTimeEquals(Encoding.ASCII.GetBytes(Challenge(verifier)),
                                                Encoding.ASCII.GetBytes(challenge));

    // The game client's state value: 16-128 base64url characters.
    public static bool IsState(string? s) =>
        s is { Length: >= 16 and <= 128 } && s.All(c => char.IsAsciiLetterOrDigit(c) || c is '-' or '_');

    // The game client listens on http://127.0.0.1:PORT/callback, nowhere else:
    // the one-time code may only go back to the machine that asked for it.
    public static bool IsLoopbackRedirect(string? s)
    {
        if (s is null || !Uri.TryCreate(s, UriKind.Absolute, out var uri))
            return false;
        return uri.Scheme == Uri.UriSchemeHttp && uri.Host == "127.0.0.1" && !uri.IsDefaultPort &&
               uri.Port is > 0 and < 65536 && uri.AbsolutePath == "/callback" && uri.Query.Length == 0 &&
               uri.Fragment.Length == 0 && uri.UserInfo.Length == 0 &&
               s == $"http://127.0.0.1:{uri.Port}/callback";
    }
}
