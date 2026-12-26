#include "editor/PlayTest.h"

#include "core/Log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdlib>
#include <format>

namespace tg::editor
{

namespace
{

#ifdef _WIN32
constexpr const char* EXE = ".exe";
#else
constexpr const char* EXE = "";
#endif

// Colour codes, should a child's logger use them.
std::string WithoutEscapes(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] == '\x1b' && i + 1 < text.size() && text[i + 1] == '[')
        {
            i += 2;
            while (i < text.size() && !(text[i] >= '@' && text[i] <= '~'))
            {
                ++i;
            }
            continue;
        }
        out += text[i];
    }
    return out;
}

// spdlog's lines say their level in brackets.
std::string LevelOf(const std::string& line)
{
    if (line.find("[error]") != std::string::npos || line.find("[critical]") != std::string::npos)
    {
        return "error";
    }
    if (line.find("[warning]") != std::string::npos || line.find("[warn]") != std::string::npos)
    {
        return "warn";
    }
    return "info";
}

// The text after spdlog's "[time] [name] [level] ".
std::string MessageOf(const std::string& line)
{
    std::size_t at = 0;
    for (int field = 0; field < 3; ++field)
    {
        const auto open = line.find('[', at);
        const auto close = line.find("] ", open == std::string::npos ? at : open);
        if (open != at || close == std::string::npos)
        {
            break;
        }
        at = close + 2;
    }
    return line.substr(at);
}

std::string DefaultPlayerName()
{
    for (const char* var : {"USERNAME", "USER"})
    {
        if (const char* v = std::getenv(var); v && *v)
        {
            return v;
        }
    }
    return "Mapper";
}

} // namespace

PlayTest::PlayTest(std::shared_ptr<LogSink> log) : m_log(std::move(log))
{
    if (const char* base = SDL_GetBasePath())
    {
        m_binDir = base;
    }
    m_server.source = "server";
    m_client.source = "client";
}

PlayTest::~PlayTest()
{
    Stop();
}

PlayTest::Started PlayTest::Play(const std::filesystem::path& map, const PlayTestSettings& settings, std::string* error)
{
    Update();
    if (m_server.process && m_map == map && m_settings == settings)
    {
        // The server sees the save and reloads the room; the client follows.
        if (!m_client.process && m_listening)
        {
            StartClient();
        }
        else if (!m_client.process)
        {
            m_clientWanted = true;
        }
        SetState("Playing: the room reloads with each save");
        return Started::RELOADING;
    }
    Stop();
    // The server runs in the binaries' folder: give it the whole path.
    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(map, ec);
    m_map = map;
    m_settings = settings;
    if (m_settings.playerName.empty())
    {
        m_settings.playerName = DefaultPlayerName();
    }

    std::vector<std::string> args = {(m_binDir / (std::string("server") + EXE)).string(),
                                     "--no-auth",
                                     "--watch-maps",
                                     "--port",
                                     std::to_string(m_settings.port),
                                     "--room-name",
                                     "Play-test",
                                     "--map",
                                     (ec ? map : absolute).string(),
                                     "--mode",
                                     m_settings.mode,
                                     "--bots",
                                     std::to_string(m_settings.bots),
                                     "--bot-skill",
                                     m_settings.botSkill,
                                     "--workers",
                                     "1",
                                     "--debug-port", // the editor's script debugger (Debug panel)
                                     std::to_string(m_settings.port + 1)};
    if (m_settings.mode != "ffa")
    {
        args.push_back("--teams");
        args.push_back(std::to_string(std::clamp(m_settings.teams, 2, 4)));
    }
    if (!Start(m_server, args, error))
    {
        SetState("Not started: " + *error, true);
        return Started::FAILED;
    }
    m_listening = false;
    m_clientWanted = true;
    SetState(std::format("Server starting on port {}...", m_settings.port));
    return Started::SERVER;
}

void PlayTest::Stop()
{
    m_clientWanted = false;
    Kill(m_client, false);
    Kill(m_server, true);
    m_listening = false;
    if (!m_state.empty() && !m_stateBad)
    {
        SetState("Stopped");
    }
}

void PlayTest::Update()
{
    Pump(m_server);
    Pump(m_client);
    int code = 0;
    if (m_server.process && Reap(m_server, &code))
    {
        const std::string why = m_server.lastError.empty() ? std::format("it exited ({})", code) : m_server.lastError;
        if (!m_listening)
        {
            m_failure = why;
        }
        SetState("Server stopped: " + why, true);
        m_listening = false;
        m_clientWanted = false;
        Kill(m_client, false);
    }
    if (m_client.process && Reap(m_client, &code))
    {
        if (m_server.process)
        {
            SetState("Client closed; the server is still up (Play opens the client again)");
        }
    }
    if (m_server.process && m_listening && m_clientWanted && !m_client.process)
    {
        StartClient();
    }
}

