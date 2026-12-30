// Dedicated server: hosts a lobby and game rooms (each an authoritative World)
// over one ENet port. Rooms come from --config FILE, or from the flags (one room
// beside the lobby, where newcomers land).

#include "core/FixedTimestep.h"
#include "core/CrashReport.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Version.h"
#include "game/Protocol.h"
#include "game/RoomManager.h"
#include "game/ScriptDebug.h"
#include "game/ServerRoom.h"
#include "net/Net.h"
#include "net/Ticket.h"
#include "net/Transport.h"
#include "online/Pkce.h"
#include "online/ServerCentral.h"
#include "online/WebServerTransport.h"
#include "script/Program.h"
#include "sim/RoomScripts.h"
#include "sim/SimConfig.h"

#include <sodium.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <charconv>
#include <format>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <string_view>
#include <vector>

#ifndef _WIN32
#include <poll.h>
#include <unistd.h>
#endif

namespace
{

std::atomic<bool> g_quit{false};

// Lines typed at the server's console, read on a thread of their own.
std::mutex g_consoleMutex;
std::deque<std::string> g_consoleLines;

void AddConsoleLine(std::string line)
{
    if (!line.empty() && line.back() == '\r')
    {
        line.pop_back();
    }
    const std::lock_guard lock(g_consoleMutex);
    g_consoleLines.push_back(std::move(line));
}

void PollConsole()
{
#ifdef _WIN32
    std::string line;
    while (std::getline(std::cin, line))
    {
        AddConsoleLine(std::move(line));
    }
#else
    // Never blocked in a read: glibc's exit() waits for a thread that is
    // reading stdin, so a server whose console stays open (a pipe) would hang.
    std::string text;
    while (!g_quit)
    {
        pollfd in{STDIN_FILENO, POLLIN, 0};
        if (::poll(&in, 1, 200) <= 0)
        {
            continue; // nothing typed, or a signal
        }
        char buffer[1024];
        const ssize_t n = ::read(STDIN_FILENO, buffer, sizeof(buffer));
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
        {
            continue;
        }
        if (n <= 0)
        {
            break; // closed
        }
        text.append(buffer, static_cast<std::size_t>(n));
        for (std::size_t end = text.find('\n'); end != std::string::npos; end = text.find('\n'))
        {
            AddConsoleLine(text.substr(0, end));
            text.erase(0, end + 1);
        }
    }
    if (!text.empty())
    {
        AddConsoleLine(std::move(text)); // a last line without its end
    }
#endif
}

void OnSignal(int)
{
    g_quit = true;
}

struct Options
{
    std::uint16_t port = tg::net::DEFAULT_PORT;
    std::uint64_t maxTicks = 0; // 0 = run until Ctrl+C
    std::string map = "proving_ground";
    int bots = 0;
    int minPlayers = 0;     // bots fill the room up to this many while anyone is playing
    std::string botLoadout; // preset or chassis id; empty = cycle through all
    tg::game::BotSkill botSkill = tg::game::BotSkill::NORMAL;
    int teams = 0; // 0 = the mode's default (2 for team modes)
    bool friendlyFire = false;
    std::string mode;    // ffa, tdm, ctf; empty = tdm (ffa with --teams 1)
    int scoreLimit = -1; // -1 = defs/modes.json default, 0 = none
    double timeLimitMinutes = -1.0;
    std::vector<std::string> scripts; // room overrides, layered over the mode's and the map's scripts
    std::uint32_t contentKBps = 256;  // per client
    std::string testCrash;            // --test-crash: how
    std::size_t maxPerAddress = tg::net::DEFAULT_MAX_PER_ADDRESS; // connections from one IP address
    std::string config;                                           // server config file; empty = one room from the flags
    std::string identity = "server_identity.key";                 // the server's private key (made on first start)
    std::string dmContacts = "dm_contacts.json";                  // the seasonal DM list (with --central)
    std::string roomName = "Main";                                // the flags' room
    std::string lobbyMap = "proving_ground";
    tg::net::LinkSimulation link;
    int workers = -1;    // threads ticking rooms beside the network thread; -1 = one per core, less one
    std::string central; // the account service; players need join tickets from it
    bool noAuth = false; // no account service: anyone joins under any name
    std::string serverName = "TankGame Server"; // as listed
    std::string publicHost;                     // where players reach this server; empty: the address the service sees
    std::uint16_t webPort = 0;                  // WebSockets for browser players, on this computer only; 0: none
    std::string webUrl;                         // where browsers reach that port: wss://HOST/PATH
    bool watchMaps = false;                     // reload a room when its map file is saved (the editor's play-test)
    std::uint16_t debugPort = 0;                // script debugging for the editor (no-auth only); 0: none
    bool verbose = false;
};

template <class T>
bool ParseNumber(std::string_view text, T& out)
{
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc{} && ptr == text.data() + text.size();
}

bool ParseOptions(int argc, char** argv, Options& opt)
{
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == "--port" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.port))
            {
                return false;
            }
        }
        else if (arg == "--content-rate" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.contentKBps) || opt.contentKBps == 0)
            {
                return false;
            }
        }
        else if (arg == "--max-per-address" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.maxPerAddress) || opt.maxPerAddress == 0)
            {
                return false;
            }
        }
        else if (arg == "--test-crash" && hasValue)
        {
            opt.testCrash = argv[++i];
        }
        else if (arg == "--ticks" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.maxTicks))
            {
                return false;
            }
        }
        else if (arg == "--map" && hasValue)
        {
            opt.map = argv[++i];
        }
        else if (arg == "--bots" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.bots))
            {
                return false;
            }
        }
        else if (arg == "--min-players" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.minPlayers) || opt.minPlayers < 0 ||
                opt.minPlayers >= tg::sim::MAX_PLAYERS_PER_ROOM)
            {
                return false;
            }
        }
        else if (arg == "--bot-loadout" && hasValue)
        {
            opt.botLoadout = argv[++i];
        }
        else if (arg == "--bot-skill" && hasValue)
        {
            const auto skill = tg::game::ParseBotSkill(argv[++i]);
            if (!skill)
            {
                return false;
            }
            opt.botSkill = *skill;
        }
        else if (arg == "--teams" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.teams) || opt.teams < 1 || opt.teams > 4)
            {
                return false;
            }
        }
        else if (arg == "--mode" && hasValue)
        {
            opt.mode = argv[++i];
        }
        else if (arg == "--score-limit" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.scoreLimit) || opt.scoreLimit < 0)
            {
                return false;
            }
        }
        else if (arg == "--time-limit" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.timeLimitMinutes) || opt.timeLimitMinutes < 0.0)
            {
                return false;
            }
        }
        else if (arg == "--workers" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.workers) || opt.workers < 0 || opt.workers > 64)
            {
                return false;
            }
        }
        else if (arg == "--config" && hasValue)
        {
            opt.config = argv[++i];
        }
        else if (arg == "--central" && hasValue)
        {
            opt.central = argv[++i];
        }
        else if (arg == "--no-auth")
        {
            opt.noAuth = true;
        }
        else if (arg == "--server-name" && hasValue)
        {
            opt.serverName = argv[++i];
        }
        else if (arg == "--public-host" && hasValue)
        {
            opt.publicHost = argv[++i];
        }
        else if (arg == "--web-port" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.webPort) || opt.webPort == 0)
            {
                return false;
            }
        }
        else if (arg == "--web-url" && hasValue)
        {
            opt.webUrl = argv[++i];
        }
        else if (arg == "--identity" && hasValue)
        {
            opt.identity = argv[++i];
        }
        else if (arg == "--dm-contacts" && hasValue)
        {
            opt.dmContacts = argv[++i];
        }
        else if (arg == "--room-name" && hasValue)
        {
            opt.roomName = argv[++i];
        }
        else if (arg == "--lobby-map" && hasValue)
        {
            opt.lobbyMap = argv[++i];
        }
        else if (arg == "--script" && hasValue)
        {
            opt.scripts.push_back(argv[++i]);
        }
        else if (arg == "--watch-maps")
        {
            opt.watchMaps = true;
        }
        else if (arg == "--debug-port" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.debugPort) || opt.debugPort == 0)
            {
                return false;
            }
        }
        else if (arg == "--friendly-fire")
        {
            opt.friendlyFire = true;
        }
        else if (arg == "--sim-latency" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.link.latencyMs))
            {
                return false;
            }
        }
        else if (arg == "--sim-jitter" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.link.jitterMs))
            {
                return false;
            }
        }
        else if (arg == "--sim-loss" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.link.lossPercent))
            {
                return false;
            }
        }
        else if (arg == "-v" || arg == "--verbose")
        {
            opt.verbose = true;
        }
        else
        {
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    Options opt;
    const bool parsed = ParseOptions(argc, argv, opt);
    if (parsed && opt.central.empty() == !opt.noAuth)
    {
        std::fputs(opt.noAuth
                       ? "server: --central and --no-auth don't go together\n"
                       : "server: say how players sign in: --central URL (the account service checks them) or\n"
                         "        --no-auth (a local server: anyone joins under any name, and it isn't listed)\n",
                   stderr);
        return 2;
    }
    if (parsed && !opt.webUrl.empty())
    {
        std::string why;
        if (opt.webPort == 0)
        {
            why = "it needs --web-port, the port it leads to";
        }
        else if (tg::online::CheckWebUrl(opt.webUrl, &why) && !opt.publicHost.empty() &&
                 tg::online::ServiceHost(opt.webUrl) != opt.publicHost)
        {
            why = "it must be on this server's --public-host"; // the account service lists no other
        }
        if (!why.empty())
        {
            std::fprintf(stderr, "server: --web-url %s: %s\n", opt.webUrl.c_str(), why.c_str());
            return 2;
        }
    }
    if (parsed && opt.debugPort != 0 && !opt.noAuth)
    {
        std::fputs("server: --debug-port is for a local server: it needs --no-auth (script debugging pauses rooms)\n",
                   stderr);
        return 2;
    }
    if (!parsed)
    {
        std::fputs("usage: server --central URL [--server-name NAME] [--public-host HOST] | --no-auth\n"
                   "       server [--port N] [--workers N] [--config FILE]   (rooms from a config file; see "
                   "game/RoomManager.h)\n"
                   "       server [--port N] [--room-name NAME] [--lobby-map NAME|FILE] [--map NAME|FILE] [--mode "
                   "ffa|tdm|ctf] [--teams 1-4] [--friendly-fire]\n"
                   "              [--score-limit N] [--time-limit MINUTES]   (0 = no limit)\n"
                   "              [--bots N] [--bot-loadout PRESET|CHASSIS] [--bot-skill training|easy|normal|hard] "
                   "[--ticks N]\n"
                   "              [--min-players N]   (bots fill the room up to N while anyone is playing)\n"
                   "              [--script NAME|FILE]...   (room rules layered over the mode's and map's scripts)\n"
                   "              [--content-rate KB/S]   (map downloads, per client; default 256)\n"
                   "              [--max-per-address N]   (connections from one IP address; default 8)\n"
                   "              [--web-port N] [--web-url wss://HOST/PATH]   (players in browsers: a WebSocket port on "
                   "this computer,\n"
                   "              and the address a web server passes on to it; docs/WEB.md)\n"
                   "              [--identity FILE]   (the server's private key; made if missing; default "
                   "server_identity.key)\n"
                   "              [--dm-contacts FILE]   (who may DM whom this season, with --central; default "
                   "dm_contacts.json)\n"
                   "              [--watch-maps]   (reload a room when its JSON map file or a script of it is saved)\n"
                   "              [--debug-port N]   (script debugging for the editor; --no-auth only)\n"
                   "              [--test-crash access|throw|abort|overflow|thread]   (crash, to try the crash "
                   "reports)\n"
                   "              [--sim-latency MS] [--sim-jitter MS] [--sim-loss PERCENT] [-v]\n",
                   stderr);
        return 2;
    }
    tg::log::Init("server", opt.verbose);
    TG_INFO("{} server {} ({}), protocol {}", tg::GAME_NAME, tg::VERSION_STRING, tg::sim::BuildInfo(),
            tg::net::PROTOCOL_VERSION);
    tg::crash::OnPurpose(opt.testCrash);

    const auto dataDir = tg::FindDataDir();
    if (!dataDir)
    {
        TG_ERROR("data/ directory not found (set TANKGAME_DATA)");
        return 1;
    }
    std::string error;
    const auto defs = tg::sim::LoadDefs(*dataDir, &error);
    if (!defs)
    {
        TG_ERROR("{}", error);
        return 1;
    }

    // The rooms: from the config file, or the lobby plus one room from the flags.
    tg::game::ServerConfig config;
    if (!opt.config.empty())
    {
        auto loaded = tg::game::LoadServerConfig(opt.config, &error);
        if (!loaded)
        {
            TG_ERROR("{}", error);
            return 1;
        }
        config = std::move(*loaded);
        TG_INFO("config: {}", opt.config);
    }
    else
    {
        config.lobby.map = opt.lobbyMap;
        config.contentBytesPerSecond = opt.contentKBps * 1024;
        tg::game::RoomSpec room;
        room.name = opt.roomName;
        room.map = opt.map;
        if (!opt.mode.empty())
        {
            const auto mode = tg::sim::ParseMode(opt.mode);
            if (!mode)
            {
                TG_ERROR("unknown mode '{}' (ffa, tdm, ctf or lobby)", opt.mode);
                return 2;
            }
            room.mode = *mode;
        }
        room.teams = opt.teams;
        room.friendlyFire = opt.friendlyFire;
        if (opt.scoreLimit >= 0)
        {
            room.scoreLimit = opt.scoreLimit;
        }
        if (opt.timeLimitMinutes >= 0.0)
        {
            room.timeLimit = static_cast<float>(opt.timeLimitMinutes * 60.0);
        }
        room.bots = opt.bots;
        room.minPlayers = opt.minPlayers;
        room.botLoadout = opt.botLoadout;
        room.botSkill = opt.botSkill;
        room.scripts = opt.scripts;
        config.rooms.push_back(std::move(room));
        config.landing = opt.roomName;
    }
    const std::size_t workers =
        opt.workers >= 0 ? static_cast<std::size_t>(opt.workers) : tg::WorkerPool::DefaultThreads();
    tg::game::RoomManager rooms(*defs, *dataDir, workers);
    if (!rooms.Configure(config, &error))
    {
        TG_ERROR("{}", error);
        return 1;
    }
    for (std::size_t i = 0; i < rooms.RoomCount(); ++i)
    {
        const tg::game::HostedRoom& r = rooms.GetRoom(i);
        TG_INFO("room '{}':", r.Name());
        for (const std::string& line : r.Description())
        {
            TG_INFO("  {}", line);
        }
    }
    TG_INFO("newcomers go to '{}'", config.landing.empty() ? tg::game::LOBBY_NAME : config.landing);
    if (opt.watchMaps)
    {
        rooms.SetWatchMaps(true);
        TG_INFO("watching map files: a room reloads when its map is saved");
    }
    const tg::game::PlayerRoomRules& playerRules = rooms.PlayerRules();
    if (playerRules.enabled)
    {
        TG_INFO("players may open up to {} rooms ({} each) on {} map{}, up to {} bots; empty ones close after {:.0f} s",
                playerRules.maxRooms, playerRules.perPlayer, playerRules.maps.size(),
                playerRules.maps.size() == 1 ? "" : "s", playerRules.maxBots, playerRules.closeAfter);
    }
    else
    {
        TG_INFO("players may not open rooms");
    }

    // The key players' clients remember this server by. Keep the file
    // private: whoever has it can pass for this server.
    std::string keyError;
    bool keyCreated = false;
    const auto identity = tg::net::LoadOrCreateIdentity(opt.identity, &keyError, &keyCreated);
    if (!identity)
    {
        TG_ERROR("server identity: {}", keyError);
        return 1;
    }
    TG_INFO("{} identity key {}; fingerprint {}", keyCreated ? "made a new" : "loaded the", opt.identity,
            tg::net::Fingerprint(identity->publicKey));

    tg::net::EnetLibrary enet;
    tg::net::EnetServerTransport transport;
    transport.SetIdentity(*identity);
    const std::size_t maxRooms = rooms.RoomCount() + (playerRules.enabled ? playerRules.maxRooms : 0);
    const auto peers = std::min<std::size_t>(4095, maxRooms * tg::sim::MAX_PLAYERS_PER_ROOM);
    if (!enet.Ok() || !transport.Listen(opt.port, peers, opt.maxPerAddress))
    {
        TG_ERROR("failed to listen on UDP port {}", opt.port);
        return 1;
    }
    if (opt.link.Enabled())
    {
        transport.SetLinkSimulation(opt.link);
        TG_WARN("link simulation: {} ms latency, {} ms jitter, {}% loss", opt.link.latencyMs, opt.link.jitterMs,
                opt.link.lossPercent);
    }
    TG_INFO("listening on UDP port {} at {} ticks/s; rooms tick on {} worker thread{} beside this one", opt.port,
            tg::sim::TICK_RATE, rooms.WorkerCount(), rooms.WorkerCount() == 1 ? "" : "s");

    // Players in browsers come by WebSocket, beside the others.
    std::unique_ptr<tg::online::WebServerTransport> web;
    if (opt.webPort != 0)
    {
        tg::online::WebServerTransport::Config wc;
        wc.identity = *identity;
        wc.port = opt.webPort;
        wc.maxConnections = std::min<std::size_t>(peers, 256);
        wc.maxPerAddress = opt.maxPerAddress;
        if (opt.webUrl.starts_with("wss://"))
        {
            wc.origin = "https" + opt.webUrl.substr(3, opt.webUrl.find('/', 6) - 3);
        }
        wc.newPeerId = [&transport]
        {
            return transport.NewPeerId();
        };
        web = std::make_unique<tg::online::WebServerTransport>(std::move(wc));
        std::string why;
        if (!web->Listen(&why))
        {
            TG_ERROR("failed to listen for browser players on TCP port {}: {}", opt.webPort, why);
            return 1;
        }
        if (opt.link.Enabled())
        {
            TG_WARN("the link simulation doesn't cover players in browsers");
        }
        TG_INFO("listening for browser players on 127.0.0.1:{}{}", opt.webPort,
                opt.webUrl.empty() ? std::string() : ", reached at " + opt.webUrl);
    }
    const auto transportOf = [&](std::uint32_t peerId) -> tg::net::ServerTransport&
    {
        if (web && web->Has(peerId))
        {
            return *web;
        }
        return transport;
    };

    // Who may join: players with a join ticket from the account service, or
    // (--no-auth) anyone, under any name.
    tg::net::TicketChecker tickets(identity->publicKey);
    std::unique_ptr<tg::online::ServerCentral> central;
    if (opt.noAuth)
    {
        TG_WARN("no-auth: anyone may join under any name; not listed, and players must choose \"local server, no "
                "auth\" to join");
    }
    else
    {
        std::string why;
        const auto url = tg::online::CheckServiceUrl(opt.central, &why);
        if (!url)
        {
            TG_ERROR("--central {}: {}", opt.central, why);
            return 2;
        }
        tg::online::ServerCentral::Config cc;
        cc.serviceUrl = *url;
        cc.identity = *identity;
        cc.name = opt.serverName;
        cc.host = opt.publicHost;
        cc.port = opt.port;
        cc.webUrl = opt.webUrl;
        central = std::make_unique<tg::online::ServerCentral>(std::move(cc));
        central->Start();
        rooms.RequireTickets(&tickets);
        TG_INFO("players sign in through the account service at {}", *url);
        std::string contactsError;
        auto contacts = tg::game::LoadDmContacts(opt.dmContacts, &contactsError);
        if (!contacts)
        {
            TG_ERROR("{}", contactsError);
            return 2;
        }
        rooms.SetDmContacts(std::move(*contacts));
    }
    std::unique_ptr<tg::game::ScriptDebugServer> debug;
    if (opt.debugPort != 0)
    {
        debug = std::make_unique<tg::game::ScriptDebugServer>(rooms, *dataDir);
        if (!debug->Listen(opt.debugPort, *identity))
        {
            TG_ERROR("failed to listen for the script debugger on UDP port {}", opt.debugPort);
            return 1;
        }
        TG_WARN("script debugging on UDP port {}: an editor there can pause this server's rooms", opt.debugPort);
    }
    double lastFigures = -1e9;
    double lastContactsSave = tg::MonotonicSeconds();
    const auto saveContacts = [&]
    {
        if (!rooms.TakeDmContactsChanged())
        {
            return;
        }
        std::string why;
        if (!tg::game::SaveDmContacts(opt.dmContacts, rooms.GetDmContacts(), &why))
        {
            TG_WARN("{}", why);
        }
    };

    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);

    // Operator commands typed at the console (help lists them). On Windows the
    // thread blocks reading, so it is left to end with the process.
    std::thread console(PollConsole);
