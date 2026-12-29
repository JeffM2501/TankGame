#pragma once

// Encryption for game traffic (libsodium), independent of ENet so it can be
// tested on its own. The transports in Transport.h use it like this:
//
// 1. Address check, before ENet sets up anything: the client sends a padded
//    request; the server answers with a cookie (a keyed hash of the client's
//    address and the time) and keeps nothing; the client echoes it, and only
//    then may that address open an ENet connection. A spoofed address never
//    sees its cookie, so it can't use up the server's connection slots.
// 2. Key exchange, as the first ENet packets: the client sends a fresh X25519
//    key; the server answers with its own fresh key and its long-lived
//    Ed25519 identity key, signing both exchange keys with the identity key.
//    Both derive one key per direction (crypto_kx).
// 3. Every later packet is sealed with XChaCha20-Poly1305: a per-channel
//    counter in front, used in the nonce, which must rise on each channel, so
//    replayed, reordered-older or altered packets are refused.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tg::net
{

using PublicKey = std::array<std::uint8_t, 32>;

// Initializes libsodium once (thread-safe); false if it can't run here.
bool CryptoInit();

// A server's long-lived identity: an Ed25519 key pair.
struct ServerIdentity
{
    PublicKey publicKey{};
    std::array<std::uint8_t, 64> secretKey{};
};
[[nodiscard]] ServerIdentity MakeIdentity();
// Reads the identity from a key file, or makes one and writes it (readable
// by the owner only, where the OS allows). nullopt (and *error) on failure.
[[nodiscard]] std::optional<ServerIdentity> LoadOrCreateIdentity(const std::filesystem::path& file, std::string* error,
                                                                 bool* created = nullptr);
// A short, readable form of a public key for people to compare
// ("3f9a-07c2-..."): 16 bytes of its hash, in eight groups.
[[nodiscard]] std::string Fingerprint(const PublicKey& key);
[[nodiscard]] std::string ToHex(std::span<const std::uint8_t> bytes);
[[nodiscard]] std::optional<PublicKey> PublicKeyFromHex(std::string_view hex);

// --- 1. Address cookies -----------------------------------------------------

// Raw datagrams of the address check start with these bytes, which no ENet
// packet from our clients can (they never set ENet's compression flag).
inline constexpr std::array<std::uint8_t, 4> COOKIE_MAGIC{0xFF, 0xFF, 'T', 'G'};
inline constexpr std::uint8_t COOKIE_REQUEST = 'R';
inline constexpr std::uint8_t COOKIE_REPLY = 'C';
inline constexpr std::uint8_t COOKIE_ECHO = 'E';
inline constexpr std::size_t COOKIE_BYTES = 16;
// A request is padded to at least this, so the reply is never bigger: the
// server can't be used to amplify floods at someone else's address.
inline constexpr std::size_t COOKIE_REQUEST_BYTES = 64;

class CookieMaker
{
public:
    CookieMaker(); // a random secret
    // address: the client's IP and port as bytes; window: the time in whole
    // periods (cookies made in this period or the last are accepted).
    [[nodiscard]] std::array<std::uint8_t, COOKIE_BYTES> Make(std::span<const std::uint8_t> address,
                                                              std::uint64_t window) const;
    [[nodiscard]] bool Check(std::span<const std::uint8_t> address, std::span<const std::uint8_t> cookie,
                             std::uint64_t window) const;

private:
    std::array<std::uint8_t, 32> m_secret{};
};

[[nodiscard]] std::vector<std::uint8_t> CookieRequest();
[[nodiscard]] std::vector<std::uint8_t> CookieMessage(std::uint8_t kind, std::span<const std::uint8_t> cookie);
// The kind byte of an address-check datagram (and its cookie for a reply or
// echo), or nullopt if it isn't one.
struct CookieDatagram
{
    std::uint8_t kind = 0;
    std::array<std::uint8_t, COOKIE_BYTES> cookie{};
};
[[nodiscard]] std::optional<CookieDatagram> ParseCookieDatagram(std::span<const std::uint8_t> datagram);

// --- Address proof (Phase 9 milestone 4) --------------------------------------
// The central service checks a server runs at its address by sending a
// challenge to its game port; the server signs it with its identity key
// (services/central/TankGame.Central/AddressProof.cs is the other side). The
// signed text is set apart by its prefix, so the answer can't stand in for a
// key exchange or a signed request. The answer is smaller than the challenge.
inline constexpr std::uint8_t PROOF_CHALLENGE = 'V';
inline constexpr std::uint8_t PROOF_ANSWER = 'P';
inline constexpr std::size_t PROOF_CHALLENGE_BYTES = 128;
inline constexpr std::size_t PROOF_ANSWER_BYTES = 4 + 1 + 64;
// The answer to send, or nullopt if `datagram` isn't a challenge.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> AnswerAddressProof(const ServerIdentity& identity,
                                                                          std::span<const std::uint8_t> datagram);
