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

define_dummy_symbol(mmgame_singlecircuit);

#include "singlecircuit.h"

#include "agiworld/meshlight.h"
#include "arts7/bank.h"
#include "arts7/lamp.h"
#include "arts7/sim.h"
#include "data7/memstat.h"
#include "gameman.h"
#include "localize/localize.h"
#include "mod_wphunt.h" // MOD (NOT vanilla): SP "Waypoint Hunt" mode
#include "mod_bomb.h"   // MOD (NOT vanilla): SP "Bomb Tag" mode
#include "mod_copsrobbers.h" // MOD (NOT vanilla): SP "Cops & Robbers" mode
#include "mod_timeattack.h"  // MOD (NOT vanilla): SP "Time Attack" (TrackMania) mode
#include "mod_battleroyale.h" // MOD (NOT vanilla): SP "Battle Royale" (shrinking arena) mode
#include "mmai/aiMap.h"
#include "mmai/aivehicleopponent.h"
#include "mmaudio/manager.h"
#include "mmaudio/sound.h"
#include "mmaudio/mmvoicecommentary.h"
#include "mmcity/cullcity.h"
#include "mmcityinfo/cityinfo.h"
#include "mmcityinfo/citylist.h"
#include "mmcityinfo/miscdata.h"
#include "mmcityinfo/playerdata.h"
#include "mmcityinfo/racedata.h"
#include "mmcityinfo/state.h"
#include "mmcityinfo/vehinfo.h"
#include "mmcityinfo/vehlist.h"
#include "mmgame/popup.h"
#include "mmui/pu_results.h"
#include "mminput/input.h"
#include "player.h"
#include "waypoints.h"
#include "wphud.h"

#include <cstring>

#ifndef ARTS_STANDALONE
i16 mmSingleCircuit::OppFinishPositions[MaxOpponents] {};
i32 mmSingleCircuit::OppNumCheck[MaxOpponents] {};
#endif

mmSingleCircuit::mmSingleCircuit() = default;

mmSingleCircuit::~mmSingleCircuit()
{
    {
        ARTS_MEM_STAT("mmSingleCircuit Destructor");

        // The asm deletes these three under a BeginMemStat/EndMemStat scope, then nulls them.
        // Waypoints is a raw pointer this game mode owns; StartSounds/RaceData are unique_ptr
        // members of the mmGame base whose dtor only release()s them (relinquish without freeing),
        // so the derived destructor is their real owner. Resetting each unique_ptr deletes + nulls
        // it in one step (matching the asm's delete + null), leaving the base dtor a clean no-op.
        delete Waypoints;
        StartSounds = nullptr;
        RaceData = nullptr;
        Waypoints = nullptr;
    }
}

