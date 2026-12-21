#include "game/LoadoutEditor.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>

namespace tg::game {

namespace {

std::string capitalize(std::string s)
{
    if (!s.empty())
        s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

// "1.5" rather than "1.500000"; whole numbers without decimals.
std::string num(float v)
{
    if (std::fabs(v - std::round(v)) < 0.01f)
        return std::format("{}", static_cast<int>(std::round(v)));
    return std::format("{:.2g}", v);
}

std::string percent(float multiplier)
{
    const int p = static_cast<int>(std::round((multiplier - 1.0f) * 100.0f));
    return std::format("{}{}%", p >= 0 ? "+" : "", p);
}

} // namespace

LoadoutEditor::LoadoutEditor(const sim::Defs& defs, sim::Loadout initial) : m_defs(defs), m_loadout(std::move(initial))
{
}

std::string LoadoutEditor::problem() const
{
    return sim::validateLoadout(m_defs, m_loadout);
}

void LoadoutEditor::setLoadout(sim::Loadout loadout)
{
    m_loadout = std::move(loadout);
}

bool LoadoutEditor::fits(const std::string& weapon, sim::WeaponSlot slot) const
{
    const sim::WeaponDef* w = m_defs.findWeapon(weapon);
    if (!w)
        return false;
    const auto it = w->slots.find(m_loadout.chassis);
    return it != w->slots.end() && it->second == slot;
}

void LoadoutEditor::fit(Keep keep)
{
    const sim::ChassisDef* c = m_defs.findChassis(m_loadout.chassis);
    if (!c)
        return;
    auto overflow = [&] {
        const int passives = static_cast<int>(m_loadout.passives.size());
        const int actives = m_loadout.active.empty() ? 0 : 1;
        return std::max(0, passives - c->passiveSlots) + std::max(0, actives - c->activeSlots) - c->flexSlots;
    };
    // Only parts spilling into flex slots compete for them: the active does when
    // the chassis has no active slot, passives beyond the passive slots do.
    if (keep == Keep::Passives && overflow() > 0 && !m_loadout.active.empty() && c->activeSlots == 0)
        m_loadout.active.clear();
    while (overflow() > 0 && static_cast<int>(m_loadout.passives.size()) > c->passiveSlots)
        m_loadout.passives.erase(m_loadout.passives.begin()); // oldest first
    if (overflow() > 0)
        m_loadout.active.clear();
}

void LoadoutEditor::setChassis(const std::string& id)
{
    if (!m_defs.findChassis(id) || id == m_loadout.chassis)
        return;
    const sim::Loadout starter = m_defs.defaultLoadout(id);
    m_loadout.chassis = id;
    if (!fits(m_loadout.main, sim::WeaponSlot::Main))
        m_loadout.main = starter.main;
    if (!m_loadout.alt.empty() && !fits(m_loadout.alt, sim::WeaponSlot::Alt))
        m_loadout.alt = starter.alt;
    fit(Keep::Active);
}

void LoadoutEditor::setMain(const std::string& id)
{
    if (fits(id, sim::WeaponSlot::Main))
        m_loadout.main = id;
}

void LoadoutEditor::setAlt(const std::string& id)
{
    if (id.empty() || fits(id, sim::WeaponSlot::Alt))
        m_loadout.alt = id;
}

void LoadoutEditor::togglePassive(const std::string& id)
{
    const sim::AccessoryDef* a = m_defs.findAccessory(id);
    if (!a || a->slot != sim::AccessorySlot::Passive)
        return;
    auto& p = m_loadout.passives;
    if (const auto it = std::find(p.begin(), p.end(), id); it != p.end()) {
        p.erase(it);
        return;
    }
    // Make room by dropping the active (flex slot) or older passives, keeping this one.
    p.push_back(id);
    fit(Keep::Passives);
}

void LoadoutEditor::setActive(const std::string& id)
{
    if (!id.empty()) {
        const sim::AccessoryDef* a = m_defs.findAccessory(id);
        if (!a || a->slot != sim::AccessorySlot::Active)
            return;
    }
    m_loadout.active = m_loadout.active == id ? std::string() : id;
    fit(Keep::Active);
}

bool LoadoutEditor::applyPreset(const std::string& id)
{
    const auto it = m_defs.presets.find(id);
    if (it == m_defs.presets.end())
        return false;
    m_loadout = it->second.loadout;
    return true;
}

std::vector<LoadoutOption> LoadoutEditor::chassisOptions() const
{
    std::vector<const sim::ChassisDef*> list;
    for (const auto& [id, c] : m_defs.chassis)
        list.push_back(&c);
    // Light to heavy.
    std::sort(list.begin(), list.end(), [](const auto* a, const auto* b) { return a->hitPoints < b->hitPoints; });
    std::vector<LoadoutOption> out;
    for (const sim::ChassisDef* c : list)
        out.push_back({c->id, capitalize(c->id), chassisDetail(*c), c->id == m_loadout.chassis});
    return out;
}

std::vector<LoadoutOption> LoadoutEditor::mainOptions() const
{
    std::vector<LoadoutOption> out;
    for (const sim::WeaponDef* w : m_defs.weaponList)
        if (fits(w->id, sim::WeaponSlot::Main))
            out.push_back({w->id, w->name, weaponDetail(*w), w->id == m_loadout.main});
    return out;
}

std::vector<LoadoutOption> LoadoutEditor::altOptions() const
{
    std::vector<LoadoutOption> out{{"", "None", "", m_loadout.alt.empty()}};
    for (const sim::WeaponDef* w : m_defs.weaponList)
        if (fits(w->id, sim::WeaponSlot::Alt))
            out.push_back({w->id, w->name, weaponDetail(*w), w->id == m_loadout.alt});
    return out;
}

std::vector<LoadoutOption> LoadoutEditor::passiveOptions() const
{
    std::vector<LoadoutOption> out;
    for (const sim::AccessoryDef* a : m_defs.accessoryList)
        if (a->slot == sim::AccessorySlot::Passive) {
            const bool on = std::ranges::find(m_loadout.passives, a->id) != m_loadout.passives.end();
            out.push_back({a->id, a->name, accessoryDetail(*a), on});
        }
    return out;
}

std::vector<LoadoutOption> LoadoutEditor::activeOptions() const
{
    std::vector<LoadoutOption> out{{"", "None", "", m_loadout.active.empty()}};
    for (const sim::AccessoryDef* a : m_defs.accessoryList)
        if (a->slot == sim::AccessorySlot::Active)
            out.push_back({a->id, a->name, accessoryDetail(*a), a->id == m_loadout.active});
    return out;
}

std::vector<LoadoutOption> LoadoutEditor::presetOptions() const
{
    std::vector<LoadoutOption> out;
    for (const auto& [id, p] : m_defs.presets)
        out.push_back({id, p.name, capitalize(p.loadout.chassis), p.loadout == m_loadout});
    return out;
}

std::string LoadoutEditor::slotSummary() const
{
    const sim::ChassisDef* c = m_defs.findChassis(m_loadout.chassis);
    if (!c)
        return {};
    std::vector<std::string> parts;
    if (c->passiveSlots > 0)
        parts.push_back(std::format("{} passive", c->passiveSlots));
    if (c->activeSlots > 0)
        parts.push_back(std::format("{} active", c->activeSlots));
    if (c->flexSlots > 0)
        parts.push_back(std::format("{} flex (passive or active)", c->flexSlots));
    // e.g. "1 passive, 1 active"
    std::string s;
    for (const std::string& p : parts)
        s += (s.empty() ? "" : ", ") + p;
    return s.empty() ? std::string("no accessory slots") : s;
}

std::string LoadoutEditor::weaponDetail(const sim::WeaponDef& w)
{
    std::string s;
    switch (w.type) {
    case sim::WeaponType::Shield:
        return std::format("blocks a {}° arc while held, {} J/s", num(w.arc), num(w.chargeCost));
    case sim::WeaponType::Area:
        return std::format("heals {} in {} m, {} J, every {} s", num(w.heal), num(w.areaRadius), num(w.chargeCost),
                           num(w.cooldown));
    case sim::WeaponType::Hitscan:
        if (w.heal > 0.0f)
            s = std::format("heals {}", num(w.heal));
        else if (w.designate > 0.0f && w.damage <= 0.0f)
            s = std::format("marks for {} s", num(w.designate));
        else
            s = std::format("{} dmg instant", num(w.damage));
        break;
    case sim::WeaponType::Projectile:
        s = w.pellets > 1 ? std::format("{}×{} dmg", w.pellets, num(w.damage)) : std::format("{} dmg", num(w.damage));
        if (w.splashRadius > 0.0f)
            s += std::format(" +{} splash", num(w.splashDamage));
        if (w.lock != sim::LockMode::None)
            s += w.lock == sim::LockMode::Designated ? ", homes on marked" : ", homing";
        break;
    }
    s += std::format(" · {} J · {} s", num(w.chargeCost), num(w.cooldown));
    if (w.specialAmmo > 0)
        s += std::format(" · {} rounds", w.specialAmmo);
    return s;
}

std::string LoadoutEditor::accessoryDetail(const sim::AccessoryDef& a)
{
    std::vector<std::string> parts;
    if (a.speedMultiplier != 1.0f)
        parts.push_back(percent(a.speedMultiplier) + " speed");
    if (a.capacitorMultiplier != 1.0f)
        parts.push_back(percent(a.capacitorMultiplier) + " capacitor");
    if (a.rechargeMultiplier != 1.0f)
        parts.push_back(percent(a.rechargeMultiplier) + " recharge");
    if (a.hitPointsMultiplier != 1.0f)
        parts.push_back(percent(a.hitPointsMultiplier) + " HP");
    if (a.ammoMultiplier != 1.0f)
        parts.push_back(percent(a.ammoMultiplier) + " ammo");
    if (a.pickupRadiusMultiplier != 1.0f)
        parts.push_back(percent(a.pickupRadiusMultiplier) + " pickup radius");
    if (a.damageMultiplier != 1.0f)
        parts.push_back(percent(a.damageMultiplier) + " damage");
    if (a.radius > 0.0f)
        parts.push_back(num(a.radius) + " m");
    if (a.drain > 0.0f)
        parts.push_back(num(a.drain) + " J/s held");
    if (a.activationCost > 0.0f)
        parts.push_back(std::format("{} J, {} s cooldown", num(a.activationCost), num(a.cooldown)));
    std::string s;
    for (const std::string& p : parts)
        s += (s.empty() ? "" : " · ") + p;
    return s;
}

std::string LoadoutEditor::chassisDetail(const sim::ChassisDef& c)
{
    return std::format("{} HP · {} m/s · {} J +{}/s", num(c.hitPoints), num(c.topSpeed), num(c.capacitor),
                       num(c.recharge));
}

} // namespace tg::game
