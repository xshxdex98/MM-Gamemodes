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

#include "arts7/node.h"

#include "cd.h"
#include "dash.h"
#include "mmeffects/meshform.h"
#include "mmeffects/mmnumber.h"
#include "mmeffects/mmtext.h"
#include "vector7/vector4.h"

class AudSound;
class mmCircuitHUD;
class mmCRHUD;
class mmWPHUD;

class mmTimer final : public asNode
{
public:
    // ??0mmTimer@@QAE@XZ
    mmTimer() = default;

    // ??1mmTimer@@UAE@XZ
    ~mmTimer() override = default;

    // ?GetTime@mmTimer@@QAEMXZ
    f32 GetTime();

    // ?Init@mmTimer@@QAEXHM@Z
    void Init(b32 count_down, f32 start_time);

    // ?Reset@mmTimer@@UAEXXZ
    void Reset() override;

    // ?Start@mmTimer@@QAEXXZ
    void Start();

    // ?StartStop@mmTimer@@QAEXXZ | unused
    void StartStop();

    // ?Stop@mmTimer@@QAEXXZ
    void Stop();

    // ?Update@mmTimer@@UAEXXZ
    void Update() override;

    b32 CountDown {};
    f32 StartTime {};
    f32 Time {};
    b32 Running {};
};

// check_size(mmTimer, 0x30);  // de-ossify pass: asm-free (no asm field/data access; new_/delete_ are C++)

class mmArrow final : public asNode
{
public:
    // ??0mmArrow@@QAE@XZ
    mmArrow();

    // ??1mmArrow@@UAE@XZ
    ~mmArrow() override = default;

    // ?Init@mmArrow@@QAEXPAVMatrix34@@@Z
    void Init(Matrix34* transform);

    // ?Reset@mmArrow@@UAEXXZ
    void Reset() override;

    // ?SetInterest@mmArrow@@QAEXPAVVector3@@@Z
    void SetInterest(Vector3* interest);

    // ?Update@mmArrow@@UAEXXZ
    void Update() override;

private:
    // mmHUD::Init re-parents the arrow's coordinate system to the player view.
    friend class mmHUD;

    // ?ReColorArrow@mmArrow@@AAEXH@Z
    void ReColorArrow(i32 request);

    Ptr<asLinearCS> LinearCS;
    Vector3* Interest;
    Ptr<asMeshSetForm> GreenArrow;
    Ptr<asMeshSetForm> YellowArrow;
    i32 Color;
    Matrix34* Transform;
};

// check_size(mmArrow, 0x38);  // de-ossify pass: asm-free (no asm field/data access; new_/delete_ are C++)

class mmHUD final : public asNode
{
public:
    // ??0mmHUD@@QAE@XZ
    mmHUD();

    // ??1mmHUD@@UAE@XZ
    ~mmHUD() override;

    // ?ActivateDash@mmHUD@@QAEXXZ
    void ActivateDash();

    // ?ActivateGold@mmHUD@@QAEXXZ
    void ActivateGold();

    // ?AddPlayer@mmHUD@@QAEXPADKHH@Z
    void AddPlayer(char* name, ulong id, i32 score, i32 color_packed);

#ifdef ARTS_DEV_BUILD
    // ?AddWidgets@mmHUD@@UAEXPAVBank@@@Z
    void AddWidgets(Bank* bank) override;
#endif

    // ?Cull@mmHUD@@UAEXXZ
    void Cull() override;

    // ?DeactivateDash@mmHUD@@QAEXXZ
    void DeactivateDash();

    // ?DeactivateGold@mmHUD@@QAEXXZ
    void DeactivateGold();

    // ?Disable@mmHUD@@QAEXH@Z
    void Disable(i32 disable_timers);

    // ?Enable@mmHUD@@QAEXXZ
    void Enable();

    // ?GetClass@mmHUD@@UAEPAVMetaClass@@XZ
    MetaClass* GetClass() override;

    // ?GetPosHdg@mmHUD@@QAEXAAVVector4@@@Z
    void GetPosHdg(Vector4& out);

    // ?GetTime@mmHUD@@QAEXPADM@Z
    void GetTime(char* dest, f32 time);

    // ?Init@mmHUD@@QAEXPADPAVmmPlayer@@@Z
    void Init(char* veh_name, mmPlayer* player);

    // ?IsDashActive@mmHUD@@QAEHXZ
    b32 IsDashActive();

    // ?PlayNetAlert@mmHUD@@QAEXXZ
    void PlayNetAlert();

