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

define_dummy_symbol(mmui_racebase);

#include "racebase.h"

#include "agi/pipeline.h"
#include "core/string.h"
#include "mmcityinfo/cityinfo.h"
#include "mmcityinfo/citylist.h"
#include "mmcityinfo/state.h"
#include "mmai/aiData.h" // MOD: aiRaceData — read the per-race AIMAP opponent count for the roller cross-check
#include "mmgame/mod_wphunt.h" // MOD: WaypointHunt — a custom mode
#include "mmgame/sp_custom.h"  // MOD: shared "Custom Mods" selector + dropdown mode list
#include "mmeffects/mmtext.h"
#include "mmwidget/bm_button.h"
#include "mmwidget/icon.h"
#include "mmwidget/label.h" // MOD: UILabel — the "WAYPOINT HUNT" text tag on the Custom mode button
#include "mmwidget/manager.h"
#include "mmwidget/slider.h"
#include "mmwidget/textdrop.h"
#include "mmwidget/textroller2.h"
#include "mmwidget/widget.h"
#include "mmwidget/wstore.h" // MOD: WArray — claim the stored-table slot for the CUSTOM MODE dropdown
#include "vector7/vector4.h" // MOD: the stored widget rect is a Vector4

// Address is passed (as an empty, zero-filled LocString) to the race-name text node;
// the binary used the uninitialised global dword_705910 for the same purpose.
static i32 EmptyRaceText;

// MOD (NOT vanilla): the custom-mode text labels, so GameCallback can HIGHLIGHT the selected one
// (UILabel::SwitchState → yellow FG) — visible confirmation of which Custom mode is picked. Refilled each Init.
// SINGLE-PLAYER no longer uses these: its column of one-button-per-mode radios was replaced by the CUSTOM MODE
// dropdown (which shows the selection itself). MULTIPLAYER still has the single "Time attack" button, so the
// array and the highlighter stay for it.
static UILabel* s_customModeLabels[14] {}; // MOD: [12] = Time Attack (MP), [13] = Battle Royale
static void HighlightSelectedCustomMode(i32 gameMode)
{
    for (i32 r = 5; r <= 13; ++r)
        if (s_customModeLabels[r])
            s_customModeLabels[r]->SwitchState(gameMode == r ? 1 : 0);
}

// MOD (NOT vanilla): the mode-radio index of the FIRST custom mode. RaceMenuBase::GameMode is a radio index:
// 0..4 are the vanilla modes (blitz / circuit / checkpoint / cruise / cops), and every custom mode sits above
// them at kFirstCustomRadio + (its index in SpCustom::DropdownOptions()) - 1. Keeping the two spaces one
// addition apart is what lets the new CUSTOM MODE dropdown drive the existing radio plumbing (SetRW, the
// description banner, ChangeLocalVals) without any of it having to learn about the dropdown.
static constexpr i32 kFirstCustomRadio = 5;

// MOD (NOT vanilla): radio index <-> SpCustom dropdown index. Kept as the single pair of conversions so
// SetStateRace, SyncRaceState and GameCallback can't drift apart as modes are added to SpCustom.
static i32 RadioToCustomIndex(i32 gameMode)
{
    const i32 index = gameMode - (kFirstCustomRadio - 1); // radio 5 -> dropdown index 1
    return (index > 0 && index < SpCustom::DropdownCount()) ? index : 0;
}

// Every custom mode is MMSTATE.GameMode == Circuit(3) underneath, so the radio is what disambiguates them in
// the menu. Returns radio 1 (plain Circuit) when no custom mode is selected.
static i32 SpCustomToRadio()
{
    const i32 index = SpCustom::IndexOf(SpCustom::Selected());
    return (index > 0) ? (index + kFirstCustomRadio - 1) : 1;
}

// MOD (NOT vanilla): Time Attack races on a circuit the PLAYER picks — that circuit IS the track — so it is
// the one custom mode that keeps the race-name dropdown. The others all run on circuit 0 and hide it.
static bool SpCustomPicksItsRace()
{
    return SpCustom::Selected() == SpCustom::TimeAttack;
}

// Gold-medal vehicle tuning multipliers (asm: .data float bit patterns).
f32 GoldDamageScale = 0.34f;
f32 GoldHPScale = 0.7f;

RaceMenuBase::RaceMenuBase(i32 menu_id)
    : UIMenu(menu_id)
{
    // Callback (@0xF0) and the three mmRaceData members (@0x144/@0x5F8/@0xAAC) are default-constructed
    // automatically, matching the binary's inlined member ctors.
    mmCityInfo* city = CityListPtr->GetCurrentCity();

    char city_dir[64];
    std::sprintf(city_dir, city->RaceDir);

    char path[64];

    std::sprintf(path, "%s\\mmracedata", city_dir);
    RaceData.Load(path);

    std::sprintf(path, "%s\\mmblitzdata", city_dir);
    BlitzData.Load(path);

    std::sprintf(path, "%s\\mmcircuitdata", city_dir);
    CircuitData.Load(path);

    OpponentsRoller = nullptr;
    TrafficSlider = 0;
    CopSlider = 0;
    dword13C = nullptr;
    dword140 = nullptr;
    MaxPlayers = 8;
}

