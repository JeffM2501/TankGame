#include "game/Protocol.h"

#include "sim/Map.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <vector>

namespace tg::game {

namespace {

std::int8_t quantizeAxis(float v)
{
    return static_cast<std::int8_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 127.0f));
}

} // namespace

net::InputFrame quantize(const sim::TankInput& input)
{
    net::InputFrame f;
    f.forward = quantizeAxis(input.forward);
    f.turn = quantizeAxis(input.turn);
    f.aimYaw = input.aimYaw;
    f.aimPitch = input.aimPitch;
    f.buttons = static_cast<std::uint8_t>((input.fire ? net::InputFrame::kButtonFire : 0) |
                                          (input.fireAlt ? net::InputFrame::kButtonFireAlt : 0) |
                                          (input.active ? net::InputFrame::kButtonActive : 0));
    return f;
}

sim::TankInput toTankInput(const net::InputFrame& frame)
{
    sim::TankInput in;
    in.forward = static_cast<float>(frame.forward) / 127.0f;
    in.turn = static_cast<float>(frame.turn) / 127.0f;
    // Reject NaN/inf aim from a malicious client; the sim wraps and clamps the rest.
    in.aimYaw = std::isfinite(frame.aimYaw) ? frame.aimYaw : 0.0f;
    in.aimPitch = std::isfinite(frame.aimPitch) ? frame.aimPitch : 0.0f;
    in.fire = (frame.buttons & net::InputFrame::kButtonFire) != 0;
    in.fireAlt = (frame.buttons & net::InputFrame::kButtonFireAlt) != 0;
    in.active = (frame.buttons & net::InputFrame::kButtonActive) != 0;
    return in;
}

net::WireLoadout toWire(const sim::Loadout& l)
{
    return {l.chassis, l.main, l.alt, l.passives, l.active};
}

sim::Loadout fromWire(const net::WireLoadout& l)
{
    return {l.chassis, l.main, l.alt, l.passives, l.active};
}

std::optional<ContentHash> hashGameContent(const std::filesystem::path& dataDir, const std::filesystem::path& mapFile)
{
    std::vector<std::filesystem::path> files;
    for (const auto& f : sim::defsFiles())
        files.push_back(dataDir / f);
    files.push_back(mapFile);
    // The prefabs the map places are part of it.
    const auto map = sim::loadMapFile(mapFile);
    if (!map)
        return std::nullopt;
    const auto prefabDir = sim::prefabDirForMap(mapFile);
    for (const std::string& name : map->prefabs)
        files.push_back(sim::prefabFile(prefabDir, name));
    // So are the models it places, since their colliders are part of the simulation.
    const auto modelDir = sim::modelDirForMap(mapFile);
    for (const std::string& name : map->models)
        files.push_back(sim::modelFile(modelDir, name));
    std::vector<std::uint8_t> all;
    for (const auto& file : files) {
        std::ifstream in(file, std::ios::binary);
        if (!in)
            return std::nullopt;
        all.insert(all.end(), std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        all.push_back(0); // separator so file boundaries matter
    }
    return hashBytes(all);
}

} // namespace tg::game