    // ?PostChatMessage@mmHUD@@QAEXPAD@Z
    void PostChatMessage(aconst char* source);

    // ?RecordPosition@mmHUD@@QAEXPAD@Z
    void RecordPosition(aconst char* name);

    // ?RemovePlayer@mmHUD@@QAEXK@Z
    void RemovePlayer(ulong id);

    // ?ResChange@mmHUD@@UAEXHH@Z
    void ResChange(i32 width, i32 height) override;

    // ?Reset@mmHUD@@UAEXXZ
    void Reset() override;

    // ?ResetTimers@mmHUD@@QAEXXZ
    void ResetTimers();

    // ?SetLapTime@mmHUD@@QAEXHMH@Z
    void SetLapTime(i32 lap, f32 time, i32 is_current);

    // ?SetMessage@mmHUD@@QAEXPAULocString@@MH@Z
    void SetMessage(LocString* message, f32 time, b32 top = false);

    // ?SetMessage2@mmHUD@@QAEXPAULocString@@@Z
    void SetMessage2(LocString* message);

    // MOD (NOT vanilla): in-race SCOREBOARD overlay (toggled by Tab in multiplayer). ShowScoreboard
    // activates/hides the node; SetScoreboardLine writes one row. Populated by mmGameMulti::ToggleScoreboard.
    void ShowScoreboard(b32 on);
    void SetScoreboardLine(i32 line, char* text);

    // MOD (NOT vanilla): always-on LIVE LEADERBOARD (top-left, in MP races). Unlike the Tab scoreboard it
    // stays visible while driving; mmGameMulti::UpdateScore ranks racers by checkpoints and writes the rows.
    void ShowLeaderboard(b32 on);
    void SetLeaderboardLine(i32 line, char* text);

    // MOD (FATI): set the text EFFECTS of one leaderboard row (e.g. MM_TEXT_HIGHLIGHT to colour the local
    // player's row in the highlight colour). Passthrough to the Leaderboard mmTextNode.
    void SetLeaderboardEffects(i32 line, i32 effects);

    // MOD (NOT vanilla — SPECTATE GUIDE): persistent bottom-left control-hint overlay shown ONLY while
    // spectating (post-race or late-join). ShowSpectateGuide activates/hides the node; SetSpectateGuideLine
    // writes one row. Populated each frame by mmGameMulti::UpdateSpectateHud with the live key bindings +
    // toggle states (Free look ON/OFF, Free cam ON/OFF, who you're watching).
    void ShowSpectateGuide(b32 on);
    void SetSpectateGuideLine(i32 line, char* text);

    // MOD (NOT vanilla — SP "TIME ATTACK"): the always-on TrackMania-style board (top-left): a header row
    // with the session countdown, then the racers ranked by best time, "name on the left, time on the right".
    // ShowTaBoard activates/hides the node; SetTaBoardLine writes one row. Driven per-frame by
    // mmgame/mod_timeattack.cpp. Deliberately its OWN node (not the MP scoreboard/leaderboard) so neither of
    // those changes behaviour, and so it is not gated behind -leaderboard.
    void ShowTaBoard(b32 on);
    void SetTaBoardLine(i32 line, char* text);

    // MOD (NOT vanilla): re-style the TaBoard — rebuild it at a new rect, row count and row pitch, optionally
    // with the LARGER HUD font and per-line effect flags (e.g. MM_TEXT_OUTLINE).
    //
    // The board is shared by Time Attack and Battle Royale, so this is opt-in: whoever wants the alternative
    // look calls it, and a mode that never calls it keeps the original small-font layout exactly as it was.
    // Safe to call repeatedly — mmTextNode::Init resets the line count and reallocates.
    void StyleTaBoard(f32 x, f32 y, f32 width, f32 height, i32 rows, f32 row_pitch, i32 effects, b32 big_font);

    // MOD (NOT vanilla): -fakehud — fill the leaderboard / chat / scoreboard with FAKE entries so the HUD
    // layout, font and row offsets can be verified SOLO (no other players). Called per-frame from Update().
    void FakeTestData();

    // ?SetScore@mmHUD@@QAEXPAD@Z
    void SetScore(char* score);

    // ?SetScore@mmHUD@@QAEXKH@Z
    void SetScore(ulong player, i32 score);

    // ?SetStandings@mmHUD@@QAEXHH@Z
    void SetStandings(i32 place, i32 total);