void RaceMenuBase::Init(i32 isMultiplayer)
{
    if (isMultiplayer)
        IsMultiplayer = 1;
    else
        IsMultiplayer = 0;

    f32 widget_width = UIMenu::WIDGET_WIDTH;
    f32 left_margin = UIMenu::UI_LEFT_MARGIN;
    f32 widget_height = UIMenu::WIDGET_HEIGHT;
    f32 dropdown_x = widget_width + left_margin + 0.1f;

    field_98 = 0;
    TimeOfDay = 0;
    Weather = 0;
    NumLaps = 3;
    MaxOpponents = 0;
    OpponentsRoller = nullptr;

    // MOD (NOT vanilla): 14 slots instead of 5. Slots [0..4] are the vanilla mode buttons; [5..13] are the
    // custom-mode RADIO INDICES (see kFirstCustomRadio). In SINGLE-PLAYER none of [5..13] is created any more
    // — the CUSTOM MODE dropdown drives those radio values instead — but the slots are kept so the indices
    // stay meaningful and so MULTIPLAYER can still put its one "Time attack" button in [12].
    // Zero-init so every slot that isn't created in this layout is a safe nullptr rather than garbage.
    ModeButtons = static_cast<UIBMButton**>(operator new(14 * sizeof(UIBMButton*)));
    for (i32 i = 0; i < 14; ++i)
        ModeButtons[i] = nullptr; // MOD

    CustomModeDropdown = nullptr; // MOD: rebuilt below; must not be a stale pointer if this Init bails early
    for (i32 i = 0; i < 14; ++i)
        s_customModeLabels[i] = nullptr; // MOD: the labels belong to the widgets this Init is about to rebuild

    // Five game-mode radio buttons; cb_1 = GameCallback, the focus callback binds the mode index.
    ModeButtons[0] = AddBMButton(-1, "race_blitz"_xconst, left_margin, 0.05f, 6,
        ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::GameCallback), this), &GameMode, 0, 0,
        ::Callback(reinterpret_cast< ::Callback::Member1>(&RaceMenuBase::FocusDescription), this, reinterpret_cast<void*>(0)));

    f32 button_height =
        static_cast<f32>(ModeButtons[0]->Height) / static_cast<f32>(agiPipeline::CurrentPipe->GetHeight());
    f32 y1 = button_height + 0.05f;
    ModeButtons[1] = AddBMButton(-1, "race_circ"_xconst, left_margin, y1, 6,
        ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::GameCallback), this), &GameMode, 1, 0,
        ::Callback(reinterpret_cast< ::Callback::Member1>(&RaceMenuBase::FocusDescription), this, reinterpret_cast<void*>(1)));

    f32 y2 = button_height + y1;
    ModeButtons[2] = AddBMButton(-1, "race_waypt"_xconst, left_margin, y2, 6,
        ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::GameCallback), this), &GameMode, 2, 0,
        ::Callback(reinterpret_cast< ::Callback::Member1>(&RaceMenuBase::FocusDescription), this, reinterpret_cast<void*>(2)));

    SetFocusWidget(-1);

    f32 y3 = button_height + y2;
    ModeButtons[3] = AddBMButton(-1, "race_roam"_xconst, left_margin, y3, 6,
        ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::GameCallback), this), &GameMode, 3, 0,
        ::Callback(reinterpret_cast< ::Callback::Member1>(&RaceMenuBase::FocusDescription), this, reinterpret_cast<void*>(3)));

    f32 last_button_y = y3;
    if (IsMultiplayer == 1)
    {
        last_button_y = button_height + y3;
        ModeButtons[4] = AddBMButton(-1, "race_cops"_xconst, left_margin, last_button_y, 6,
            ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::GameCallback), this), &GameMode, 4, 0,
            ::Callback(reinterpret_cast< ::Callback::Member1>(
                &RaceMenuBase::FocusDescription), this, reinterpret_cast<void*>(4)));
    }
    // MOD note: the SP "Custom" (Waypoint Hunt) mode button is NOT created here — it is created LAST, at the end
    // of Init(), so it doesn't bump widget_count_ for every following widget (RetrieveWidgetData keys saved
    // positions on the creation index, so inserting a button mid-Init mis-positioned all the rollers/dropdown).

    // Two strings the original constructs here but never uses (one is reserved to 150 bytes); reproduced for fidelity.
    string unused_b;
    unused_b.Init(100);
    string unused_a;

    f32 roller_y = last_button_y + 0.1f;

    // LAPS roller + icon (overlaps the CHECKPOINTS roller; only one is shown per game mode).
    // Phase 3 (de-ossify): the LAPS roller max = the entry count of GetNumberStrings() (extended to 20 in
    // MenuManager), backed by the enlarged mmSingleCircuit::LapTimes[20] (its check_size was dropped). The
    // 2nd arg after the format list is wrapMode (not the max), so it keeps its original value.
    LapsRoller = AddTextRoller2(2, reinterpret_cast<LocString*>("LAPS"_xconst), &NumLaps, left_margin, roller_y,
        widget_width, widget_height, MenuMgr()->GetNumberStrings(), 0, 10, -1, MenuMgr()->GetFontHeight1(),
        ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::LapsCallback), this));

    LapsIcon = new UIIcon();
    LapsRoller->AddChild(LapsIcon);
    if (IsMultiplayer == 1)
        LapsIcon->Init(const_cast<char*>("host_laps"), LapsRoller->X - 0.02f, LapsRoller->Y - 0.03125f);
    else
        LapsIcon->Init(const_cast<char*>("race_laps"), LapsRoller->X - 0.20625f, LapsRoller->Y + 0.010416667f);
    MenuMgr()->AddBrackets(LapsBracketL, LapsBracketR, LapsRoller, 0.02f, 0.0f);

    // CHECKPOINTS roller + icon.
    CheckpointsRoller = AddTextRoller2(3, reinterpret_cast<LocString*>("CHECKPOINTS"_xconst), &NumLaps, left_margin, roller_y,
        widget_width, widget_height, MenuMgr()->GetNumberStrings(), 0, 10, -1, MenuMgr()->GetFontHeight1(),
        ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::WPCallback), this));

    CheckpointsIcon = new UIIcon();
    CheckpointsRoller->AddChild(CheckpointsIcon);
    if (IsMultiplayer == 1)
        CheckpointsIcon->Init(const_cast<char*>("host_checkpoints"), CheckpointsRoller->X - 0.02f, CheckpointsRoller->Y - 0.03125f);
    else
        CheckpointsIcon->Init(const_cast<char*>("race_checkpoints"), CheckpointsRoller->X - 0.20625f, CheckpointsRoller->Y + 0.010416667f);
    MenuMgr()->AddBrackets(CheckpointsBracketL, CheckpointsBracketR, CheckpointsRoller, 0.02f, 0.0f);

    // OPPONENTS roller + icon (single-player only).
    if (!IsMultiplayer)
    {
        f32 opp_y = LapsRoller->FramedHeight + roller_y;
        // OPPONENTS max = the entry count of GetOpponentCountStrings(), which is now EXTENDED to 128 (see
        // mmwidget/manager.cpp:919, MOD #145). The roller therefore lets you pick up to 128. NOTE: the actual
        // number that SPAWNS is still bounded by the per-race AI-map opponent count — picking 50 only spawns 50 if
        // the race defines that many spawn points. To force more than a race defines, use the -oppcount flag
        // (mmai/aiData.cpp), which overrides MMSTATE.MaxOpponents. The 2nd arg after the format list is wrapMode.
        OpponentsRoller = AddTextRoller2(4, reinterpret_cast<LocString*>("OPPONENTS"_xconst), &MaxOpponents,
            widget_width + left_margin, opp_y, widget_width * 0.33333334f, widget_height, MenuMgr()->GetOpponentCountStrings(), 0,
            10, -1, MenuMgr()->GetFontHeight1(),
            ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::AICallback), this));

        OpponentsIcon = new UIIcon();
        OpponentsRoller->AddChild(OpponentsIcon);
        OpponentsIcon->Init(const_cast<char*>("race_oppo"), OpponentsRoller->X - 0.20625f, OpponentsRoller->Y + 0.010416667f);
        MenuMgr()->AddBrackets(OpponentsBracketL, OpponentsBracketR, OpponentsRoller, 0.02f, 0.0f);
    }

    // RACE NAME dropdown + icon.
    const char* drop_frame = (IsMultiplayer != 1) ? "race_drop_frame" : "host_drop_frame";
    RaceDropdown = AddTextDropdown(0, reinterpret_cast<LocString*>("RACE NAME"_xconst),
        reinterpret_cast<i32*>(&MMSTATE.EventId), dropdown_x, 0.1f, widget_width, widget_height,
        MenuMgr()->GetCheckpointNames(), 10, -1, 24,
        ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::SetStateRace), this), const_cast<char*>(drop_frame));

    RaceNameIcon = new UIIcon();
    RaceDropdown->AddChild(RaceNameIcon);
    RaceNameIcon->Init(const_cast<char*>("race_name"), RaceDropdown->X - 0.021875f, RaceDropdown->Y - 0.043749999f);
    MenuMgr()->AddBrackets(RaceNameBracketL, RaceNameBracketR, RaceDropdown, 0.02f, 0.0f);

    // Race-name text node (created and initialised, but intentionally not added as a child).
    RaceNameText = new mmTextNode();
    RaceNameText->Init(dropdown_x, 0.2f, widget_width, widget_height * 4.0f, 1, 1);
    RaceNameText->AddText(
        MenuMgr()->GetFont(16), reinterpret_cast<LocString*>(&EmptyRaceText), 48, 0.0f, 0.0f);

    // Environment-settings button + tooltip.
    EnvButton = AddBMButton(7, "race_env"_xconst, 0.8f, 0.4f, 4, nullptr, nullptr, -1, 0, nullptr);
    EnvButton->AddToolTip(this, reinterpret_cast<LocString*>("This is a test"_xconst));

    // Time-of-day icon strip.
    string tod_icons;
    tod_icons.Init(100);
    tod_icons = "race_imorn|race_inoon|race_isuns|race_inite";
    AddBMLabel(-1, const_cast<char*>("TOD Icons"), &tod_icons, 0.5f, 0.34999999f,
        reinterpret_cast<i32*>(&MMSTATE.TimeOfDay));

    // Weather icon strip.
    string weather_icons;
    weather_icons.Init(100);
    weather_icons = "race_isun|race_ifog|race_irain|race_isnow";
    AddBMLabel(-1, const_cast<char*>("Weather Icons"), &weather_icons, 0.5f, 0.5f,
        reinterpret_cast<i32*>(&MMSTATE.Weather));

    f32 ped_y = 0.6f;
    if (!IsMultiplayer)
    {
        TrafficSlider = AddSlider(9, reinterpret_cast<LocString*>("TRAFFIC DENSITY"_xconst), &MMSTATE.AmbientDensity, 0.4f,
            0.6f, widget_width, widget_height, 0.0f, 1.0f, 11, 0, 20, 0, nullptr);
        TrafficSlider->SetReadWrite(0);

        CopSlider = AddSlider(10, reinterpret_cast<LocString*>("COP DENSITY"_xconst), &MMSTATE.CopDensity, 0.4f, 0.7f,
            widget_width, widget_height, 0.0f, 1.0f, 11, 0, 20, 0, nullptr);
        ped_y = 0.8f;
        CopSlider->SetReadWrite(0);
    }

    PedSlider = AddSlider(11, reinterpret_cast<LocString*>("PEDESTRIAN DENSITY"_xconst), &MMSTATE.PedDensity, 0.4f,
        ped_y, widget_width, widget_height, 0.0f, 1.0f, 11, 0, 20, 0, nullptr);
    f32 next_y = ped_y + 0.1f;
    PedSlider->SetReadWrite(0);

    if (IsMultiplayer == 1)
    {
        AddTextField(-1, reinterpret_cast<LocString*>("Password"_xconst), reinterpret_cast<char*>(gapC8), 0.4f, next_y,
            widget_width, widget_height, 8, 1, 183, 24, 0, nullptr);

        next_y = next_y + 0.2f;
        AddTextRoller2(-1, reinterpret_cast<LocString*>("Max Players"_xconst), reinterpret_cast<i32*>(&MaxPlayers), 0.4f,
            next_y, widget_width, widget_height, MenuMgr()->GetOpponentCountStrings(), 0, 10, -1, MenuMgr()->GetFontHeight1(),
            nullptr); // MOD: reverted to 10 (cap is back at kMaxNetPlayers=8; the InitNetworkPlayers clamp keeps >8 safe)
    }

    // Race-description icon strip.
    string desc_icons;
    // MOD (NOT vanilla): the BMLabel indexes this strip by GameMode, which is a RADIO index — and the custom
    // modes occupy radios 5..13 (kFirstCustomRadio upward). So the strip needs an entry for EVERY radio, not
    // just the vanilla 0..4, or the custom modes read past the end of it. Entries 5..13 reuse the circuit
    // banner as placeholder art (every custom mode runs on the circuit pipeline underneath).
    // Keep the entry count == 5 + SpCustom::DropdownCount() - 1 when modes are added.
    desc_icons.Init(200); // MOD: raised from 50 - the strip outgrew the original reservation
    desc_icons = "race_tblitz|race_tcirc|race_twaypt|race_troam|race_tcops|"
                 "race_tcirc|race_tcirc|race_tcirc|race_tcirc|race_tcirc|"
                 "race_tcirc|race_tcirc|race_tcirc|race_tcirc";
    AddBMLabel(-1, const_cast<char*>("race desc icons"), &desc_icons, 0.4844f, 0.25f, &GameMode);

    // Change-environment button (killed when there is only one city to choose from).
    f32 cenv_y = button_height + next_y;
    ChangeEnvButton = AddBMButton(8, "race_cenv"_xconst, left_margin, cenv_y, 4, nullptr, nullptr, -1, 0, nullptr);
    if (CityListPtr->NumCities < 2)
        ChangeEnvButton->Kill();

    // ===================================== MOD (NOT vanilla) =====================================
    // THE CUSTOM MODE PICKER. Created LAST (after every other widget) so it does NOT bump widget_count_ for the
    // rollers/dropdown/sliders — those key their saved screen positions on the creation INDEX via
    // RetrieveWidgetData, so inserting a widget earlier shifts every later one onto somebody else's stored
    // entry (the menu mess). A widget added at a fresh ordinal has no stored entry, so the coordinates passed
    // below are honoured as written.
    //
    // SINGLE-PLAYER: one UITextDropdown listing every custom mode, styled like the CAR COLOR dropdown in the
    // garage. It REPLACED a column of eight one-button-per-mode radios that had grown down the left of this
    // menu and was about to grow again. The dropdown writes a plain index; CustomModeCB turns that into the
    // same GameMode radio value the buttons used to set, so nothing downstream changed.
    //
    // MULTIPLAYER: still ONE button - "Time attack" (radio 12). The other custom modes are single-player-only
    // (they drive AI opponents), but Time Attack is humans-only and runs on the MP Circuit pipeline, so it
    // belongs in the host-race menu too. NOTE: the pick is not networked yet, so each client selects it in
    // their own menu (or passes -timeattack); see mmgame/mod_timeattack_mp.h.
    if (ModeButtons[0])
    {
        // ---- HOW A WIDGET IN THIS MENU ACTUALLY GETS POSITIONED --------------------------------------------
        // Two transforms sit between "the x/y you pass to an Add* call" and "where the widget lands", and the
        // SECOND one is the one that bites:
        //
        //   1. UIMenu::ScaleWidget maps into the menu's sub-rect: final = menu_origin + passed * menu_size.
        //      For the race menu that rect is (0,0)-(1,1), i.e. identity — but it is not identity for every
        //      menu, so a coordinate READ BACK off a neighbouring widget (uiWidget::X/Y, already in final
        //      space) is converted back to menu space below before being passed on.
        //
        //   2. WArray::RetrieveWidgetData(menu_id, ORDINAL, x, y, w, h) then OVERWRITES what you passed with a
        //      stored entry keyed on (menu id, the widget's creation index). This menu's stored table has
        //      entries beyond the widget count, so a brand-new widget at a fresh ordinal is NOT free to place
        //      itself — the first cut of this dropdown asked for the left column and was silently moved to
        //      (0.82, 0.83), bottom-right, off behind everything else.
        //
        // Fighting (2) is hopeless: UITextDropdown::Init derives DrawX/DrawY/DropPixelX/DropPixelY from the
        // coordinates it is handed, so patching uiWidget::X/Y afterwards moves the hit box and not the pixels.
        // Instead we USE the mechanism: write the entry for the ordinal this dropdown is about to occupy, so
        // RetrieveWidgetData hands Init exactly the position we chose. That is precisely what the in-game menu
        // editor does, and it works whether or not an entry already existed.
        const f32 menu_w = (menu_width_ != 0.0f) ? menu_width_ : 1.0f;
        const f32 menu_h = (menu_height_ != 0.0f) ? menu_height_ : 1.0f;

        // The mode-button column, measured. Left edge = the left-most button; bottom edge = the lowest one.
        // The DB does not lay them out in creation order (e.g. "Cruise" can end up on top), and MP has the
        // extra [4] "Cops & robbers", so scan rather than index. Button Height is in PIXELS (the convention
        // this file already uses), hence the divide by the pipe height to reach final space.
        const f32 pipe_h = static_cast<f32>(agiPipeline::CurrentPipe->GetHeight());

        UIBMButton* bottom = ModeButtons[0];
        f32 col_left = ModeButtons[0]->X;
        f32 col_bottom = ModeButtons[0]->Y + static_cast<f32>(ModeButtons[0]->Height) / pipe_h;

        for (i32 b = 1; b <= 4; ++b)
        {
            if (!ModeButtons[b])
                continue;
            if (ModeButtons[b]->X < col_left)
                col_left = ModeButtons[b]->X;
            const f32 edge = ModeButtons[b]->Y + static_cast<f32>(ModeButtons[b]->Height) / pipe_h;
            if (edge > col_bottom)
            {
                col_bottom = edge;
                bottom = ModeButtons[b];
            }
        }

        // One button's height, in FINAL space, used for the gap below the column.
        const f32 row_h = static_cast<f32>(bottom->Height) / pipe_h;

        // Menu space, ready to be passed to an Add* call (which will scale it exactly once).
        const f32 btnX = (col_left - menu_x_) / menu_w;
        const f32 col_bh = row_h / menu_h;

        // The blank frame bitmap differs per menu, and the widget's LABEL is that bitmap name - which has to be
        // present in the menu's SetNavigationOrder list (mmgame/interface.cpp) or it asserts "Unexpected widget".
        // The SP race menu lists "race_drop_frame"; the MP host-race menu lists "host_drop_frame".
        aconst char* frame_bmp = IsMultiplayer ? "host_drop_frame"_xconst : "race_drop_frame"_xconst;

        // Helper: a blank dropdown-frame button at (x,y) with a disabled text label on top. Labels are Disabled
        // (AddLabel calls Disable()) so the menu's hit-test skips them and the click falls THROUGH to the frame
        // button → the mode switches. The frame's auto hit-area is tiny, so widen it to the label's bounds.
        const auto makeModeButton = [&](i32 slot, i32 radio, char* label, f32 y) {
            ModeButtons[slot] = AddBMButton(-1, frame_bmp, btnX, y, 6,
                ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::GameCallback), this), &GameMode, radio,
                0,
                ::Callback(reinterpret_cast< ::Callback::Member1>(&RaceMenuBase::FocusDescription), this,
                    reinterpret_cast<void*>(radio)));
            UILabel* tag = AddLabel(-1, reinterpret_cast<LocString*>(label), btnX + 0.02f, y + 0.004f, 0.28f,
                col_bh, 0, 20);
            tag->SetText(reinterpret_cast<LocString*>(label));
            if (slot >= 0 && slot < 14)
                s_customModeLabels[slot] = tag; // remember it so GameCallback can highlight the selected mode
            ModeButtons[slot]->MinX = tag->MinX;
            ModeButtons[slot]->MinY = tag->MinY;
            ModeButtons[slot]->MaxX = tag->MaxX;
            ModeButtons[slot]->MaxY = tag->MaxY;
        };

        // First custom row: just under the bottom edge of the mode-button column, in MENU space. (MP's single
        // button keeps this; the SP dropdown computes its own row below, because the LAPS / CHECKPOINTS /
        // OPPONENTS rows live directly under the buttons and a full-width dropdown would sit on top of them.)
        const f32 y5 = (col_bottom + row_h * 0.35f - menu_y_) / menu_h;

        if (IsMultiplayer)
        {
            // Humans-only mode: the sole custom entry that makes sense over the network. Still a button —
            // a one-entry dropdown would be worse than a checkbox.
            makeModeButton(12, 12, "Time attack"_xconst, y5);
            HighlightSelectedCustomMode(GameMode);
        }
        else
        {
            // Seed the dropdown from whatever custom mode is currently selected (SpCustom is a process-wide
            // static, so it survives leaving and re-entering this menu) BEFORE the widget is built — Init
            // copies the value pointer's contents into CurValue.
            CustomModeUI = SpCustom::IndexOf(SpCustom::Selected());

            // deco_mode 1 = draw the caption text; the CAR COLOR dropdown passes 0 (no caption) because its
            // own colour names make it obvious. A bare box in the mode column would not be, so this one keeps
            // its "CUSTOM MODE" caption. Everything else — the frame, the drop arrow, the option list format —
            // is the same widget the garage uses. (init_arg8/init_arg10 are ignored by UITextDropdown::Init;
            // they are passed as the garage passes them purely so the two call sites read alike.)
            // ---- WHERE IT GOES ---------------------------------------------------------------------------
            // MEASURED, not computed. uiWidget's geometry fields are not in one consistent unit — on these
            // bitmap buttons Width and Height are PIXELS (which is why the existing code divides Height by the
            // pipe height), while the rollers report GetScreenHeight() == 0 and carry their real extent in
            // MaxY. Deriving a "column span" from those mixed units is how the first attempt at this ended up
            // asking for y = 0.977, off the bottom of the screen.
            //
            // So these come from the [BRUIDBG] layout dump below, off a real run of this menu:
            //     mode buttons   x 0.0719 -> 0.4031, rows ending at y 0.4375
            //     LAPS/CHECKPTS  y 0.4625      (one row, shares its slot)
            //     OPPONENTS      y 0.5312      (framed bottom ~0.60)
            //     next thing down the LEFT column: nothing (TRAFFIC DENSITY starts at x 0.3984, y 0.7396)
            // which leaves the band below the OPPONENTS row free and column-aligned. The dump is kept
            // permanently so that if the stored layout ever changes, the overlap shows up as a log line rather
            // than as a dropdown nobody can find.
            //
            // The gametype column is the buttons PLUS the LAPS / CHECKPOINTS / OPPONENTS rows stacked under
            // them; "under the gametypes" therefore means under all of that, not under the last button (which
            // is where the laps roller lives).
            const f32 kColLeft = 0.0719f;  // left edge of the mode-button column
            const f32 kColWidth = 0.3312f; // its width (0.4031 - 0.0719)
            const f32 kColStackY = 0.6200f; // first free row below the OPPONENTS roller

            const f32 drop_x = (kColLeft - menu_x_) / menu_w;
            const f32 drop_y = (kColStackY - menu_y_) / menu_h;
            const f32 drop_w = kColWidth / menu_w; // match the mode buttons' width so the column lines up

            // Claim the stored-table entry for the ordinal this dropdown is about to take (see the long note
            // above). widget_count_ is read BEFORE the Add* call because that is the ordinal Add* will use.
            if (WArray* wstore = MenuMgr()->GetWidgetArray())
            {
                // The stored Vector4 packs the rect as w=x, x=y, y=w, z=h (see wstore.cpp).
                Vector4 want;
                want.w = drop_x;
                want.x = drop_y;
                want.y = drop_w;
                want.z = widget_height;

                const i32 ordinal = GetWidgetCount();
                bool patched = false;

                for (i32 e = 0; e < wstore->Count; ++e)
                {
                    if (wstore->Entries[e].MenuID != menu_id_ || wstore->Entries[e].WidgetID != ordinal)
                        continue;
                    wstore->Entries[e].Position = want;
                    patched = true;
                    break;
                }

                if (!patched)
                    wstore->AddWidgetData(menu_id_, ordinal, want, const_cast<char*>("CUSTOM MODE"));

                Displayf(">>> [BRUIDBG] stored-table entry for (menu %d, ordinal %d): %s -> (%.4f,%.4f) %.4fx%.4f",
                    menu_id_, ordinal, patched ? "PATCHED existing" : "ADDED new", drop_x, drop_y, drop_w,
                    widget_height);
            }

            CustomModeDropdown = AddTextDropdown(-1, reinterpret_cast<LocString*>("CUSTOM MODE"_xconst),
                &CustomModeUI, drop_x, drop_y, drop_w, widget_height,
                string(SpCustom::DropdownOptions()), 1, 1, 10,
                ::Callback(static_cast< ::Callback::Member0>(&RaceMenuBase::CustomModeCB), this), nullptr);

            // ---- LAYOUT DUMP -------------------------------------------------------------------------------
            // Placement in this menu is not computable: coordinates are either overwritten from the widget DB
            // (RetrieveWidgetData, keyed on the creation ORDINAL) or transformed by ScaleWidget. So log where
            // every widget ACTUALLY landed and flag anything the new dropdown's span overlaps. This turns
            // "does it collide?" from an eyeball question into a grep, which is what settled the same problem
            // for the garage's UNDERGLOW dropdown. Grep the log for [BRUIDBG].
            if (CustomModeDropdown)
            {
                const f32 dd_x0 = CustomModeDropdown->X;
                const f32 dd_y0 = CustomModeDropdown->Y;
                const f32 dd_x1 = dd_x0 + CustomModeDropdown->Width;
                const f32 dd_y1 = dd_y0 + CustomModeDropdown->GetScreenHeight();

                Displayf(">>> [BRUIDBG] menu rect: origin (%.4f,%.4f) size (%.4f,%.4f)", menu_x_, menu_y_,
                    menu_width_, menu_height_);
                Displayf(">>> [BRUIDBG] mode-button column measured: left=%.4f bottom=%.4f rowH=%.4f", col_left,
                    col_bottom, row_h);
                Displayf(">>> [BRUIDBG] asked menu-space (%.4f,%.4f) w=%.4f -> landed final (%.4f,%.4f)-(%.4f,%.4f)",
                    drop_x, drop_y, drop_w, dd_x0, dd_y0, dd_x1, dd_y1);

                for (i32 w = 0; w < GetWidgetCount(); ++w)
                {
                    uiWidget* other = GetWidget(w);
                    if (!other || other == CustomModeDropdown)
                        continue;

                    const f32 ox0 = other->X;
                    const f32 oy0 = other->Y;
                    const f32 ox1 = ox0 + other->Width;
                    const f32 oy1 = oy0 + other->GetScreenHeight();

                    const bool overlaps = (ox0 < dd_x1) && (ox1 > dd_x0) && (oy0 < dd_y1) && (oy1 > dd_y0);

                    Displayf(">>> [BRUIDBG]   %-20s (%.4f,%.4f)-(%.4f,%.4f)%s",
                        other->Label ? other->Label : "(no label)", ox0, oy0, ox1, oy1,
                        overlaps ? "   <== OVERLAPS CUSTOM MODE" : "");
                }
            }
        }
    }
    // ============================================================================================

    field_B4 = 0;
    SetBstate(0);

    if (!BlitzData.GetNumRaces())
        ModeButtons[0]->Kill();
    if (!CircuitData.GetNumRaces())
    {
        ModeButtons[1]->Kill();
        // MOD: the custom modes are circuit-backed → no circuits means no custom modes either. In SP that is
        // the whole dropdown; in MP it is the one "Time attack" button. The loop covers any custom radio that
        // happens to have a button in this layout, so adding modes needs no change here.
        if (CustomModeDropdown)
        {
            CustomModeUI = 0;
            SpCustom::SetSelected(SpCustom::None); // a stale pick must not survive into a circuit-less city
            CustomModeDropdown->SetValue(0);
            // TurnOff, not Kill: Kill() is a UIBMButton method, not a uiWidget one. TurnOff is the same
            // mechanism WidgetOnOff uses to hide the RACE NAME dropdown per game mode.
            WidgetOnOff(0, CustomModeDropdown);
        }
        for (i32 b = 5; b < 14; ++b)
            if (ModeButtons[b])
                ModeButtons[b]->Kill();
    }

    ChangeLocalVals();
    CityChange();
}

