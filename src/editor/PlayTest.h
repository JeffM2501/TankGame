#pragma once

// The editor's play-test: a local no-auth server on the map being edited
// (watching it, so each save reloads the room) and the game client joined to
// it, both run as child processes whose output goes to the editor's log. The
// server takes the script debugger on the port after the game's.

#include "editor/LogSink.h"

#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct SDL_Process;

namespace tg::editor
{

struct PlayTestSettings
{
    std::string mode = "ffa"; // ffa, tdm or ctf
    int teams = 2;            // team modes: 2-4
    int bots = 2;
    std::string botSkill = "normal";
    std::string playerName;
    int port = 27660; // away from a playtest server on the default port
    bool operator==(const PlayTestSettings&) const = default;
};

class PlayTest
{
public:
    enum class Started
    {
        SERVER,
        RELOADING,
        FAILED
    };

    explicit PlayTest(std::shared_ptr<LogSink> log);
    ~PlayTest();
    PlayTest(const PlayTest&) = delete;
    PlayTest& operator=(const PlayTest&) = delete;

    // Plays the (just saved) map: starts the server, then the client once the
    // server listens. With the server already up on this map and these
    // settings, the save reloads its room: only a closed client is opened again.
    Started Play(const std::filesystem::path& map, const PlayTestSettings& settings, std::string* error);
    void Stop();
    // Each frame: takes the processes' output, opens the client once the server
    // listens, and notices processes that ended.
    void Update();

    [[nodiscard]] bool ServerRunning() const
    {
        return m_server.process != nullptr;
    }
    [[nodiscard]] bool ClientRunning() const
    {
        return m_client.process != nullptr;
    }
    // The server is up and taking players (and the script debugger, on port + 1).
    [[nodiscard]] bool ServerListening() const
    {
        return m_server.process && m_listening;
    }
    [[nodiscard]] int Port() const
    {
        return m_settings.port;
    }
    // Where it stands, for the panel ("" when nothing ran yet).
    [[nodiscard]] const std::string& GetState() const
    {
        return m_state;
    }
    [[nodiscard]] bool StateBad() const
    {
        return m_stateBad;
    }
    // Set once when the server stops before it listens (why, from its log).
    [[nodiscard]] std::string TakeFailure()
    {
        return std::exchange(m_failure, {});
    }

private:
    struct Child
    {
        SDL_Process* process = nullptr;
        std::string source;  // server or client
        std::string pending; // output not yet ending in a newline
        std::string lastError;
    };

    bool Start(Child& child, const std::vector<std::string>& args, std::string* error);
    void Pump(Child& child);                // output into the log
    bool Reap(Child& child, int* exitCode); // true once it ended (and is gone)
    void Kill(Child& child, bool politely);
    void StartClient();
    void SetState(std::string text, bool bad = false);

    std::shared_ptr<LogSink> m_log;
    std::filesystem::path m_binDir;
    Child m_server, m_client;
    std::filesystem::path m_map;
    PlayTestSettings m_settings;
    bool m_listening = false;
    bool m_clientWanted = false;
    std::string m_state;
    bool m_stateBad = false;
    std::string m_failure;
};

} // namespace tg::editor