b32 mmSingleCircuit::Init()
{
    if (!mmGame::Init())
        return false;

    RaceData = arnew mmRaceData();
    RaceData->Load(arts_formatf<128>("%s\\mmcircuitdata", RaceDir));

    GameState = 0;

#ifndef ARTS_STANDALONE
    std::memset(&OldOppNumCheck, 0xAA, sizeof(OldOppNumCheck));
    std::memset(&OldOppFinishPositions, 0xAA, sizeof(OldOppFinishPositions));
#endif

    for (usize i = 0; i < MaxOpponents; ++i)
    {
        OppNumCheck[i] = 1;
        OppFinishPositions[i] = 0;
    }

    NumFinished = 0;

    AddChild(Player.get());

    if (HasAIMap)
        AddChild(&AIMAP);

    AddChild(pCullCity.get());
    AddChild(&Icons);

    if (Waypoints)
        AddChild(Waypoints);

    AddChild(&Player->HudMap);
    AddChild(&Player->Hud);

    LampCS->AddChild(Lamp.get());
    AddChild(LampCS.get());

    AddChild(&FooBar);
    AddChild(Popup.get());

    GameMgr()->InitGhostCar(MMSTATE.CarName, MapName);

    // MOD (NOT vanilla): SP "Waypoint Hunt" mode. If the -wphunt flag is set, arm the hunt on this Circuit race
    // (opponents are loaded by now). No-op when the flag is off, so vanilla Circuit is unchanged. See
    // mmgame/mod_wphunt.cpp.
    WaypointHunt::Begin(Player.get(), Waypoints, this);

    // MOD (NOT vanilla): SP "Bomb Tag" mode. Armed on this Circuit race when -bombtag is set (no-op otherwise,
    // so vanilla Circuit is unchanged). See mmgame/mod_bomb.cpp.
    BombTag::Begin(Player.get(), Waypoints, this);

    // MOD (NOT vanilla): SP "Cops & Robbers" mode. Armed on this Circuit race when -spcnr / the menu pick is set
    // (no-op otherwise, so vanilla Circuit is unchanged). See mmgame/mod_copsrobbers.cpp.
    CopsRobbers::Begin(Player.get(), Waypoints, this);

    // MOD (NOT vanilla): SP "Time Attack" (TrackMania) mode. Armed on this Circuit race when -timeattack / the
    // menu pick is set (no-op otherwise, so vanilla Circuit is unchanged). Must run HERE, at the end of Init:
    // the mode reads the track's start line off Waypoints and needs the opponents to already exist.
    // See mmgame/mod_timeattack.cpp.
    TimeAttack::Begin(Player.get(), Waypoints, this);

    // MOD (NOT vanilla): SP "Battle Royale" (shrinking arena) mode. Armed on this Circuit race when
    // -battleroyale / the menu pick is set (no-op otherwise, so vanilla Circuit is unchanged). Must run HERE,
    // at the end of Init: the mode deactivates the waypoint route and needs the opponents to already exist.
    // The arena itself is not chosen until the drop (GameState >= 3) — the AI map is loaded by then either
    // way, but the drop is also where a race RESTART re-picks it. See mmgame/mod_battleroyale.cpp.
    BattleRoyale::Begin(Player.get(), Waypoints, this);

    return true;
}

void mmSingleCircuit::Reset()
{
    AudMgr()->Reset();

    if (MMSTATE.HasMidtownCD)
        AudMgr()->StopCD();

    GameInput()->Reset();

    GameStateWait = 0.0f;
    GameState = 0;
    LapCounter = 1;
    BestLapTime = 0.0f;

    for (usize i = 0; i < MaxOpponents; ++i)
    {
        OppNumCheck[i] = 1;
        OppFinishPositions[i] = 0;
    }

    NumFinished = 0;
    DisableRacers();

    mmGame::Reset();

    Player->SetPreRaceCam();

    if (MMSTATE.HasMidtownCD)
        AudMgr()->PlayCDTrack(GetCDTrack(4), 1);

    if (VoiceCommentary)
        VoiceCommentary->PlayPreRace();

    Player->Hud.StopTimers();
}

void mmSingleCircuit::UpdateDebugKeyInput(i32 /*arg1*/)
{}

void mmSingleCircuit::UpdateGameInput(i32 /*arg1*/)
{}

mmWaypoints* mmSingleCircuit::GetWaypoints()
{
    return Waypoints;
}

void mmSingleCircuit::InitMyPlayer()
{
    Player = arnew mmPlayer();
}

void mmSingleCircuit::InitOtherPlayers()
{
    mmGame::InitOtherPlayers();
}

void mmSingleCircuit::Update()
{
    agiBeginCones();
    mmGame::Update();
    // MOD note: the SP "Waypoint Hunt" per-frame loop used to live HERE; it now lives in the dedicated
    // mmSingleWPHunt::Update() subclass override (mmsinglewphunt.cpp), so vanilla Circuit's Update is clean.
}

void mmSingleCircuit::EnableRacers()
{
    Player->Car.EnableDriving(true);
    Player->Car.Sim.EnableDamage = static_cast<i16>(MMSTATE.DisableDamage == 0);

    for (i32 i = 0; i < AIMAP.NumOpponents; ++i)
    {
        aiVehicleOpponent* opp = AIMAP.Opponent(i);
        opp->Car.EnableDriving(true);
        opp->Car.Sim.EnableDamage = 1;
    }
}

void mmSingleCircuit::DisableRacers()
{
    Player->Car.EnableDriving(false);
    Player->Car.Sim.EnableDamage = 0;

    for (i32 i = 0; i < AIMAP.NumOpponents; ++i)
    {
        aiVehicleOpponent* opp = AIMAP.Opponent(i);
        opp->Car.EnableDriving(false);
        opp->Car.Sim.EnableDamage = 0;
    }
}