bool PlayTest::Start(Child& child, const std::vector<std::string>& args, std::string* error)
{
    std::error_code ec;
    if (!std::filesystem::exists(args[0], ec))
    {
        *error = args[0] + " is not built";
        return false;
    }
    std::vector<const char*> argv;
    for (const std::string& a : args)
    {
        argv.push_back(a.c_str());
    }
    argv.push_back(nullptr);
    const std::string cwd = m_binDir.string();
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv.data());
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
    SDL_SetStringProperty(props, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, cwd.c_str());
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true); // no console window
    child.process = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    if (!child.process)
    {
        *error = std::string("could not start ") + args[0] + ": " + SDL_GetError();
        return false;
    }
    child.pending.clear();
    child.lastError.clear();
    std::string line;
    for (std::size_t i = 1; i < args.size(); ++i)
    {
        line += (args[i].find(' ') != std::string::npos ? "\"" + args[i] + "\"" : args[i]) + " ";
    }
    TG_INFO("play-test: started {} {}", child.source, line);
    return true;
}

void PlayTest::Pump(Child& child)
{
    if (!child.process)
    {
        return;
    }
    SDL_IOStream* out = SDL_GetProcessOutput(child.process);
    if (!out)
    {
        return;
    }
    char buffer[4096];
    while (true)
    {
        const std::size_t n = SDL_ReadIO(out, buffer, sizeof(buffer));
        if (n == 0)
        {
            break;
        }
        child.pending.append(buffer, n);
    }
    std::size_t newline;
    while ((newline = child.pending.find('\n')) != std::string::npos)
    {
        std::string raw = WithoutEscapes(child.pending.substr(0, newline));
        child.pending.erase(0, newline + 1);
        if (!raw.empty() && raw.back() == '\r')
        {
            raw.pop_back();
        }
        if (raw.empty())
        {
            continue;
        }
        LogLine line;
        line.level = LevelOf(raw);
        line.source = child.source;
        line.text = child.source + "  " + MessageOf(raw);
        if (line.level == "error")
        {
            child.lastError = MessageOf(raw);
        }
        if (&child == &m_server && raw.find("listening on UDP port") != std::string::npos)
        {
            m_listening = true;
            SetState(std::format("Server up on port {}; opening the client", m_settings.port));
        }
        if (m_log)
        {
            m_log->Add(std::move(line));
        }
    }
}

bool PlayTest::Reap(Child& child, int* exitCode)
{
    if (!child.process || !SDL_WaitProcess(child.process, false, exitCode))
    {
        return false;
    }
    Pump(child); // what it said last
    if (!child.pending.empty())
    {
        child.pending += '\n';
        Pump(child);
    }
    TG_INFO("play-test: the {} exited ({})", child.source, *exitCode);
    SDL_DestroyProcess(child.process);
    child.process = nullptr;
    return true;
}

void PlayTest::Kill(Child& child, bool politely)
{
    if (!child.process)
    {
        return;
    }
    int code = 0;
    if (politely)
    {
        // The server's console takes "quit": it stops cleanly.
        if (SDL_IOStream* in = SDL_GetProcessInput(child.process))
        {
            const char quit[] = "quit\n";
            SDL_WriteIO(in, quit, sizeof(quit) - 1);
            SDL_FlushIO(in);
        }
        for (int i = 0; i < 40 && !SDL_WaitProcess(child.process, false, &code); ++i)
        {
            SDL_Delay(25);
        }
    }
    if (!SDL_WaitProcess(child.process, false, &code))
    {
        SDL_KillProcess(child.process, true);
        SDL_WaitProcess(child.process, true, &code);
    }
    Pump(child);
    SDL_DestroyProcess(child.process);
    child.process = nullptr;
}

void PlayTest::StartClient()
{
    m_clientWanted = false;
    const std::vector<std::string> args = {(m_binDir / (std::string("client") + EXE)).string(),
                                           "--connect",
                                           std::format("127.0.0.1:{}", m_settings.port),
                                           "--no-auth",
                                           "--name",
                                           m_settings.playerName};
    std::string error;
    if (!Start(m_client, args, &error))
    {
        SetState("Client not started: " + error, true);
        return;
    }
    SetState("Playing: the room reloads with each save");
}

void PlayTest::SetState(std::string text, bool bad)
{
    m_state = std::move(text);
    m_stateBad = bad;
}

} // namespace tg::editor
