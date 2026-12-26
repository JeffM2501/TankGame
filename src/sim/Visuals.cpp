#include "sim/Visuals.h"

#include "sim/Defs.h"

#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <set>

namespace tg::sim
{

glm::vec3 ChassisVisual::ToTank(const glm::vec3& kitPoint) const
{
    const float a = glm::radians(yaw);
    const float c = std::cos(a), s = std::sin(a);
    const glm::vec3 p = kitPoint * scale;
    return {c * p.x + s * p.z, p.y, -s * p.x + c * p.z};
}

glm::vec3 ChassisVisual::ToKit(const glm::vec3& tankPoint) const
{
    const float a = glm::radians(yaw);
    const float c = std::cos(a), s = std::sin(a);
    const glm::vec3& p = tankPoint;
    return glm::vec3(c * p.x - s * p.z, p.y, s * p.x + c * p.z) / scale;
}

std::vector<std::string> TankVisuals::ModelNames() const
{
    std::set<std::string> names;
    for (const auto& [id, c] : chassis)
    {
        names.insert(c.hull);
    }
    for (const auto* parts : {&weapons, &accessories, &pickups, &projectiles})
    {
        for (const auto& [id, p] : *parts)
        {
            names.insert(p.model);
        }
    }
    for (const PartVisual* p : {&drone, &flag, &marker})
    {
        if (!p->model.empty())
        {
            names.insert(p->model);
        }
    }
    return {names.begin(), names.end()};
}

void TrackMotion::Update(const glm::vec3& now, float nowYaw)
{
    if (started)
    {
        const glm::vec3 step = now - position;
        if (step.x * step.x + step.y * step.y + step.z * step.z <= 4.0f * 4.0f)
        {
            travel += step.x * std::sin(nowYaw) + step.z * std::cos(nowYaw); // along ForwardFromYaw
            turned += std::remainder(nowYaw - yaw, glm::two_pi<float>());
        }
    }
    position = now;
    yaw = nowYaw;
    started = true;
}

TankLook AssembleTank(const TankVisuals& visuals, const Loadout& loadout)
{
    TankLook look;
    const auto chassis = visuals.chassis.find(loadout.chassis);
    if (chassis == visuals.chassis.end())
    {
        return look;
    }
    const ChassisVisual& hull = chassis->second;
    look.chassis = &hull;

    std::set<std::string> taken;
    auto place = [&](const std::string& item, const PartVisual& part, const std::string& mount)
    {
        const auto point = hull.points.find(mount);
        const auto def = visuals.mounts.find(mount);
        if (point == hull.points.end() || def == visuals.mounts.end() || !taken.insert(mount).second)
        {
            return false;
        }
        TankPart p{part.model, mount, def->second.node, point->second, part.scale * def->second.scale, item, &part};
        if (p.node == MountNode::TURRET)
        {
            p.offset -= hull.turretPivot;
        }
        else if (p.node == MountNode::BARREL)
        {
            p.offset -= hull.barrelPivot;
        }
        look.parts.push_back(std::move(p));
        return true;
    };
    auto weapon = [&](const std::string& id, const char* mount)
    {
        const auto it = visuals.weapons.find(id);
        return !id.empty() && it != visuals.weapons.end() && place(id, it->second, mount);
    };
    look.hideBarrel = weapon(loadout.main, "main");
    weapon(loadout.alt, "alt");

    std::vector<std::string> accessories = loadout.passives;
    if (!loadout.active.empty())
    {
        accessories.push_back(loadout.active);
    }
    for (const std::string& id : accessories)
    {
        const auto it = visuals.accessories.find(id);
        if (it == visuals.accessories.end())
        {
            continue;
        }
        for (const std::string& mount : it->second.mounts)
        {
            if (place(id, it->second, mount))
            {
                break;
            }
        }
    }
    return look;
}

} // namespace tg::sim