i32 mmSingleCircuit::ProgressCheck(i32 /*arg1*/, i32 num_finished)
{
    // Circuit "passed" rule: amateurs need a top-4 finish, pros must win outright.
    if (MMSTATE.Difficulty == mmSkillLevel::Amateur && num_finished <= 3)
        return 1;

    if (MMSTATE.Difficulty != mmSkillLevel::Professional || num_finished > 1)
        return 0;

    return static_cast<i32>(MMSTATE.Difficulty);
}

void mmSingleCircuit::NextRace()
{
    // Advance to the next circuit event in the city's list.
    if (MMSTATE.EventId == CityList()->GetCurrentCity()->CircuitCount - 1)
        return;

    i32 next = (MMSTATE.EventId + 1) % CityList()->GetCurrentCity()->CircuitCount;
    if (next == MMSTATE.EventId)
        return;

    MMSTATE.EventId = next;

    if (MMCURRPLAYER.Loaded)
    {
        MMCURRPLAYER.LastGamePicked = static_cast<i32>(MMSTATE.GameMode);
        MMCURRPLAYER.LastRacePicked = next;
        MMCURRPLAYER.Save(MMCURRPLAYER.GetFileName(), 1);
    }

    MMSTATE.MaxOpponents = static_cast<f32>(RaceData->GetNumOpponents(next, MMSTATE.Difficulty));
    MMSTATE.CopDensity = static_cast<f32>(RaceData->GetNumCops(next, MMSTATE.Difficulty));
    MMSTATE.PedDensity = RaceData->GetPedDensity(next, MMSTATE.Difficulty);
    MMSTATE.AmbientDensity = RaceData->GetAmbientDensity(next, MMSTATE.Difficulty);
    MMSTATE.TimeOfDay = static_cast<mmTimeOfDay>(RaceData->GetTimeOfDay(next, MMSTATE.Difficulty));
    MMSTATE.Weather = static_cast<mmWeather>(RaceData->GetWeather(next, MMSTATE.Difficulty));
    MMSTATE.NumLaps = RaceData->GetNumLaps(next, MMSTATE.Difficulty);
    MMSTATE.TimeLimit = RaceData->GetTimeLimit(next, MMSTATE.Difficulty);
    MMSTATE.RaceDifficulty = RaceData->GetDifficulty(next, MMSTATE.Difficulty);
    MMSTATE.GameState = mmGameState::Drive;
}

// ?mmSingleCircuitMetaClass@@3VMetaClass@@A
ARTS_IMPORT extern MetaClass mmSingleCircuitMetaClass;

MetaClass* mmSingleCircuit::GetClass()
{
    return &mmSingleCircuitMetaClass;
}

#ifdef ARTS_DEV_BUILD
void mmSingleCircuit::AddWidgets(Bank* bank)
{
    current_bank_ = bank;
    current_bank_->AddSlider("Opp1 NumCheck", &OppNumCheck[0], 0, 30, 1.0f);
    current_bank_->AddSlider("Opp2 NumCheck", &OppNumCheck[1], 0, 30, 1.0f);
    current_bank_->AddSlider("Opp3 NumCheck", &OppNumCheck[2], 0, 30, 1.0f);
    current_bank_->AddSlider("Opp4 NumCheck", &OppNumCheck[3], 0, 30, 1.0f);
    current_bank_->AddSlider("Opp5 NumCheck", &OppNumCheck[4], 0, 30, 1.0f);
    current_bank_->AddSlider("Opp6 NumCheck", &OppNumCheck[5], 0, 30, 1.0f);
    current_bank_->AddSlider("Opp7 NumCheck", &OppNumCheck[6], 0, 30, 1.0f);
    current_bank_->AddSlider("Opp8 NumCheck", &OppNumCheck[7], 0, 30, 1.0f);
    asNode::AddWidgets(bank);
}
#endif

void mmSingleCircuit::DeclareFields()
{
    mmGame::DeclareFields();
}

