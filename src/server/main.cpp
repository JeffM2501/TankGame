// Dedicated server: hosts a lobby and game rooms (each an authoritative World)
// over one ENet port. Rooms come from --config FILE, or from the flags (one room
// beside the lobby, where newcomers land).

#include "core/FixedTimestep.h"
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
#include "script/Program.h"
#include "sim/RoomScripts.h"
#include "sim/SimConfig.h"

#include <sodium.h>

#include <algorithm>
#include <atomic>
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

namespace {

std::atomic<bool> g_quit{false};

// Lines typed at the server's console, read on a thread of their own.
std::mutex g_consoleMutex;
std::deque<std::string> g_consoleLines;

void readConsole()
{
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const std::lock_guard lock(g_consoleMutex);
        g_consoleLines.push_back(std::move(line));
    }
}

void onSignal(int)
{
    g_quit = true;
}

struct Options {
    std::uint16_t port = tg::net::kDefaultPort;
    std::uint64_t maxTicks = 0; // 0 = run until Ctrl+C
    std::string map = "proving_ground";
    int bots = 0;
    std::string botLoadout; // preset or chassis id; empty = cycle through all
    tg::game::BotSkill botSkill = tg::game::BotSkill::Normal;
    int teams = 0; // 0 = the mode's default (2 for team modes)
    bool friendlyFire = false;
    std::string mode;       // ffa, tdm, ctf; empty = tdm (ffa with --teams 1)
    int scoreLimit = -1;    // -1 = defs/modes.json default, 0 = none
    double timeLimitMinutes = -1.0;
    std::vector<std::string> scripts; // room overrides, layered over the mode's and the map's scripts
    std::uint32_t contentKBps = 256; // per client
    std::size_t maxPerAddress = tg::net::kDefaultMaxPerAddress; // connections from one IP address
    std::string config;              // server config file; empty = one room from the flags
    std::string identity = "server_identity.key"; // the server's private key (made on first start)
    std::string dmContacts = "dm_contacts.json";  // the seasonal DM list (with --central)
    std::string roomName = "Main";   // the flags' room
    std::string lobbyMap = "proving_ground";
    tg::net::LinkSimulation link;
    int workers = -1;                // threads ticking rooms beside the network thread; -1 = one per core, less one
    std::string central;             // the account service; players need join tickets from it
    bool noAuth = false;             // no account service: anyone joins under any name
    std::string serverName = "TankGame Server"; // as listed
    std::string publicHost;          // where players reach this server; empty: the address the service sees
    bool watchMaps = false;          // reload a room when its map file is saved (the editor's play-test)
    std::uint16_t debugPort = 0;     // script debugging for the editor (no-auth only); 0: none
    bool verbose = false;
};

template <class T>
bool parseNumber(std::string_view text, T& out)
{
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc{} && ptr == text.data() + text.size();
}

