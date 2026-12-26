#pragma once

// The rules behind the loadout screen, kept free of UI code so they can be
// tested: picking a part never leaves an illegal build. Incompatible choices are
// swapped for the chassis' starter parts, and accessories that no longer fit are
// dropped (the newest pick wins).

#include "sim/Defs.h"

#include <string>
#include <vector>

namespace tg::game
{

struct LoadoutOption
{
    std::string id; // empty = "none"
    std::string name;
    std::string detail; // one line of stats
    bool selected = false;
};

class LoadoutEditor
{
public:
    LoadoutEditor(const sim::Defs& defs, sim::Loadout initial);

    [[nodiscard]] const sim::Loadout& GetLoadout() const
    {
        return m_loadout;
    }
    // Empty when the build is legal (always, unless the start was illegal).
    [[nodiscard]] std::string GetProblem() const;

    void SetLoadout(sim::Loadout loadout);
    void SetChassis(const std::string& id);
    void SetMain(const std::string& id);
    void SetAlt(const std::string& id); // empty = none
    void TogglePassive(const std::string& id);
    void SetActive(const std::string& id); // empty = none
    bool ApplyPreset(const std::string& id);

    // Choices for the current chassis, in data order.
    [[nodiscard]] std::vector<LoadoutOption> ChassisOptions() const;
    [[nodiscard]] std::vector<LoadoutOption> MainOptions() const;
    [[nodiscard]] std::vector<LoadoutOption> AltOptions() const; // starts with "none"
    [[nodiscard]] std::vector<LoadoutOption> PassiveOptions() const;
    [[nodiscard]] std::vector<LoadoutOption> ActiveOptions() const; // starts with "none"
    [[nodiscard]] std::vector<LoadoutOption> PresetOptions() const;
    // E.g. "1 passive, 1 active" or "1 flex slot (passive or active)".
    [[nodiscard]] std::string SlotSummary() const;

    [[nodiscard]] static std::string WeaponDetail(const sim::WeaponDef& w);
    [[nodiscard]] static std::string AccessoryDetail(const sim::AccessoryDef& a);
    [[nodiscard]] static std::string ChassisDetail(const sim::ChassisDef& c);

private:
    enum class Keep
    {
        PASSIVES,
        ACTIVE
    };
    // Drops accessories until the build fits the chassis' slots.
    void Fit(Keep keep);
    [[nodiscard]] bool Fits(const std::string& weapon, sim::WeaponSlot slot) const;

    const sim::Defs& m_defs;
    sim::Loadout m_loadout;
};

} // namespace tg::game