void mmSingleCircuit::InitGameObjects()
{
    ResetPosition.x = 0.0f;
    ResetPosition.y = 0.0f;
    ResetPosition.z = 0.0f;
    Waypoints = new mmWaypoints();

    if (VoiceCommentary)
        Waypoints->VoiceCommentary = VoiceCommentary.get();

    char dest[72];
    arts_sprintf(dest, "%s\\circuit%d", RaceDir, MMSTATE.EventId);

    if (!Waypoints->Init(Player.get(), dest, 1, 0, MMSTATE.NumLaps, 0))
    {
        if (!Waypoints->Init(Player.get(), MapName, 1, 0, MMSTATE.NumLaps, 0))
        {
            MMSTATE.GameState = mmGameState::Menus;
            return;
        }

        MMSTATE.EventId = 0;
    }

    Player->HudMap.Waypoints = Waypoints;
    Waypoints->GetStart(ResetPosition);
    StartAngle = Waypoints->GetStartAngle() * -0.017453292f;
    Player->Car.Sim.SetResetPos(ResetPosition);
    Player->Car.Sim.ResetRotation = StartAngle;
    Player->Car.Reset();

    StartSounds = arnew AudSound(AudSound::Get2DFlags(), 6, i16(-1));
    StartSounds->Load(const_cast<char*>("Startracelow"), 0);
    StartSounds->SetVolume(0.89999998f, -1);
    StartSounds->Load(const_cast<char*>("Startracehigh"), 1);
    StartSounds->SetVolume(0.89999998f, -1);
    StartSounds->Load(const_cast<char*>("Endofracetag"), 2);
    StartSounds->SetVolume(0.92500001f, -1);
    StartSounds->Load(const_cast<char*>("Youlose"), 3);
    StartSounds->SetVolume(0.92500001f, -1);
    StartSounds->Load(const_cast<char*>("Messagenote"), 5);
    StartSounds->SetVolume(0.89999998f, -1);
    StartSounds->SetPriority(23);
}

void mmSingleCircuit::HitWaterHandler()
{
    // Respawn at the last cleared checkpoint, then restore the real reset transform/score
    // so the lap isn't otherwise disturbed.
    Vector3 reset_position = Player->Car.Sim.ResetPosition;
    f32 reset_rotation = Player->Car.Sim.ResetRotation;

    Vector3 checkpoint;
    Waypoints->GetWaypoint(Waypoints->LastClearedWaypoint, checkpoint);
    Player->Car.Sim.ResetRotation = Waypoints->GetHeading(Waypoints->LastClearedWaypoint) * -0.017453292f;
    Player->Car.Sim.SetResetPos(checkpoint);

    i32 score = Player->Score;
    Player->Reset();
    Player->Car.Sim.SetResetPos(reset_position);
    Player->Car.Sim.ResetRotation = reset_rotation;
    Player->Score = score;
}

void mmSingleCircuit::InitHUD()
{
    if (Waypoints)
        Player->Hud.SetWPCleared(0, Waypoints->PositionCount);

    Player->Hud.StopTimers();
    Player->Hud.Reset();
    Icons.MinIconDist2 = 400.0f;
}