bool parseOptions(int argc, char** argv, Options& opt)
{
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == "--port" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.port))
                return false;
        } else if (arg == "--content-rate" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.contentKBps) || opt.contentKBps == 0)
                return false;
        } else if (arg == "--max-per-address" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.maxPerAddress) || opt.maxPerAddress == 0)
                return false;
        } else if (arg == "--ticks" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.maxTicks))
                return false;
        } else if (arg == "--map" && hasValue) {
            opt.map = argv[++i];
        } else if (arg == "--bots" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.bots))
                return false;
        } else if (arg == "--bot-loadout" && hasValue) {
            opt.botLoadout = argv[++i];
        } else if (arg == "--bot-skill" && hasValue) {
            const auto skill = tg::game::parseBotSkill(argv[++i]);
            if (!skill)
                return false;
            opt.botSkill = *skill;
        } else if (arg == "--teams" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.teams) || opt.teams < 1 || opt.teams > 4)
                return false;
        } else if (arg == "--mode" && hasValue) {
            opt.mode = argv[++i];
        } else if (arg == "--score-limit" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.scoreLimit) || opt.scoreLimit < 0)
                return false;
        } else if (arg == "--time-limit" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.timeLimitMinutes) || opt.timeLimitMinutes < 0.0)
                return false;
        } else if (arg == "--workers" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.workers) || opt.workers < 0 || opt.workers > 64)
                return false;
        } else if (arg == "--config" && hasValue) {
            opt.config = argv[++i];
        } else if (arg == "--central" && hasValue) {
            opt.central = argv[++i];
        } else if (arg == "--no-auth") {
            opt.noAuth = true;
        } else if (arg == "--server-name" && hasValue) {
            opt.serverName = argv[++i];
        } else if (arg == "--public-host" && hasValue) {
            opt.publicHost = argv[++i];
        } else if (arg == "--identity" && hasValue) {
            opt.identity = argv[++i];
        } else if (arg == "--dm-contacts" && hasValue) {
            opt.dmContacts = argv[++i];
        } else if (arg == "--room-name" && hasValue) {
            opt.roomName = argv[++i];
        } else if (arg == "--lobby-map" && hasValue) {
            opt.lobbyMap = argv[++i];
        } else if (arg == "--script" && hasValue) {
            opt.scripts.push_back(argv[++i]);
        } else if (arg == "--watch-maps") {
            opt.watchMaps = true;
        } else if (arg == "--debug-port" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.debugPort) || opt.debugPort == 0)
                return false;
        } else if (arg == "--friendly-fire") {
            opt.friendlyFire = true;
        } else if (arg == "--sim-latency" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.link.latencyMs))
                return false;
        } else if (arg == "--sim-jitter" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.link.jitterMs))
                return false;
        } else if (arg == "--sim-loss" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.link.lossPercent))
                return false;
        } else if (arg == "-v" || arg == "--verbose") {
            opt.verbose = true;
        } else {
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    Options opt;
    const bool parsed = parseOptions(argc, argv, opt);
    if (parsed && opt.central.empty() == !opt.noAuth) {
        std::fputs(opt.noAuth ? "server: --central and --no-auth don't go together\n"
                              : "server: say how players sign in: --central URL (the account service checks them) or\n"
                                "        --no-auth (a local server: anyone joins under any name, and it isn't listed)\n",
                   stderr);
        return 2;
    }
    if (parsed && opt.debugPort != 0 && !opt.noAuth) {
        std::fputs("server: --debug-port is for a local server: it needs --no-auth (script debugging pauses rooms)\n",
                   stderr);
        return 2;
    }
    if (!parsed) {
        std::fputs("usage: server --central URL [--server-name NAME] [--public-host HOST] | --no-auth\n"
                   "       server [--port N] [--workers N] [--config FILE]   (rooms from a config file; see game/RoomManager.h)\n"
                   "       server [--port N] [--room-name NAME] [--lobby-map NAME|FILE] [--map NAME|FILE] [--mode ffa|tdm|ctf] [--teams 1-4] [--friendly-fire]\n"
                   "              [--score-limit N] [--time-limit MINUTES]   (0 = no limit)\n"
                   "              [--bots N] [--bot-loadout PRESET|CHASSIS] [--bot-skill training|easy|normal|hard] [--ticks N]\n"
                   "              [--script NAME|FILE]...   (room rules layered over the mode's and map's scripts)\n"
                   "              [--content-rate KB/S]   (map downloads, per client; default 256)\n"
                   "              [--max-per-address N]   (connections from one IP address; default 8)\n"
                   "              [--identity FILE]   (the server's private key; made if missing; default server_identity.key)\n"
                   "              [--dm-contacts FILE]   (who may DM whom this season, with --central; default dm_contacts.json)\n"
                   "              [--watch-maps]   (reload a room when its JSON map file or a script of it is saved)\n"
                   "              [--debug-port N]   (script debugging for the editor; --no-auth only)\n"
                   "              [--sim-latency MS] [--sim-jitter MS] [--sim-loss PERCENT] [-v]\n",
                   stderr);
        return 2;
    }
    tg::log::init("server", opt.verbose);
    TG_INFO("{} server {} ({}), protocol {}", tg::kGameName, tg::kVersionString, tg::sim::buildInfo(),
            tg::net::kProtocolVersion);

    const auto dataDir = tg::findDataDir();
    if (!dataDir) {
        TG_ERROR("data/ directory not found (set TANKGAME_DATA)");
        return 1;
    }
    std::string error;
    const auto defs = tg::sim::loadDefs(*dataDir, &error);
    if (!defs) {
        TG_ERROR("{}", error);
        return 1;
    }

    // The rooms: from the config file, or the lobby plus one room from the flags.
    tg::game::ServerConfig config;
    if (!opt.config.empty()) {
        auto loaded = tg::game::loadServerConfig(opt.config, &error);
        if (!loaded) {
            TG_ERROR("{}", error);
            return 1;
        }
        config = std::move(*loaded);
        TG_INFO("config: {}", opt.config);
    } else {
        config.lobby.map = opt.lobbyMap;
        config.contentBytesPerSecond = opt.contentKBps * 1024;
        tg::game::RoomSpec room;
        room.name = opt.roomName;
        room.map = opt.map;
        if (!opt.mode.empty()) {
            const auto mode = tg::sim::parseMode(opt.mode);
            if (!mode) {
                TG_ERROR("unknown mode '{}' (ffa, tdm, ctf or lobby)", opt.mode);
                return 2;
            }
            room.mode = *mode;
        }
        room.teams = opt.teams;
        room.friendlyFire = opt.friendlyFire;
        if (opt.scoreLimit >= 0)
            room.scoreLimit = opt.scoreLimit;
        if (opt.timeLimitMinutes >= 0.0)
            room.timeLimit = static_cast<float>(opt.timeLimitMinutes * 60.0);
        room.bots = opt.bots;
        room.botLoadout = opt.botLoadout;
        room.botSkill = opt.botSkill;
        room.scripts = opt.scripts;
        config.rooms.push_back(std::move(room));
        config.landing = opt.roomName;
    }
    const std::size_t workers =
        opt.workers >= 0 ? static_cast<std::size_t>(opt.workers) : tg::WorkerPool::defaultThreads();
    tg::game::RoomManager rooms(*defs, *dataDir, workers);
    if (!rooms.configure(config, &error)) {
        TG_ERROR("{}", error);
        return 1;
    }
    for (std::size_t i = 0; i < rooms.roomCount(); ++i) {
        const tg::game::HostedRoom& r = rooms.room(i);
        TG_INFO("room '{}':", r.name());
        for (const std::string& line : r.description())
            TG_INFO("  {}", line);
    }
    TG_INFO("newcomers go to '{}'", config.landing.empty() ? tg::game::kLobbyName : config.landing);
    if (opt.watchMaps) {
        rooms.setWatchMaps(true);
        TG_INFO("watching map files: a room reloads when its map is saved");
    }
    const tg::game::PlayerRoomRules& playerRules = rooms.playerRules();
    if (playerRules.enabled)
        TG_INFO("players may open up to {} rooms ({} each) on {} map{}, up to {} bots; empty ones close after {:.0f} s",
                playerRules.maxRooms, playerRules.perPlayer, playerRules.maps.size(),
                playerRules.maps.size() == 1 ? "" : "s", playerRules.maxBots, playerRules.closeAfter);
    else
        TG_INFO("players may not open rooms");

    // The key players' clients remember this server by. Keep the file
    // private: whoever has it can pass for this server.
    std::string keyError;
    bool keyCreated = false;
    const auto identity = tg::net::loadOrCreateIdentity(opt.identity, &keyError, &keyCreated);
    if (!identity) {
        TG_ERROR("server identity: {}", keyError);
        return 1;
    }
    TG_INFO("{} identity key {}; fingerprint {}", keyCreated ? "made a new" : "loaded the", opt.identity,
            tg::net::fingerprint(identity->publicKey));

    tg::net::EnetLibrary enet;
    tg::net::EnetServerTransport transport;
    transport.setIdentity(*identity);
    const std::size_t maxRooms = rooms.roomCount() + (playerRules.enabled ? playerRules.maxRooms : 0);
    const auto peers = std::min<std::size_t>(4095, maxRooms * tg::sim::kMaxPlayersPerRoom);
    if (!enet.ok() || !transport.listen(opt.port, peers, opt.maxPerAddress)) {
        TG_ERROR("failed to listen on UDP port {}", opt.port);
        return 1;
    }
    if (opt.link.enabled()) {
        transport.setLinkSimulation(opt.link);
        TG_WARN("link simulation: {} ms latency, {} ms jitter, {}% loss", opt.link.latencyMs, opt.link.jitterMs,
                opt.link.lossPercent);
    }
    TG_INFO("listening on UDP port {} at {} ticks/s; rooms tick on {} worker thread{} beside this one", opt.port,
            tg::sim::kTickRate, rooms.workerCount(), rooms.workerCount() == 1 ? "" : "s");

    // Who may join: players with a join ticket from the account service, or
    // (--no-auth) anyone, under any name.
    tg::net::TicketChecker tickets(identity->publicKey);
    std::unique_ptr<tg::online::ServerCentral> central;
    if (opt.noAuth) {
        TG_WARN("no-auth: anyone may join under any name; not listed, and players must choose \"local server, no "
                "auth\" to join");
    } else {
        std::string why;
        const auto url = tg::online::checkServiceUrl(opt.central, &why);
        if (!url) {
            TG_ERROR("--central {}: {}", opt.central, why);
            return 2;
        }
        tg::online::ServerCentral::Config cc;
        cc.serviceUrl = *url;
        cc.identity = *identity;
        cc.name = opt.serverName;
        cc.host = opt.publicHost;
        cc.port = opt.port;
        central = std::make_unique<tg::online::ServerCentral>(std::move(cc));
        central->start();
        rooms.requireTickets(&tickets);
        TG_INFO("players sign in through the account service at {}", *url);
        std::string contactsError;
        auto contacts = tg::game::loadDmContacts(opt.dmContacts, &contactsError);
        if (!contacts) {
            TG_ERROR("{}", contactsError);
            return 2;
        }
        rooms.setDmContacts(std::move(*contacts));
    }
    std::unique_ptr<tg::game::ScriptDebugServer> debug;
    if (opt.debugPort != 0) {
        debug = std::make_unique<tg::game::ScriptDebugServer>(rooms, *dataDir);
        if (!debug->listen(opt.debugPort, *identity)) {
            TG_ERROR("failed to listen for the script debugger on UDP port {}", opt.debugPort);
            return 1;
        }
        TG_WARN("script debugging on UDP port {}: an editor there can pause this server's rooms", opt.debugPort);
    }
    double lastFigures = -1e9;
    double lastContactsSave = tg::monotonicSeconds();
    const auto saveContacts = [&] {
        if (!rooms.takeDmContactsChanged())
            return;
        std::string why;
        if (!tg::game::saveDmContacts(opt.dmContacts, rooms.dmContacts(), &why))
            TG_WARN("{}", why);
    };

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    // Operator commands typed at the console (help lists them). The thread
    // blocks reading, so it is left to end with the process.
    std::thread(readConsole).detach();
    TG_INFO("type help for the console commands");

    tg::FixedTimestep clock(tg::sim::kTickRate);
    double last = tg::monotonicSeconds();
    std::vector<tg::net::TransportEvent> events;

    while (!g_quit) {
        // Sleep in the network wait until the next tick is due (1 ms granularity).
        events.clear();
        const double waitMs = clock.timeUntilNextTick() * 1000.0;
        transport.poll(events, waitMs > 1.0 ? static_cast<std::uint32_t>(waitMs) : 0);
        for (auto& ev : events) {
            switch (ev.type) {
            case tg::net::TransportEvent::Type::Connected: {
                tg::net::PublicKey key{};
                if (ev.bytes.size() == key.size())
                    std::copy(ev.bytes.begin(), ev.bytes.end(), key.begin());
                rooms.onConnect(ev.peerId, key, transport.addressOf(ev.peerId));
                break;
            }
            case tg::net::TransportEvent::Type::Disconnected:
                rooms.onDisconnect(ev.peerId);
                break;
            case tg::net::TransportEvent::Type::Packet:
                rooms.onPacket(ev.peerId, ev.bytes);
                break;
            }
        }

        std::deque<std::string> typed;
        {
            const std::lock_guard lock(g_consoleMutex);
            typed.swap(g_consoleLines);
        }
        for (const std::string& line : typed) {
            const auto first = line.find_first_not_of(' ');
            if (first != std::string::npos && (line.substr(first) == "quit" || line.substr(first) == "stop")) {
                g_quit = true;
                continue;
            }
            for (const std::string& out : rooms.command(line))
                TG_INFO("> {}", out);
        }

        const double now = tg::monotonicSeconds();
        const int ticks = clock.advance(now - last);
        last = now;
        if (ticks > 0)
            for (const tg::net::PeerStats& s : transport.stats())
                rooms.setLink(s.peerId, {s.pingMs, s.jitterMs, s.queuedBytes});
        for (int i = 0; i < ticks; ++i)
            rooms.tick();
        for (const tg::game::MatchResult& result : rooms.takeResults()) {
            if (!central)
                continue; // only signed-in players' matches are kept, so none here
            std::array<std::uint8_t, 16> reportId{};
            randombytes_buf(reportId.data(), reportId.size());
            const auto ended = std::chrono::duration_cast<std::chrono::seconds>(
                                   std::chrono::system_clock::now().time_since_epoch())
                                   .count();
            TG_INFO("[{}] reporting the match ({} signed-in players) to the account service", result.room,
                    result.players.size());
            central->reportResult(tg::game::matchReportJson(result, reportId, ended));
        }

        if (central) {
            if (auto keys = central->takeKeys())
                tickets.setKeys(std::move(*keys));
            if (rooms.takeKeysWanted())
                central->wantKeys();
            rooms.setSeason(central->season());
            if (auto tiers = central->takeTiers())
                rooms.setRankTiers(std::move(*tiers));
            if (auto sanctions = central->takeSanctions())
                rooms.setSanctions(tg::game::parseSanctions(*sanctions));
            for (const tg::game::PlayerReport& report : rooms.takeReports())
                central->reportPlayer(tg::game::playerReportJson(report));
            if (now - lastContactsSave >= 30.0) {
                lastContactsSave = now;
                saveContacts();
            }
            if (now - lastFigures >= 5.0) { // the heartbeat's figures, kept fresh
                lastFigures = now;
                tg::online::ServerFigures figures;
                for (std::size_t i = 0; i < rooms.roomCount(); ++i) {
                    const tg::game::HostedRoom& r = rooms.room(i);
                    tg::online::RoomFigures room;
                    room.name = r.name();
                    room.map = r.config().mapName;
                    room.mode = tg::sim::modeId(r.config().mode);
                    room.players = static_cast<int>(r.room().playerCount());
                    room.maxPlayers = static_cast<int>(tg::sim::kMaxPlayersPerRoom);
                    figures.players += room.players;
                    figures.rooms.push_back(std::move(room));
                }
                figures.maxPlayers = static_cast<int>(peers);
                figures.accounts = rooms.accounts();
                central->setFigures(std::move(figures));
            }
        }

        if (debug)
            debug->poll(now);
        for (const auto& packet : rooms.takeOutgoing()) {
            transport.send(packet.clientId, packet.bytes, packet.reliable);
            if (packet.disconnectAfter)
                transport.disconnectLater(packet.clientId);
        }
        transport.flush();

        if (ticks > 0 && clock.tickCount() % (60 * 60) == 0)
            for (std::size_t i = 0; i < rooms.roomCount(); ++i) {
                const tg::game::ServerRoom& r = rooms.room(i).room();
                TG_INFO("[{}] tick {}: {} players, {} tanks", rooms.room(i).name(), clock.tickCount(),
                        r.playerCount(), r.world().tanks().size());
            }
        if (opt.maxTicks != 0 && clock.tickCount() >= opt.maxTicks)
            break;
    }

    TG_INFO("shutting down after {} ticks", clock.tickCount());
    if (central)
        saveContacts();
    central.reset();
    transport.shutdown();
    return 0;
}
