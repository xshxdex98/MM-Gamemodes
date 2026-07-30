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

define_dummy_symbol(mmgame_hud);

#include "hud.h"

// asm: FirstPrintTime=dd 1; LastResetTime=dd ?(0); arotX=dd 0C1A00000r(-20.0f); defmass=dd ?(0)
i32 FirstPrintTime = 1;
f32 LastResetTime;
f32 arotX = -20.0f;
f32 defmass;

#include "agi/bitmap.h"
#include "agi/pipeline.h"
#include "agi/viewport.h"
#include "agiworld/meshset.h"
#include "arts7/bank.h"
#include "arts7/cullmgr.h"
#include "arts7/sim.h"
#include "core/string.h"
#include "localize/localize.h"
#include "mmaudio/sound.h"
#include "mmcity/cullcity.h"
#include "mmcityinfo/state.h"
#include "mmeffects/meshform.h"

#include <mem/cmd_param.h> // MOD: -fakehud test flag

// MOD: -fakehud dynamic leaderboard pulls the real AI opponents/bots from AIMAP + their progress from Waypoints.
#include "mmai/aiMap.h"
#include "mmai/aiVehicleOpponent.h"
#include "hudmap.h"
#include "waypoints.h"

#include "game.h" // MOD: GetRacerName (shared randomized opponent/bot names)
#include "gameman.h"
#include "wphud.h"

#include "midtown.h"
#include "mmcamcs/viewcs.h"
#include "mmcar/car.h"
#include "mmcity/positions.h"
#include "player.h"
#include "vector7/matrix34.h"

#include <cmath>
#include <cstdio>
#include <cstring>

// ?mmHUDMetaClass@@3VMetaClass@@A
ARTS_IMPORT extern MetaClass mmHUDMetaClass;

// The original's drag-strip display flag is an unnamed global read only by the
// (debug) drag timer; kept file-local here. Set when DragTimer mass display fires.
static i32 ShowDragTimer = 0;

// Accumulated time since the last on-screen chat message; reset alongside the HUD timers.
static f32 TimeSinceLastChatMessage = 0.0f;

// Shared empty string used to clear the HUD's lower message line.
static LocString EmptyMessage {};

f32 mmTimer::GetTime()
{
    return Time;
}

void mmTimer::Init(b32 count_down, f32 start_time)
{
    CountDown = count_down;
    StartTime = start_time;
    Time = start_time;
}

void mmTimer::Reset()
{
    Time = StartTime;
}

void mmTimer::Start()
{
    Running = true;
}

void mmTimer::StartStop()
{
    Running ^= true;
}

void mmTimer::Stop()
{
    Running = false;
}

void mmTimer::Update()
{
    if (!Running)
        return;

    if (CountDown)
    {
        Time -= Sim()->GetUpdateDelta();

        if (Time <= 0.0f)
        {
            Time = 0.0f;
            Running = false;
        }
    }
    else
    {
        Time += Sim()->GetUpdateDelta();
    }
}

MetaClass* mmHUD::GetClass()
{
    return &mmHUDMetaClass;
}

