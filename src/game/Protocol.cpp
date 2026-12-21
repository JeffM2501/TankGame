#include "game/Protocol.h"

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
                                          (input.jump ? net::InputFrame::kButtonJump : 0));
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
    in.jump = (frame.buttons & net::InputFrame::kButtonJump) != 0;
    return in;
}

std::optional<ContentHash> hashGameContent(const std::filesystem::path& dataDir, const std::filesystem::path& mapFile)
{
    const std::filesystem::path files[] = {dataDir / "defs" / "chassis.json", dataDir / "defs" / "weapons.json",
                                           dataDir / "defs" / "movement.json", mapFile};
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
