#include "online/CredentialStore.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincred.h>
#else
#include <dlfcn.h>
#endif

#include <mutex>
#include <utility>
#include <vector>

namespace tg::online {

CredentialStore::CredentialStore(std::string target) : m_target(std::move(target)) {}

#ifdef _WIN32

namespace {

std::wstring wide(const std::string& utf8)
{
    if (utf8.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

} // namespace

bool CredentialStore::available() const
{
    return true;
}

bool CredentialStore::save(const std::string& secret)
{
    std::wstring target = wide(m_target);
    std::wstring user = L"TankGame";
    std::vector<BYTE> blob(secret.begin(), secret.end());
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = target.data();
    credential.CredentialBlobSize = static_cast<DWORD>(blob.size());
    credential.CredentialBlob = blob.data();
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE; // this user, this machine
    credential.UserName = user.data();
    const bool ok = CredWriteW(&credential, 0) != FALSE;
    SecureZeroMemory(blob.data(), blob.size());
    return ok;
}

std::optional<std::string> CredentialStore::load() const
{
    PCREDENTIALW credential = nullptr;
    if (!CredReadW(wide(m_target).c_str(), CRED_TYPE_GENERIC, 0, &credential))
        return std::nullopt;
    std::string secret(reinterpret_cast<const char*>(credential->CredentialBlob), credential->CredentialBlobSize);
    CredFree(credential);
    return secret;
}

bool CredentialStore::remove()
{
    return CredDeleteW(wide(m_target).c_str(), CRED_TYPE_GENERIC, 0) != FALSE || GetLastError() == ERROR_NOT_FOUND;
}

#else

// libsecret's API, declared here so the game builds and runs without it.
namespace {

struct SecretSchemaAttribute {
    const char* name;
    int type; // SECRET_SCHEMA_ATTRIBUTE_STRING = 0
};
struct SecretSchema {
    const char* name;
    int flags; // SECRET_SCHEMA_NONE = 0
    SecretSchemaAttribute attributes[32];
    int reserved;
    void* reserved1;
    void* reserved2;
    void* reserved3;
    void* reserved4;
    void* reserved5;
    void* reserved6;
    void* reserved7;
};
struct GError;

using StoreFn = int (*)(const SecretSchema*, const char*, const char*, const char*, void*, GError**, ...);
using LookupFn = char* (*)(const SecretSchema*, void*, GError**, ...);
using ClearFn = int (*)(const SecretSchema*, void*, GError**, ...);
using FreeFn = void (*)(char*);
using ErrorFreeFn = void (*)(GError*);

struct Libsecret {
    StoreFn store = nullptr;
    LookupFn lookup = nullptr;
    ClearFn clear = nullptr;
    FreeFn free = nullptr;
    ErrorFreeFn errorFree = nullptr;
    bool ok = false;
};

const Libsecret& libsecret()
{
    static const Libsecret lib = [] {
        Libsecret l;
        void* handle = dlopen("libsecret-1.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!handle)
            return l;
        l.store = reinterpret_cast<StoreFn>(dlsym(handle, "secret_password_store_sync"));
        l.lookup = reinterpret_cast<LookupFn>(dlsym(handle, "secret_password_lookup_sync"));
        l.clear = reinterpret_cast<ClearFn>(dlsym(handle, "secret_password_clear_sync"));
        l.free = reinterpret_cast<FreeFn>(dlsym(handle, "secret_password_free"));
        l.errorFree = reinterpret_cast<ErrorFreeFn>(dlsym(handle, "g_error_free"));
        l.ok = l.store && l.lookup && l.clear && l.free;
        return l;
    }();
    return lib;
}

const SecretSchema kSchema = {"org.tankgame.Session", 0, {{"target", 0}, {nullptr, 0}}, 0,
                              nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};

void dropError(GError* error)
{
    if (error && libsecret().errorFree)
        libsecret().errorFree(error);
}

} // namespace

bool CredentialStore::available() const
{
    return libsecret().ok;
}

bool CredentialStore::save(const std::string& secret)
{
    if (!available())
        return false;
    GError* error = nullptr;
    const std::string label = "TankGame sign-in (" + m_target + ")";
    const int ok = libsecret().store(&kSchema, nullptr, label.c_str(), secret.c_str(), nullptr, &error, "target",
                                     m_target.c_str(), nullptr);
    const bool failed = error != nullptr;
    dropError(error);
    return ok != 0 && !failed;
}

std::optional<std::string> CredentialStore::load() const
{
    if (!available())
        return std::nullopt;
    GError* error = nullptr;
    char* secret = libsecret().lookup(&kSchema, nullptr, &error, "target", m_target.c_str(), nullptr);
    dropError(error);
    if (!secret)
        return std::nullopt;
    std::string out(secret);
    libsecret().free(secret);
    return out;
}

bool CredentialStore::remove()
{
    if (!available())
        return false;
    GError* error = nullptr;
    libsecret().clear(&kSchema, nullptr, &error, "target", m_target.c_str(), nullptr);
    const bool failed = error != nullptr;
    dropError(error);
    return !failed;
}

#endif

} // namespace tg::online
