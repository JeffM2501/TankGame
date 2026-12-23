#include "net/Secure.h"

#include <sodium.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <mutex>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace tg::net {

namespace {

constexpr std::array<std::uint8_t, 4> kHelloMagic{'T', 'K', 'X', kHandshakeVersion};
constexpr std::string_view kSignContext = "TankGame key exchange v1";

// What the server signs: both exchange keys, so neither can be swapped.
std::vector<std::uint8_t> transcript(std::span<const std::uint8_t> clientKey, std::span<const std::uint8_t> serverKey)
{
    std::vector<std::uint8_t> out(kSignContext.begin(), kSignContext.end());
    out.insert(out.end(), clientKey.begin(), clientKey.end());
    out.insert(out.end(), serverKey.begin(), serverKey.end());
    return out;
}

void nonceFor(std::uint8_t channel, std::uint64_t counter, std::uint8_t (&nonce)[crypto_aead_xchacha20poly1305_ietf_NPUBBYTES])
{
    std::memset(nonce, 0, sizeof(nonce));
    nonce[0] = channel;
    for (int i = 0; i < 8; ++i)
        nonce[1 + i] = static_cast<std::uint8_t>(counter >> (8 * i));
}

} // namespace

bool cryptoInit()
{
    static const bool ok = sodium_init() >= 0;
    return ok;
}

ServerIdentity makeIdentity()
{
    cryptoInit();
    ServerIdentity id;
    crypto_sign_keypair(id.publicKey.data(), id.secretKey.data());
    return id;
}

std::optional<ServerIdentity> loadOrCreateIdentity(const std::filesystem::path& file, std::string* error, bool* created)
{
    if (!cryptoInit()) {
        if (error)
            *error = "libsodium failed to start";
        return std::nullopt;
    }
    if (created)
        *created = false;
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) {
        std::ifstream in(file, std::ios::binary);
        ServerIdentity id;
        in.read(reinterpret_cast<char*>(id.secretKey.data()), static_cast<std::streamsize>(id.secretKey.size()));
        if (!in || in.peek() != std::char_traits<char>::eof()) {
            if (error)
                *error = file.generic_string() + ": not a server identity key (64 bytes)";
            return std::nullopt;
        }
        crypto_sign_ed25519_sk_to_pk(id.publicKey.data(), id.secretKey.data());
        return id;
    }
    ServerIdentity id = makeIdentity();
    if (file.has_parent_path())
        std::filesystem::create_directories(file.parent_path(), ec);
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(id.secretKey.data()), static_cast<std::streamsize>(id.secretKey.size()));
        if (!out) {
            if (error)
                *error = "cannot write " + file.generic_string();
            return std::nullopt;
        }
    }
#ifndef _WIN32
    ::chmod(file.c_str(), S_IRUSR | S_IWUSR);
#endif
    if (created)
        *created = true;
    return id;
}

std::string toHex(std::span<const std::uint8_t> bytes)
{
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const std::uint8_t b : bytes) {
        out += kDigits[b >> 4];
        out += kDigits[b & 15];
    }
    return out;
}

std::optional<PublicKey> publicKeyFromHex(std::string_view hex)
{
    if (hex.size() != 64)
        return std::nullopt;
    PublicKey key{};
    const auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < key.size(); ++i) {
        const int hi = digit(hex[2 * i]), lo = digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return std::nullopt;
        key[i] = static_cast<std::uint8_t>(hi * 16 + lo);
    }
    return key;
}

std::string fingerprint(const PublicKey& key)
{
    cryptoInit();
    std::uint8_t hash[16];
    crypto_generichash(hash, sizeof(hash), key.data(), key.size(), nullptr, 0);
    const std::string hex = toHex(hash);
    std::string out;
    for (std::size_t i = 0; i < hex.size(); i += 4)
        out += (i ? "-" : "") + hex.substr(i, 4);
    return out;
}

// --- Cookies --------------------------------------------------------------------

CookieMaker::CookieMaker()
{
    cryptoInit();
    randombytes_buf(m_secret.data(), m_secret.size());
}

