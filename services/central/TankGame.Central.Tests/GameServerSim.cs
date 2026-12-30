using System.Net;
using System.Net.Http.Json;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;
using NSec.Cryptography;
using Xunit;

namespace TankGame.Central.Tests;

// A stand-in game server: an access key, signed requests to the central
// service, and a UDP port that answers the address check (as
// src/net/Transport.cpp does), or answers it wrongly, or not at all.
public sealed class GameServerSim : IDisposable
{
    public enum Answering { Properly, WithAnotherKey, Never }

    private static readonly SignatureAlgorithm Ed25519 = SignatureAlgorithm.Ed25519;
    private readonly HttpClient _http;
    private readonly UdpClient _udp = new(new IPEndPoint(IPAddress.Loopback, 0));
    private readonly CancellationTokenSource _stop = new();
    private readonly Key _wrongKey = Key.Create(Ed25519);
    private long _lastTime;

    public Key Key { get; } = Key.Create(Ed25519);
    public byte[] PublicKey => Key.PublicKey.Export(KeyBlobFormat.RawPublicKey);
    public string PublicKeyHex => Convert.ToHexStringLower(PublicKey);
    public int Port => ((IPEndPoint)_udp.Client.LocalEndPoint!).Port;
    public Answering Mode { get; set; } = Answering.Properly;
    public int ChallengesSeen;

    public GameServerSim(HttpClient http)
    {
        _http = http;
        _ = Task.Run(AnswerAsync);
    }

    public void Dispose()
    {
        _stop.Cancel();
        _udp.Dispose();
        Key.Dispose();
        _wrongKey.Dispose();
    }

    private async Task AnswerAsync()
    {
        try
        {
            while (!_stop.IsCancellationRequested)
            {
                var got = await _udp.ReceiveAsync(_stop.Token);
                var b = got.Buffer;
                if (b.Length != AddressProof.ChallengeBytes || !b.AsSpan(0, 4).SequenceEqual(AddressProof.Magic) ||
                    b[4] != AddressProof.Challenge)
                    continue;
                Interlocked.Increment(ref ChallengesSeen);
                if (Mode == Answering.Never)
                    continue;
                var signer = Mode == Answering.Properly ? Key : _wrongKey;
                var signature = Ed25519.Sign(signer, AddressProof.SignedPart(b.AsSpan(5, 32), PublicKey));
                byte[] answer = [.. AddressProof.Magic, AddressProof.Answer, .. signature];
                await _udp.SendAsync(answer, got.RemoteEndPoint, _stop.Token);
            }
        }
        catch (Exception e) when (e is OperationCanceledException or ObjectDisposedException or SocketException)
        {
        }
    }

    // The next request time: now, and always later than the last one.
    public long NextTime()
    {
        var now = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
        _lastTime = Math.Max(now, _lastTime + 1);
        return _lastTime;
    }

    // A signed POST; the parts can be spoiled to test the checks.
    public async Task<HttpResponseMessage> PostAsync(string path, object body, long? time = null, Key? signWith = null,
                                                     string? signedPath = null, byte[]? sentBody = null,
                                                     bool sign = true)
    {
        var bytes = JsonSerializer.SerializeToUtf8Bytes(body, ServerStore.Json);
        var t = time ?? NextTime();
        var text = ServerRequest.SignedText("POST", signedPath ?? path, t, bytes);
        var signature = Ed25519.Sign(signWith ?? Key, Encoding.UTF8.GetBytes(text));
        using var request = new HttpRequestMessage(HttpMethod.Post, path)
        {
            Content = new ByteArrayContent(sentBody ?? bytes),
        };
        request.Content.Headers.ContentType = new("application/json");
        if (sign)
        {
            request.Headers.Add("X-TankGame-Key", PublicKeyHex);
            request.Headers.Add("X-TankGame-Time", t.ToString());
            request.Headers.Add("X-TankGame-Signature", Convert.ToHexStringLower(signature));
        }
        return await _http.SendAsync(request);
    }

    public Task<HttpResponseMessage> ApplyAsync(string name = "Test Server", int? port = null) =>
        PostAsync("/servers/apply", new { name, host = "127.0.0.1", port = port ?? Port });

    public string? WebUrl { get; set; } // sent with its heartbeats

    public static object Beat(int players = 3, int maxPlayers = 32, string? webUrl = null) => new
    {
        web_url = webUrl,
        players,
        max_players = maxPlayers,
        rooms = new[] { new { name = "Lobby", map = "gatehouse", mode = "ctf", players, max_players = maxPlayers } },
    };

    public Task<HttpResponseMessage> HeartbeatAsync() => PostAsync("/servers/heartbeat", Beat(webUrl: WebUrl));

    // Applies, has `owner` claim it, and approves it as the admin tool would:
    // a server ready for its first heartbeat. Returns its id.
    public async Task<long> RegisterAsync(CentralFixture fixture, string ownerAccessToken, string name = "Test Server",
                                          bool approve = true)
    {
        var applied = await ApplyAsync(name);
        Assert.Equal(HttpStatusCode.OK, applied.StatusCode);
        var code = (await applied.Content.ReadFromJsonAsync<JsonElement>()).GetProperty("claim_code").GetString()!;
        var claimed = await ClaimAsync(_http, ownerAccessToken, code);
        Assert.Equal(HttpStatusCode.OK, claimed.StatusCode);
        var id = (await claimed.Content.ReadFromJsonAsync<JsonElement>()).GetProperty("server_id").GetInt64();
        if (approve)
            Assert.True(await fixture.Servers.DecideAsync(id, ServerStore.Status.Approved, CancellationToken.None));
        return id;
    }

    public static async Task<HttpResponseMessage> ClaimAsync(HttpClient http, string? accessToken, string code)
    {
        using var request = new HttpRequestMessage(HttpMethod.Post, "/servers/claim")
        {
            Content = JsonContent.Create(new { code }),
        };
        if (accessToken is not null)
            request.Headers.Authorization = new("Bearer", accessToken);
        return await http.SendAsync(request);
    }

    public static async Task<HttpResponseMessage> JoinAsync(HttpClient http, string? accessToken, object body)
    {
        using var request = new HttpRequestMessage(HttpMethod.Post, "/join") { Content = JsonContent.Create(body) };
        if (accessToken is not null)
            request.Headers.Authorization = new("Bearer", accessToken);
        return await http.SendAsync(request);
    }
}
