#include "game/Protocol.h"

#include "sim/Map.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <vector>

namespace tg::game
{

namespace
{

std::int8_t QuantizeAxis(float v)
{
    return static_cast<std::int8_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 127.0f));
}

} // namespace

net::InputFrame Quantize(const sim::TankInput& input)
{
    net::InputFrame f;
    f.forward = QuantizeAxis(input.forward);
    f.turn = QuantizeAxis(input.turn);
    f.aimYaw = input.aimYaw;
    f.aimPitch = input.aimPitch;
    f.buttons = static_cast<std::uint8_t>((input.fire ? net::InputFrame::BUTTON_FIRE : 0) |
                                          (input.fireAlt ? net::InputFrame::BUTTON_FIRE_ALT : 0) |
                                          (input.active ? net::InputFrame::BUTTON_ACTIVE : 0));
    return f;
}

sim::TankInput ToTankInput(const net::InputFrame& frame)
{
    sim::TankInput in;
    in.forward = static_cast<float>(frame.forward) / 127.0f;
    in.turn = static_cast<float>(frame.turn) / 127.0f;
    // Reject NaN/inf aim from a malicious client; the sim wraps and clamps the rest.
    in.aimYaw = std::isfinite(frame.aimYaw) ? frame.aimYaw : 0.0f;
    in.aimPitch = std::isfinite(frame.aimPitch) ? frame.aimPitch : 0.0f;
    in.fire = (frame.buttons & net::InputFrame::BUTTON_FIRE) != 0;
    in.fireAlt = (frame.buttons & net::InputFrame::BUTTON_FIRE_ALT) != 0;
    in.active = (frame.buttons & net::InputFrame::BUTTON_ACTIVE) != 0;
    return in;
}

net::WireLoadout ToWire(const sim::Loadout& l)
{
    return {l.chassis, l.main, l.alt, l.passives, l.active};
}

sim::Loadout FromWire(const net::WireLoadout& l)
{
    return {l.chassis, l.main, l.alt, l.passives, l.active};
}

std::optional<ContentHash> HashGameContent(const std::filesystem::path& dataDir, const sim::Defs& defs,
                                           const sim::CompiledMap& map)
{
    std::vector<std::uint8_t> all;
    std::vector<std::filesystem::path> files = sim::DefsFiles();
    files.insert(files.end(), defs.setupFiles.begin(), defs.setupFiles.end()); // turret pivots and muzzles
    for (const auto& f : files)
    {
        std::ifstream in(dataDir / f, std::ios::binary);
        if (!in)
        {
            return std::nullopt;
        }
        // Without carriage returns: git may check these text files out with
        // Windows line endings, and the rules are the same.
        std::remove_copy(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>(), std::back_inserter(all),
                         '\r');
        all.push_back(0); // separator so file boundaries matter
    }
    all.insert(all.end(), map.bytes.begin(), map.bytes.end());
    return HashBytes(all);
}

} // namespace tg::game