std::array<std::uint8_t, kCookieBytes> CookieMaker::make(std::span<const std::uint8_t> address, std::uint64_t window) const
{
    std::array<std::uint8_t, kCookieBytes> out{};
    crypto_generichash_state state;
    crypto_generichash_init(&state, m_secret.data(), m_secret.size(), out.size());
    crypto_generichash_update(&state, address.data(), address.size());
    std::uint8_t when[8];
    for (int i = 0; i < 8; ++i)
        when[i] = static_cast<std::uint8_t>(window >> (8 * i));
    crypto_generichash_update(&state, when, sizeof(when));
    crypto_generichash_final(&state, out.data(), out.size());
    return out;
}

bool CookieMaker::check(std::span<const std::uint8_t> address, std::span<const std::uint8_t> cookie,
                        std::uint64_t window) const
{
    if (cookie.size() != kCookieBytes)
        return false;
    for (const std::uint64_t w : {window, window - 1}) {
        const auto expected = make(address, w);
        if (sodium_memcmp(expected.data(), cookie.data(), kCookieBytes) == 0)
            return true;
        if (window == 0)
            break;
    }
    return false;
}

std::vector<std::uint8_t> cookieRequest()
{
    std::vector<std::uint8_t> out(kCookieMagic.begin(), kCookieMagic.end());
    out.push_back(kCookieRequest);
    out.resize(kCookieRequestBytes, 0);
    return out;
}

std::vector<std::uint8_t> cookieMessage(std::uint8_t kind, std::span<const std::uint8_t> cookie)
{
    std::vector<std::uint8_t> out(kCookieMagic.begin(), kCookieMagic.end());
    out.push_back(kind);
    out.insert(out.end(), cookie.begin(), cookie.end());
    return out;
}

namespace {

constexpr std::string_view kProofContext = "TankGame address proof v1";

std::vector<std::uint8_t> proofText(std::span<const std::uint8_t> nonce, const PublicKey& serverKey)
{
    std::vector<std::uint8_t> text(kProofContext.begin(), kProofContext.end());
    text.insert(text.end(), nonce.begin(), nonce.end());
    text.insert(text.end(), serverKey.begin(), serverKey.end());
    return text;
}

} // namespace

std::optional<std::vector<std::uint8_t>> answerAddressProof(const ServerIdentity& identity,
                                                            std::span<const std::uint8_t> datagram)
{
    if (datagram.size() != kProofChallengeBytes ||
        !std::equal(kCookieMagic.begin(), kCookieMagic.end(), datagram.begin()) ||
        datagram[kCookieMagic.size()] != kProofChallenge)
        return std::nullopt;
    cryptoInit();
    const auto text = proofText(datagram.subspan(5, 32), identity.publicKey);
    std::vector<std::uint8_t> answer(kCookieMagic.begin(), kCookieMagic.end());
    answer.push_back(kProofAnswer);
    std::array<std::uint8_t, 64> signature{};
    crypto_sign_detached(signature.data(), nullptr, text.data(), text.size(), identity.secretKey.data());
    answer.insert(answer.end(), signature.begin(), signature.end());
    return answer;
}

std::vector<std::uint8_t> addressProofChallenge(const std::array<std::uint8_t, 32>& nonce)
{
    std::vector<std::uint8_t> challenge(kProofChallengeBytes, 0);
    std::copy(kCookieMagic.begin(), kCookieMagic.end(), challenge.begin());
    challenge[4] = kProofChallenge;
    std::copy(nonce.begin(), nonce.end(), challenge.begin() + 5);
    return challenge;
}

bool checkAddressProof(std::span<const std::uint8_t> answer, const std::array<std::uint8_t, 32>& nonce,
                       const PublicKey& serverKey)
{
    if (answer.size() != kProofAnswerBytes || !std::equal(kCookieMagic.begin(), kCookieMagic.end(), answer.begin()) ||
        answer[4] != kProofAnswer)
        return false;
    cryptoInit();
    const auto text = proofText(nonce, serverKey);
    return crypto_sign_verify_detached(answer.data() + 5, text.data(), text.size(), serverKey.data()) == 0;
}