mmHUD::mmHUD()
{
    // The asNode base and every embedded member (DashView, ExternalView, the three message
    // mmTextNodes, NumberFont, HudElements, Arrow, the three mmTimers, NumberText, PositionText,
    // CDPlayer) are default-constructed automatically by the compiler before this body runs.

    WpHud = nullptr;
    CircuitHud = nullptr;
    CrHud = nullptr;
    TimerCountDown = 0;

    AddChild(&HudElements);
    HudElements.AddChild(&DashView);
    HudElements.AddChild(&ExternalView);

    // PATCH: Disable scaling CD Player Font (the height arg is the fixed 0x18, not a scaled value).
    NumberFont.LoadFont(reinterpret_cast<char*>(LOC_STRING(MM_IDS_BROADWAY)), 0x18, 0xFFFFFF);

    PositionFont = mmText::CreateLocFont(LOC_STRING(MM_IDS_FONT_GILLSANS_12_24_400_2), agiPipeline::CurrentPipe->GetWidth());

    TimerParts[2] = 10;
    TimerParts[5] = 10;
    TimerY = 0;
    WaypointDist = 0;

    HudElements.AddChild(&Arrow);

    ShowTimer = 1;
    field_B4C = 8;

    UpperMessage.Init(0.1f, 0.8f, 0.8f, 0.075f, 1, 1);
    LowerMessage.Init(0.1f, 0.875f, 0.8f, 0.075f, 1, 1);
    ChatMessages.Init(0.0f, 0.65f, 0.33f, 0.25f, 5, 1);
    ShowMessageAtTop = 0;

    MessageFont = mmText::CreateLocFont(LOC_STRING(MM_IDS_FONT_GILLSANS_20_36_400), agiPipeline::CurrentPipe->GetWidth());
    UpperMessage.AddText(MessageFont, &EmptyMessage, 3, 0.0f, 0.0f);
    LowerMessage.AddText(MessageFont, &EmptyMessage, 3, 0.0f, 0.0f);

    // MOD (2026-06-18): bumped the in-race chat / scoreboard / live-leaderboard font from GILLSANS_8_16 (the
    // smallest) to 12_24 (~1.5x) for readability. Still fits the row spacing (0.045/0.05 of screen height).
    ChatFont = mmText::CreateLocFont(LOC_STRING(MM_IDS_FONT_GILLSANS_12_24_400), agiPipeline::CurrentPipe->GetWidth());
    for (i32 i = 0; i < 5; ++i)
        // MOD FIX (2026-06-18): per-row offset belongs in Y (5th arg), not X (4th) — see Leaderboard note.
        ChatMessages.AddText(ChatFont, &EmptyMessage, 0, 0.0f, static_cast<f32>(i) * 0.05f);

    AddChild(&UpperMessage);
    AddChild(&LowerMessage);
    AddChild(&ChatMessages);

    LowerMessage.ClearNodeFlag(NODE_FLAG_ACTIVE);
    ChatMessages.ClearNodeFlag(NODE_FLAG_ACTIVE);

    // MOD (NOT vanilla): in-race SCOREBOARD overlay (Tab in multiplayer). Same multi-line text-node pattern
    // as the chat backlog; starts hidden, shown/populated on demand by mmGameMulti::ToggleScoreboard.
    Scoreboard.Init(0.34f, 0.15f, 0.42f, 0.66f, 13, 1); // 13 rows = header + up to 12 players
    for (i32 i = 0; i < 13; ++i)
        // MOD FIX (2026-06-18): per-row offset belongs in Y (5th arg), not X (4th) — see Leaderboard note.
        Scoreboard.AddText(ChatFont, &EmptyMessage, 0, 0.0f, static_cast<f32>(i) * 0.05f);
    AddChild(&Scoreboard);
    Scoreboard.ClearNodeFlag(NODE_FLAG_ACTIVE);

    // MOD (NOT vanilla): always-on LIVE LEADERBOARD. TOP-RIGHT (2026-06-18, was top-left 0.02,0.20). x=0.50 ->
    // the block sits in the right half; width 0.49 reaches ~0.99 so even a long row "> 8th - LongName - CP
    // 24/24 - LP 2/2 - 210 ms - DONE" has room and the lap/ms don't run off the screen edge. Up to 8 rows;
    // starts hidden, filled each frame by mmGameMulti::UpdateScore (MP) or FakeTestData (-fakehud, solo).
    // MOD (COMPACT — FATI 2026-06-28): narrower box (the rows are now short "> 1 Robin 7/24 +2") + tighter row
    // spacing, so the leaderboard takes far less screen. Stays TOP-RIGHT (the mirror moved to top-center, so no
    // overlap). x=0.75/w=0.24 reaches ~0.99; row pitch 0.045 -> 0.040.
    Leaderboard.Init(0.58f, 0.05f, 0.41f, 0.34f, 8, 1); // MOD (FATI): widened for name+ping/[BOT] + metres + seconds
    for (i32 i = 0; i < 8; ++i)
        // MOD FIX (2026-06-18): the per-row offset is the Y (5th arg), NOT X (4th) — every entry was rendered
        // at the same Y (stacked on one line). AddText(font, text, fx, X, Y): give each row a vertical offset.
        Leaderboard.AddText(ChatFont, &EmptyMessage, 0, 0.0f, static_cast<f32>(i) * 0.040f);
    AddChild(&Leaderboard);
    Leaderboard.ClearNodeFlag(NODE_FLAG_ACTIVE);

    // MOD (NOT vanilla — SPECTATE GUIDE): bottom-left control-hint overlay, shown only while spectating. Same
    // multi-line text-node pattern as the scoreboard/chat; starts hidden, driven by mmGameMulti::UpdateSpectateHud.
    SpectateGuide.Init(0.02f, 0.80f, 0.70f, 0.18f, 4, 1); // 4 rows: title + 3 hint lines
    for (i32 i = 0; i < 4; ++i)
        SpectateGuide.AddText(ChatFont, &EmptyMessage, 0, 0.0f, static_cast<f32>(i) * 0.045f);
    AddChild(&SpectateGuide);
    SpectateGuide.ClearNodeFlag(NODE_FLAG_ACTIVE);

    // MOD (NOT vanilla — SP "TIME ATTACK"): the mode's live board (names + times). RIGHT-HAND SIDE, per
    // request. x=0.60 with w=0.39 reaches ~0.99, so even the longest row ("> 1 MadManMammoth  1:24.55  +2.13")
    // has room without running off the screen edge. y starts at 0.16 to sit BELOW the big lap timer, which the
    // vanilla HUD draws in the top-right corner — the one thing on that side it could collide with. 10 rows at
    // a 0.040 pitch = 0.40 of screen height, ending ~0.56, well clear of the message lines (y >= 0.8). Same
    // multi-line text-node pattern as the chat/scoreboard. Starts hidden; mod_timeattack.cpp shows and fills
    // it, so it never appears in a race that isn't Time Attack.
    TaBoard.Init(0.72f, 0.16f, 0.27f, 0.42f, 10, 1);
    for (i32 i = 0; i < 10; ++i)
        TaBoard.AddText(ChatFont, &EmptyMessage, 0, 0.0f, static_cast<f32>(i) * 0.040f);
    AddChild(&TaBoard);
    TaBoard.ClearNodeFlag(NODE_FLAG_ACTIVE);

    if (MMSTATE.NetworkStatus != mmNetworkStatus::None)
    {
        AlertSound = new AudSound(AudSound::Get2DFlags(), 1, -1);
        AlertSound->Load(const_cast<char*>("Carhorn1double"), 0);
        AlertSound->SetPriority(0x17);
        AlertSound->SetVolume(0.85f, -1);
    }

    PositionText.Init(0.2f, 0.25f, 0.75f, 0.075f, 1, 1);
    PositionText.AddText(PositionFont, reinterpret_cast<LocString*>("Position"_xconst), 0, 0.0f, 0.0f);
    HudElements.AddChild(&PositionText);

    TogglePositionDisplay(0);

    CDPlayer.Init(this);
    HudElements.AddChild(&CDPlayer);
}