// A challenge with this nonce (tests; the central service sends the real ones).
[[nodiscard]] std::vector<std::uint8_t> AddressProofChallenge(const std::array<std::uint8_t, 32>& nonce);
// Whether `answer` proves `serverKey` answered the challenge with `nonce`.
[[nodiscard]] bool CheckAddressProof(std::span<const std::uint8_t> answer, const std::array<std::uint8_t, 32>& nonce,
                                     const PublicKey& serverKey);

// --- 3. Sealed packets --------------------------------------------------------

inline constexpr std::size_t SEAL_OVERHEAD = 8 + 16; // counter + authentication tag
inline constexpr std::size_t SECURE_CHANNELS = 8;

class SecureChannel
{
public:
    SecureChannel() = default;
    SecureChannel(const std::array<std::uint8_t, 32>& receiveKey, const std::array<std::uint8_t, 32>& sendKey);
    ~SecureChannel();
    SecureChannel(SecureChannel&& other) noexcept;
    SecureChannel& operator=(SecureChannel&& other) noexcept;
    SecureChannel(const SecureChannel&) = delete;
    SecureChannel& operator=(const SecureChannel&) = delete;

    [[nodiscard]] bool Valid() const
    {
        return m_valid;
    }
    // channel < SECURE_CHANNELS.
    [[nodiscard]] std::vector<std::uint8_t> Seal(std::uint8_t channel, std::span<const std::uint8_t> plaintext);
    // nullopt if the packet is too short, altered, for another channel, or
    // not newer than the last one opened on its channel.
    [[nodiscard]] std::optional<std::vector<std::uint8_t>> Open(std::uint8_t channel,
                                                                std::span<const std::uint8_t> packet);

    enum class OpenStatus
    {
        OK,
        STALE,   // replayed or outside the replay window (not tampered)
        INVALID, // truncated, wrong channel, or failed authentication tag
    };
    // Like Open(), but when `allowOutOfOrder` is true (unreliable channels)
    // authentic packets within the last 64 counters are accepted out of order,
    // and replays/too-old counters report STALE instead of INVALID.
    [[nodiscard]] OpenStatus OpenPacket(std::uint8_t channel, std::span<const std::uint8_t> packet,
                                        bool allowOutOfOrder, std::vector<std::uint8_t>* out);

private:
    void Wipe();

    bool m_valid = false;
    std::array<std::uint8_t, 32> m_receiveKey{};
    std::array<std::uint8_t, 32> m_sendKey{};
    std::array<std::uint64_t, SECURE_CHANNELS> m_sent{};         // next counter to send
    std::array<std::uint64_t, SECURE_CHANNELS> m_received{};     // next counter above the highest opened
    std::array<std::uint64_t, SECURE_CHANNELS> m_replayWindow{}; // seen bits below m_received (bit 0 = m_received - 1)
};

// --- 2. Key exchange ------------------------------------------------------------

inline constexpr std::uint8_t HANDSHAKE_VERSION = 1;
inline constexpr std::size_t CLIENT_HELLO_BYTES = 4 + 32;
inline constexpr std::size_t SERVER_HELLO_BYTES = 4 + 32 + 32 + 64;

class ClientHandshake
{
public:
    ClientHandshake(); // a fresh exchange key
    ~ClientHandshake();
    ClientHandshake(const ClientHandshake&) = delete;
    ClientHandshake& operator=(const ClientHandshake&) = delete;

    [[nodiscard]] std::vector<std::uint8_t> MakeHello() const;
    // The exchange key: join tickets are bound to it.
    [[nodiscard]] const PublicKey& GetPublicKey() const
    {
        return m_public;
    }
    // Checks the server's answer: its signature must be valid for the
    // identity key it names, and if `expected` is given that key must be it.
    // The identity goes to *identity either way (for the error message).
    [[nodiscard]] std::optional<SecureChannel> Finish(std::span<const std::uint8_t> serverHello,
                                                      const std::optional<PublicKey>& expected, PublicKey* identity,
                                                      std::string* error) const;

private:
    std::array<std::uint8_t, 32> m_public{};
    std::array<std::uint8_t, 32> m_secret{};
};

// The server's side: the answer to send and the channel, or nullopt (and *error).
struct ServerHandshakeResult
{
    std::vector<std::uint8_t> reply;
    SecureChannel channel;
};
[[nodiscard]] std::optional<ServerHandshakeResult>
AcceptClient(const ServerIdentity& identity, std::span<const std::uint8_t> clientHello, std::string* error);

} // namespace tg::net