void RaceMenuBase::UsesLobby(i32 /*arg1*/)
{}

void RaceMenuBase::FocusDescription(i32 mode)
{
    if (!IsMultiplayer && mode == 4)
        GameMode = 0;
}

void RaceMenuBase::WidgetOnOff(i32 on, uiWidget* widget)
{
    if (widget)
    {
        if (on)
            widget->TurnOn();
        else
            widget->TurnOff();
    }
}

void RaceMenuBase::SetRW()
{
    b32 readOnly = true;
    i32 unlockAll = MMSTATE.UnlockAllRaces == 1;
    // MOD (NOT vanilla, race-limit feature): with the race cap raised to 32 (kMaxRaces), EventId reaches 31, and
    // a SIGNED `1 << 31` is overflow-UB. Use an UNSIGNED shift (well-defined) then reinterpret as the i32 mask
    // bit. 32 is the ceiling precisely because these masks are i32 — one bit per race. (Vanilla: `1 << EventId`.)
    i32 eventBit = static_cast<i32>(1u << MMSTATE.EventId);

    switch (GameMode)
    {
        case 0:
            WidgetOnOff(0, LapsRoller);
            WidgetOnOff(0, OpponentsRoller);
            WidgetOnOff(0, dword13C);
            WidgetOnOff(0, dword140);
            if (eventBit & BlitzMask)
            {
                WidgetOnOff(1, CheckpointsRoller);
                readOnly = false;
            }
            else
            {
                WidgetOnOff(unlockAll, CheckpointsRoller);
                readOnly = unlockAll == 0;
            }
            break;

        case 1:
            WidgetOnOff(0, LapsRoller);
            WidgetOnOff(0, CheckpointsRoller);
            WidgetOnOff(0, OpponentsRoller);
            WidgetOnOff(0, dword13C);
            WidgetOnOff(0, dword140);
            if (eventBit & CircuitMask)
            {
                WidgetOnOff(1, LapsRoller);
                WidgetOnOff(1, OpponentsRoller);
                readOnly = false;
            }
            else
            {
                WidgetOnOff(unlockAll, LapsRoller);
                WidgetOnOff(unlockAll, OpponentsRoller);
                readOnly = unlockAll == 0;
            }
            break;

        case 2:
            WidgetOnOff(0, LapsRoller);
            WidgetOnOff(0, CheckpointsRoller);
            WidgetOnOff(0, OpponentsRoller);
            WidgetOnOff(0, dword13C);
            WidgetOnOff(0, dword140);
            // ===================================== MOD (NOT vanilla) =====================================
            // Show the OPPONENTS roller for CHECKPOINT races (GameMode 2) too. VANILLA only showed it on
            // Circuit (case 1) — Checkpoint turned all rollers off. Gated exactly like Circuit: on for an
            // available/unlocked checkpoint event. The roller is capped at the race's opponent count by
            // AICallback (already clamps to the data via GetNumOpponents), bounded by mmGame::MaxOpponents
            // (=128). FOLLOW-UP (logged): AICallback hardcodes CircuitData.GetNumOpponents — for Checkpoint
            // the cap should read the Checkpoint race data (RaceData), else the clamp count may be wrong.
            if (eventBit & CheckpointMask)
                WidgetOnOff(1, OpponentsRoller); // MOD
            else
                WidgetOnOff(unlockAll, OpponentsRoller); // MOD
            // ============================================================================================
            readOnly = (eventBit & CheckpointMask) == 0 && unlockAll == 0;
            break;

        case 3:
            readOnly = false;
            WidgetOnOff(0, LapsRoller);
            WidgetOnOff(0, CheckpointsRoller);
            WidgetOnOff(0, OpponentsRoller);
            WidgetOnOff(0, dword13C);
            WidgetOnOff(0, dword140);
            break;

        // ===================================== MOD (NOT vanilla) =====================================
        // Custom / Waypoint Hunt: show ONLY the OPPONENTS roller (pick how many cars to hunt against).
        // No LAPS/CHECKPOINTS — the mode is elimination rounds, not laps. Always editable.
        // Time Attack (12) shares this layout: OPPONENTS = how many rivals share the track, and LAPS is not
        // a menu choice there either (laps-per-run is fixed at 1 unless -talaps says otherwise).
        // Battle Royale (13) too: OPPONENTS = how many cars are in the lobby, and it has no laps at all
        // (its waypoint route is deactivated outright).
        // MOD: 6..11 (Bomb Tag + the five CnR variants) now share this branch as well. They always did want
        // exactly this layout, but they had no case at all and so fell through `default:` and inherited
        // whichever rollers the PREVIOUS mode had left on screen - which only became obvious once the dropdown
        // made all of them one click apart.
        case 5:
        case 6:
        case 7:
        case 8:
        case 9:
        case 10:
        case 11:
        case 12:
        case 13:
            readOnly = false;
            WidgetOnOff(0, LapsRoller);
            WidgetOnOff(0, CheckpointsRoller);
            WidgetOnOff(1, OpponentsRoller);
            WidgetOnOff(0, dword13C);
            WidgetOnOff(0, dword140);
            break;
        // ============================================================================================

        case 4:
            WidgetOnOff(0, LapsRoller);
            WidgetOnOff(0, CheckpointsRoller);
            WidgetOnOff(1, dword13C);
            WidgetOnOff(1, dword140);
            break;

        default:
            break;
    }

    if (IsMultiplayer == 1)
    {
        WidgetOnOff(0, OpponentsRoller);
        readOnly = false;
    }

    EnvButton->SetReadOnly(readOnly);

    if (readOnly)
        EnvButton->Kill();
    else
        EnvButton->Unkill();
}