mmHUD::~mmHUD()
{
    delete AlertSound;
    delete WpHud;
    delete CircuitHud;
    delete CrHud;

    // Every embedded member and the ~asNode base destructor run automatically afterwards.
}

#ifdef ARTS_DEV_BUILD
void mmHUD::AddWidgets(Bank* bank)
{
    bank->AddSlider("arrowrotY", &arotX, -360.0f, 360.0f, 1.0f);
    CDPlayer.AddWidgets(bank);
    asNode::AddWidgets(bank);
}
#endif

void mmHUD::DeclareFields()
{
    // mmHUD declares no fields of its own; chain to the (Brick) base class.
    asNode::DeclareFields();
}

void mmHUD::GetPosHdg(Vector4& out)
{
    mmViewCS* viewcs = Player->ViewCS;
    f32 heading = static_cast<f32>(std::atan2(-viewcs->World.m2.x, viewcs->World.m2.z));

    out.x = viewcs->World.m3.x;
    out.y = viewcs->World.m3.y;
    out.z = viewcs->World.m3.z;
    out.w = heading * 57.295776f; // radians -> degrees

    // The original also builds (and discards) a rotation matrix about -heading.
    Matrix34 m;
    m.Identity();
    m.RotateAbs(m.m1, -heading);
}

void mmHUD::RecordPosition(aconst char* name)
{
    GetPosHdg(CurrentPosition);

    i32 index = RegisterPosition(CurrentPosition, 0, 0, 0, 0, const_cast<char*>(name));

    // Buffer is always allocated (and freed) even when the slot was rejected, matching the original.
    char* message = static_cast<char*>(operator new(std::strlen(name) + 40));

    if (index >= 0)
    {
        std::sprintf(message, "Pos #%d saved (%s)", index + 1, name);
        SetMessage(LOC_TEXT(message), 5.0f, 0);
    }

    operator delete(message);
}

void mmHUD::Reset()
{
    UpperMessage.SetString(0, &EmptyMessage);
    LowerMessage.SetString(0, &EmptyMessage);
    MessageFadeTime = 0.0f;

    std::memset(FhCP, 0, sizeof(FhCP)); // MOD: reset -fakehud dynamic-leaderboard opponent progress each race
    std::memset(FhWp, 0, sizeof(FhWp));
    std::memset(FhCrossTime, 0, sizeof(FhCrossTime));
    PlayerCrossTime = 0.0f;
    PrevPlayerCp = -1;
    for (i32 i = 0; i < 64; ++i)
        LeaderCpTime[i] = -1.0f; // -1 = checkpoint not reached by anyone yet

    if (DragTimer)
    {
        // Drag-strip debug readout: show the car's mass and stamp the reset time.
        char dest[20];
        arts_sprintf(dest, "Mass=%f", Player->Car.Sim.ICS.Mass);
        SetMessage(LOC_TEXT(dest), 3.0f, 0);
        LastResetTime = ARTSPTR->GetElapsed();
        ShowDragTimer = 1;
    }

    asNode::Reset();
}

void mmHUD::Init(char* veh_name, mmPlayer* player)
{
    Player = player;
    DashView.Init(veh_name, player);
    ExternalView.Init(player);

    ClockTimer.Init(0, 0.0f);
    AddChild(&ClockTimer);
    BlitzTimer.Init(1, 0.0f);
    AddChild(&BlitzTimer);
    LapTimer.Init(0, 0.0f);
    LapTimer.Time = 0.0f;
    AddChild(&LapTimer);

    Arrow.Init(&Player->ViewCS->World);
    Arrow.LinearCS->Inherit = Player->ViewCS;
    ShowTimer = 1;
    Arrow.ActivateNode();

    switch (MMSTATE.GameMode)
    {
        case mmGameMode::Checkpoint:
            WpHud = new mmWPHUD();
            HudElements.AddChild(WpHud);
            break;

        case mmGameMode::CnR:
            CrHud = new mmCRHUD();
            CrHud->Init(Player->ViewCS, MMSTATE.NetName, MMSTATE.CRGameClass);
            HudElements.AddChild(CrHud);
            ShowTimer = 0;
            break;

        case mmGameMode::Circuit:
            CircuitHud = new mmCircuitHUD();
            CircuitHud->Init();
            HudElements.AddChild(CircuitHud);
            break;

        case mmGameMode::Blitz:
            WpHud = new mmWPHUD();
            HudElements.AddChild(WpHud);
            TimerCountDown = 1;
            break;

        default: // Cruise
            ShowTimer = 0;
            Arrow.DeactivateNode();
            break;
    }

    defmass = Player->Car.Sim.ICS.Mass;

    if (!DamageWarningSound)
    {
        DamageWarningSound = new AudSound(AudSound::GetFreqChange2DFlags(), 1, -1);
        DamageWarningSound->Load("Damagewarning"_xconst, 0);
        DamageWarningSound->SetVolume(0.94999999f, -1);
        DamageWarningSound->SetFrequency(0.64999998f, -1);
    }
}

// MOD (NOT vanilla): -fakehud — populate the leaderboard / chat / Tab scoreboard with FAKE entries so the HUD
// layout, font size and per-row vertical offsets can be checked SOLO (single-player needs no other players;
// mmGameMulti::UpdateScore doesn't run in SP so the fake rows aren't overwritten). Per-frame + idempotent.
static mem::cmd_param PARAM_fakehud {"fakehud", "Fill leaderboard/chat/scoreboard with fake data (solo HUD test)"};

