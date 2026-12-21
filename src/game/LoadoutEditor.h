#pragma once

// The rules behind the loadout screen, kept free of UI code so they can be
// tested: picking a part never leaves an illegal build. Incompatible choices are
// swapped for the chassis' starter parts, and accessories that no longer fit are
// dropped (the newest pick wins).

#include "sim/Defs.h"

#include <string>
#include <vector>

namespace tg::game {

struct LoadoutOption {
    std::string id; // empty = "none"
    std::string name;
    std::string detail; // one line of stats
    bool selected = false;
};

class LoadoutEditor {
public:
    LoadoutEditor(const sim::Defs& defs, sim::Loadout initial);

    [[nodiscard]] const sim::Loadout& loadout() const { return m_loadout; }
    // Empty when the build is legal (always, unless the start was illegal).
    [[nodiscard]] std::string problem() const;

    void setLoadout(sim::Loadout loadout);
    void setChassis(const std::string& id);
    void setMain(const std::string& id);
    void setAlt(const std::string& id); // empty = none
    void togglePassive(const std::string& id);
    void setActive(const std::string& id); // empty = none
    bool applyPreset(const std::string& id);

    // Choices for the current chassis, in data order.
    [[nodiscard]] std::vector<LoadoutOption> chassisOptions() const;
    [[nodiscard]] std::vector<LoadoutOption> mainOptions() const;
    [[nodiscard]] std::vector<LoadoutOption> altOptions() const; // starts with "none"
    [[nodiscard]] std::vector<LoadoutOption> passiveOptions() const;
    [[nodiscard]] std::vector<LoadoutOption> activeOptions() const; // starts with "none"
    [[nodiscard]] std::vector<LoadoutOption> presetOptions() const;
    // E.g. "1 passive, 1 active" or "1 flex slot (passive or active)".
    [[nodiscard]] std::string slotSummary() const;

    [[nodiscard]] static std::string weaponDetail(const sim::WeaponDef& w);
    [[nodiscard]] static std::string accessoryDetail(const sim::AccessoryDef& a);
    [[nodiscard]] static std::string chassisDetail(const sim::ChassisDef& c);

private:
    enum class Keep { Passives, Active };
    // Drops accessories until the build fits the chassis' slots.
    void fit(Keep keep);
    [[nodiscard]] bool fits(const std::string& weapon, sim::WeaponSlot slot) const;

    const sim::Defs& m_defs;
    sim::Loadout m_loadout;
};

} // namespace tg::game