b32 RaceMenuBase::IsEnvEnabled()
{
    return EnvButton->State != 4;
}

// Blitz (case 0 / mmGameMode::Blitz) environment density defaults.
static constexpr f32 kBlitzDefaultPedDensity = 0.25f;
static constexpr f32 kBlitzDefaultAmbientDensity = 0.5f;
static constexpr f32 kBlitzDefaultCopDensity = 1.0f;

// ===================================== MOD (NOT vanilla) =====================================
// The actual opponent count defined in the per-race AIMAP data file (race<N>.aimap / circuit<N>.aimap /
// blitz<N>.aimap), used to CROSS-CHECK against mmRaceData::GetNumOpponents (which is a flat 8 for every
// race). Loads a temporary aiRaceData and counts its VALID opponents (path-file present) — exactly the
// count the game caps spawning to at race start (aiMap::Init). The aiRaceData ctor is null-guarded, so a
// missing file → 0 → returns -1 (no cross-check; fall back to GetNumOpponents). Set per race-select,
// read in AICallback to take min(GetNumOpponents, this).
static i32 g_RaceFileOpponentCount = -1;

static i32 GetRaceFileOpponentCount(mmGameMode mode, i32 eventId)
{
    mmCityInfo* city = CityListPtr ? CityListPtr->GetCurrentCity() : nullptr;
    if (!city)
        return -1;

    char data_file[128];
    switch (mode)
    {
        case mmGameMode::Checkpoint: arts_sprintf(data_file, "race%d.aimap", eventId); break;
        case mmGameMode::Circuit:    arts_sprintf(data_file, "circuit%d.aimap", eventId); break;
        case mmGameMode::Blitz:      arts_sprintf(data_file, "blitz%d.aimap", eventId); break;
        default: return -1;
    }

    aiRaceData rd(data_file, city->RaceDir);
    i32 n = rd.Opponents.Size();
    return n > 0 ? n : -1;
}
// ============================================================================================