void mmHUD::FakeTestData()
{
    // ---------- DYNAMIC leaderboard from the REAL AI opponents/bots (single-player). It tracks each opponent's
    // checkpoints live via AnyAIWPHit (FhCP/FhWp, zeroed per race in Reset) + ranks them against this player,
    // using the exact same row format as the real MP leaderboard. In actual multiplayer the leaderboard is
    // driven by mmGameMulti::UpdateScore instead (player + remote players + bots), so this is the solo mirror.
    mmWaypoints* wp = Player->HudMap.GetWaypoints();
    if (wp)
    {
        i32 pos_count = wp->PositionCount;
        b32 is_circuit = (MMSTATE.GameMode == mmGameMode::Circuit);
        i32 lap_total = is_circuit ? wp->LapTarget : 1;
        if (lap_total < 1)
            lap_total = 1;
        i32 cp_total = pos_count * lap_total;

        Vector3 next_wp {};
        wp->GetWaypoint(wp->CurrentWaypoint, next_wp);

        f32 now = ARTSPTR->GetElapsed();

        struct LbRow
        {
            i32 score;
            f32 dist;
            bool me;
            f32 cross_time; // wall time this racer last crossed a checkpoint (for the F1 time gap)
            Vector3 pos;    // MOD (FATI): car world position, for the metre gap to the racer ahead
            f32 half_len;   // MOD (FATI): half the car length, so the gap is BUMPER-to-bumper not centre-to-centre
            bool is_bot;    // MOD (FATI): -fakehud opponents are local AI bots -> "[BOT]" tag (no real ping solo)
            char name[40];
        };
        LbRow rows[16];
        i32 n = 0;

        // local player
        {
            // The player's Score counts the START line (begins at 1); the opponents' AnyAIWPHit count begins at
            // 0. 0-base the player so everyone reads "CP 0/N" on the grid (was "player 1, opponents 0").
            i32 cp = (Player->Score > 0) ? (Player->Score - 1) : 0;
            if (cp != PrevPlayerCp) // crossed a checkpoint -> stamp the time (+ leader time if first to reach it)
            {
                PrevPlayerCp = cp;
                PlayerCrossTime = now;
                if (cp >= 0 && cp < 64 && LeaderCpTime[cp] < 0.0f)
                    LeaderCpTime[cp] = now;
            }
            Vector3 d = Player->Car.GetICS()->Matrix.m3 - next_wp;
            rows[n].score = cp;
            rows[n].dist = d.x * d.x + d.y * d.y + d.z * d.z;
            rows[n].me = true;
            rows[n].cross_time = PlayerCrossTime;
            rows[n].pos = Player->Car.GetICS()->Matrix.m3;
            rows[n].half_len = Player->Car.Sim.Dimensions.z * 0.5f;
            rows[n].is_bot = false;
            arts_sprintf(rows[n].name, "%s", (MMSTATE.NetName[0]) ? MMSTATE.NetName : "You");
            ++n;
        }

        // AI opponents / bots
        for (i32 i = 0; i < AIMAP.NumOpponents && n < 16 && i < 16; ++i)
        {
            aiVehicleOpponent* opp = AIMAP.Opponent(i);
            if (!opp)
                continue;
            mmCar& oc = opp->Car;
            if (wp->AnyAIWPHit(FhWp[i], oc.Model.ChainId, oc.GetICS()->Matrix, oc.Sim.Dimensions, 5.0f))
            {
                ++FhCP[i];
                FhCrossTime[i] = now;
                i32 c = FhCP[i];
                if (c >= 0 && c < 64 && LeaderCpTime[c] < 0.0f)
                    LeaderCpTime[c] = now; // first racer to reach checkpoint c = the leader's split time
            }

            Vector3 d = oc.GetICS()->Matrix.m3 - next_wp;
            rows[n].score = FhCP[i];
            rows[n].dist = d.x * d.x + d.y * d.y + d.z * d.z;
            rows[n].me = false;
            rows[n].cross_time = FhCrossTime[i];
            rows[n].pos = oc.GetICS()->Matrix.m3;
            rows[n].half_len = oc.Sim.Dimensions.z * 0.5f;
            rows[n].is_bot = true; // MOD (FATI): AI opponents are bots
            arts_sprintf(rows[n].name, "%s", GetRacerName(i)); // MOD: randomized name from the shared pool
            ++n;
        }

        // rank: score desc, then distance-to-next-waypoint asc
        for (i32 a = 1; a < n; ++a)
        {
            LbRow key = rows[a];
            i32 b = a - 1;
            while (b >= 0 && (rows[b].score < key.score || (rows[b].score == key.score && rows[b].dist > key.dist)))
            {
                rows[b + 1] = rows[b];
                --b;
            }
            rows[b + 1] = key;
        }

        // MOD (COMPACT — FATI 2026-06-28): mirror the MP leaderboard's tight row "> 1 Robin  7/24 +2" so the
        // -fakehud SP test shows the SAME compact layout (rank, name<=10, checkpoints/total, gap-behind-leader).
        // (No per-row "done" field here, so no FIN marker.)
        i32 shown = (n < 8) ? n : 8;
        for (i32 i = 0; i < shown; ++i)
        {
            // MOD (FATI 2026-06-29): gap is now relative to the LEADER — bumper-to-bumper metres to 1st place
            // (centre-to-centre minus both half-lengths, clamped >=0) PLUS the seconds behind the leader at our
            // current checkpoint (F1-style: our cross-time minus the leader's split for that checkpoint, like the
            // previous version). Leader (i==0) shows none.
            char gap[24];
            if (i > 0)
            {
                Vector3 dd = rows[i].pos - rows[0].pos;
                f32 m = std::sqrt(dd.x * dd.x + dd.y * dd.y + dd.z * dd.z) - rows[i].half_len - rows[0].half_len;
                if (m < 0.0f)
                    m = 0.0f;
                i32 cp = rows[i].score;
                f32 ldr = (cp >= 0 && cp < 64) ? LeaderCpTime[cp] : -1.0f;
                f32 sec = (ldr >= 0.0f) ? (rows[i].cross_time - ldr) : 0.0f;
                if (sec < 0.0f)
                    sec = 0.0f;
                arts_sprintf(gap, "  %.0fm +%.1fs", m, sec);
            }
            else
                gap[0] = '\0';

            // MOD (FATI): name + "[BOT]" tag for AI bots (no real ping in solo -fakehud).
            char who[40];
            if (rows[i].is_bot)
                arts_sprintf(who, "%.10s [BOT]", rows[i].name);
            else
                arts_sprintf(who, "%.10s", rows[i].name);

            char line[80];
            arts_sprintf(line, "%s%d %s  %d/%d%s", rows[i].me ? "> " : "", i + 1, who, rows[i].score, cp_total, gap);
            SetLeaderboardLine(i, line);
            SetLeaderboardEffects(i, rows[i].me ? MM_TEXT_HIGHLIGHT : 0); // colour the local player's row
        }
        for (i32 i = shown; i < 8; ++i)
            SetLeaderboardLine(i, const_cast<char*>(""));
        ShowLeaderboard(1);
    }

    // MOD (FATI 2026-06-29): the static fake CHAT was removed — it cluttered the -fakehud leaderboard test. (The
    // real chat path is unchanged; re-add a fake-chat block here if the chat font/layout ever needs a solo check.)
}

