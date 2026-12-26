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

#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace tg::online
{

CredentialStore::CredentialStore(std::string target) : m_target(std::move(target))
{
}

#ifdef _WIN32

namespace
{

std::wstring Wide(const std::string& utf8)
{
    if (utf8.empty())
    {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

} // namespace

bool CredentialStore::Available() const
{
    return true;
}

bool CredentialStore::Save(const std::string& secret)
{
    std::wstring target = Wide(m_target);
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

std::optional<std::string> CredentialStore::Load() const
{
    PCREDENTIALW credential = nullptr;
    if (!CredReadW(Wide(m_target).c_str(), CRED_TYPE_GENERIC, 0, &credential))
    {
        return std::nullopt;
    }
    const std::unique_ptr<CREDENTIALW, decltype(&CredFree)> owner(credential, &CredFree);
    return std::string(reinterpret_cast<const char*>(credential->CredentialBlob), credential->CredentialBlobSize);
}

bool CredentialStore::Remove()
{
    return CredDeleteW(Wide(m_target).c_str(), CRED_TYPE_GENERIC, 0) != FALSE || GetLastError() == ERROR_NOT_FOUND;
}

#else

// libsecret's API, declared here so the game builds and runs without it.
namespace
{

struct SecretSchemaAttribute
{
    const char* name;
    int type; // SECRET_SCHEMA_ATTRIBUTE_STRING = 0
};
struct SecretSchema
{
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

struct Libsecret
{
    StoreFn store = nullptr;
    LookupFn lookup = nullptr;
    ClearFn clear = nullptr;
    FreeFn free = nullptr;
    ErrorFreeFn errorFree = nullptr;
    bool ok = false;
};

const Libsecret& GetLibsecret()
{
    static const Libsecret lib = []
    {
        Libsecret l;
        void* handle = dlopen("libsecret-1.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!handle)
        {
            return l;
        }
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

const SecretSchema SCHEMA = {"org.tankgame.Session",
                             0,
                             {{"target", 0}, {nullptr, 0}},
                             0,
                             nullptr,
                             nullptr,
                             nullptr,
                             nullptr,
                             nullptr,
                             nullptr,
                             nullptr};

void DropError(GError* error)
{
    if (error && GetLibsecret().errorFree)
    {
        GetLibsecret().errorFree(error);
    }
}

} // namespace

bool CredentialStore::Available() const
{
    return GetLibsecret().ok;
}

bool CredentialStore::Save(const std::string& secret)
{
    if (!Available())
    {
        return false;
    }
    GError* error = nullptr;
    const std::string label = "TankGame sign-in (" + m_target + ")";
    const int ok = GetLibsecret().store(&SCHEMA, nullptr, label.c_str(), secret.c_str(), nullptr, &error, "target",
                                        m_target.c_str(), nullptr);
    const bool failed = error != nullptr;
    DropError(error);
    return ok != 0 && !failed;
}

std::optional<std::string> CredentialStore::Load() const
{
    if (!Available())
    {
        return std::nullopt;
    }
    GError* error = nullptr;
    char* secret = GetLibsecret().lookup(&SCHEMA, nullptr, &error, "target", m_target.c_str(), nullptr);
    DropError(error);
    if (!secret)
    {
        return std::nullopt;
    }
    std::string out(secret);
    GetLibsecret().free(secret);
    return out;
}

bool CredentialStore::Remove()
{
    if (!Available())
    {
        return false;
    }
    GError* error = nullptr;
    GetLibsecret().clear(&SCHEMA, nullptr, &error, "target", m_target.c_str(), nullptr);
    const bool failed = error != nullptr;
    DropError(error);
    return !failed;
}

#endif

} // namespace tg::online