void RaceMenuBase::SetStateRace()
{
    i32 eventId = MMSTATE.EventId;

    switch (static_cast<i32>(MMSTATE.GameMode))
    {
        case 0:
            MMSTATE.PedDensity = kBlitzDefaultPedDensity;
            MMSTATE.AmbientDensity = kBlitzDefaultAmbientDensity;
            MMSTATE.CopDensity = kBlitzDefaultCopDensity;
            MMSTATE.Weather = static_cast<mmWeather>(0);
            MMSTATE.TimeOfDay = static_cast<mmTimeOfDay>(1);
            UsesLobby(0);
            break;

        case 1:
            if (MMSTATE.EventId < 0 || eventId >= RaceData.GetNumRaces())
            {
                UsesLobby(1);
                break;
            }
            MMSTATE.MaxOpponents = static_cast<f32>(RaceData.GetNumOpponents(eventId, MMSTATE.Difficulty));
            // MOD (NOT vanilla): seed the racebase OPPONENTS roller member from the Checkpoint race data
            // + clamp via AICallback, so the roller (now shown for Checkpoint) displays the ACTUAL
            // opponent count from the race files instead of defaulting to 1. Mirrors the Circuit case.
            // Also cross-check against the AIMAP file's real opponent count (AICallback takes the lower).
            g_RaceFileOpponentCount = GetRaceFileOpponentCount(MMSTATE.GameMode, eventId); // MOD
            MaxOpponents = RaceData.GetNumOpponents(eventId, MMSTATE.Difficulty);
            AICallback();
            MMSTATE.CopDensity = static_cast<f32>(RaceData.GetNumCops(eventId, MMSTATE.Difficulty));
            MMSTATE.PedDensity = RaceData.GetPedDensity(eventId, MMSTATE.Difficulty);
            MMSTATE.AmbientDensity = RaceData.GetAmbientDensity(eventId, MMSTATE.Difficulty);
            MMSTATE.TimeOfDay = static_cast<mmTimeOfDay>(RaceData.GetTimeOfDay(eventId, MMSTATE.Difficulty));
            MMSTATE.Weather = static_cast<mmWeather>(RaceData.GetWeather(eventId, MMSTATE.Difficulty));
            MMSTATE.NumLaps = 1;
            MMSTATE.TimeLimit = RaceData.GetTimeLimit(eventId, MMSTATE.Difficulty);
            MMSTATE.RaceDifficulty = RaceData.GetDifficulty(eventId, MMSTATE.Difficulty);
            if (MMSTATE.UnlockAllRaces)
                RaceDropdown->SetDisabledMask(0);
            else
                RaceDropdown->SetDisabledMask(~UnlockedMask);
            RaceDropdown->SetValue(MMSTATE.EventId);
            UsesLobby(1);
            break;

        case 3:
            if (MMSTATE.EventId < 0 || eventId >= CircuitData.GetNumRaces())
            {
                UsesLobby(1);
                break;
            }
            g_RaceFileOpponentCount = GetRaceFileOpponentCount(MMSTATE.GameMode, eventId); // MOD: AIMAP cross-check
            MaxOpponents = CircuitData.GetNumOpponents(eventId, MMSTATE.Difficulty);
            AICallback();
            MMSTATE.CopDensity = static_cast<f32>(CircuitData.GetNumCops(eventId, MMSTATE.Difficulty));
            MMSTATE.PedDensity = CircuitData.GetPedDensity(eventId, MMSTATE.Difficulty);
            MMSTATE.AmbientDensity = CircuitData.GetAmbientDensity(eventId, MMSTATE.Difficulty);
            MMSTATE.TimeOfDay = static_cast<mmTimeOfDay>(CircuitData.GetTimeOfDay(eventId, MMSTATE.Difficulty));
            MMSTATE.Weather = static_cast<mmWeather>(CircuitData.GetWeather(eventId, MMSTATE.Difficulty));
            MMSTATE.NumLaps = CircuitData.GetNumLaps(eventId, MMSTATE.Difficulty);
            MMSTATE.TimeLimit = CircuitData.GetTimeLimit(eventId, MMSTATE.Difficulty);
            MMSTATE.RaceDifficulty = CircuitData.GetDifficulty(eventId, MMSTATE.Difficulty);
            NumLaps = MMSTATE.NumLaps - 1;
            RaceDropdown->SetDisabledMask(0);
            UsesLobby(1);
            break;

        case 4:
            if (MMSTATE.EventId >= 0 && eventId < BlitzData.GetNumRaces())
            {
                MMSTATE.CopDensity = static_cast<f32>(BlitzData.GetNumCops(eventId, MMSTATE.Difficulty));
                MMSTATE.PedDensity = BlitzData.GetPedDensity(eventId, MMSTATE.Difficulty);
                MMSTATE.AmbientDensity = BlitzData.GetAmbientDensity(eventId, MMSTATE.Difficulty);
                MMSTATE.TimeOfDay = static_cast<mmTimeOfDay>(BlitzData.GetTimeOfDay(eventId, MMSTATE.Difficulty));
                MMSTATE.Weather = static_cast<mmWeather>(BlitzData.GetWeather(eventId, MMSTATE.Difficulty));
                NumLaps = BlitzData.GetNumLaps(eventId, MMSTATE.Difficulty);
                WPCallback();
                MMSTATE.TimeLimit = BlitzData.GetTimeLimit(eventId, MMSTATE.Difficulty);
                MMSTATE.RaceDifficulty = BlitzData.GetDifficulty(eventId, MMSTATE.Difficulty);
                RaceDropdown->SetDisabledMask(0);
            }
            UsesLobby(1);
            break;

        default:
            RaceDropdown->SetDisabledMask(-1);
            UsesLobby(0);
            break;
    }

    SetRW();
    Weather = static_cast<i32>(MMSTATE.Weather) + 1;
    TimeOfDay = static_cast<i32>(MMSTATE.TimeOfDay) + 1;
}