void mmHUD::Update()
{
    if (static_cast<bool>(PARAM_fakehud)) // MOD: -fakehud — solo HUD layout/font test (fake leaderboard/chat/scoreboard)
        FakeTestData();

    if (DragTimer && Player->Car.Sim.SpeedMPH >= 60.0f && ShowDragTimer)
    {
        // Drag-strip readout: print the elapsed 0-60 time once.
        ShowDragTimer = 0;
        char dest[20];
        arts_sprintf(dest, "%f", ARTSPTR->GetElapsed() - LastResetTime);
        SetMessage(LOC_TEXT(dest), 10.0f, 0);
    }

    // Place the message lines based on top/bottom flag and viewport aspect.
    f32 lower_y;
    if (ShowMessageAtTop)
    {
        UpperMessage.y_ = (ViewParams().Y <= 0.4f) ? 0.2f : 0.05f;
        lower_y = (ViewParams().Y <= 0.4f) ? 0.27500001f : 0.1f;
    }
    else
    {
        UpperMessage.y_ = (ViewParams().Y <= 0.4f) ? 0.80000001f : 0.05f;
        lower_y = (ViewParams().Y <= 0.4f) ? 0.875f : 0.1f;
    }
    LowerMessage.y_ = lower_y;

    if (MessageFadeTime != 0.0f)
    {
        MessageFadeTime -= ARTSPTR->GetUpdateDelta();
        if (MessageFadeTime <= 0.0f)
        {
            UpperMessage.SetString(0, &EmptyMessage);
            LowerMessage.SetString(0, &EmptyMessage);
            LowerMessage.DeactivateNode();
            MessageFadeTime = 0.0f;
        }
    }

    TimeSinceLastChatMessage += ARTSPTR->GetUpdateDelta();
    if (TimeSinceLastChatMessage > 15.0f)
        ChatMessages.DeactivateNode();

    if (ShowPosition)
    {
        GetPosHdg(CurrentPosition);
        i16 hit_id = mmCullCity::GetInstance()->GetHitId(*reinterpret_cast<Vector3*>(&CurrentPosition));
        char source[64];
        arts_sprintf(source, "Pos = %5.0f, %5.0f, %5.0f, Az = %4.0f, ID=%d", CurrentPosition.x,
            CurrentPosition.y, CurrentPosition.z, CurrentPosition.w, hit_id);
        PositionText.SetString(0, LOC_TEXT(source));
    }

    if (ShowTimer)
    {
        if (HudElements.IsNodeActive())
            CULLMGR->DeclareBitmap(this, Bitmaps[0]);

        if (ShowTimer)
        {
            f32 time;
            if (TimerCountDown)
            {
                time = BlitzTimer.GetTime();
                if (time < 0.0f)
                    time = 0.0f;
            }
            else
            {
                time = LapTimer.GetTime();
            }

            f64 whole;
            i32 hundredths = static_cast<i32>(static_cast<i64>(std::modf(time + 0.005, &whole) * 100.0));
            i32 seconds = static_cast<i32>(static_cast<i64>(whole) % 60);
            i32 minutes = static_cast<i32>(static_cast<i64>(whole * 0.01666666666666667) % 100);
            TimerParts[0] = minutes / 10;
            if (minutes / 10 > 60) // FIXME (faithful to original; probably meant clamp to 9)
                TimerParts[0] = 60;
            TimerParts[1] = minutes % 10;
            TimerParts[3] = seconds / 10;
            TimerParts[4] = seconds % 10;
            TimerParts[6] = hundredths / 10;
            TimerParts[7] = hundredths % 10;
        }
    }

    if (Player->Car.Sim.Damage <= 0.75f || (static_cast<i64>(ARTSPTR->GetElapsed() * 16.0f) & 8) == 0)
        DamageWarning = 0;

    asNode::Update();
    mmCullCity::GetInstance()->RenderWeb.UpdateMirror();
}