    // ?SetWPCleared@mmHUD@@QAEXHH@Z
    void SetWPCleared(i32 current, i32 total);

    // ?StartTimers@mmHUD@@QAEXXZ
    void StartTimers();

    // ?StopTimers@mmHUD@@QAEXXZ
    void StopTimers();

    // ?ToggleDash@mmHUD@@QAEXXZ
    void ToggleDash();

    // ?ToggleExternalView@mmHUD@@QAEXXZ
    void ToggleExternalView();

    // ?ToggleMirror@mmHUD@@QAEXXZ
    void ToggleMirror();

    // ?TogglePositionDisplay@mmHUD@@QAEXH@Z
    void TogglePositionDisplay(i32 mode);

    // ?Update@mmHUD@@UAEXXZ
    void Update() override;

    // ?UpdatePaused@mmHUD@@UAEXXZ
    void UpdatePaused() override;

    // ?DeclareFields@mmHUD@@SAXXZ
    ARTS_EXPORT static void DeclareFields();

    mmPlayer* Player;
    mmDashView DashView;
    mmExternalView ExternalView;
    void* PositionFont;
    void* MessageFont;
    void* ChatFont;
    mmTextNode UpperMessage;
    mmTextNode LowerMessage;
    mmTextNode ChatMessages;
    mmNumberFont NumberFont;
    i32 TimerCountDown;
    i32 WaypointDist;
    i32 field_AE4;
    i32 ShowTimer;
    agiBitmap* Bitmaps[11] {}; // MOD: zero-init (ResChange releases old lap-timer digits; same uninit-member fix as gauge BitmapGears)
    i32 field_B18;
    i32 field_B1C;
    i32 field_B20;
    i32 field_B24;
    i32 TimerParts[8];
    i32 field_B48;
    i32 field_B4C;
    i32 TimerY;
    asNode HudElements;
    mmWPHUD* WpHud;
    mmCircuitHUD* CircuitHud;
    mmCRHUD* CrHud;
    mmArrow Arrow;
    f32 MessageFadeTime;
    i32 field_BBC;
    b32 ShowMessageAtTop;
    mmTimer ClockTimer;
    mmTimer LapTimer;
    mmTimer BlitzTimer;
    AudSound* AlertSound;
    b32 ShowPosition;
    mmNumber NumberText;
    mmTextNode PositionText;
    Vector4 CurrentPosition;
    mmCDPlayer CDPlayer;
    b16 DamageWarning;
    AudSound* DamageWarningSound;
    mmTextNode Scoreboard; // MOD: in-race scoreboard overlay (Tab). Appended at the end (mmHUD is asm-free).
    mmTextNode Leaderboard; // MOD: always-on live leaderboard (top-right, MP races). Appended at the end.
    mmTextNode SpectateGuide; // MOD: spectate control-hint overlay (bottom-left, MP spectate). Appended at the end.
    mmTextNode TaBoard; // MOD: SP "Time Attack" live board (top-left). Appended at the end (mmHUD is asm-free).

    // MOD (NOT vanilla): -fakehud DYNAMIC leaderboard — per-AI-opponent checkpoint count + AnyAIWPHit cursor,
    // so the solo (single-player) leaderboard reflects the real bots live. Zeroed each race in Reset().
    i32 FhCP[16] {};
    u32 FhWp[16] {};

    // MOD (NOT vanilla): F1-style TIME gap for the -fakehud leaderboard. LeaderCpTime[c] = the earliest wall
    // time any racer reached checkpoint c (the "leader" line); FhCrossTime[i]/PlayerCrossTime = when each
    // racer last crossed a checkpoint. gap = your-cross-time - LeaderCpTime[your-cp]. All zeroed/reset per race.
    f32 LeaderCpTime[64] {};
    f32 FhCrossTime[16] {};
    f32 PlayerCrossTime {};
    i32 PrevPlayerCp {};

    // MOD (NOT vanilla): the larger font StyleTaBoard uses, created lazily on first use so a mode that never
    // asks for it never pays for it. Appended at the end (mmHUD is asm-free).
    void* BigBoardFont {};
};

// check_size(mmHUD, 0xE94);  // de-ossify pass: asm-free (no asm field/data access; new_/delete_ are C++)

// ?FirstPrintTime@@3HA
extern i32 FirstPrintTime;

// ?LastResetTime@@3MA
extern f32 LastResetTime;

// ?arotX@@3MA
extern f32 arotX;

// ?defmass@@3MA
extern f32 defmass;