void RaceMenuBase::ChangeLocalVals()
{
    switch (static_cast<i32>(MMSTATE.GameMode))
    {
        case 0:
            WidgetOnOff(0, RaceDropdown);
            GameMode = 3;
            break;

        case 1:
            WidgetOnOff(1, RaceDropdown);
            RaceDropdown->AssignString(MenuManager::Instance->GetCheckpointNames());
            GameMode = 2;
            break;

        case 2:
            WidgetOnOff(0, RaceDropdown);
            GameMode = 4;
            break;

        case 3:
            // MOD (NOT vanilla): MMSTATE.GameMode == Circuit(3) backs the vanilla Circuit mode AND every custom
            // mode. SpCustom::IsActive() disambiguates and SpCustomToRadio maps back to the right radio button;
            // most custom modes then hide the race-name dropdown because they always run on circuit 0. Time
            // Attack is the exception — its circuit IS the track, so it keeps the dropdown. Without a custom
            // mode this is a normal Circuit race with the circuit-name dropdown (radio 1).
            // MOD: in MULTIPLAYER only Time Attack exists as a custom mode - the others drive AI opponents and
            // have no MP button. Without this guard a leftover single-player pick (SpCustom is a process-wide
            // static) would put the MP menu on a radio index that has no button here.
            if (SpCustom::IsActive() && (!IsMultiplayer || SpCustom::Selected() == SpCustom::TimeAttack))
            {
                if (SpCustomPicksItsRace())
                {
                    // MOD: Time Attack — keep the circuit-name dropdown so the player designates the track.
                    WidgetOnOff(1, RaceDropdown);
                    RaceDropdown->AssignString(MenuManager::Instance->GetCircuitNames());
                    if (MMSTATE.EventId >= CircuitData.GetNumRaces())
                        MMSTATE.EventId = 0;
                }
                else
                {
                    WidgetOnOff(0, RaceDropdown); // no race-name dropdown for the other custom modes
                    MMSTATE.EventId = 0;          // they always run on circuit 0 underneath
                }
                GameMode = SpCustomToRadio();
            }
            else
            {
                WidgetOnOff(1, RaceDropdown);
                RaceDropdown->AssignString(MenuManager::Instance->GetCircuitNames());
                GameMode = 1;
                if (MMSTATE.EventId >= CircuitData.GetNumRaces())
                    MMSTATE.EventId = 0;
            }
            AICallback();
            NumLaps = MMSTATE.NumLaps - 1;
            break;

        case 4:
            WidgetOnOff(1, RaceDropdown);
            RaceDropdown->AssignString(MenuManager::Instance->GetBlitzNames());
            GameMode = 0;
            if (MMSTATE.EventId >= BlitzData.GetNumRaces())
                MMSTATE.EventId = 0;
            WPCallback();
            break;

        default:
            break;
    }

    // MOD (NOT vanilla): ChangeLocalVals is the one place that derives GameMode from the SHARED SpCustom
    // selection (case 3 above), and it is reached without going through GameCallback - SyncRaceState calls it
    // directly when the menu is re-entered. Re-point the dropdown here too, or coming back into the race menu
    // would show NONE next to a live custom mode.
    {
        const i32 customIndex = RadioToCustomIndex(GameMode);
        CustomModeUI = customIndex;
        if (CustomModeDropdown)
            CustomModeDropdown->SetValue(customIndex);
    }

    FocusDescription(GameMode);
}