void mmHUD::ToggleMirror()
{
    // MOD (2026-06-26): the real toggle is RESTORED (was force-OFF under the 2026-06-16 TEMPORARY BLOCK) so we can
    // turn the rear-view mirror on to work on its render bug (main-view meshes BLACK + facade warp while on — see
    // BRINGUP_STATUS). The auto-enable at race start (player.cpp) is still off, so the mirror starts OFF and this
    // key flips it; normal play is unaffected unless you turn it on.
    ScreenClearCount = 3;
    CullCity()->RenderWeb.EnableMirror ^= true;
    MMSTATE.EnableMirror = CullCity()->RenderWeb.EnableMirror;
    Displayf(">>> [MIRROR] toggled %s", CullCity()->RenderWeb.EnableMirror ? "ON" : "OFF");
}

void mmHUD::TogglePositionDisplay(i32 mode)
{
    // FIXME: Move to constructor
    if (DashView.GetParentNode() == &HudElements)
    {
        // DashView is not a HUD element, and should not be hidden when a menu is shown.
        // To avoid drawing over the HUD, it should also come before HudElements
        HudElements.RemoveChild(&DashView);
        InsertChild(1, &DashView);

        // Show position text while paused
        PositionText.SetNodeFlag(NODE_FLAG_UPDATE_PAUSED);
    }

    ShowPosition = (mode != -1) ? (mode != 0) : !ShowPosition;

    if (ShowPosition)
        PositionText.ActivateNode();
    else
        PositionText.DeactivateNode();
}

void mmHUD::UpdatePaused()
{}

void mmHUD::StartTimers()
{
    ClockTimer.Start();
    LapTimer.Start();
}

void mmHUD::StopTimers()
{
    ClockTimer.Stop();
    LapTimer.Stop();
}

void mmHUD::ResetTimers()
{
    ClockTimer.Reset();
    LapTimer.Reset();
    TimeSinceLastChatMessage = 0.0f;
}

// MOD (NOT vanilla): show/hide the in-race scoreboard overlay (Tab).
void mmHUD::ShowScoreboard(b32 on)
{
    if (on)
        Scoreboard.ActivateNode();
    else
        Scoreboard.DeactivateNode();
}

// MOD (NOT vanilla): write one scoreboard row (caller passes a formatted "name   score" string).
void mmHUD::SetScoreboardLine(i32 line, char* text)
{
    Scoreboard.touched_ = 1;
    Scoreboard.SetString(line, LOC_TEXT(text));
}

// MOD (NOT vanilla): show/hide the always-on live leaderboard (top-left, MP races).
void mmHUD::ShowLeaderboard(b32 on)
{
    // MOD (ROBIN): leaderboard OFF by default for v1 (its ping was never verified). Opt in with -leaderboard.
    // The feature is fully present (it was in the Fati build we tested); this just hides the display.
    static mem::cmd_param PARAM_leaderboard {"leaderboard", "Show the always-on MP leaderboard (ping unverified)"};
    if (!PARAM_leaderboard.get_or(false))
        on = 0;

    if (on)
        Leaderboard.ActivateNode();
    else
        Leaderboard.DeactivateNode();
}

// MOD (NOT vanilla): write one leaderboard row (caller passes a formatted "1st - Name" string).
void mmHUD::SetLeaderboardLine(i32 line, char* text)
{
    Leaderboard.touched_ = 1;
    Leaderboard.SetString(line, LOC_TEXT(text));
}

// MOD (FATI): per-row effects (MM_TEXT_HIGHLIGHT colours the local player's row). SetEffects no-ops if unchanged.
void mmHUD::SetLeaderboardEffects(i32 line, i32 effects)
{
    Leaderboard.SetEffects(line, effects);
}

// MOD (NOT vanilla — SPECTATE GUIDE): show/hide the spectate control-hint overlay (bottom-left).
void mmHUD::ShowSpectateGuide(b32 on)
{
    if (on)
        SpectateGuide.ActivateNode();
    else
        SpectateGuide.DeactivateNode();
}

// MOD (NOT vanilla — SPECTATE GUIDE): write one hint row (caller passes a formatted line).
void mmHUD::SetSpectateGuideLine(i32 line, char* text)
{
    SpectateGuide.touched_ = 1;
    SpectateGuide.SetString(line, LOC_TEXT(text));
}

// MOD (NOT vanilla — SP "TIME ATTACK"): show/hide the mode's live board (top-left). Unlike the MP
// leaderboard this is NOT gated behind a flag — the board IS the mode's scoring display, and it only ever
// gets activated by mod_timeattack.cpp.
void mmHUD::ShowTaBoard(b32 on)
{
    if (on)
        TaBoard.ActivateNode();
    else
        TaBoard.DeactivateNode();
}

// MOD (NOT vanilla — SP "TIME ATTACK"): write one board row (caller passes a formatted
// "> 1 Robin        1:24.55  +2.13" string; row 0 is the session-countdown header).
void mmHUD::SetTaBoardLine(i32 line, char* text)
{
    TaBoard.touched_ = 1;
    TaBoard.SetString(line, LOC_TEXT(text));
}

// MOD (NOT vanilla): see hud.h. Rebuilds the TaBoard at a new size/pitch, optionally in the larger HUD font
// and with per-line effects. Only a mode that wants the alternative look calls this.
void mmHUD::StyleTaBoard(f32 x, f32 y, f32 width, f32 height, i32 rows, f32 row_pitch, i32 effects, b32 big_font)
{
    if (rows < 1)
        rows = 1;

    void* font = ChatFont;

    if (big_font)
    {
        if (!BigBoardFont)
        {
            // The same spec the centre-screen message line uses (GILLSANS 20/36) - roughly 1.5x the board's
            // usual 12/24 - so this is an existing, already-loaded-at-this-resolution font rather than a new
            // asset.
            BigBoardFont = mmText::CreateLocFont(
                LOC_STRING(MM_IDS_FONT_GILLSANS_20_36_400), agiPipeline::CurrentPipe->GetWidth());
        }

        if (BigBoardFont)
            font = BigBoardFont;
    }

    // Init resets line_count_ and reallocates both the line array and the backing bitmap, so a rebuild is
    // clean. Preserve whether the board was on screen - restyling should not reveal a hidden board.
    const b32 was_active = TaBoard.IsNodeActive();

    TaBoard.Init(x, y, width, height, rows, 1);

    for (i32 i = 0; i < rows; ++i)
        TaBoard.AddText(font, &EmptyMessage, effects, 0.0f, static_cast<f32>(i) * row_pitch);

    if (was_active)
        TaBoard.ActivateNode();
    else
        TaBoard.ClearNodeFlag(NODE_FLAG_ACTIVE);
}

