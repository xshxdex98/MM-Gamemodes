/*
    Open1560 - An Open Source Re-Implementation of Midtown Madness 1 Beta
    Copyright (C) 2020 Brick

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program. If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include "mmwidget/menu.h"

#include "mmcityinfo/racedata.h"

class uiWidget;
class UIBMButton;
class UIIcon;
class mmTextNode;

class RaceMenuBase : public UIMenu
{
public:
    // ??0RaceMenuBase@@QAE@H@Z
    RaceMenuBase(i32 menu_id);

    // Original destroys the 3 mmRaceData members (reverse order) then ~UIMenu; a defaulted dtor
    // reproduces that exactly (Callback + the raw widget pointers are trivially destructible).
    // ??1RaceMenuBase@@UAE@XZ
    ~RaceMenuBase() override = default;

    // ?UsesLobby@RaceMenuBase@@UAEXH@Z | inline
    virtual void UsesLobby(i32 /*arg1*/);

    // ?AICallback@RaceMenuBase@@QAEXXZ
    void AICallback();

    // ?ChangeLocalVals@RaceMenuBase@@QAEXXZ
    void ChangeLocalVals();

    // ?CityChange@RaceMenuBase@@QAEXXZ
    void CityChange();

    // ?FocusDescription@RaceMenuBase@@QAEXH@Z
    void FocusDescription(i32 mode);

    // ?GameCallback@RaceMenuBase@@QAEXXZ
    void GameCallback();

    // ?Init@RaceMenuBase@@QAEXH@Z
    void Init(i32 isMultiplayer);

    // ?IsEnvEnabled@RaceMenuBase@@QAEHXZ
    b32 IsEnvEnabled();

    // ?LapsCallback@RaceMenuBase@@QAEXXZ
    void LapsCallback();

    // ?SetRW@RaceMenuBase@@QAEXXZ
    void SetRW();

    // ?SetStateRace@RaceMenuBase@@QAEXXZ
    void SetStateRace();

    // ?SyncRaceState@RaceMenuBase@@QAEXXZ
    void SyncRaceState();

    // ?WPCallback@RaceMenuBase@@QAEXXZ
    void WPCallback();

    // MOD (NOT vanilla): the CUSTOM MODE dropdown's change callback. Translates the dropdown index into the
    // mode-radio index GameMode already speaks (0 = NONE = plain Circuit, N = radio 4+N) and then runs the
    // ordinary GameCallback, so every downstream consumer — SetStateRace, ChangeLocalVals, SetRW, the
    // description banner — keeps working off the one value it always did.
    void CustomModeCB();

    // ?WidgetOnOff@RaceMenuBase@@QAEXHPAVuiWidget@@@Z
    void WidgetOnOff(i32 on, uiWidget* widget);

    i32 IsMultiplayer;          // 0x90
    i32 GameMode;               // 0x94
    i32 field_98;               // 0x98 — cleared in Init; not deducible
    i32 field_9C;               // 0x9C — not deducible (never referenced)
    i32 MaxOpponents;           // 0xA0
    u32 MaxPlayers;             // 0xA4 — multiplayer max-player count (Max Players roller; defaults to 8)
    i32 TimeOfDay;              // 0xA8
    i32 Weather;                // 0xAC
    i32 NumLaps;                // 0xB0
    i32 field_B4;               // 0xB4 — cleared in Init; not deducible
    i32 UnlockedMask;           // 0xB8
    i32 BlitzMask;              // 0xBC
    i32 CheckpointMask;         // 0xC0
    i32 CircuitMask;            // 0xC4
    u8 gapC8[0x28];             // 0xC8 — remainder of the original 52-byte mask block
    Callback Callback;          // 0xF0
    UITextDropdown* RaceDropdown; // 0x104
    UITextRoller2* LapsRoller;   // 0x108
    UITextRoller2* CheckpointsRoller; // 0x10C
    UITextRoller2* OpponentsRoller;   // 0x110
    UIBMButton** ModeButtons;   // 0x114 — [0]=blitz, [1]=circuit, [2]=checkpoint mode buttons
    i32 field_118;              // 0x118 — not deducible
    UIBMButton* EnvButton;      // 0x11C — environment-settings button (race_env)
    UIBMButton* ChangeEnvButton; // 0x120 — change-city/environment button (race_cenv)
    i32 field_124;              // 0x124 — not deducible (never referenced)
    i32 field_128;              // 0x128 — not deducible (never referenced)
    UIIcon* RaceNameIcon;       // 0x12C — race-name dropdown icon
    UISlider* TrafficSlider;    // 0x130 — traffic-density slider (single-player only)
    UISlider* CopSlider;        // 0x134 — cop-density slider (single-player only)
    UISlider* PedSlider;        // 0x138 — pedestrian-density slider
    uiWidget* dword13C;         // 0x13C — cops-mode widget; turned on for game mode 4, otherwise off (not deducible)
    uiWidget* dword140;         // 0x140 — cops-mode widget; turned on for game mode 4, otherwise off (not deducible)
    mmRaceData RaceData;        // 0x144
    mmRaceData BlitzData;       // 0x5F8
    mmRaceData CircuitData;     // 0xAAC
    mmTextNode* RaceNameText;   // 0xF60 — race-name text node
    UIIcon* LapsBracketL;       // 0xF64 — left bracket icon around the LAPS roller
    UIIcon* LapsBracketR;       // 0xF68 — right bracket icon around the LAPS roller
    UIIcon* CheckpointsBracketL; // 0xF6C — left bracket icon around the CHECKPOINTS roller
    UIIcon* CheckpointsBracketR; // 0xF70 — right bracket icon around the CHECKPOINTS roller
    UIIcon* OpponentsBracketL;  // 0xF74 — left bracket icon around the OPPONENTS roller
    UIIcon* OpponentsBracketR;  // 0xF78 — right bracket icon around the OPPONENTS roller
    UIIcon* RaceNameBracketL;   // 0xF7C — left bracket icon around the RACE NAME dropdown
    UIIcon* RaceNameBracketR;   // 0xF80 — right bracket icon around the RACE NAME dropdown
    UIIcon* OpponentsIcon;      // 0xF84 — opponents icon
    UIIcon* LapsIcon;           // 0xF88 — laps icon
    UIIcon* CheckpointsIcon;    // 0xF8C — checkpoints icon

    // MOD (NOT vanilla): the single-player CUSTOM MODE dropdown, which replaced the column of one-button-per-
    // mode radios that used to stack down the left of this menu. Appended at the END of the class: the
    // check_size above was dropped by the de-ossify pass (nothing in asm reads RaceMenuBase's layout), so
    // adding members here is safe, but they must stay LAST so no existing offset moves.
    UITextDropdown* CustomModeDropdown {nullptr};

    // The dropdown's bound value: an index into SpCustom::DropdownOptions(), NOT a SpCustom::Mode and NOT a
    // GameMode radio. 0 = NONE (a plain circuit race). Kept in sync with GameMode by GameCallback so that
    // clicking a vanilla mode button snaps the dropdown back to NONE.
    i32 CustomModeUI {0};
};

// check_size(RaceMenuBase, 0xF90);  // de-ossify pass: asm-free

// ?GoldDamageScale@@3MA
extern f32 GoldDamageScale;

// ?GoldHPScale@@3MA
extern f32 GoldHPScale;