void mmSingleCircuit::UpdateScore()
{
    i32 opps_ahead = 1;

    if (Waypoints)
        Player->Score = Waypoints->LastWaypoint;

    for (i32 i = 0; i < AIMAP.NumOpponents; ++i)
    {
        i32 our_check = Player->Score;
        i32 opp_check = OppNumCheck[i];

        if (our_check < OppNumCheck[i] || OppFinishPositions[i])
            ++opps_ahead;

        if (our_check == opp_check)
        {
            Vector3 gate;
            Waypoints->GetWaypoint(Waypoints->CurrentWaypoint, gate);

            Vector3& our_pos = Player->Car.GetICS()->Matrix.m3;
            asInertialCS* opp_ics = AIMAP.Opponent(i)->Car.GetICS();

            f32 ox = our_pos.x - gate.x;
            f32 oy = our_pos.y - gate.y;
            f32 oz = our_pos.z - gate.z;
            f32 our_dist2 = ox * ox + oy * oy + oz * oz;

            f32 ex = opp_ics->Matrix.m3.x - gate.x;
            f32 ey = opp_ics->Matrix.m3.y - gate.y;
            f32 ez = opp_ics->Matrix.m3.z - gate.z;

            if (ex * ex + ey * ey + ez * ez < our_dist2)
                ++opps_ahead;
        }
    }

    for (i32 i = 0; i < AIMAP.NumOpponents; ++i)
    {
        i32 opp_check = OppNumCheck[i];

        Vector3 gate;
        // BUGFIX (upstream issue #74 crash log: INT_DIVIDE_BY_ZERO in UpdateScore): guard the `% PositionCount`
        // divide-by-zero when the race has no/unloaded waypoints (PositionCount == 0). Same as mmGameSingle.
        i32 pos_count = Waypoints->PositionCount;
        Waypoints->GetWaypoint(pos_count > 0 ? (OppNumCheck[i] % pos_count) : 0, gate);

        asInertialCS* opp_ics = AIMAP.Opponent(i)->Car.GetICS();
        f32 dx = opp_ics->Matrix.m3.x - gate.x;
        f32 dy = opp_ics->Matrix.m3.y - gate.y;
        f32 dz = opp_ics->Matrix.m3.z - gate.z;

        OppIcons[i].Place = 1;
        OppIcons[i].Enabled = 1;

        f32 opp_dist2 = dx * dx + dy * dy + dz * dz;

        if (OppFinishPositions[i] == 0)
        {
            for (i32 j = 0; j < AIMAP.NumOpponents; ++j)
            {
                if (i == j)
                    continue;

                if (opp_check < OppNumCheck[j])
                {
                    ++OppIcons[i].Place;
                }
                else if (OppFinishPositions[j])
                {
                    ++OppIcons[i].Place;
                }
                else if (opp_check == OppNumCheck[j])
                {
                    asInertialCS* other_ics = AIMAP.Opponent(j)->Car.GetICS();
                    f32 jx = other_ics->Matrix.m3.x - gate.x;
                    f32 jy = other_ics->Matrix.m3.y - gate.y;
                    f32 jz = other_ics->Matrix.m3.z - gate.z;

                    if (opp_dist2 > jx * jx + jy * jy + jz * jz)
                        ++OppIcons[i].Place;
                }
            }

            if (Player->Score > OppNumCheck[i])
            {
                ++OppIcons[i].Place;
            }
            else if (Player->Score == OppNumCheck[i])
            {
                asInertialCS* player_ics = Player->Car.GetICS();
                f32 px = player_ics->Matrix.m3.x - gate.x;
                f32 py = player_ics->Matrix.m3.y - gate.y;
                f32 pz = player_ics->Matrix.m3.z - gate.z;

                if (opp_dist2 > px * px + py * py + pz * pz)
                    ++OppIcons[i].Place;
            }
        }
        else
        {
            OppIcons[i].Place = OppFinishPositions[i];
            OppIcons[i].Enabled = 1;
        }
    }

    if (GameState < 4)
        Player->Hud.SetStandings(opps_ahead, AIMAP.NumOpponents + 1);
}

void mmSingleCircuit::FinishMessage(i32 racer, i32 place)
{
    if (racer == -1)
    {
        u32 message;

        switch (place)
        {
            case 0: message = 185; break;
            case 1: message = 186; break;
            case 2: message = 187; break;
            case 3: message = 188; break;
            case 4: message = 189; break;
            case 5: message = 190; break;
            case 6: message = 191; break;
            case 7: message = 192; break;
            default: message = 193; break;
        }

        Player->Hud.SetMessage(AngelReadString(message), 5.0f, 1);
    }
    else
    {
        Player->Hud.SetMessage(OpponentNames.SubString(racer).get_loc(), 5.0f, 0);
        Player->Hud.SetMessage2(FinishMessages.SubString(place + 1).get_loc());
    }
}