void mmHUD::PostChatMessage(aconst char* source)
{
    // Scroll the 4-line chat backlog up one and drop the new message in at the bottom.
    i32 dst = 0;
    for (i32 i = 0; i < 4; ++i)
    {
        ChatMessages.touched_ = 1;
        ChatMessages.SetString(dst++, LOC_TEXT(ChatMessages.lines_[i + 1].Text));
    }

    ChatMessages.SetString(dst, LOC_TEXT(const_cast<char*>(source)));
    ChatMessages.ActivateNode();
    TimeSinceLastChatMessage = 0.0f;
}

void mmHUD::Enable()
{
    HudElements.ActivateNode();
    LapTimer.ActivateNode();
    ClockTimer.ActivateNode();
    BlitzTimer.ActivateNode();
}

void mmHUD::Disable(i32 disable_timers)
{
    HudElements.DeactivateNode();

    if (disable_timers)
    {
        LapTimer.DeactivateNode();
        ClockTimer.DeactivateNode();
        BlitzTimer.DeactivateNode();
    }
}

void mmHUD::SetStandings(i32 place, i32 total)
{
    if (CircuitHud)
        CircuitHud->SetStandings(place, total);
    else if (WpHud)
        WpHud->SetStandings(place, total);
}

void mmHUD::SetLapTime(i32 lap, f32 time, i32 is_current)
{
    char text[16];
    GetTime(text, time);
    CircuitHud->SetLapTime(lap, time, text, is_current);
}

void mmHUD::SetWPCleared(i32 current, i32 total)
{
    CircuitHud->SetWPCleared(current, total);
}

void mmHUD::SetMessage(LocString* message, f32 time, b32 top)
{
    ShowMessageAtTop = top;
    UpperMessage.SetString(0, message);
    MessageFadeTime = time;
    SetMessage2(&EmptyMessage);
}

void mmHUD::SetMessage2(LocString* message)
{
    LowerMessage.SetString(0, message);
    LowerMessage.ActivateNode();
}

void mmHUD::SetScore(char* score)
{
    CrHud->SetScore(score);
}

void mmHUD::SetScore(ulong player, i32 score)
{
    CrHud->SetScore(player, score);
}

void mmHUD::AddPlayer(char* name, ulong id, i32 score, i32 color_packed)
{
    CrHud->AddPlayer(name, id, score, static_cast<u32>(color_packed));
}

void mmHUD::RemovePlayer(ulong id)
{
    CrHud->RemovePlayer(id);
}

void mmHUD::ActivateGold()
{
    CrHud->ActivateGold();
}

void mmHUD::DeactivateGold()
{
    CrHud->DeactivateGold();
}

void mmHUD::GetTime(char* dest, f32 time)
{
    const char* src = GetLocTime(time);
    arts_strcpy(dest, std::strlen(src) + 1, src);
}

void mmHUD::PlayNetAlert()
{
    AlertSound->PlayOnce(-1.0f, -1.0f);
}

b32 mmHUD::IsDashActive()
{
    return DashView.TestNodeFlag(NODE_FLAG_ACTIVE);
}

void mmHUD::ActivateDash()
{
    MMSTATE.DashView = true;
    DashView.Activate();
    ExternalView.DeactivateNode();
}

void mmHUD::DeactivateDash()
{
    MMSTATE.DashView = false;
    DashView.Deactivate();

    // Falling back from the dash: restore the external-view chase cam if it was the
    // previously-selected mode.
    if (MMSTATE.ExternalView)
        ExternalView.ActivateNode();
}

void mmHUD::ToggleDash()
{
    // A dash that's mid camera-transition is force-killed before toggling, so the
    // transition auto-hide in mmDashView::Update doesn't fight this.
    if (DashView.InTransition)
    {
        DashView.InTransition = 0;
        DashView.Deactivate();
    }

    if (MMSTATE.DashView)
        DeactivateDash();
    else
        ActivateDash();
}

void mmHUD::ToggleExternalView()
{
    if (ExternalView.IsNodeActive())
    {
        MMSTATE.ExternalView = false;
        ExternalView.DeactivateNode();
    }
    else if (!MMSTATE.DashView)
    {
        // The dash and the external chase cam are mutually exclusive; only switch to
        // the external view when the dash isn't currently up.
        MMSTATE.ExternalView = true;
        ExternalView.ActivateNode();
    }
}