std::optional<CookieDatagram> parseCookieDatagram(std::span<const std::uint8_t> datagram)
{
    if (datagram.size() < kCookieMagic.size() + 1 ||
        !std::equal(kCookieMagic.begin(), kCookieMagic.end(), datagram.begin()))
        return std::nullopt;
    CookieDatagram d;
    d.kind = datagram[kCookieMagic.size()];
    const auto body = datagram.subspan(kCookieMagic.size() + 1);
    switch (d.kind) {
    case kCookieRequest:
        if (datagram.size() < kCookieRequestBytes)
            return std::nullopt; // unpadded: answering would amplify
        return d;
    case kCookieReply:
    case kCookieEcho:
        if (body.size() != kCookieBytes)
            return std::nullopt;
        std::copy(body.begin(), body.end(), d.cookie.begin());
        return d;
    default:
        return std::nullopt;
    }
}

// --- Sealed packets -------------------------------------------------------------

SecureChannel::SecureChannel(const std::array<std::uint8_t, 32>& receiveKey, const std::array<std::uint8_t, 32>& sendKey)
    : m_valid(true), m_receiveKey(receiveKey), m_sendKey(sendKey)
{
    cryptoInit(); // picks the fastest code for this CPU
}

SecureChannel::~SecureChannel()
{
    wipe();
}

SecureChannel::SecureChannel(SecureChannel&& other) noexcept
{
    *this = std::move(other);
}

SecureChannel& SecureChannel::operator=(SecureChannel&& other) noexcept
{
    if (this != &other) {
        m_valid = other.m_valid;
        m_receiveKey = other.m_receiveKey;
        m_sendKey = other.m_sendKey;
        m_sent = other.m_sent;
        m_received = other.m_received;
        other.wipe();
    }
    return *this;
}

void SecureChannel::wipe()
{
    sodium_memzero(m_receiveKey.data(), m_receiveKey.size());
    sodium_memzero(m_sendKey.data(), m_sendKey.size());
    m_valid = false;
}

