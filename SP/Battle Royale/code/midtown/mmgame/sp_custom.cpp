/*
    Open1560 - An Open Source Re-Implementation of Midtown Madness 1 Beta

    MOD (NOT vanilla) — see sp_custom.h. Single source of truth for the SP custom-mode selection.
*/

define_dummy_symbol(mmgame_sp_custom); // MOD

#include "sp_custom.h"

namespace
{
    SpCustom::Mode g_selected = SpCustom::None;

    // MOD: the ONE table the race menu's CUSTOM MODE dropdown is built from. Keep kDropdownModes in the same
    // order as the labels below, and APPEND ONLY — the dropdown's stored index is the menu's memory of the
    // pick, so an insertion would re-point it at a different mode.
    constexpr SpCustom::Mode kDropdownModes[] {
        SpCustom::None,
        SpCustom::WaypointHunt,
        SpCustom::BombTag,
        SpCustom::CopsRobbers,
        SpCustom::CopsRobbersRush,
        SpCustom::CopsRobbersCop,
        SpCustom::CopsRobbersInfect,
        SpCustom::CopsRobbersLast,
        SpCustom::TimeAttack,
        SpCustom::BattleRoyale,
    };

    constexpr i32 kDropdownCount = static_cast<i32>(sizeof(kDropdownModes) / sizeof(kDropdownModes[0]));

    const char* const kDropdownLabels =
        "NONE (plain circuit)|"
        "WAYPOINT HUNT|"
        "BOMB TAG|"
        "COPS & ROBBERS|"
        "GOLD RUSH|"
        "ROLE REVERSAL|"
        "INFECTION|"
        "LAST STANDING|"
        "TIME ATTACK|"
        "BATTLE ROYALE";
} // namespace

const char* SpCustom::DropdownOptions()
{
    return kDropdownLabels;
}

i32 SpCustom::DropdownCount()
{
    return kDropdownCount;
}

SpCustom::Mode SpCustom::ModeAt(i32 index)
{
    if (index <= 0 || index >= kDropdownCount)
        return None;

    return kDropdownModes[index];
}

i32 SpCustom::IndexOf(Mode m)
{
    for (i32 i = 1; i < kDropdownCount; ++i)
        if (kDropdownModes[i] == m)
            return i;

    return 0;
}

void SpCustom::SetSelected(Mode m)
{
    g_selected = m;
}

SpCustom::Mode SpCustom::Selected()
{
    return g_selected;
}

bool SpCustom::IsActive()
{
    return g_selected != None;
}
