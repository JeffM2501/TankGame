// Dedicated server: hosts one ServerRoom (an authoritative World) over ENet.
// Phase 8 turns this into a multi-room host with a lobby.

#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Version.h"
#include "game/Protocol.h"
#include "game/ServerRoom.h"
#include "net/Net.h"
#include "net/Transport.h"
#include "script/Program.h"
#include "sim/RoomScripts.h"
#include "sim/SimConfig.h"

#include <atomic>
#include <charconv>
#include <format>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::atomic<bool> g_quit{false};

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
    tg::net::LinkSimulation link;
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
        } else if (arg == "--script" && hasValue) {
            opt.scripts.push_back(argv[++i]);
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
    if (!parseOptions(argc, argv, opt)) {
        std::fputs("usage: server [--port N] [--map NAME|FILE] [--mode ffa|tdm|ctf] [--teams 1-4] [--friendly-fire]\n"
                   "              [--score-limit N] [--time-limit MINUTES]   (0 = no limit)\n"
                   "              [--bots N] [--bot-loadout PRESET|CHASSIS] [--bot-skill easy|normal|hard] [--ticks N]\n"
                   "              [--script NAME|FILE]...   (room rules layered over the mode's and map's scripts)\n"
                   "              [--content-rate KB/S]   (map downloads, per client; default 256)\n"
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
    // A JSON map is compiled here; a .tgmap file is already compiled.
    const std::filesystem::path mapPath = tg::sim::resolveMapPath(*dataDir, opt.map);
    const auto compiled = defs ? tg::sim::loadMap(mapPath, &error) : std::nullopt;
    const auto contentHash = compiled ? tg::game::hashGameContent(*dataDir, *compiled) : std::nullopt;
    if (!compiled || !contentHash) {
        TG_ERROR("{}", error.empty() ? "cannot hash game content" : error);
        return 1;
    }
    const tg::sim::Map* map = &compiled->map;
    // What clients may download: the compiled map and the models it places.
    const auto modelDir = mapPath.extension() == tg::sim::kCompiledMapExtension ? *dataDir / "models"
                                                                                : tg::sim::modelDirForMap(mapPath);
    auto content = tg::game::buildContentPackage(*compiled, mapPath.stem().string(), modelDir, &error);
    if (!content) {
        TG_ERROR("{}", error);
        return 1;
    }
    TG_INFO("content: map {} bytes + {} model{}, {} KB in all, hash {}", compiled->bytes.size(), map->assets.size(),
            map->assets.size() == 1 ? "" : "s", (content->totalBytes() + 1023) / 1024,
            compiled->hash.toHex().substr(0, 16));

    // Mode and teams: free-for-all has one team, the team modes 2-4.
    tg::sim::GameMode mode = opt.teams == 1 ? tg::sim::GameMode::FreeForAll : tg::sim::GameMode::TeamDeathmatch;
    if (!opt.mode.empty()) {
        const auto parsed = tg::sim::parseMode(opt.mode);
        if (!parsed) {
            TG_ERROR("unknown mode '{}' (ffa, tdm or ctf)", opt.mode);
            return 2;
        }
        mode = *parsed;
    }
    int teams = mode == tg::sim::GameMode::FreeForAll ? 1 : (opt.teams == 0 ? 2 : opt.teams);
    if (mode != tg::sim::GameMode::FreeForAll && teams < 2) {
        TG_ERROR("{} needs 2-4 teams", tg::sim::modeName(mode));
        return 2;
    }
    if (const std::string why = tg::game::checkMapForMode(*map, mode, teams); !why.empty()) {
        TG_ERROR("{}", why);
        return 1;
    }
    const tg::sim::ModeLimits& limits = defs->match.defaultsFor(mode);

    tg::game::RoomConfig config;
    config.mapName = mapPath.stem().string();
    config.contentHash = *contentHash;
    config.content = std::make_shared<const tg::game::ContentPackage>(std::move(*content));
    config.contentBytesPerSecond = opt.contentKBps * 1024;
    config.teams = teams;
    config.friendlyFire = opt.friendlyFire;
    config.mode = mode;
    config.botSkill = opt.botSkill;
    config.scoreLimit = opt.scoreLimit >= 0 ? opt.scoreLimit : limits.scoreLimit;
    config.timeLimit = opt.timeLimitMinutes >= 0.0 ? static_cast<float>(opt.timeLimitMinutes * 60.0) : limits.timeLimit;
    const auto scripts = tg::sim::loadRoomScripts(*dataDir, *map, mapPath.stem().string(), opt.scripts, &error);
    if (!scripts) {
        TG_ERROR("{}", error);
        return 1;
    }
    TG_INFO("rules: '{}' script (mode)", defs->modeScripts[static_cast<std::size_t>(mode)]->name);
    for (const tg::sim::RoomScript& s : *scripts) {
        TG_INFO("script '{}' ({}): {}", s.name, tg::sim::layerName(s.layer), s.file.generic_string());
        for (const std::string& w : s.warnings)
            TG_WARN("  {}", w);
    }
    config.scripts = tg::sim::programsOf(*scripts);
    tg::game::ServerRoom room(*defs, *map, config);

    // Bots cycle through the role presets and starter builds unless told otherwise.
    std::vector<std::string> botBuilds;
    if (!opt.botLoadout.empty())
        botBuilds.push_back(opt.botLoadout);
    else {
        for (const auto& [id, preset] : defs->presets)
            botBuilds.push_back(id);
        for (const auto& [id, chassis] : defs->chassis)
            botBuilds.push_back(id);
    }
    for (int i = 0; i < opt.bots; ++i) {
        const std::string& build = botBuilds[static_cast<std::size_t>(i) % botBuilds.size()];
        if (room.addBot(build) == 0)
            TG_WARN("could not add bot with loadout '{}'", build);
    }
    TG_INFO("map '{}' by {} ({}): {} solids, {} targets, {} pickups, {} flags, {} bots", map->name, map->author,
            map->license, room.world().solids().size(), room.world().targets().size(), room.world().pickups().size(),
            room.world().flags().size(), opt.bots);
    if (opt.bots > 0)
        TG_INFO("bot skill: {}", tg::game::botSkillName(opt.botSkill));
    TG_INFO("{}, {} team{}{}; score limit {}, time limit {}", tg::sim::modeName(mode), teams, teams == 1 ? "" : "s",
            opt.friendlyFire ? ", friendly fire" : "", config.scoreLimit == 0 ? std::string("none") : std::to_string(config.scoreLimit),
            config.timeLimit == 0.0f ? std::string("none")
                                     : std::format("{}:{:02}", static_cast<int>(config.timeLimit) / 60,
                                                   static_cast<int>(config.timeLimit) % 60));

    tg::net::EnetLibrary enet;
    tg::net::EnetServerTransport transport;
    if (!enet.ok() || !transport.listen(opt.port, tg::sim::kMaxPlayersPerRoom)) {
        TG_ERROR("failed to listen on UDP port {}", opt.port);
        return 1;
    }
    if (opt.link.enabled()) {
        transport.setLinkSimulation(opt.link);
        TG_WARN("link simulation: {} ms latency, {} ms jitter, {}% loss", opt.link.latencyMs, opt.link.jitterMs,
                opt.link.lossPercent);
    }
    TG_INFO("listening on UDP port {} at {} ticks/s", opt.port, tg::sim::kTickRate);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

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
            case tg::net::TransportEvent::Type::Connected:
                room.onConnect(ev.peerId);
                break;
            case tg::net::TransportEvent::Type::Disconnected:
                room.onDisconnect(ev.peerId);
                break;
            case tg::net::TransportEvent::Type::Packet:
                room.onPacket(ev.peerId, ev.bytes);
                break;
            }
        }

        const double now = tg::monotonicSeconds();
        const int ticks = clock.advance(now - last);
        last = now;
        for (int i = 0; i < ticks; ++i)
            room.tick();

        for (const auto& packet : room.takeOutgoing()) {
            transport.send(packet.clientId, packet.bytes, packet.reliable);
            if (packet.disconnectAfter)
                transport.disconnectLater(packet.clientId);
        }
        transport.flush();

        if (ticks > 0 && clock.tickCount() % (60 * 60) == 0)
            TG_INFO("tick {}: {} players, {} tanks", clock.tickCount(), room.playerCount(),
                    room.world().tanks().size());
        if (opt.maxTicks != 0 && clock.tickCount() >= opt.maxTicks)
            break;
    }

    TG_INFO("shutting down after {} ticks", clock.tickCount());
    transport.shutdown();
    return 0;
}