std::vector<std::uint8_t> SecureChannel::seal(std::uint8_t channel, std::span<const std::uint8_t> plaintext)
{
    std::vector<std::uint8_t> out;
    if (!m_valid || channel >= kSecureChannels)
        return out;
    const std::uint64_t counter = m_sent[channel]++;
    out.resize(8 + plaintext.size() + crypto_aead_xchacha20poly1305_ietf_ABYTES);
    for (int i = 0; i < 8; ++i)
        out[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(counter >> (8 * i));
    std::uint8_t nonce[crypto_aead_xchacha20poly1305_ietf_NPUBBYTES];
    nonceFor(channel, counter, nonce);
    unsigned long long written = 0;
    crypto_aead_xchacha20poly1305_ietf_encrypt(out.data() + 8, &written, plaintext.data(), plaintext.size(), &channel, 1,
                                               nullptr, nonce, m_sendKey.data());
    out.resize(8 + static_cast<std::size_t>(written));
    return out;
}

std::optional<std::vector<std::uint8_t>> SecureChannel::open(std::uint8_t channel, std::span<const std::uint8_t> packet)
{
    if (!m_valid || channel >= kSecureChannels || packet.size() < kSealOverhead)
        return std::nullopt;
    std::uint64_t counter = 0;
    for (int i = 0; i < 8; ++i)
        counter |= static_cast<std::uint64_t>(packet[static_cast<std::size_t>(i)]) << (8 * i);
    if (counter < m_received[channel])
        return std::nullopt; // replayed, or older than one already opened
    std::uint8_t nonce[crypto_aead_xchacha20poly1305_ietf_NPUBBYTES];
    nonceFor(channel, counter, nonce);
    std::vector<std::uint8_t> out(packet.size() - kSealOverhead);
    unsigned long long written = 0;
    if (crypto_aead_xchacha20poly1305_ietf_decrypt(out.data(), &written, nullptr, packet.data() + 8, packet.size() - 8,
                                                   &channel, 1, nonce, m_receiveKey.data()) != 0)
        return std::nullopt;
    out.resize(static_cast<std::size_t>(written));
    m_received[channel] = counter + 1;
    return out;
}

// --- Key exchange -----------------------------------------------------------------

ClientHandshake::ClientHandshake()
{
    cryptoInit();
    crypto_kx_keypair(m_public.data(), m_secret.data());
}

ClientHandshake::~ClientHandshake()
{
    sodium_memzero(m_secret.data(), m_secret.size());
}

std::vector<std::uint8_t> ClientHandshake::hello() const
{
    std::vector<std::uint8_t> out(kHelloMagic.begin(), kHelloMagic.end());
    out.insert(out.end(), m_public.begin(), m_public.end());
    return out;
}

std::optional<SecureChannel> ClientHandshake::finish(std::span<const std::uint8_t> serverHello,
                                                     const std::optional<PublicKey>& expected, PublicKey* identity,
                                                     std::string* error) const
{
    const auto fail = [&](const char* why) -> std::optional<SecureChannel> {
        if (error)
            *error = why;
        return std::nullopt;
    };
    if (serverHello.size() != kServerHelloBytes ||
        !std::equal(kHelloMagic.begin(), kHelloMagic.end(), serverHello.begin()))
        return fail("the server's key exchange is malformed (an older or different server?)");
    const auto serverKey = serverHello.subspan(4, 32);
    PublicKey id{};
    std::copy_n(serverHello.begin() + 36, 32, id.begin());
    const auto signature = serverHello.subspan(68, 64);
    if (identity)
        *identity = id;
    const auto signedPart = transcript(m_public, serverKey);
    if (crypto_sign_verify_detached(signature.data(), signedPart.data(), signedPart.size(), id.data()) != 0)
        return fail("the server's key exchange isn't signed by its identity key");
    if (expected && sodium_memcmp(expected->data(), id.data(), id.size()) != 0)
        return fail("the server's identity key isn't the one expected for it");
    std::array<std::uint8_t, 32> rx{}, tx{};
    if (crypto_kx_client_session_keys(rx.data(), tx.data(), m_public.data(), m_secret.data(), serverKey.data()) != 0)
        return fail("the server's exchange key is unusable");
    SecureChannel channel(rx, tx);
    sodium_memzero(rx.data(), rx.size());
    sodium_memzero(tx.data(), tx.size());
    return channel;
}

std::optional<ServerHandshakeResult> acceptClient(const ServerIdentity& identity, std::span<const std::uint8_t> clientHello,
                                                  std::string* error)
{
    cryptoInit();
    if (clientHello.size() != kClientHelloBytes || !std::equal(kHelloMagic.begin(), kHelloMagic.end(), clientHello.begin())) {
        if (error)
            *error = "malformed key exchange";
        return std::nullopt;
    }
    const auto clientKey = clientHello.subspan(4, 32);
    std::array<std::uint8_t, 32> pub{}, sec{};
    crypto_kx_keypair(pub.data(), sec.data());
    std::array<std::uint8_t, 32> rx{}, tx{};
    const bool ok = crypto_kx_server_session_keys(rx.data(), tx.data(), pub.data(), sec.data(), clientKey.data()) == 0;
    sodium_memzero(sec.data(), sec.size());
    if (!ok) {
        if (error)
            *error = "unusable exchange key";
        return std::nullopt;
    }
    ServerHandshakeResult result;
    result.reply.assign(kHelloMagic.begin(), kHelloMagic.end());
    result.reply.insert(result.reply.end(), pub.begin(), pub.end());
    result.reply.insert(result.reply.end(), identity.publicKey.begin(), identity.publicKey.end());
    const auto signedPart = transcript(clientKey, pub);
    std::array<std::uint8_t, 64> signature{};
    crypto_sign_detached(signature.data(), nullptr, signedPart.data(), signedPart.size(), identity.secretKey.data());
    result.reply.insert(result.reply.end(), signature.begin(), signature.end());
    result.channel = SecureChannel(rx, tx);
    sodium_memzero(rx.data(), rx.size());
    sodium_memzero(tx.data(), tx.size());
    return result;
}

} // namespace tg::net
