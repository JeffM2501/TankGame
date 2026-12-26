#pragma once

// Keeps the refresh token in the operating system's store for secrets:
// Windows Credential Manager, or the Secret Service on Linux (libsecret,
// loaded at run time, so it is optional: without it, signing in lasts until
// the game closes).

#include <optional>
#include <string>

namespace tg::online
{

class CredentialStore
{
public:
    // `target` names the secret, e.g. "TankGame:https://central.example.org".
    explicit CredentialStore(std::string target);

    [[nodiscard]] bool Available() const;
    bool Save(const std::string& secret);
    [[nodiscard]] std::optional<std::string> Load() const;
    bool Remove();

    [[nodiscard]] const std::string& GetTarget() const
    {
        return m_target;
    }

private:
    std::string m_target;
};

} // namespace tg::online