#ifdef _WIN32
    console.detach();
#endif
    TG_INFO("type help for the console commands");

    tg::FixedTimestep clock(tg::sim::TICK_RATE);
    double last = tg::MonotonicSeconds();
    std::vector<tg::net::TransportEvent> events;

    while (!g_quit)
    {
        // Sleep in the network wait until the next tick is due (1 ms granularity).
        events.clear();
        const double waitMs = clock.TimeUntilNextTick() * 1000.0;
        transport.Poll(events, waitMs > 1.0 ? static_cast<std::uint32_t>(waitMs) : 0);
        if (web)
        {
            web->Poll(events);
        }
        for (auto& ev : events)
        {
            switch (ev.type)
            {
            case tg::net::TransportEvent::Type::CONNECTED:
            {
                tg::net::PublicKey key{};
                if (ev.bytes.size() == key.size())
                {
                    std::copy(ev.bytes.begin(), ev.bytes.end(), key.begin());
                }
                rooms.OnConnect(ev.peerId, key, transportOf(ev.peerId).AddressOf(ev.peerId));
                break;
            }
            case tg::net::TransportEvent::Type::DISCONNECTED:
                rooms.OnDisconnect(ev.peerId);
                break;
            case tg::net::TransportEvent::Type::PACKET:
                rooms.OnPacket(ev.peerId, ev.bytes);
                break;
            }
        }

        std::deque<std::string> typed;
        {
            const std::lock_guard lock(g_consoleMutex);
            typed.swap(g_consoleLines);
        }
        for (const std::string& line : typed)
        {
            const auto first = line.find_first_not_of(' ');
            if (first != std::string::npos && (line.substr(first) == "quit" || line.substr(first) == "stop"))
            {
                g_quit = true;
                continue;
            }
            for (const std::string& out : rooms.RunCommand(line))
            {
                TG_INFO("> {}", out);
            }
        }

        const double now = tg::MonotonicSeconds();
        const int ticks = clock.Advance(now - last);
        last = now;
        if (ticks > 0)
        {
            for (const tg::net::PeerStats& s : transport.Stats())
            {
                rooms.SetLink(s.peerId, {s.pingMs, s.jitterMs, s.queuedBytes});
            }
            for (const tg::net::PeerStats& s : web ? web->Stats() : std::vector<tg::net::PeerStats>{})
            {
                rooms.SetLink(s.peerId, {s.pingMs, s.jitterMs, s.queuedBytes});
            }
        }
        for (int i = 0; i < ticks; ++i)
        {
            rooms.Tick();
        }
        for (const tg::game::MatchResult& result : rooms.TakeResults())
        {
            if (!central)
            {
                continue; // only signed-in players' matches are kept, so none here
            }
            std::array<std::uint8_t, 16> reportId{};
            randombytes_buf(reportId.data(), reportId.size());
            const auto ended =
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                    .count();
            TG_INFO("[{}] reporting the match ({} signed-in players) to the account service", result.room,
                    result.players.size());
            central->ReportResult(tg::game::MatchReportJson(result, reportId, ended));
        }

        if (central)
        {
            if (auto keys = central->TakeKeys())
            {
                tickets.SetKeys(std::move(*keys));
            }
            if (rooms.TakeKeysWanted())
            {
                central->WantKeys();
            }
            rooms.SetSeason(central->Season());
            if (auto tiers = central->TakeTiers())
            {
                rooms.SetRankTiers(std::move(*tiers));
            }
            if (auto sanctions = central->TakeSanctions())
            {
                rooms.SetSanctions(tg::game::ParseSanctions(*sanctions));
            }
            for (const tg::game::PlayerReport& report : rooms.TakeReports())
            {
                central->ReportPlayer(tg::game::PlayerReportJson(report));
            }
            if (now - lastContactsSave >= 30.0)
            {
                lastContactsSave = now;
                saveContacts();
            }
            if (now - lastFigures >= 5.0)
            { // the heartbeat's figures, kept fresh
                lastFigures = now;
                tg::online::ServerFigures figures;
                for (std::size_t i = 0; i < rooms.RoomCount(); ++i)
                {
                    const tg::game::HostedRoom& r = rooms.GetRoom(i);
                    tg::online::RoomFigures room;
                    room.name = r.Name();
                    room.map = r.GetConfig().mapName;
                    room.mode = tg::sim::ModeId(r.GetConfig().mode);
                    room.players = static_cast<int>(r.GetRoom().PlayerCount());
                    room.maxPlayers = static_cast<int>(tg::sim::MAX_PLAYERS_PER_ROOM);
                    figures.players += room.players;
                    figures.rooms.push_back(std::move(room));
                }
                figures.maxPlayers = static_cast<int>(peers);
                figures.accounts = rooms.Accounts();
                central->SetFigures(std::move(figures));
            }
        }

        if (debug)
        {
            debug->Poll(now);
        }
        for (const auto& packet : rooms.TakeOutgoing())
        {
            tg::net::ServerTransport& to = transportOf(packet.clientId);
            to.Send(packet.clientId, packet.bytes, packet.reliable);
            if (packet.disconnectAfter)
            {
                to.DisconnectLater(packet.clientId);
            }
        }
        transport.Flush();
        if (web)
        {
            web->Flush();
        }

        if (ticks > 0 && clock.TickCount() % (60 * 60) == 0)
        {
            for (std::size_t i = 0; i < rooms.RoomCount(); ++i)
            {
                const tg::game::ServerRoom& r = rooms.GetRoom(i).GetRoom();
                TG_INFO("[{}] tick {}: {} players, {} tanks", rooms.GetRoom(i).Name(), clock.TickCount(),
                        r.PlayerCount(), r.GetWorld().Tanks().size());
            }
        }
        if (opt.maxTicks != 0 && clock.TickCount() >= opt.maxTicks)
        {
            break;
        }
    }

    TG_INFO("shutting down after {} ticks", clock.TickCount());
    if (central)
    {
        saveContacts();
    }
    central.reset();
    transport.Shutdown();
    g_quit = true; // --ticks ends the loop without it
    if (console.joinable())
    {
        console.join();
    }
    return 0;
}