void RaceMenuBase::SyncRaceState()
{
    switch (static_cast<i32>(MMSTATE.GameMode))
    {
        case 0: GameMode = 3; break;
        case 1: GameMode = 2; break;
        case 2: GameMode = 4; break;
        // MOD: custom modes share enum Circuit(3); map back to their radio (5 = Waypoint Hunt, 6 = Bomb Tag,
        // 7..11 = the CnR variants, 12 = Time Attack) — see SpCustomToRadio.
        case 3:
            // MOD: same MP guard as SetStateRace - only Time Attack is a valid custom mode over the network.
            GameMode = (SpCustom::IsActive() && (!IsMultiplayer || SpCustom::Selected() == SpCustom::TimeAttack))
                ? SpCustomToRadio()
                : 1;
            break;
        case 4: GameMode = 0; break;
        default: break;
    }

    SetStateRace();
    ChangeLocalVals();
}

void RaceMenuBase::CityChange()
{
    char file[64];
    char dir[32];

    mmCityInfo* city = CityListPtr->GetCurrentCity();
    arts_strcpy(dir, city->RaceDir);

    if (city->CheckpointCount)
    {
        arts_sprintf(file, "%s\\mmracedata", dir);
        RaceData.Load(file);
        ModeButtons[2]->Unkill();
    }
    else
    {
        ModeButtons[2]->Kill();
        if (GameMode == 2)
            GameMode = 3;
    }

    if (city->CircuitCount)
    {
        arts_sprintf(file, "%s\\mmcircuitdata", dir);
        CircuitData.Load(file);
        ModeButtons[1]->Unkill();
        // MOD (NOT vanilla): every custom mode is circuit-backed, so the CUSTOM MODE dropdown lives and dies
        // with the circuit button. Kept in step HERE as well as in Init because switching city is the other
        // way a circuit-less map can be reached — and switching BACK has to bring them all round again.
        WidgetOnOff(1, CustomModeDropdown);
        for (i32 b = 5; b < 14; ++b)
            if (ModeButtons[b])
                ModeButtons[b]->Unkill();
    }
    else
    {
        ModeButtons[1]->Kill();
        if (GameMode == 1)
            GameMode = 3;

        // MOD: no circuits -> no custom modes. Drop any live pick as well as hiding the control, or the mode
        // would still be armed when the race starts on a map that cannot host it.
        if (CustomModeDropdown)
        {
            if (RadioToCustomIndex(GameMode) > 0)
                GameMode = 3;
            CustomModeUI = 0;
            CustomModeDropdown->SetValue(0);
            SpCustom::SetSelected(SpCustom::None);
            WidgetOnOff(0, CustomModeDropdown);
        }
        for (i32 b = 5; b < 14; ++b)
            if (ModeButtons[b])
                ModeButtons[b]->Kill();
    }

    if (city->BlitzCount)
    {
        arts_sprintf(file, "%s\\mmblitzdata", dir);
        BlitzData.Load(file);
        ModeButtons[0]->Unkill();
    }
    else
    {
        ModeButtons[0]->Kill();
        if (!GameMode)
            GameMode = 3;
    }

    this->Callback.Call(nullptr);
    GameCallback();
}