void mmSingleCircuit::UpdateGame()
{
    switch (GameState)
    {
        case 0:
            // Wait for the pre-race fly-by to finish, then start the 3-2-1 countdown.
            if (!Player->InPreRaceCam)
            {
                Player->Hud.ResetTimers();
                Player->Hud.StopTimers();
                GameStateWait = 2.5f;
                GameState = 1;
                StartSounds->ActiveSound = START_SND_READY;
                StartSounds->PlayOnce(-1.0f, -1.0f);
            }
            break;

        case 1:
            GameStateWait -= ARTSPTR->GetUpdateDelta();
            if (GameStateWait <= 1.25f)
            {
                GameState = 2;
                GameStateWait = 1.25f;
                StartSounds->PlayOnce(-1.0f, -1.0f);
            }
            else
            {
                Player->Hud.SetMessage(LOC_STRING(MM_IDS_RACE_READY), 1.25f, 1);
            }
            break;

        case 2:
            GameStateWait -= ARTSPTR->GetUpdateDelta();
            if (GameStateWait <= 0.0f)
            {
                StartSounds->ActiveSound = START_SND_SET;
                StartSounds->PlayOnce(-1.0f, -1.0f);
                Player->Hud.SetMessage(LOC_STRING(MM_IDS_RACE_GO), 1.25f, 1);
                EnableRacers();
                Player->Hud.StartTimers();
                Player->Hud.ResetTimers();
                GameState = 3;
            }
            else
            {
                Player->Hud.SetMessage(LOC_STRING(MM_IDS_RACE_SET), 1.25f, 1);
            }
            break;

        case 3:
            // Max damage during the race costs a time penalty (state 7 holds for 5s).
            if (!MMSTATE.DisableDamage && Player->IsMaxDamaged())
            {
                StartSounds->ActiveSound = START_SND_OPP_FINISHED;
                StartSounds->PlayOnce(-1.0f, -1.0f);
                Player->Hud.SetMessage(LOC_STRING(MM_IDS_DAMAGE_PENALTY), 5.0f, 0);
                if (VoiceCommentary)
                    VoiceCommentary->PlayTimePenalty();
                GameStateWait = 5.0f;
                GameState = 7;
            }
            if (MMCURRPLAYER.Loaded && Player->Hud.CircuitHud->CurrentLap == LapCounter)
            {
                RegisterLap();
                ++LapCounter;
            }
            break;

        case 4:
            Popup->Lock();
            GameStateWait -= ARTSPTR->GetUpdateDelta();
            if (GameStateWait <= 0.0f && GameStateWait > -1.0f)
            {
                if (!Player->IsMaxDamaged() || ShowResults)
                {
                    if (!Popup->IsEnabled())
                        Popup->ShowResults();
                    if (MMSTATE.HasMidtownCD)
                    {
                        i32 cd_track = GetCDTrack(4);
                        if (cd_track != -1)
                            AUDMGRPTR->PlayCDTrack(cd_track, 1);
                    }
                }
                else
                {
                    Popup->ProcessEscape(0);
                }
            }
            break;

        case 7:
            GameStateWait -= ARTSPTR->GetUpdateDelta();
            if (GameStateWait <= 0.0f)
            {
                Player->Car.Model.Reset();
                Player->Car.Sim.CurrentDamage = 0.0f;
                GameState = 3;
            }
            break;

        default:
            break;
    }

    if ((GameState == 3 || GameState == 7) && Waypoints->Finished)
    {
        // The local player crossed the finish line: freeze the car, show results, register the finish.
        ShowResults = 1;
        GameState = 4;
        Player->Hud.SetStandings(NumFinished + 1, AIMAP.NumOpponents + 1);
        Player->SetPostRaceCam();
        Player->ForceStop = 1;
        Player->Hud.LapTimer.Stop();
        Player->Car.Sim.EnableDamage = 0;
        if (MMSTATE.HasMidtownCD)
            AUDMGRPTR->StopCD();
        FinishMessage(-1, NumFinished);
        RegisterLap();
        StartSounds->ActiveSound = NumFinished ? START_SND_FINISH_OTHER : START_SND_FINISH_FIRST;
        StartSounds->PlayOnce(-1.0f, -1.0f);

        i32 unlock = RegisterFinish();
        if (unlock)
        {
            if (VoiceCommentary)
                VoiceCommentary->PlayUnlock(unlock);
        }
        else if (VoiceCommentary)
        {
            VoiceCommentary->PlayResults(NumFinished);
        }

        if (MMCURRPLAYER.Loaded)
        {
            ++NumFinished;
            f32 time = Player->Hud.LapTimer.GetTime();
            Popup->Results->AddName(NumFinished, MMCURRPLAYER.PlayerName, time);
            MMCURRPLAYER.Save(MMCURRPLAYER.GetFileName(), 1);
            if (MiscDataLoaded)
            {
                if (static_cast<i32>(MMSTATE.Difficulty))
                    MiscData.Save(const_cast<char*>("pro"), 1);
                else
                    MiscData.Save(const_cast<char*>("amateur"), 1);
            }
        }
        else
        {
            ++NumFinished;
            f32 time = Player->Hud.LapTimer.GetTime();
            Popup->Results->AddName(NumFinished, LocPlayerName, time);
        }

        if (MMSTATE.EventId == CityListPtr->GetCurrentCity()->CircuitCount - 1)
            Popup->Results->DisableNextRace();

        GameStateWait = 5.0f;
    }

    UpdateScore();

    if (MMSTATE.GameMode == mmGameMode::Circuit && GameState >= 3 && AIMAP.NumOpponents)
    {
        for (i32 i = 0; i < AIMAP.NumOpponents; ++i)
        {
            mmCar& opp_car = AIMAP.Opponent(i)->Car;
            Vector3 dims = opp_car.Sim.Dimensions;

            // BUGFIX (upstream issue #74): guard the `% PositionCount` divide-by-zero (no/unloaded waypoints) and
            // skip the waypoint-hit test when there are no waypoints to hit.
            i32 pos_count = Waypoints->PositionCount;
            if (pos_count > 0 &&
                Waypoints->AIWPHit(
                    OppNumCheck[i] % pos_count, opp_car.Model.ChainId, opp_car.GetICS()->Matrix, dims, 5.0f))
                ++OppNumCheck[i];

            if (!OppFinishPositions[i] && AIMAP.Opponent(i)->IsFinished)
            {
                f32 time = Player->Hud.ClockTimer.GetTime();
                ++NumFinished;
                Popup->Results->AddName(NumFinished, OpponentNames.SubString(i + 1).get(), time);
                OppFinishPositions[i] = NumFinished;

                if (GameState == 3)
                {
                    FinishMessage(i + 1, NumFinished - 1);
                    StartSounds->ActiveSound = START_SND_OPP_FINISHED;
                    StartSounds->PlayOnce(-1.0f, -1.0f);
                }
            }
        }
    }
}

