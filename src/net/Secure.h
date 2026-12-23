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

namespace tg::net {

using PublicKey = std::array<std::uint8_t, 32>;

// Initializes libsodium once (thread-safe); false if it can't run here.
bool cryptoInit();

// A server's long-lived identity: an Ed25519 key pair.
struct ServerIdentity {
    PublicKey publicKey{};
    std::array<std::uint8_t, 64> secretKey{};
};
[[nodiscard]] ServerIdentity makeIdentity();
// Reads the identity from a key file, or makes one and writes it (readable
// by the owner only, where the OS allows). nullopt (and *error) on failure.
[[nodiscard]] std::optional<ServerIdentity> loadOrCreateIdentity(const std::filesystem::path& file, std::string* error,
                                                                 bool* created = nullptr);
// A short, readable form of a public key for people to compare
// ("3f9a-07c2-..."): 16 bytes of its hash, in eight groups.
[[nodiscard]] std::string fingerprint(const PublicKey& key);
[[nodiscard]] std::string toHex(std::span<const std::uint8_t> bytes);
[[nodiscard]] std::optional<PublicKey> publicKeyFromHex(std::string_view hex);

// --- 1. Address cookies -----------------------------------------------------

// Raw datagrams of the address check start with these bytes, which no ENet
// packet from our clients can (they never set ENet's compression flag).
inline constexpr std::array<std::uint8_t, 4> kCookieMagic{0xFF, 0xFF, 'T', 'G'};
inline constexpr std::uint8_t kCookieRequest = 'R';
inline constexpr std::uint8_t kCookieReply = 'C';
inline constexpr std::uint8_t kCookieEcho = 'E';
inline constexpr std::size_t kCookieBytes = 16;
// A request is padded to at least this, so the reply is never bigger: the
// server can't be used to amplify floods at someone else's address.
inline constexpr std::size_t kCookieRequestBytes = 64;

class CookieMaker {
public:
    CookieMaker(); // a random secret
    // address: the client's IP and port as bytes; window: the time in whole
    // periods (cookies made in this period or the last are accepted).
    [[nodiscard]] std::array<std::uint8_t, kCookieBytes> make(std::span<const std::uint8_t> address,
                                                              std::uint64_t window) const;
    [[nodiscard]] bool check(std::span<const std::uint8_t> address, std::span<const std::uint8_t> cookie,
                             std::uint64_t window) const;

private:
    std::array<std::uint8_t, 32> m_secret{};
};

[[nodiscard]] std::vector<std::uint8_t> cookieRequest();
[[nodiscard]] std::vector<std::uint8_t> cookieMessage(std::uint8_t kind, std::span<const std::uint8_t> cookie);
// The kind byte of an address-check datagram (and its cookie for a reply or
// echo), or nullopt if it isn't one.
struct CookieDatagram {
    std::uint8_t kind = 0;
    std::array<std::uint8_t, kCookieBytes> cookie{};
};
[[nodiscard]] std::optional<CookieDatagram> parseCookieDatagram(std::span<const std::uint8_t> datagram);

// --- 3. Sealed packets --------------------------------------------------------

inline constexpr std::size_t kSealOverhead = 8 + 16; // counter + authentication tag
inline constexpr std::size_t kSecureChannels = 8;

class SecureChannel {
public:
    SecureChannel() = default;
    SecureChannel(const std::array<std::uint8_t, 32>& receiveKey, const std::array<std::uint8_t, 32>& sendKey);
    ~SecureChannel();
    SecureChannel(SecureChannel&& other) noexcept;
    SecureChannel& operator=(SecureChannel&& other) noexcept;
    SecureChannel(const SecureChannel&) = delete;
    SecureChannel& operator=(const SecureChannel&) = delete;

    [[nodiscard]] bool valid() const { return m_valid; }
    // channel < kSecureChannels.
    [[nodiscard]] std::vector<std::uint8_t> seal(std::uint8_t channel, std::span<const std::uint8_t> plaintext);
    // nullopt if the packet is too short, altered, for another channel, or
    // not newer than the last one opened on its channel.
    [[nodiscard]] std::optional<std::vector<std::uint8_t>> open(std::uint8_t channel, std::span<const std::uint8_t> packet);

private:
    void wipe();

    bool m_valid = false;
    std::array<std::uint8_t, 32> m_receiveKey{};
    std::array<std::uint8_t, 32> m_sendKey{};
    std::array<std::uint64_t, kSecureChannels> m_sent{};     // next counter to send
    std::array<std::uint64_t, kSecureChannels> m_received{}; // next counter acceptable
};

// --- 2. Key exchange ------------------------------------------------------------

inline constexpr std::uint8_t kHandshakeVersion = 1;
inline constexpr std::size_t kClientHelloBytes = 4 + 32;
inline constexpr std::size_t kServerHelloBytes = 4 + 32 + 32 + 64;

class ClientHandshake {
public:
    ClientHandshake(); // a fresh exchange key
    ~ClientHandshake();
    ClientHandshake(const ClientHandshake&) = delete;
    ClientHandshake& operator=(const ClientHandshake&) = delete;

    [[nodiscard]] std::vector<std::uint8_t> hello() const;
    // Checks the server's answer: its signature must be valid for the
    // identity key it names, and if `expected` is given that key must be it.
    // The identity goes to *identity either way (for the error message).
    [[nodiscard]] std::optional<SecureChannel> finish(std::span<const std::uint8_t> serverHello,
                                                      const std::optional<PublicKey>& expected, PublicKey* identity,
                                                      std::string* error) const;

private:
    std::array<std::uint8_t, 32> m_public{};
    std::array<std::uint8_t, 32> m_secret{};
};

// The server's side: the answer to send and the channel, or nullopt (and *error).
struct ServerHandshakeResult {
    std::vector<std::uint8_t> reply;
    SecureChannel channel;
};
[[nodiscard]] std::optional<ServerHandshakeResult> acceptClient(const ServerIdentity& identity,
                                                                std::span<const std::uint8_t> clientHello,
                                                                std::string* error);

} // namespace tg::net