void mmHUD::ResChange(i32 width, i32 height)
{
    // The lap-timer digits come in full-size and half-size art; the half set is used
    // below 640px. Re-acquire all 11 (0-9 plus the colon) on every resolution change.
    bool half = Pipe()->GetWidth() < 640;

    for (i32 i = 0; i < 11; ++i)
    {
        if (Bitmaps[i])
            Bitmaps[i]->Release();
    }

    for (i32 i = 0; i < 10; ++i)
    {
        Bitmaps[i] = as_raw Pipe()->GetBitmap(arts_formatf<32>(half ? "digi_%d_half" : "digi_%d", i),
            0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    }

    Bitmaps[10] = as_raw Pipe()->GetBitmap(
        half ? "digi_colon_half" : "digi_colon", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);

    asNode::ResChange(width, height);
}

void mmHUD::Cull()
{
    if (!ShowTimer)
        return;

    // Blit the 8-glyph lap timer ("MM:SS:CC") centered horizontally. TimerParts holds the
    // bitmap index per glyph; slots 2 and 5 are the colons (index 10), the rest are digits.
    agiBitmap* digit = Bitmaps[0];
    agiBitmap* colon = Bitmaps[10];

    i32 x = Pipe()->GetWidth() / 2 - 3 * digit->GetWidth() - colon->GetWidth();

    for (i32 i = 0; i < 8; ++i)
    {
        agiBitmap* glyph = Bitmaps[TimerParts[i]];

        if (i == 2 || i == 5)
            Pipe()->CopyBitmap(x, TimerY, glyph, 0, 0, colon->GetWidth(), colon->GetHeight());
        else
            Pipe()->CopyBitmap(x, TimerY, glyph, 0, 0, digit->GetWidth(), digit->GetHeight());

        x += glyph->GetWidth();
    }
}

mmArrow::mmArrow()
{
    LinearCS = arnew asLinearCS();

    GreenArrow = arnew asMeshSetForm();
    GreenArrow->SetShape("hudarrow1"_xconst, "BOTTOM"_xconst, nullptr);
    asMeshSetForm::Lighter = nullptr;
    asMeshSetForm::SphMapTex = nullptr;
    GreenArrow->SetZRead(false);
    GreenArrow->SetZWrite(false);
    GreenArrow->Color = 0x8000FF00;

    YellowArrow = arnew asMeshSetForm();
    YellowArrow->SetShape("hudarrow2"_xconst, "BOTTOM"_xconst, nullptr);
    asMeshSetForm::Lighter = nullptr;
    asMeshSetForm::SphMapTex = nullptr;
    YellowArrow->SetZRead(false);
    YellowArrow->SetZWrite(false);
    YellowArrow->Color = 0x80FFFF00;

    LinearCS->Matrix.m3 = {0.0f, 2.0f, -6.1f};
    Interest = 0;
    Transform = 0;

    LinearCS->AddChild(GreenArrow.get());
    LinearCS->AddChild(YellowArrow.get());
    AddChild(LinearCS.get());

    Color = 2;
}

void mmArrow::Init(Matrix34* transform)
{
    Transform = transform;
}

void mmArrow::Reset()
{
    Interest = nullptr;
    asNode::Reset();
}

void mmArrow::SetInterest(Vector3* interest)
{
    Interest = interest;
}

void mmArrow::ReColorArrow(i32 request)
{
    agiMeshSet* mesh = GreenArrow->Mesh;

    // Only swap arrows when the request changes and the mesh actually carries per-vertex colors.
    if (request != Color && mesh && mesh->Colors)
    {
        if (request == 1 && Color != 1)
        {
            YellowArrow->ActivateNode();
            GreenArrow->DeactivateNode();
        }

        if (request == 0 && Color != 0)
        {
            YellowArrow->DeactivateNode();
            GreenArrow->ActivateNode();
        }

        Color = request;
    }
}

void mmArrow::Update()
{
    if (Interest && Transform)
    {
        // Point the arrow's local frame at the interest point, projected onto the transform's Y plane.
        Vector3 target = *Interest;
        target.y = Transform->m3.y;

        Matrix34 inv = Transform->Inverse();
        Vector3 local;
        local.Dot(target, inv);

        f32 inv_mag = local.InvMag();

        // Build an orthonormal frame: m2 = -normalize(local), m0 = YAXIS x m2, m1 = m2 x m0.
        Matrix34& m = LinearCS->Matrix;
        m.m2.x = -(inv_mag * local.x);
        m.m2.y = -(inv_mag * local.y);
        m.m2.z = -(inv_mag * local.z);

        m.m0.x = YAXIS.y * m.m2.z - YAXIS.z * m.m2.y;
        m.m0.y = YAXIS.z * m.m2.x - YAXIS.x * m.m2.z;
        m.m0.z = YAXIS.x * m.m2.y - YAXIS.y * m.m2.x;

        m.m1.x = m.m2.y * m.m0.z - m.m2.z * m.m0.y;
        m.m1.y = m.m2.z * m.m0.x - m.m2.x * m.m0.z;
        m.m1.z = m.m2.x * m.m0.y - m.m2.y * m.m0.x;

        m.m3.x = 0.0f;
        m.m3.y = 2.0f;
        m.m3.z = -6.0999999f;
        m.Rotate(XAXIS, arotX * 0.017453292f);

        // Swap to the warning (yellow) arrow when it faces away, back to green when it faces forward.
        if ((Color == 0 || Color == 2) && m.m2.z < 0.0f)
            ReColorArrow(1);
        if ((Color == 1 || Color == 2) && m.m2.z > 0.0f)
            ReColorArrow(0);
    }

    asNode::Update();
}

// Phase 3a (de-ossify): metaclass alloc/free thunks ported from asm (new_mmHUD/delete_mmHUD).
// ?new_mmHUD@@YAPAXH@Z
ARTS_EXPORT void* new_mmHUD(i32 count)
{
    return new mmHUD[count];
}

// ?delete_mmHUD@@YAXPAXH@Z
ARTS_EXPORT void delete_mmHUD(void* ptr, i32 /*flags*/)
{
    delete[] static_cast<mmHUD*>(ptr);
}