// Records the just-completed lap's time from the circuit HUD and updates the best lap.
// BestLapTime and LapTimes[10] are laid out contiguously (BestLapTime at index 0, LapTimes at
// 1..10), so the current lap number indexes straight off &BestLapTime — matching the original's
// single-array access. BestLapTime is zero until the first lap, which is why a zero best also
// counts as "beaten". Returns 1 when a new best lap was set.
b32 mmSingleCircuit::RegisterLap()
{
    mmCircuitHUD* circuit_hud = Player->Hud.CircuitHud;

    (&BestLapTime)[circuit_hud->CurrentLap] = circuit_hud->LastLapTime;

    if (circuit_hud->LastLapTime < BestLapTime || BestLapTime == 0.0f)
    {
        BestLapTime = circuit_hud->LastLapTime;

        return true;
    }

    return false;
}

i32 mmSingleCircuit::RegisterFinish()
{
    mmPlayerRecord record;

    i32 flags = 0;
    Popup->Results->SetMessage(LOC_TEXT(""));

    // The result only counts toward the player profile if nothing was cheated and the race settings
    // exactly match the circuit's canonical difficulty parameters.
    if (CHEATING)
        return 0;

    if (static_cast<f32>(RaceData->GetNumCops(MMSTATE.EventId, MMSTATE.Difficulty)) != MMSTATE.CopDensity)
        return 0;
    if (RaceData->GetAmbientDensity(MMSTATE.EventId, MMSTATE.Difficulty) != MMSTATE.AmbientDensity)
        return 0;
    if (static_cast<i32>(MMSTATE.TimeOfDay) != RaceData->GetTimeOfDay(MMSTATE.EventId, MMSTATE.Difficulty))
        return 0;
    if (static_cast<i32>(MMSTATE.Weather) != RaceData->GetWeather(MMSTATE.EventId, MMSTATE.Difficulty))
        return 0;
    if (MMSTATE.NumLaps != RaceData->GetNumLaps(MMSTATE.EventId, MMSTATE.Difficulty))
        return 0;
    if (static_cast<f32>(RaceData->GetNumOpponents(MMSTATE.EventId, MMSTATE.Difficulty)) != MMSTATE.MaxOpponents)
        return 0;

    record.Time = BestLapTime;
    std::strcpy(record.CarName, MMSTATE.CarName);
    record.Passed = ProgressCheck(MMSTATE.EventId, NumFinished + 1);
    record.Score = CalculateRaceScore(NumFinished + 1, static_cast<i32>(MMSTATE.RaceDifficulty));

    if (IsChicago)
    {
        i32 circuit_passed_before = MMCURRPLAYER.GetCircuitPassed();
        i32 total_passed_before = MMCURRPLAYER.GetTotalPassed();
        i32 total_score_before = MMCURRPLAYER.GetTotalScore();

        MMCURRPLAYER.RegisterFinish(record, static_cast<i32>(MMSTATE.GameMode), MMSTATE.EventId);

        // Unlocking the Panoz GT (its UnlockScore crossed this race, on Pro).
        if (MMCURRPLAYER.GetTotalScore() >= VehList()->GetVehicleInfo("vppanozgt")->UnlockScore &&
            MMCURRPLAYER.Difficulty == 1)
        {
            if (total_score_before < VehList()->GetVehicleInfo("vppanozgt")->UnlockScore)
            {
                flags = UNLOCK_SCORE_VEHICLE;
                Popup->Results->SetMessage(LOC_STRING(MM_IDS_UNLOCK_PANOZ_SPIN));
            }
        }

        // First two circuits passed.
        if (total_passed_before != MMCURRPLAYER.GetTotalPassed() && MMCURRPLAYER.GetTotalPassed() == 2)
        {
            flags |= UNLOCK_FIRST_TWO;
            Popup->Results->SetMessage(LOC_STRING(MM_IDS_UNLOCK_CITY_BUS_DRIVE));
        }

        // Halfway through the city's circuits.
        if (circuit_passed_before != MMCURRPLAYER.GetCircuitPassed())
        {
            i32 circuit_count = CityList()->GetCurrentCity()->CircuitCount;
            if (MMCURRPLAYER.GetCircuitPassed() == circuit_count / 2)
            {
                flags |= UNLOCK_HALFWAY;
                Popup->Results->SetMessage(LOC_STRING(MM_IDS_UNLOCK_MUSTANG_FASTBACK));
            }
        }

        // All circuits passed.
        if (circuit_passed_before != MMCURRPLAYER.GetCircuitPassed())
        {
            i32 circuit_count = CityList()->GetCurrentCity()->CircuitCount;
            if (MMCURRPLAYER.GetCircuitPassed() == circuit_count)
            {
                flags |= UNLOCK_ALL_PASSED;
                Popup->Results->SetMessage(LOC_STRING(MM_IDS_UNLOCK_BEATEN_CIRCUIT));
            }
        }
    }

    // Record each lap against the city's miscellaneous best-times data.
    if (MiscDataLoaded)
    {
        for (i32 i = 0; i < MMSTATE.NumLaps; ++i)
        {
            f32 lap_time = LapTimes[i];
            i32 score = (i == 0) ? record.Score : 0;
            MiscData.CheckCircuit(
                MMCURRPLAYER.GetName(), lap_time, MMSTATE.EventId, MMSTATE.CarName, record.Passed, score);
        }
    }

    return flags;
}

// Phase 3a (de-ossify): metaclass alloc/free thunks ported from asm (new_mmSingleCircuit/delete_mmSingleCircuit).
// ?new_mmSingleCircuit@@YAPAXH@Z
ARTS_EXPORT void* new_mmSingleCircuit(i32 count)
{
    return new mmSingleCircuit[count];
}

// ?delete_mmSingleCircuit@@YAXPAXH@Z
ARTS_EXPORT void delete_mmSingleCircuit(void* ptr, i32 /*flags*/)
{
    delete[] static_cast<mmSingleCircuit*>(ptr);
}
