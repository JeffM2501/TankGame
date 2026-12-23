using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using NSec.Cryptography;

namespace TankGame.Central;

// Before players are sent to a server, it must show it runs at its address:
// a random challenge goes to its game port as a raw datagram, and only the
// holder of its key can answer it (the game server's side is in
// src/net/Transport.cpp). The datagrams look like the game's address check:
//
//   challenge: FF FF 'T' 'G' 'V' | nonce [32] | zero padding to 128 bytes
//   answer:    FF FF 'T' 'G' 'P' | Ed25519 signature [64] of
//              "TankGame address proof v1" | nonce | server key
//
// The answer is smaller than the challenge, so this can't be used to flood
// someone else with bigger packets than were sent.
public static class AddressProof
{
    public static readonly byte[] Magic = [0xFF, 0xFF, (byte)'T', (byte)'G'];
    public const byte Challenge = (byte)'V';
    public const byte Answer = (byte)'P';
    public const int ChallengeBytes = 128;
    public static readonly byte[] Context = "TankGame address proof v1"u8.ToArray();

    public static byte[] SignedPart(ReadOnlySpan<byte> nonce, ReadOnlySpan<byte> serverKey) =>
        [.. Context, .. nonce, .. serverKey];

    // Asks the server at `address` to prove it holds `serverKey`: true once a
    // good answer comes back from that address and port.
    public static async Task<bool> ProveAsync(IPEndPoint address, byte[] serverKey, int tries, TimeSpan wait,
                                              CancellationToken cancel)
    {
        var publicKey = NSec.Cryptography.PublicKey.Import(SignatureAlgorithm.Ed25519, serverKey,
                                                           KeyBlobFormat.RawPublicKey);
        using var udp = new UdpClient(AddressFamily.InterNetwork);
        for (var attempt = 0; attempt < tries; ++attempt)
        {
            var nonce = RandomNumberGenerator.GetBytes(32);
            var challenge = new byte[ChallengeBytes];
            Magic.CopyTo(challenge, 0);
            challenge[4] = Challenge;
            nonce.CopyTo(challenge, 5);
            await udp.SendAsync(challenge, address, cancel);

            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancel);
            timeout.CancelAfter(wait);
            try
            {
                while (true)
                {
                    var answer = await udp.ReceiveAsync(timeout.Token);
                    if (!answer.RemoteEndPoint.Equals(address))
                        continue; // only the address being checked counts
                    var b = answer.Buffer;
                    if (b.Length == 5 + 64 && b.AsSpan(0, 4).SequenceEqual(Magic) && b[4] == Answer &&
                        SignatureAlgorithm.Ed25519.Verify(publicKey, SignedPart(nonce, serverKey), b.AsSpan(5)))
                        return true;
                }
            }
            catch (OperationCanceledException) when (!cancel.IsCancellationRequested)
            {
                // no answer in time: try again
            }
            catch (SocketException)
            {
                // e.g. the port is closed (an ICMP error came back): try again
            }
        }
        return false;
    }

    // Addresses players may be sent to: public unicast IPv4 only.
    public static bool IsPublic(IPAddress address)
    {
        if (address.AddressFamily != AddressFamily.InterNetwork)
            return false;
        var b = address.GetAddressBytes();
        return !(b[0] == 0 || b[0] == 10 || b[0] == 127 || b[0] >= 224 ||   // this net, private, loopback, multicast, reserved
                 (b[0] == 100 && (b[1] & 0xC0) == 64) ||                    // 100.64/10 carrier NAT
                 (b[0] == 169 && b[1] == 254) ||                            // link local
                 (b[0] == 172 && (b[1] & 0xF0) == 16) ||                    // 172.16/12
                 (b[0] == 192 && b[1] == 168) ||                            // 192.168/16
                 (b[0] == 192 && b[1] == 0 && (b[2] == 0 || b[2] == 2)) ||  // 192.0.0/24, 192.0.2/24
                 (b[0] == 192 && b[1] == 88 && b[2] == 99) ||               // 6to4 relay
                 (b[0] == 198 && (b[1] & 0xFE) == 18) ||                    // 198.18/15 benchmarking
                 (b[0] == 198 && b[1] == 51 && b[2] == 100) ||              // documentation
                 (b[0] == 203 && b[1] == 0 && b[2] == 113));                // documentation
    }

    // The IPv4 addresses a host (an address or a name) stands for, or an
    // empty list.
    public static async Task<IPAddress[]> ResolveAsync(string host, CancellationToken cancel)
    {
        if (IPAddress.TryParse(host, out var literal))
            return literal.AddressFamily == AddressFamily.InterNetwork ? [literal] : [];
        try
        {
            var all = await Dns.GetHostAddressesAsync(host, AddressFamily.InterNetwork, cancel);
            return all;
        }
        catch (SocketException)
        {
            return [];
        }
    }

    // A host as servers may name themselves: an IPv4 address or a DNS name.
    public static bool IsHostName(string? host) =>
        host is { Length: > 0 and <= 253 } &&
        (IPAddress.TryParse(host, out var a) ? a.AddressFamily == AddressFamily.InterNetwork
                                             : Uri.CheckHostName(host) == UriHostNameType.Dns);
}