void RaceMenuBase::GameCallback()
{
    // MOD (NOT vanilla): every custom mode is a RADIO index at or above kFirstCustomRadio and runs the full
    // Circuit pipeline (city + opponents + grid + aimap) with its own overlay flagged. Resolving the index
    // through SpCustom means adding a mode to that one table is all it takes - this function, SetStateRace,
    // SyncRaceState and ChangeLocalVals need no edit. Normal modes (0..4) clear the overlay.
    const i32 customIndex = RadioToCustomIndex(GameMode);

    if (customIndex > 0)
    {
        MMSTATE.GameMode = static_cast<mmGameMode>(3); // Circuit-backed run
    }
    else
    {
        switch (GameMode)
        {
            case 0: MMSTATE.GameMode = static_cast<mmGameMode>(4); break;
            case 1: MMSTATE.GameMode = static_cast<mmGameMode>(3); break;
            case 2: MMSTATE.GameMode = static_cast<mmGameMode>(1); break;
            case 3: MMSTATE.GameMode = static_cast<mmGameMode>(0); break;
            case 4: MMSTATE.GameMode = static_cast<mmGameMode>(2); break;
            default: break;
        }
    }

    SpCustom::SetSelected(SpCustom::ModeAt(customIndex));

    // MOD: keep the CUSTOM MODE dropdown showing the truth. It is not only its own callback that gets here -
    // clicking a vanilla mode button (Blitz/Circuit/Checkpoint/Cruise) also lands in GameCallback, and the
    // dropdown has to snap back to NONE when that happens.
    CustomModeUI = customIndex;
    if (CustomModeDropdown)
        CustomModeDropdown->SetValue(customIndex);

    HighlightSelectedCustomMode(GameMode); // MOD: light the selected Custom-mode label yellow (MP button only)

    MMSTATE.EventId = 0;
    SetStateRace();
    ChangeLocalVals();
}

// MOD (NOT vanilla): the CUSTOM MODE dropdown changed. Translate its index into the mode-radio index GameMode
// already speaks and run the ordinary GameCallback, so SetStateRace / ChangeLocalVals / SetRW / the
// description banner all keep working off the one value they always did.
//
// Index 0 ("NONE") falls back to radio 1 = plain Circuit rather than to whatever vanilla mode happened to be
// selected before: every custom mode is circuit-backed, so Circuit is the mode the player was effectively in.
void RaceMenuBase::CustomModeCB()
{
    if (CustomModeUI < 0 || CustomModeUI >= SpCustom::DropdownCount())
        CustomModeUI = 0;

    GameMode = (CustomModeUI > 0) ? (CustomModeUI + kFirstCustomRadio - 1) : 1;

    GameCallback();
}

void RaceMenuBase::LapsCallback()
{
    MMSTATE.NumLaps = NumLaps + 1;
}

void RaceMenuBase::WPCallback()
{
    i32 blitzLaps = BlitzData.GetNumLaps(MMSTATE.EventId, static_cast<mmSkillLevel>(0));

    if (NumLaps > 0)
    {
        i32 clamped = blitzLaps - 1;
        if (NumLaps < clamped)
            clamped = NumLaps;
        NumLaps = clamped;
        MMSTATE.NumLaps = clamped + 1;
    }
    else
    {
        NumLaps = 0;
        MMSTATE.NumLaps = 1;
    }
}

void RaceMenuBase::AICallback()
{
    // MOD (NOT vanilla): pick the race-data set for the CURRENT mode (vanilla hardcoded CircuitData).
    // Checkpoint (MMSTATE.GameMode 1) → RaceData; Circuit (3) → CircuitData. Required now the OPPONENTS
    // roller also shows for Checkpoint, else its clamp would read the wrong (Circuit) opponent count.
    i32 numOpponents = (static_cast<i32>(MMSTATE.GameMode) == 1)
        ? RaceData.GetNumOpponents(MMSTATE.EventId, static_cast<mmSkillLevel>(0))
        : CircuitData.GetNumOpponents(MMSTATE.EventId, static_cast<mmSkillLevel>(0));

    // MOD (NOT vanilla): cross-check with the AIMAP file's REAL opponent count (set per race-select in
    // SetStateRace) and take the LOWER — so the OPPONENTS roller can't exceed what the map actually
    // defines (mmRaceData::GetNumOpponents is a flat 8 for every race). Mirrors the game's own spawn cap
    // (aiMap::Init: min(aiRaceData->Opponents.Size(), MMSTATE.MaxOpponents)).
    if (g_RaceFileOpponentCount > 0 && g_RaceFileOpponentCount < numOpponents)
        numOpponents = g_RaceFileOpponentCount;

    i32 clamped = numOpponents - 1;

    if (MaxOpponents > 0)
    {
        if (MaxOpponents < clamped)
            clamped = MaxOpponents;
    }
    else
    {
        clamped = 0;
    }

    MaxOpponents = clamped;
    MMSTATE.MaxOpponents = static_cast<f32>(clamped + 1);
}
