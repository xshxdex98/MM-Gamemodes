/*
    Open1560 - An Open Source Re-Implementation of Midtown Madness 1 Beta

    MOD (NOT vanilla) — Single-Player "Battle Royale" game mode. THE ENTIRE FILE IS MOD CONTENT.

    See mod_battleroyale.h for the rules. In one line: a random road-dense SQUARE of the city becomes the
    arena, everybody is dropped into it spread out, a see-through wall closes in on all four sides, five
    seconds outside it damages you out, and the last car alive wins.

    Everything this file logs is tagged with a [BR*] debug marker and goes to battleroyale_<ts>.log (see
    brdebuglog.h for the marker legend). Grep that file after a run - it is the mode's black box.
*/

define_dummy_symbol(mmgame_mod_battleroyale); // MOD

#include "mod_battleroyale.h"

#include "br_wall.h"    // MOD: the shrinking arena wall renderer
#include "brdebuglog.h" // MOD: BRDebugf - the mode's own battleroyale_<ts>.log
#include "sp_custom.h"  // MOD: shared "Custom Mods" selector (which custom mode the menu picked)

#include "game.h"      // MOD: mmGame (host) - GameState/ShowResults/StartSounds/Popup + GetRacerName
#include "hud.h"       // MOD: the message line, the alive board and the zone arrow
#include "player.h"    // MOD: mmPlayer - the local racer
#include "popup.h"     // MOD: mmPopup::Results - the final placement table
#include "waypoints.h" // MOD: mmWaypoints - deactivated wholesale; the route is not the objective here
#include "wphud.h"     // MOD: mmCircuitHUD - the race position / lap counter / lap times panel, hidden here
#include "wpobject.h"  // MOD: mmWaypointObject::Deactivate

#include "arts7/cullmgr.h"
#include "arts7/sim.h"
#include "eventq7/event.h" // MOD: eqEventHandler::SuperQ - raw key state for the spectator keys
#include "eventq7/keys.h"  // MOD: EQ_KEY_LEFT / EQ_KEY_RIGHT
#include "localize/localize.h"
#include "mmai/aiGoalFollowWayPts.h"
#include "mmai/aiIntersection.h"
#include "mmai/aiMap.h"
#include "mmai/aiPath.h"
#include "mmai/aiVehicleOpponent.h"
#include "mmaudio/sound.h" // MOD: AudSound (mmGame::StartSounds) for the race-style audio cues
#include "mmcar/carsim.h"  // MOD: HitWaterTimer - the player-only drown countdown, consumed by the water rule
#include "mmcityinfo/playerdata.h"
#include "mmeffects/mmtext.h" // MOD: MM_TEXT_OUTLINE - the board's black glyph outline
#include "mmphysics/bound.h"  // MOD: PhysKnockbackScale - the skull powerup's collision-impulse hook
#include "mmcityinfo/state.h"
#include "mmui/pu_results.h"
#include "vector7/vector3.h"

#include <cmath>
#include <ctime>
#include <mem/cmd_param.h>

// ===== MOD: tunables =========================================================================================
namespace
{
    // --- the arena ---------------------------------------------------------------------------------------
    constexpr f32 kDefaultStartHalf = 340.0f; // half-extent of the opening square, metres (680 m across)
    constexpr f32 kDefaultFinalHalf = 45.0f;  // half-extent after the last scheduled phase
    constexpr f32 kSuddenDeathHalf = 18.0f;   // where sudden death drags it to if nobody has died yet
    constexpr f32 kSuddenDeathTime = 45.0f;   // seconds sudden death takes to get there

    // PACING. Three numbers set how the match feels, and they interact - raising kHoldFraction makes the wall
    // move FASTER, because the same distance has to be covered in the shorter part of each phase that is left.
    // Wall speed = (startHalf - finalHalf) / (match * (1 - holdFraction)):
    //     300s / 0.45 / 55m final -> 285m over 165s = 1.73 m/s   (the original, too sedate)
    //     240s / 0.48 / 45m final -> 295m over 125s = 2.36 m/s   (now: ~20% shorter match, ~37% faster wall)
    // The longer stable pauses are deliberate: they make the closes themselves read as events rather than as
    // a wall that is always creeping.
    constexpr i32 kPhases = 5;               // hold/shrink cycles before sudden death
    constexpr f32 kDefaultMatch = 240.0f;    // seconds the scheduled phases take in total (4:00)
    constexpr f32 kHoldFraction = 0.48f;     // of each phase, spent stable before the wall starts moving

    // --- the out-of-bounds rule --------------------------------------------------------------------------
    constexpr f32 kOobLimit = 5.0f;    // seconds outside the wall before elimination (the spec's number)
    constexpr f32 kOobDamageCap = 0.98f; // fraction of MaxDamageScaled the OOB damage ramp stops at. It must
                                         // stay BELOW 1.0: at/over max the engine's own wreck handling takes
                                         // over (player respawn, aiGoalFollowWayPts::Context bailing the bot
                                         // out of its route) and would fight this mode's own elimination.

    // --- the drop ----------------------------------------------------------------------------------------
    constexpr f32 kSpawnInset = 0.80f;   // spawn only within this fraction of the opening half-extent
    constexpr f32 kSpawnSepMax = 90.0f;  // preferred metres between two drop points
    constexpr f32 kSpawnSepMin = 12.0f;  // ...relaxed down to this when the field is large / the roads sparse
    constexpr f32 kSpawnLift = 0.35f;    // metres the drop point is raised before SetResetPos adds its own
                                         // wheel-radius offset (road-centre verts sit ON the surface)

    // --- arena selection ---------------------------------------------------------------------------------
    constexpr i32 kMaxRoadPts = 6000;   // sampled road-centre vertices held for spawning + zone queries
    constexpr i32 kRoadPtStride = 2;    // take every Nth centre vertex of every path
    // Arena selection is a LOTTERY AMONG GOOD CANDIDATES, not a search for the best one. Taking the highest
    // score made the placement feel repetitive: the opening-square road count saturates for basically any
    // downtown candidate, so the tie-break fell through to endgame road density and kept electing the same
    // few densest intersections in the city. Sampling widely and then picking UNIFORMLY among everything that
    // clears the quality bar keeps the guarantee (always road-dense, always drivable at the end) while making
    // the location genuinely different every match.
    constexpr i32 kArenaTries = 128;         // candidate squares sampled per match
    constexpr i32 kArenaMinPts = 100;        // road points inside the opening square to be eligible at all
    constexpr i32 kArenaMinEndgamePts = 5;   // ...and inside the endgame square, so the last zone is drivable
    constexpr i32 kFinalCentreTries = 128;   // candidate endgame centres sampled inside the winning square
    constexpr i32 kMaxArenaCandidates = 256; // pool cap (kArenaTries can never exceed this)

    // --- AI ----------------------------------------------------------------------------------------------
    constexpr f32 kAiRoutePeriod = 3.0f;  // seconds between "is this bot still heading somewhere sane?" passes
    constexpr f32 kAiInsetFactor = 0.55f; // bots aim at road inside this fraction of the half-extent, so they
                                          // drive toward the middle rather than hugging the wall
    constexpr i32 kMaxInt = 4096;         // ceiling on intersections the BFS will consider
    constexpr i32 kMaxChain = 512;        // ceiling on the route chain handed to SetHuntRoute

    // --- powerups ----------------------------------------------------------------------------------------
    // Table-driven by TYPE. Adding another is one row in kPickupDefs plus a case in ApplyPickup / CanUsePickup.
    enum PickupType : i32
    {
        PU_REPAIR = 0, // instant repair - clears all damage
        PU_KNOCKBACK,  // temporary collision-knockback buff
        PU_TYPE_COUNT,
    };

    struct PickupDef
    {
        u32 argb;       // marker colour; alpha is opacity
        i32 icon;       // BrWall::Icon
        i32 count;      // how many of this type live on the map at once
        f32 respawn;    // seconds before a collected one comes back somewhere else
    };

    constexpr PickupDef kPickupDefs[PU_TYPE_COUNT] {
        {0xC828FF64, 0 /*Icon_Wrench*/, 6, 30.0f}, // repair    - green, six up, back after 30s
        {0xE6F2F2F2, 1 /*Icon_Skull*/, 2, 90.0f},  // knockback - white, two up, back after 1:30
    };

    constexpr i32 kMaxPickupSlots = 12;     // >= sum of the counts above, with headroom for new types
    constexpr f32 kPickupRadius = 5.5f;     // metres; car-sized, generous enough to drive through at speed
    constexpr f32 kPickupInset = 0.85f;     // spawn within this fraction of the zone half-extent
    constexpr f32 kPickupMinApart = 60.0f;  // preferred metres between two live pickups

    // --- the knockback buff ---
    constexpr f32 kKnockbackTime = 30.0f; // seconds the buff lasts
    constexpr f32 kKnockbackScale = 4.0f; // how much harder a buffed car hits whatever it strikes
                                          //
                                          // The first value (5.0) diverged the physics: amplifying only the
                                          // struck body adds momentum on every contact, and sustained contacts
                                          // fed that back until positions went NaN. asBound::Impact now gates
                                          // amplification on real closing speed and caps the delta-v it can
                                          // impart, so this number no longer has to be small to be safe - but
                                          // 3.0 still hits hard and leaves headroom under the cap.
                                          //
                                          // This multiplies the IMPULSE delivered to the struck body, via the
                                          // PhysKnockbackScale hook in asBound::Impact. The first attempt
                                          // scaled the car's `Elasticity` instead and did nothing whatsoever,
                                          // because restitution is dead code in that function - the retail
                                          // binary computes (elasticity + 1) * impulse into a scratch it never
                                          // applies. The impulse is the only real lever.

    // --- presentation ------------------------------------------------------------------------------------
    constexpr f32 kBannerTime = 3.5f;
    constexpr f32 kPodiumHold = 5.0f;
    constexpr f32 kBoardPeriod = 0.25f;
    constexpr f32 kLogBoardPeriod = 10.0f;
    constexpr f32 kLogWallPeriod = 5.0f;

    // The wall is now ALPHA-BLENDED, so the ALPHA byte is the opacity and the RGB is the literal colour you
    // see — the reverse of the old additive wall, where RGB magnitude was the only "opacity" there was and a
    // dark colour was therefore impossible. Deep red throughout, opaque enough to read as a solid barrier and
    // transparent enough to drive toward without losing the city behind it.
    constexpr u32 kWallSafeArgb = 0xBE8C1010;    // ~75% opaque deep red - the resting state
    constexpr u32 kWallClosingArgb = 0xD2B41414; // ~82% opaque, brighter red while it is actually moving
    constexpr u32 kWallOobArgb = 0xECDC1818;     // ~93% opaque, hottest red while YOU are outside it

    // While the zone is CLOSING the wall pulses. At the distances this wall is seen from, a brightness pulse
    // reads far better than the colour change alone does - colour is what tells you the state once you are
    // looking at it, but movement is what makes you look.
    constexpr f32 kPulseHz = 1.1f;
    constexpr f32 kPulseDepth = 0.22f; // the wall fades to (1 - 2*this) of full opacity at the bottom of each
                                       // cycle and back to full at the top

    constexpr i32 kMaxRacers = 1 + 128; // 1 player + up to 128 opponents (the menu roller's cap)
    // The on-screen board: original small-font metrics (10 rows at a 0.040 pitch), parked in the TOP-RIGHT
    // corner.
    //
    // The stock TaBoard sits at y=0.16 to clear the big lap timer the vanilla HUD draws in that corner. This
    // mode hides that timer (see HideRaceFurniture), so the corner is free and the board can go right to the
    // top - which is only true because of the HUD stripping, not in general.
    constexpr i32 kBoardRows = 10;      // rows the on-screen board can show
    constexpr f32 kBoardX = 0.75f;      // 0.75 + 0.245 = 0.995, flush with the right edge
    constexpr f32 kBoardY = 0.02f;
    constexpr f32 kBoardW = 0.245f;
    constexpr f32 kBoardH = 0.42f;      // 10 rows x 0.040 = 0.40, so the rect has room
    constexpr f32 kBoardPitch = 0.040f;
    constexpr i32 kNameLen = 24;

    // MOD: file-scope so they're constructed during static init (before cmd_param::init parses argv), like
    // the sibling modes' PARAM_bomb / PARAM_timeattack.
    mem::cmd_param PARAM_battleroyale {"battleroyale", "SP Battle Royale (shrinking arena, last car alive wins)"};
    mem::cmd_param PARAM_br_match {"brmatch", "Battle Royale: seconds the scheduled zone phases take (default 240)"};
    mem::cmd_param PARAM_br_size {"brsize", "Battle Royale: half-extent of the opening arena square in metres (default 340)"};
    mem::cmd_param PARAM_br_final {"brfinal", "Battle Royale: half-extent of the final zone in metres (default 45)"};
    mem::cmd_param PARAM_br_oob {"broob", "Battle Royale: seconds outside the zone before elimination (default 5)"};

    enum Phase
    {
        BR_OFF,     // not armed
        BR_PENDING, // armed, waiting for the circuit's 3-2-1 to release the racers
        BR_RUNNING, // dropped in, zone closing, eliminations live
        BR_ENDING,  // match decided - holding the banner before the results screen
        BR_OVER,    // results handed to the popup; nothing left to do
    };

    // One sampled point of drivable road: where it is, and which way the road runs there. Straight out of the
    // AI map, so a car placed here is guaranteed to be on a real road surface - never water, never a rooftop.
    struct RoadPt
    {
        Vector3 pos {};
        f32 heading {0.0f};
    };

    struct Racer
    {
        char name[kNameLen] {};
        bool present {false};
        bool alive {false};
        f32 oobTimer {0.0f};   // seconds spent continuously outside the zone
        bool wasOutside {false};
        f32 diedAt {0.0f};     // match clock at elimination (0 = still alive)
        i32 place {0};         // 1 = winner; assigned at elimination / at the win
    };

    // One powerup on the map. `active` false + a running `respawn` is the "picked up, coming back" state.
    struct Pickup
    {
        Vector3 pos {};
        i32 type {PU_REPAIR};
        bool active {false};
        f32 respawn {0.0f};
    };

    struct BrState
    {
        Phase phase {BR_OFF};
        mmPlayer* player {nullptr};
        mmWaypoints* waypoints {nullptr};
        mmGame* host {nullptr};

        i32 numRacers {0};
        i32 numAlive {0};
        f32 clock {0.0f};    // seconds since the drop - the one time base everything derives from
        f32 endTimer {0.0f};

        // --- the zone ---
        Vector3 startCenter {};
        Vector3 finalCenter {};
        f32 startHalf {kDefaultStartHalf};
        f32 finalHalf {kDefaultFinalHalf};
        f32 matchLen {kDefaultMatch};
        f32 oobLimit {kOobLimit};

        Vector3 curCenter {};
        f32 curHalf {0.0f};
        i32 curPhase {-1};
        bool curClosing {false};

        Racer racers[kMaxRacers] {};

        // --- spectating ---
        i32 spectateIdx {-1};
        bool prevLeftDown {false};
        bool prevRightDown {false};

        // --- housekeeping ---
        f32 boardTimer {0.0f};
        f32 logBoardTimer {0.0f};
        f32 logWallTimer {0.0f};
        f32 aiRouteTimer {0.0f};
        i32 winner {-1};
        i32 nextPlace {0};

        // The colour the 3D wall was drawn in this frame, republished to the minimap box through GetZone so
        // the two views of the zone always agree.
        u32 wallArgb {kWallSafeArgb};

        Pickup pickups[kMaxPickupSlots] {};
        i32 numPickupSlots {0};

        // Per-racer knockback buff: seconds remaining. The effect itself lives in the physics hook, so there
        // is no per-car state to save and restore - clearing the timer is the whole undo.
        f32 knockback[kMaxRacers] {};

        // Each racer's collision bound, so the physics hook can map an asBound back to a racer with a pointer
        // compare. Rebuilt at the drop; the hook is only installed while a match is live.
        asBound* racerBound[kMaxRacers] {};
    };

    BrState H;

    // The zone centre the HUD arrow points at. mmArrow::SetInterest KEEPS the pointer, so it has to be an
    // address that outlives every frame - a file static, never a local.
    Vector3 s_arrowTarget {};

    // Sampled road network for this race. Rebuilt at every drop (the per-game heap is reset between games, so
    // nothing here may be cached across matches).
    RoadPt s_roadPts[kMaxRoadPts];
    i32 s_numRoadPts = 0;

    // BFS scratch for the AI re-routing. File-static so a 4096-entry pair isn't built on the stack every call.
    i16 s_parent[kMaxInt];
    i16 s_queue[kMaxInt];
    i32 s_lastDest[kMaxRacers];

    // Last frame in which each racer's position was still finite, so a divergence can be undone ON THE SPOT
    // instead of teleporting the car to a random road point halfway across the arena. See GuardAgainstNaN.
    RoadPt s_lastGood[kMaxRacers];
    f32 s_lastGoodSpeed[kMaxRacers] {};
    bool s_haveLastGood[kMaxRacers] {};

    // ----- randomness ------------------------------------------------------------------------------------
    // A local xorshift rather than the shared frand(): the arena square is THE thing that must differ from
    // race to race, and seeding off the wall clock plus a per-process counter guarantees that even on a
    // same-second restart.
    u32 s_rng = 0;

    u32 RandU32()
    {
        if (s_rng == 0)
        {
            static u32 bump = 0;
            s_rng = static_cast<u32>(std::time(nullptr)) ^ (++bump * 2654435761u) ^ 0x9E3779B9u;
            if (s_rng == 0)
                s_rng = 0x1234567u;
        }
        s_rng ^= s_rng << 13;
        s_rng ^= s_rng >> 17;
        s_rng ^= s_rng << 5;
        return s_rng;
    }

    // ----- small helpers ---------------------------------------------------------------------------------

    void FormatClock(char* dest, usize cap, f32 time)
    {
        if (time < 0.0f)
            time = 0.0f;
        const i32 total = static_cast<i32>(time + 0.999f);
        arts_snprintf(dest, cap, ARTS_TRUNCATE, "%d:%02d", total / 60, total % 60);
    }

    aiVehicleOpponent* Opp(i32 racer)
    {
        // racer 0 is the player; 1..N map onto the AI opponents.
        if (racer <= 0)
            return nullptr;
        return (racer - 1 < AIMAP.NumOpponents) ? AIMAP.Opponent(racer - 1) : nullptr;
    }

    mmCar* RacerCar(i32 racer)
    {
        if (racer == 0)
            return H.player ? &H.player->Car : nullptr;
        aiVehicleOpponent* o = Opp(racer);
        return o ? &o->Car : nullptr;
    }

    Vector3 RacerPos(i32 racer)
    {
        mmCar* c = RacerCar(racer);
        return c ? c->Sim.ICS.Matrix.m3 : Vector3 {};
    }

    const char* RacerName(i32 racer)
    {
        return (racer >= 0 && racer < H.numRacers) ? H.racers[racer].name : "?";
    }

    // Sound cue. CRITICAL (inherited from Bomb Tag): the single-player StartSounds has only 6 slots (0..5) -
    // START_SND_TIMER_WARN (=6) is OUT OF BOUNDS here and reading that slot crashes. Clamp so no caller can
    // trip it.
    void PlaySnd(i32 snd)
    {
        if (snd < 0 || snd > START_SND_OPP_FINISHED)
            return;
        if (H.host && H.host->StartSounds.get())
        {
            H.host->StartSounds->ActiveSound = snd;
            H.host->StartSounds->PlayOnce(-1.0f, -1.0f);
        }
    }

    void Announce(const char* msg, f32 hold = kBannerTime)
    {
        BRDebugf("[BR] %s", msg);
        if (H.player)
            H.player->Hud.SetMessage(LOC_TEXT(const_cast<char*>(msg)), hold, 1);
    }

    // ----- the zone --------------------------------------------------------------------------------------

    bool InsideZone(const Vector3& p, f32 shrinkBy = 0.0f)
    {
        const f32 h = H.curHalf - shrinkBy;
        if (h <= 0.0f)
            return false;
        return std::fabs(p.x - H.curCenter.x) <= h && std::fabs(p.z - H.curCenter.z) <= h;
    }

    // How far OUTSIDE the square a point is (0 when inside). Chebyshev, because the zone is a square.
    f32 DistOutside(const Vector3& p)
    {
        const f32 dx = std::fabs(p.x - H.curCenter.x) - H.curHalf;
        const f32 dz = std::fabs(p.z - H.curCenter.z) - H.curHalf;
        const f32 d = (dx > dz) ? dx : dz;
        return (d > 0.0f) ? d : 0.0f;
    }

    f32 Lerp(f32 a, f32 b, f32 t)
    {
        return a + (b - a) * t;
    }

    // Advance the zone to match H.clock. Announces phase transitions.
    void UpdateZone()
    {
        const f32 phaseLen = H.matchLen / static_cast<f32>(kPhases);
        i32 phase;
        bool closing;

        if (H.clock < H.matchLen)
        {
            phase = static_cast<i32>(H.clock / phaseLen);
            if (phase >= kPhases)
                phase = kPhases - 1;

            const f32 localT = (H.clock - static_cast<f32>(phase) * phaseLen) / phaseLen;
            const f32 shrinkT = (localT <= kHoldFraction) ? 0.0f : (localT - kHoldFraction) / (1.0f - kHoldFraction);

            closing = shrinkT > 0.0f;

            // Progress across the WHOLE schedule, not just this phase: the wall and the centre both
            // interpolate from opening to endgame in one straight line, and the hold periods are simply the
            // stretches of the clock where that progress does not advance.
            const f32 globalT = (static_cast<f32>(phase) + shrinkT) / static_cast<f32>(kPhases);

            H.curHalf = Lerp(H.startHalf, H.finalHalf, globalT);
            H.curCenter.x = Lerp(H.startCenter.x, H.finalCenter.x, globalT);
            H.curCenter.y = Lerp(H.startCenter.y, H.finalCenter.y, globalT);
            H.curCenter.z = Lerp(H.startCenter.z, H.finalCenter.z, globalT);
        }
        else
        {
            // SUDDEN DEATH. The scheduled phases are done and there is still more than one car alive, so the
            // zone keeps closing to a point rather than letting the match stall forever.
            phase = kPhases;
            const f32 sd = (kSuddenDeathTime > 0.0f)
                ? ((H.clock - H.matchLen) / kSuddenDeathTime)
                : 1.0f;
            const f32 t = (sd < 0.0f) ? 0.0f : ((sd > 1.0f) ? 1.0f : sd);
            closing = t < 1.0f;
            H.curHalf = Lerp(H.finalHalf, kSuddenDeathHalf, t);
            H.curCenter = H.finalCenter;
        }

        if (phase != H.curPhase || closing != H.curClosing)
        {
            const bool phaseChanged = (phase != H.curPhase);
            H.curPhase = phase;
            H.curClosing = closing;

            BRDebugf("[BR-ZONE] t=%.1fs phase=%d %s centre=(%.0f,%.0f) half=%.0fm", H.clock, phase,
                closing ? "CLOSING" : "stable", H.curCenter.x, H.curCenter.z, H.curHalf);

            if (H.phase == BR_RUNNING)
            {
                if (closing)
                {
                    char msg[96];
                    if (phase >= kPhases)
                        arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "SUDDEN DEATH - the zone is collapsing!");
                    else
                        arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "THE ZONE IS CLOSING (%d/%d)", phase + 1,
                            kPhases);
                    Announce(msg, 3.0f);
                    PlaySnd(START_SND_READY);
                }
                else if (phaseChanged)
                {
                    Announce("The zone is stable - for now.", 2.5f);
                }
            }
        }

        s_arrowTarget = H.curCenter;
    }

    // ----- road sampling ---------------------------------------------------------------------------------

    // Snapshot the drivable road network into s_roadPts. Every entry is a road CENTRELINE vertex out of the
    // AI map, which is the strongest "this is drivable tarmac" guarantee the engine offers: it is the same
    // data the ambient traffic and the cops are placed on.
    void SampleRoads()
    {
        s_numRoadPts = 0;

        const i32 numPaths = AIMAP.NumPaths;

        for (i32 p = 0; p < numPaths && s_numRoadPts < kMaxRoadPts; ++p)
        {
            aiPath* path = AIMAP.Path(p);

            if (!path || !path->CenterVerts || !path->VertZDirs)
                continue;

            // Id >= 9990 marks the synthetic intersection-filler paths (same filter mod_copsrobbers uses for
            // its route BFS); IsBlocked is a road the game itself has taken out of service.
            if (path->Id >= 9990 || path->IsBlocked)
                continue;

            const i32 verts = path->VertexCount;

            for (i32 v = 0; v < verts && s_numRoadPts < kMaxRoadPts; v += kRoadPtStride)
            {
                const Vector3& c = path->CenterVerts[v];

                if (!(std::isfinite(c.x) && std::isfinite(c.y) && std::isfinite(c.z)))
                    continue;

                RoadPt& rp = s_roadPts[s_numRoadPts++];
                rp.pos = c;

                // Same heading convention the cop spawner uses (aivehiclepolice.cpp): the road's forward
                // direction fed through atan2(x, z) is exactly what mmCarSim::ResetRotation wants.
                const Vector3& zd = path->VertZDirs[v];
                rp.heading = std::atan2(zd.x, zd.z);
            }
        }

        BRDebugf("[BR-ARENA] sampled %d road points from %d paths (stride %d, cap %d)", s_numRoadPts, numPaths,
            kRoadPtStride, kMaxRoadPts);
    }

    i32 CountRoadPtsInSquare(const Vector3& center, f32 half)
    {
        i32 n = 0;
        for (i32 i = 0; i < s_numRoadPts; ++i)
        {
            const Vector3& p = s_roadPts[i].pos;
            if (std::fabs(p.x - center.x) <= half && std::fabs(p.z - center.z) <= half)
                ++n;
        }
        return n;
    }

    // Choose the arena. Score kArenaTries random road points as candidate centres by how much road their
    // opening square contains, saturating at kArenaWantPts so that once a square is plainly big enough the
    // tie-break falls through to how much road is left in the ENDGAME square - which is what stops the last
    // minute of a match being fought in a car park. Returns false if the city has no usable road at all.
    bool ChooseArena()
    {
        if (s_numRoadPts <= 0)
        {
            BRDebugf("[BR-WARN] no road points sampled - cannot choose an arena");
            return false;
        }

        // --- pass 1: sample candidates and keep every one that clears the bar --------------------------------
        i32 pool[kMaxArenaCandidates];
        i32 poolN = 0;

        i32 bestIdx = -1; // best-scoring candidate, kept ONLY as the fallback if nothing clears the bar
        i32 bestScore = -1;
        i32 bestOpen = 0;

        const i32 tries = (s_numRoadPts < kArenaTries) ? s_numRoadPts : kArenaTries;

        for (i32 t = 0; t < tries; ++t)
        {
            const i32 idx = static_cast<i32>(RandU32() % static_cast<u32>(s_numRoadPts));
            const Vector3& c = s_roadPts[idx].pos;

            const i32 open = CountRoadPtsInSquare(c, H.startHalf);
            const i32 fin = CountRoadPtsInSquare(c, H.finalHalf);

            const i32 score = open * 1000 + fin;
            if (score > bestScore)
            {
                bestScore = score;
                bestIdx = idx;
                bestOpen = open;
            }

            if (open >= kArenaMinPts && fin >= kArenaMinEndgamePts && poolN < kMaxArenaCandidates)
                pool[poolN++] = idx;
        }

        if (bestIdx < 0)
        {
            BRDebugf("[BR-WARN] arena scan found nothing - cannot choose an arena");
            return false;
        }

        // --- pass 2: draw one at random from the qualifying pool --------------------------------------------
        i32 openIdx;
        if (poolN > 0)
        {
            openIdx = pool[RandU32() % static_cast<u32>(poolN)];
        }
        else
        {
            // Nothing cleared the bar (a sparse map, or an unusually large -brsize). Fall back to the best
            // candidate rather than refusing to run - a cramped arena still plays.
            openIdx = bestIdx;
            BRDebugf("[BR-WARN] no candidate cleared the quality bar (>=%d road pts opening, >=%d endgame) - "
                     "falling back to the best of %d sampled (%d pts)",
                kArenaMinPts, kArenaMinEndgamePts, tries, bestOpen);
        }

        H.startCenter = s_roadPts[openIdx].pos;

        const i32 openPts = CountRoadPtsInSquare(H.startCenter, H.startHalf);

        // --- where it ENDS ----------------------------------------------------------------------------------
        // Same lottery: collect every road point that sits well inside the opening square AND has enough road
        // around it to make a drivable endgame, then draw one. Taking the densest, as this used to, made the
        // final zone land on the same junction whenever the opening square repeated.
        i32 finalPool[kMaxArenaCandidates];
        i32 finalN = 0;

        for (i32 t = 0; t < kFinalCentreTries && finalN < kMaxArenaCandidates; ++t)
        {
            const i32 idx = static_cast<i32>(RandU32() % static_cast<u32>(s_numRoadPts));
            const Vector3& c = s_roadPts[idx].pos;

            // Keep the endgame well inside the opening square so the wall's drift never has to jump.
            if (std::fabs(c.x - H.startCenter.x) > (H.startHalf * 0.45f) ||
                std::fabs(c.z - H.startCenter.z) > (H.startHalf * 0.45f))
                continue;

            if (CountRoadPtsInSquare(c, H.finalHalf) >= kArenaMinEndgamePts)
                finalPool[finalN++] = idx;
        }

        const i32 finalIdx = (finalN > 0) ? finalPool[RandU32() % static_cast<u32>(finalN)] : openIdx;

        H.finalCenter = s_roadPts[finalIdx].pos;

        const i32 finalPts = CountRoadPtsInSquare(H.finalCenter, H.finalHalf);

        H.curCenter = H.startCenter;
        H.curHalf = H.startHalf;

        BRDebugf("[BR-ARENA] ================ ARENA CHOSEN ================");
        BRDebugf("[BR-ARENA]   drawn at random from %d qualifying opening squares (of %d sampled) and %d "
                 "qualifying endgame centres",
            poolN, tries, finalN);
        BRDebugf("[BR-ARENA]   opening : centre (%.0f,%.0f,%.0f) half %.0fm  (%d road pts inside)",
            H.startCenter.x, H.startCenter.y, H.startCenter.z, H.startHalf, openPts);
        BRDebugf("[BR-ARENA]   endgame : centre (%.0f,%.0f,%.0f) half %.0fm  (%d road pts inside)",
            H.finalCenter.x, H.finalCenter.y, H.finalCenter.z, H.finalHalf, finalPts);
        return true;
    }

    // ----- the drop --------------------------------------------------------------------------------------

    // Teleport one racer onto a road point. `pt` is a road-centre vertex, so this cannot put a car in water or
    // on a roof. Returns false only if the racer has no car.
    bool PlaceRacer(i32 racer, const RoadPt& pt, const char* why)
    {
        mmCar* car = RacerCar(racer);
        if (!car)
        {
            BRDebugf("[BR-WARN] PlaceRacer(%d) has no car - skipped (%s)", racer, why);
            return false;
        }

        // SetResetPos ADDS a wheel-radius offset to whatever it is handed, so pass a FRESH copy every time -
        // never a stored Vector3, or repeated placements would creep the spawn upward.
        Vector3 pos = pt.pos;
        pos.y += kSpawnLift;

        car->Sim.ResetRotation = pt.heading;
        car->Sim.SetResetPos(pos);
        car->Reset(); // teleports to ResetPosition/ResetRotation, zeroes velocity, clears damage

        if (aiVehicleOpponent* o = Opp(racer))
        {
            // The bot's rail set now points at wherever it used to be. Clear the latches; the route is handed
            // to it separately by RouteBotsIntoZone, and aiGoalFollowWayPts re-derives CurLink/NextLink
            // from the live car position every frame, so there is nothing else to fix up here.
            o->IsFinished = 0;
            o->IsStopped = 0;
            o->IsBackup = 0;
            o->Car.Sim.Stuck.Reset();
        }

        const Vector3& p = car->Sim.ICS.Matrix.m3;
        BRDebugf("[BR-SPAWN] %-14s -> (%.1f,%.1f,%.1f) hdg=%.3f rad  (%s)", RacerName(racer), p.x, p.y, p.z,
            pt.heading, why);
        return true;
    }

    // Pick one drop point per racer: shuffled road points inside the opening square, greedily kept at least
    // `sep` apart. The separation is relaxed (halved) whenever the field cannot be placed at the current one,
    // so a big field on a sparse map still gets placed instead of failing.
    void DropRacers()
    {
        // Candidate pool: road inside the opening square, pulled in from the wall so nobody starts already
        // being counted out of bounds.
        const f32 inset = H.startHalf * kSpawnInset;

        // static: kMaxRoadPts ints is 24 KB, which has no business on the stack of a function the game calls
        // during a load transition.
        static i32 pool[kMaxRoadPts];
        i32 poolN = 0;

        for (i32 i = 0; i < s_numRoadPts; ++i)
        {
            const Vector3& p = s_roadPts[i].pos;
            if (std::fabs(p.x - H.startCenter.x) <= inset && std::fabs(p.z - H.startCenter.z) <= inset)
                pool[poolN++] = i;
        }

        BRDebugf("[BR-SPAWN] drop pool: %d road points inside %.0fm of (%.0f,%.0f) for %d racers", poolN, inset,
            H.startCenter.x, H.startCenter.z, H.numRacers);

        if (poolN <= 0)
        {
            // Nothing inside the inset square. Fall back to the arena centre for everyone rather than leaving
            // cars on the original start grid halfway across the city.
            BRDebugf("[BR-WARN] drop pool is EMPTY - placing the whole field on the arena centre");
            RoadPt centre;
            centre.pos = H.startCenter;
            centre.heading = 0.0f;
            for (i32 i = 0; i < H.numRacers; ++i)
                PlaceRacer(i, centre, "empty drop pool fallback");
            return;
        }

        // Fisher-Yates over the candidate indices, so the drop differs every match.
        for (i32 i = poolN - 1; i > 0; --i)
        {
            const i32 j = static_cast<i32>(RandU32() % static_cast<u32>(i + 1));
            const i32 tmp = pool[i];
            pool[i] = pool[j];
            pool[j] = tmp;
        }

        f32 sep = kSpawnSepMax;

        for (;;)
        {
            Vector3 taken[kMaxRacers];
            i32 chosen[kMaxRacers];
            i32 n = 0;

            for (i32 k = 0; k < poolN && n < H.numRacers; ++k)
            {
                const Vector3& c = s_roadPts[pool[k]].pos;

                bool ok = true;
                for (i32 t = 0; t < n; ++t)
                {
                    const f32 dx = c.x - taken[t].x;
                    const f32 dz = c.z - taken[t].z;
                    if ((dx * dx + dz * dz) < (sep * sep))
                    {
                        ok = false;
                        break;
                    }
                }

                if (!ok)
                    continue;

                taken[n] = c;
                chosen[n] = pool[k];
                ++n;
            }

            if (n >= H.numRacers || sep <= kSpawnSepMin)
            {
                BRDebugf("[BR-SPAWN] placed %d/%d racers at >= %.0fm separation", n, H.numRacers, sep);

                for (i32 i = 0; i < H.numRacers; ++i)
                {
                    // If separation could not be met for everyone, the tail re-uses pool entries; they are
                    // still valid road, just closer together than ideal.
                    const i32 idx = (i < n) ? chosen[i] : pool[i % poolN];
                    PlaceRacer(i, s_roadPts[idx], (i < n) ? "drop" : "drop (separation relaxed)");
                }
                return;
            }

            sep *= 0.5f;
        }
    }

    // ----- road-graph routing (same shape as mod_copsrobbers / mod_bomb) ---------------------------------

    bool HasRealRoad(aiIntersection* X)
    {
        if (!X)
            return false;
        for (i32 j = 0; j < X->NumSinkPaths; ++j)
            if (X->SinkPaths[j] && X->SinkPaths[j]->Source)
                return true;
        for (i32 j = 0; j < X->NumSourcePaths; ++j)
            if (X->SourcePaths[j] && X->SourcePaths[j]->Source)
                return true;
        return false;
    }

    i32 NearestInt(const Vector3& pos)
    {
        const i32 n = AIMAP.NumIntersections;
        i32 best = -1;
        f32 bestD = 1e30f;
        for (i32 i = 0; i < n; ++i)
        {
            aiIntersection* X = AIMAP.Intersection(i);
            if (!X || !HasRealRoad(X))
                continue;
            const f32 d = X->Pos.Dist2(pos);
            if (d < bestD)
            {
                bestD = d;
                best = i;
            }
        }
        return best;
    }

    // A random intersection well inside the current zone - where a bot should be heading.
    i32 PickIntInZone()
    {
        const i32 n = AIMAP.NumIntersections;
        const f32 inset = H.curHalf * kAiInsetFactor;

        i32 picks[256];
        i32 np = 0;

        for (i32 i = 0; i < n && np < 256; ++i)
        {
            aiIntersection* X = AIMAP.Intersection(i);
            if (!X || !HasRealRoad(X))
                continue;
            if (std::fabs(X->Pos.x - H.curCenter.x) <= inset && std::fabs(X->Pos.z - H.curCenter.z) <= inset)
                picks[np++] = i;
        }

        if (np > 0)
            return picks[RandU32() % static_cast<u32>(np)];

        // The zone is smaller than the gap between intersections. Aim at whatever is nearest its centre.
        return NearestInt(H.curCenter);
    }

    i32 BfsRoute(i32 startId, i32 gateId, i16* outChain, i32 maxLen)
    {
        const i32 n = AIMAP.NumIntersections;
        if (n <= 0 || n > kMaxInt)
            return 0;
        if (startId < 0 || startId >= n || gateId < 0 || gateId >= n || startId == gateId)
            return 0;

        for (i32 i = 0; i < n; ++i)
            s_parent[i] = -2;

        i32 head = 0;
        i32 tail = 0;
        s_parent[startId] = -1;
        s_queue[tail++] = static_cast<i16>(startId);

        while (head < tail)
        {
            const i32 cur = s_queue[head++];
            if (cur == gateId)
                break;

            aiIntersection* X = AIMAP.Intersection(cur);
            if (!X)
                continue;

            for (i32 j = 0; j < X->NumSinkPaths; ++j)
            {
                aiPath* p = X->SinkPaths[j];
                if (!p || p->Id >= 9990 || p->IsBlocked || !p->Sink || !p->Source)
                    continue;
                if (p->Source->Id != cur)
                    continue;

                const i32 next = p->Sink->Id;
                if (next < 0 || next >= n || s_parent[next] != -2)
                    continue;

                s_parent[next] = static_cast<i16>(cur);
                if (tail < kMaxInt)
                    s_queue[tail++] = static_cast<i16>(next);
            }
        }

        if (s_parent[gateId] == -2)
            return 0;

        // Walk the parent chain back, then reverse it into outChain.
        i16 rev[kMaxChain];
        i32 len = 0;
        for (i32 at = gateId; at != -1 && len < maxLen; at = s_parent[at])
        {
            rev[len++] = static_cast<i16>(at);
            if (s_parent[at] == -2)
                return 0;
        }

        for (i32 i = 0; i < len; ++i)
            outChain[i] = rev[len - 1 - i];

        return len;
    }

    // Extend the chain a few links PAST its destination so the bot drives through the target rather than
    // parking on it (aiGoalFollowWayPts stops at the end of its route).
    i32 PadChainPastGate(i16* chain, i32 len, i32 maxLen)
    {
        const i32 n = AIMAP.NumIntersections;
        while (len < maxLen && len >= 1)
        {
            aiIntersection* last = AIMAP.Intersection(chain[len - 1]);
            if (!last)
                break;
            const i32 prev = (len >= 2) ? chain[len - 2] : -1;
            i32 next = -1;
            for (i32 j = 0; j < last->NumSinkPaths && next < 0; ++j)
            {
                aiPath* p = last->SinkPaths[j];
                if (!p || p->Id >= 9990)
                    continue;
                if (p->Source && p->Sink && p->Source->Id == chain[len - 1] && p->Sink->Id != prev &&
                    p->Sink->Id >= 0 && p->Sink->Id < n && AIMAP.Intersection(p->Sink->Id))
                    next = p->Sink->Id;
            }
            if (next < 0)
                break;
            chain[len++] = static_cast<i16>(next);
        }
        return len;
    }

    // Send bot `i` toward intersection `gateInt`. No teleport - SetHuntRoute swaps the route list and lets the
    // goal resume from wherever the car actually is.
    bool RouteOpponentTo(i32 i, i32 gateInt)
    {
        if (i <= 0)
            return false;

        aiVehicleOpponent* opp = Opp(i);
        if (!opp || !opp->WayPts.get() || gateInt < 0)
            return false;

        if (s_lastDest[i] == gateInt)
            return true;

        i32 startInt = -1;
        if (aiPath* cur = opp->RailSet.CurLink; cur && cur->Sink && HasRealRoad(cur->Sink))
            startInt = cur->Sink->Id;
        if (startInt < 0)
            startInt = NearestInt(opp->Car.Sim.ICS.Matrix.m3);
        if (startInt < 0 || startInt == gateInt)
            return false;

        i16 chain[kMaxChain];
        i32 len = BfsRoute(startInt, gateInt, chain, kMaxChain);
        if (len < 2)
            return false;

        len = PadChainPastGate(chain, len, kMaxChain);
        opp->WayPts->SetHuntRoute(chain, len);
        opp->IsStopped = 0;
        opp->IsFinished = 0;
        opp->IsBackup = 0;
        opp->Car.Sim.Stuck.Reset();
        s_lastDest[i] = gateInt;
        return true;
    }

    // Keep the field inside the zone. Every bot that is outside it - or whose current destination has fallen
    // outside it as the wall moved - is given a fresh route to a road intersection near the middle.
    void RouteBotsIntoZone(bool force)
    {
        i32 rerouted = 0;
        i32 failed = 0;

        for (i32 i = 1; i < H.numRacers; ++i)
        {
            if (!H.racers[i].alive)
                continue;

            aiVehicleOpponent* o = Opp(i);
            if (!o)
                continue;

            bool needs = force;

            if (!needs && !InsideZone(RacerPos(i), H.curHalf * 0.15f))
                needs = true; // outside, or hugging the wall

            if (!needs && s_lastDest[i] >= 0)
            {
                aiIntersection* X = AIMAP.Intersection(s_lastDest[i]);
                if (!X || !InsideZone(X->Pos))
                    needs = true; // the wall has moved past where it was going
            }

            if (!needs && s_lastDest[i] < 0)
                needs = true; // never routed

            if (!needs)
                continue;

            // Drop the "already heading there" memo before asking. That dedupe exists only to spare the
            // periodic pass a redundant BFS; once we have decided this bot NEEDS a route (it is outside, or
            // its destination fell outside the wall) it must not be able to answer "no change required" and
            // leave the bot on a route it has already run to the end of.
            s_lastDest[i] = -1;

            const i32 gate = PickIntInZone();
            if (gate >= 0 && RouteOpponentTo(i, gate))
                ++rerouted;
            else
                ++failed;
        }

        if (rerouted || failed)
            BRDebugf("[BR-AI] re-route pass (%s): %d routed, %d failed, zone half=%.0fm",
                force ? "forced" : "periodic", rerouted, failed, H.curHalf);
    }

    // ----- powerups --------------------------------------------------------------------------------------

    // Put pickup `slot` on a random road point INSIDE the current zone. Road points only, for the same reason
    // the drop uses them: they are the engine's own definition of drivable tarmac, so a pickup can never end
    // up in the river or on a roof. Tries to keep its distance from the other live pickups, relaxing that if
    // the zone is too small to honour it.
    void SpawnPickup(i32 slot, const char* why)
    {
        if (slot < 0 || slot >= H.numPickupSlots || s_numRoadPts <= 0)
            return;

        const f32 inset = H.curHalf * kPickupInset;

        for (f32 apart = kPickupMinApart; apart >= 0.0f; apart *= 0.5f)
        {
            for (i32 attempt = 0; attempt < 48; ++attempt)
            {
                const Vector3& c = s_roadPts[RandU32() % static_cast<u32>(s_numRoadPts)].pos;

                if (std::fabs(c.x - H.curCenter.x) > inset || std::fabs(c.z - H.curCenter.z) > inset)
                    continue;

                bool clear = true;
                for (i32 o = 0; o < H.numPickupSlots && clear; ++o)
                {
                    if (o == slot || !H.pickups[o].active)
                        continue;
                    const f32 dx = c.x - H.pickups[o].pos.x;
                    const f32 dz = c.z - H.pickups[o].pos.z;
                    clear = (dx * dx + dz * dz) >= (apart * apart);
                }

                if (!clear)
                    continue;

                H.pickups[slot].pos = c;
                H.pickups[slot].active = true;
                H.pickups[slot].respawn = 0.0f;

                BRDebugf("[BR-PWR] %s #%d spawned at (%.0f,%.0f) - %s (>=%.0fm from the others)",
                    (H.pickups[slot].type == PU_KNOCKBACK) ? "knockback" : "repair", slot, c.x, c.z, why, apart);
                return;
            }

            if (apart < 1.0f)
                break;
        }

        BRDebugf("[BR-WARN] pickup #%d could not be placed - no road point inside %.0fm of the zone centre (%s)",
            slot, inset, why);
    }

    // Can this racer make use of this pickup right now? A pickup that cannot be used is left on the map for
    // whoever can.
    bool CanUsePickup(i32 racer, i32 type)
    {
        mmCar* car = RacerCar(racer);
        if (!car)
            return false;

        switch (type)
        {
            case PU_REPAIR:
                // Only if actually damaged - driving over one at full health leaves it for someone who needs it.
                return car->Sim.CurrentDamage > 0.0f;

            case PU_KNOCKBACK:
                // Always usable; grabbing a second one just refreshes the timer (see ApplyPickup).
                return true;

            default:
                return false;
        }
    }

    // Give the buff. Returns a short description for the log.
    const char* ApplyPickup(i32 racer, i32 type)
    {
        mmCar* car = RacerCar(racer);
        if (!car)
            return "no car";

        switch (type)
        {
            case PU_REPAIR:
                car->ClearDamage(); // the same call mmPlayer::ResetDamage makes
                return "damage cleared";

            case PU_KNOCKBACK:
                // Nothing to do to the car itself - the effect is entirely in the physics hook, which reads
                // this timer. Grabbing a second skull just refreshes the duration.
                H.knockback[racer] = kKnockbackTime;
                return "knockback buff";

            default:
                return "unknown";
        }
    }

    void ClearKnockback(i32 racer, const char* why)
    {
        if (racer < 0 || racer >= kMaxRacers || H.knockback[racer] <= 0.0f)
            return;

        H.knockback[racer] = 0.0f;

        BRDebugf("[BR-PWR] %s knockback buff ended (%s)", RacerName(racer), why);

        if (racer == 0)
            Announce("Knockback buff expired.", 2.0f);
    }

    // Cache each racer's collision bound so the physics hook below can map an asBound back to a racer with a
    // pointer compare, exactly as Time Attack's ghost filter maps mmInstance pointers.
    void BuildBoundTable()
    {
        for (i32 i = 0; i < kMaxRacers; ++i)
            H.racerBound[i] = nullptr;

        for (i32 i = 0; i < H.numRacers; ++i)
        {
            if (mmCar* car = RacerCar(i))
                H.racerBound[i] = &car->Sim.Bound;
        }
    }

    // Which racer owns this bound? -1 for anything that is not a racer car (traffic, props, the city).
    i32 RacerForBound(asBound* bound)
    {
        if (!bound)
            return -1;

        for (i32 i = 0; i < H.numRacers; ++i)
        {
            if (H.racerBound[i] == bound)
                return i;
        }

        return -1;
    }

    // Strip the buff from EVERY racer.
    void ClearAllKnockback(const char* why)
    {
        for (i32 i = 0; i < kMaxRacers; ++i)
            ClearKnockback(i, why);
    }

    // Uninstall the physics hook. MUST happen on every path out of a live match: the hook is a raw function
    // pointer read by mmphysics on every contact in the game, and leaving it installed after the mode's state
    // has been torn down would have it reading a dead racer table.
    void RemoveKnockbackHook()
    {
        if (PhysKnockbackScale == &BattleRoyale::KnockbackScaleHook)
        {
            PhysKnockbackScale = nullptr;
            BRDebugf("[BR-PWR] knockback physics hook removed");
        }

        for (i32 i = 0; i < kMaxRacers; ++i)
            H.racerBound[i] = nullptr;
    }

    void UpdateKnockback(f32 dt)
    {
        for (i32 i = 0; i < H.numRacers; ++i)
        {
            if (H.knockback[i] <= 0.0f)
                continue;

            H.knockback[i] -= dt;
            if (H.knockback[i] <= 0.0f)
                ClearKnockback(i, "timer expired");
        }
    }

    void UpdatePickups(f32 dt)
    {
        for (i32 p = 0; p < H.numPickupSlots; ++p)
        {
            Pickup& pu = H.pickups[p];

            if (!pu.active)
            {
                pu.respawn -= dt;
                if (pu.respawn <= 0.0f)
                    SpawnPickup(p, "respawn timer elapsed");
                continue;
            }

            // The wall may have closed past it. Move it rather than deleting it, so the map always carries the
            // full set and they stay reachable.
            if (!InsideZone(pu.pos, H.curHalf * (1.0f - kPickupInset)))
            {
                BRDebugf("[BR-PWR] repair #%d fell outside the shrinking zone - relocating", p);
                SpawnPickup(p, "zone closed past it");
                continue;
            }

            for (i32 i = 0; i < H.numRacers; ++i)
            {
                if (!H.racers[i].alive)
                    continue;

                mmCar* car = RacerCar(i);
                if (!car)
                    continue;

                const Vector3& cp = car->Sim.ICS.Matrix.m3;
                const f32 dx = cp.x - pu.pos.x;
                const f32 dz = cp.z - pu.pos.z;

                if ((dx * dx + dz * dz) > (kPickupRadius * kPickupRadius))
                    continue;

                if (!CanUsePickup(i, pu.type))
                    continue; // no use to this racer right now; leave it for someone else

                const char* effect = ApplyPickup(i, pu.type);

                const f32 respawn = kPickupDefs[pu.type].respawn;
                pu.active = false;
                pu.respawn = respawn;

                BRDebugf("[BR-PWR] %s #%d collected by %s (%s); back in %.0fs",
                    (pu.type == PU_KNOCKBACK) ? "knockback" : "repair", p, RacerName(i), effect, respawn);

                if (i == 0)
                {
                    if (pu.type == PU_KNOCKBACK)
                    {
                        char msg[96];
                        arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "KNOCKBACK for %.0fs - go ram someone!",
                            kKnockbackTime);
                        Announce(msg, 3.0f);
                    }
                    else
                    {
                        Announce("REPAIRED - damage cleared!", 2.5f);
                    }
                    PlaySnd(START_SND_SET);
                }
                break; // consumed
            }
        }
    }

    // Hand the live pickups to the renderer.
    void PublishPickups()
    {
        Vector3 live[kMaxPickupSlots];
        u32 colors[kMaxPickupSlots];
        i32 icons[kMaxPickupSlots];
        i32 n = 0;

        for (i32 p = 0; p < H.numPickupSlots; ++p)
        {
            if (!H.pickups[p].active)
                continue;

            const PickupDef& def = kPickupDefs[H.pickups[p].type];
            live[n] = H.pickups[p].pos;
            colors[n] = def.argb;
            icons[n] = def.icon;
            ++n;
        }

        BrWall::SetPickups(live, colors, icons, n, H.clock);
    }

    // Build the slot table for a fresh match: `count` slots of each type, back to back.
    void BuildPickupSlots()
    {
        H.numPickupSlots = 0;

        for (i32 t = 0; t < PU_TYPE_COUNT; ++t)
        {
            for (i32 k = 0; k < kPickupDefs[t].count && H.numPickupSlots < kMaxPickupSlots; ++k)
            {
                Pickup& pu = H.pickups[H.numPickupSlots];
                pu = Pickup {};
                pu.type = t;
                ++H.numPickupSlots;
            }
        }

        BRDebugf("[BR-PWR] %d pickup slots: %d repair, %d knockback", H.numPickupSlots,
            kPickupDefs[PU_REPAIR].count, kPickupDefs[PU_KNOCKBACK].count);
    }

    // ----- the board -------------------------------------------------------------------------------------

    void RefreshBoard()
    {
        if (!H.player)
            return;

        char line[96];
        char clock[16];

        const f32 phaseLen = H.matchLen / static_cast<f32>(kPhases);
        f32 untilNext;
        if (H.clock < H.matchLen)
        {
            const f32 localT = H.clock - std::floor(H.clock / phaseLen) * phaseLen;
            untilNext = H.curClosing ? (phaseLen - localT) : (phaseLen * kHoldFraction - localT);
        }
        else
        {
            untilNext = 0.0f;
        }
        FormatClock(clock, sizeof(clock), untilNext);

        arts_snprintf(line, sizeof(line), ARTS_TRUNCATE, "BATTLE ROYALE       ALIVE %d/%d", H.numAlive,
            H.numRacers);
        H.player->Hud.SetTaBoardLine(0, line);

        if (H.clock >= H.matchLen)
            arts_snprintf(line, sizeof(line), ARTS_TRUNCATE, "ZONE  SUDDEN DEATH   %.0fm", H.curHalf);
        else if (H.curClosing)
            arts_snprintf(line, sizeof(line), ARTS_TRUNCATE, "ZONE  CLOSING %s     %.0fm", clock, H.curHalf);
        else
            arts_snprintf(line, sizeof(line), ARTS_TRUNCATE, "ZONE  closes in %s   %.0fm", clock, H.curHalf);
        H.player->Hud.SetTaBoardLine(1, line);

        // Row 2 is the player's own status - the single most important line on the board.
        if (!H.racers[0].alive)
        {
            const char* who = (H.spectateIdx > 0) ? RacerName(H.spectateIdx) : "the survivors";
            arts_snprintf(line, sizeof(line), ARTS_TRUNCATE, "ELIMINATED (%d%s)  watching %s", H.racers[0].place,
                (H.racers[0].place == 1) ? "st" : ((H.racers[0].place == 2) ? "nd" : ((H.racers[0].place == 3) ? "rd" : "th")),
                who);
        }
        else if (H.racers[0].oobTimer > 0.0f)
        {
            arts_snprintf(line, sizeof(line), ARTS_TRUNCATE, ">> OUTSIDE THE ZONE - %.1fs <<",
                H.oobLimit - H.racers[0].oobTimer);
        }
        else
        {
            arts_snprintf(line, sizeof(line), ARTS_TRUNCATE, "You are IN the zone");
        }
        H.player->Hud.SetTaBoardLine(2, line);

        // Then the surviving rivals, in racer order, each flagged with its own out-of-bounds countdown. Racer
        // order (not "closest to death" order) on purpose: a board whose rows jump around is unreadable at a
        // glance while driving, and the OUT marker already says who is in trouble.
        i32 row = 3;
        for (i32 i = 0; i < H.numRacers && row < kBoardRows; ++i)
        {
            if (!H.racers[i].alive || i == 0)
                continue;

            if (H.racers[i].oobTimer > 0.0f)
                arts_snprintf(line, sizeof(line), ARTS_TRUNCATE, " %-14s  OUT %.1fs", H.racers[i].name,
                    H.oobLimit - H.racers[i].oobTimer);
            else
                arts_snprintf(line, sizeof(line), ARTS_TRUNCATE, " %-14s  in", H.racers[i].name);

            H.player->Hud.SetTaBoardLine(row++, line);
        }

        for (; row < kBoardRows; ++row)
            H.player->Hud.SetTaBoardLine(row, const_cast<char*>(""));

        H.player->Hud.ShowTaBoard(1);
    }

    void LogBoard(const char* why)
    {
        BRDebugf("[BR-BOARD] --- %s (t=%.1fs, zone half %.0fm at (%.0f,%.0f), %d alive) ---", why, H.clock,
            H.curHalf, H.curCenter.x, H.curCenter.z, H.numAlive);
        for (i32 i = 0; i < H.numRacers; ++i)
        {
            const Racer& r = H.racers[i];
            if (!r.present)
                continue;
            const Vector3 p = RacerPos(i);
            BRDebugf("[BR-BOARD]  %-14s %-5s pos=(%.0f,%.0f) out=%.0fm oob=%.1fs%s", r.name,
                r.alive ? "ALIVE" : "DEAD", p.x, p.z, DistOutside(p), r.oobTimer,
                (i == 0) ? "   (you)" : "");
        }
    }

    // ----- spectating ------------------------------------------------------------------------------------

    void SpectateStep(i32 dir)
    {
        if (H.numAlive <= 0)
            return;

        if (dir == 0)
            dir = 1;

        const i32 start = (H.spectateIdx >= 0) ? H.spectateIdx : 0;

        for (i32 n = 1; n <= H.numRacers; ++n)
        {
            i32 i = (start + dir * n) % H.numRacers;
            if (i < 0)
                i += H.numRacers;

            if (i == 0 || !H.racers[i].alive)
                continue;

            mmCar* car = RacerCar(i);
            if (!car)
                continue;

            H.spectateIdx = i;
            if (H.player)
            {
                H.player->SetCamInterest(&car->Sim.ICS);
                char msg[64];
                arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "Spectating: %s   (Left/Right to switch)",
                    RacerName(i));
                H.player->Hud.SetMessage(LOC_TEXT(msg), 4.0f, 0);
            }
            BRDebugf("[BR-SPEC] now watching racer %d (%s)", i, RacerName(i));
            return;
        }

        BRDebugf("[BR-SPEC] no live racer to watch");
    }

    void UpdateSpectateKeys()
    {
        if (H.phase != BR_RUNNING || H.racers[0].alive)
            return;

        eqEventHandler* q = eqEventHandler::SuperQ;
        if (!q)
            return;

        const bool left = q->GetKeyState(EQ_KEY_LEFT) != 0;
        const bool right = q->GetKeyState(EQ_KEY_RIGHT) != 0;

        if (left && !H.prevLeftDown)
            SpectateStep(-1);
        else if (right && !H.prevRightDown)
            SpectateStep(1);

        H.prevLeftDown = left;
        H.prevRightDown = right;
    }

    // ----- elimination -----------------------------------------------------------------------------------

    void EnterSpectate()
    {
        if (!H.player)
            return;

        H.player->ForceStop = 1;
        H.player->Car.Sim.EnableDamage = 0;
        H.player->Car.Sim.Engine.Throttle = 0.0f;
        H.player->Car.Sim.Brakes = 1.0f;
        H.player->Hud.StopTimers();
        H.player->Hud.Arrow.SetInterest(nullptr); // the zone no longer concerns you

        H.spectateIdx = -1;
        SpectateStep(1);
    }

    void EndMatch();

    void Eliminate(i32 racer, const char* why)
    {
        Racer& r = H.racers[racer];
        if (!r.alive)
            return;

        r.alive = false;
        r.diedAt = H.clock;
        r.place = H.nextPlace--;
        --H.numAlive;

        // A dead racer must not leave a buffed car behind - put its collision elasticity back before it is
        // parked, or the wreck stays a bumper-car for anyone who hits it.
        ClearKnockback(racer, "eliminated");

        BRDebugf("[BR-ELIM] %-14s ELIMINATED at t=%.1fs (%s) -> place %d, %d left", r.name, H.clock, why,
            r.place, H.numAlive);

        char msg[96];

        if (racer == 0)
        {
            arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "*** DAMAGED OUT - you finish %d of %d ***", r.place,
                H.numRacers);
            Announce(msg, 5.0f);
            PlaySnd(START_SND_GAMEOVER);
            EnterSpectate();

            // Clear the wreck AFTER the elimination has been recorded. The damage has already done its job -
            // it killed you - and leaving the car sitting at max damage would make mmSingleCircuit's own
            // case-3 branch fire its "damage penalty" and shove the game into GameState 7 underneath us. The
            // car is parked and you are watching somebody else by now, so nobody sees it un-crumple.
            if (mmCar* pc = RacerCar(0))
                pc->ClearDamage();
        }
        else
        {
            if (aiVehicleOpponent* o = Opp(racer))
            {
                o->IsStopped = 1;
                o->Car.Sim.Engine.Throttle = 0.0f;
                o->Car.Sim.Brakes = 1.0f;
            }

            arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "%s is out - %d left", r.name, H.numAlive);
            Announce(msg, 2.5f);
            PlaySnd(START_SND_OPP_FINISHED);

            // The player was watching this one. Move on rather than staring at a parked wreck.
            if (!H.racers[0].alive && H.spectateIdx == racer)
                SpectateStep(1);
        }

        LogBoard("after elimination");

        if (H.numAlive <= 1)
            EndMatch();
    }

    // NaN SENTINEL.
    //
    // A car whose position has gone non-finite is not just a dead racer - it is a crash waiting to happen. The
    // camera follows that position, the camera drives the portal/cell traversal, and the traversal then walks
    // a garbage instance chain and dies inside mmFacadeInstance::Draw. It also silently defeats every zone
    // test, because any comparison against NaN is false: such a car reads as "outside the zone" and gets
    // quietly eliminated by the out-of-bounds timer while the real fault goes unreported.
    //
    // So: detect it, say so loudly, and put the car back on a real road point. Car.Reset() rebuilds the matrix
    // from ResetPosition and zeroes the rigid body, which clears the bad state.
    void GuardAgainstNaN()
    {
        // How much of the pre-divergence speed to hand back. Not all of it: the frame before a divergence is
        // usually the frame of a violent impact, so the sampled speed can already be inflated.
        constexpr f32 kRecoverSpeedKeep = 0.75f;
        constexpr f32 kRecoverSpeedCap = 45.0f; // m/s, roughly 100 mph - never restore more than this

        for (i32 i = 0; i < H.numRacers; ++i)
        {
            if (!H.racers[i].alive)
                continue;

            mmCar* car = RacerCar(i);
            if (!car)
                continue;

            const Vector3& p = car->Sim.ICS.Matrix.m3;

            if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z))
            {
                // Still healthy: remember where and how fast, so a divergence next frame can be undone here
                // rather than somewhere else entirely.
                const Vector3& v = car->Sim.ICS.LinearVelocity;
                const Vector3& fwd = car->Sim.ICS.Matrix.m2; // the car's forward axis

                if (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(fwd.x)
                    && std::isfinite(fwd.z))
                {
                    s_lastGood[i].pos = p;
                    s_lastGood[i].heading = std::atan2(fwd.x, fwd.z);
                    s_lastGoodSpeed[i] = v.Mag();
                    s_haveLastGood[i] = true;
                }
                continue;
            }

            // RECOVER IN PLACE. The old behaviour - drop the car on a random road point inside the zone - was
            // correct but brutal: you were driving along, and were suddenly somewhere else and stationary.
            // The last finite sample is at most one frame old, so putting the car back there is invisible by
            // comparison, and the saved speed is handed back so the recovery does not cost all your momentum.
            const bool in_place = s_haveLastGood[i];

            BRDebugf("[BR-WARN] %s has a NON-FINITE position - the physics diverged. Restoring %s.",
                RacerName(i), in_place ? "the last good position (in place)" : "onto a road point");

            // car->Reset() inside PlaceRacer clears damage as a side effect. That would hand out a free repair
            // for a fault that is not the player's doing, so put the damage back afterwards.
            const f32 damage = car->Sim.CurrentDamage;
            const bool damage_ok = std::isfinite(damage) && damage >= 0.0f;

            bool placed = false;

            if (in_place)
            {
                placed = PlaceRacer(i, s_lastGood[i], "recovered in place from a non-finite position");
            }
            else
            {
                // No sample yet (divergence on the very first frame). Any road point inside the zone will do -
                // the aim is a valid position, not a fair one.
                for (i32 attempt = 0; attempt < 64 && !placed && s_numRoadPts > 0; ++attempt)
                {
                    const i32 idx = static_cast<i32>(RandU32() % static_cast<u32>(s_numRoadPts));

                    if (!InsideZone(s_roadPts[idx].pos, H.curHalf * 0.25f))
                        continue;

                    placed = PlaceRacer(i, s_roadPts[idx], "recovered from a non-finite position");
                }
            }

            if (!placed)
            {
                BRDebugf("[BR-WARN] %s could not be recovered onto a road point - eliminating to keep it out "
                         "of the renderer",
                    RacerName(i));
                Eliminate(i, "physics diverged");
                continue;
            }

            if (damage_ok)
                car->Sim.CurrentDamage = damage;

            // Give the momentum back, pointing the way the car was facing. Both LinearMomentum and
            // LinearVelocity are set: the solver derives one from the other depending on where in the step it
            // is, and a mismatched pair would be undone on the next Update.
            const Vector3& check = car->Sim.ICS.Matrix.m3;
            if (in_place && std::isfinite(check.x) && std::isfinite(check.y) && std::isfinite(check.z))
            {
                f32 speed = s_lastGoodSpeed[i] * kRecoverSpeedKeep;
                if (!std::isfinite(speed) || speed < 0.0f)
                    speed = 0.0f;
                if (speed > kRecoverSpeedCap)
                    speed = kRecoverSpeedCap;

                const Vector3 vel(std::sin(s_lastGood[i].heading) * speed, 0.0f,
                    std::cos(s_lastGood[i].heading) * speed);

                car->Sim.ICS.LinearVelocity = vel;
                car->Sim.ICS.LinearMomentum = vel * car->Sim.ICS.Mass;
                car->Sim.ICS.AngularVelocity = Vector3(0.0f, 0.0f, 0.0f);
                car->Sim.ICS.AngularMomentum = Vector3(0.0f, 0.0f, 0.0f);

                BRDebugf("[BR-SPAWN] %s recovered with %.1f m/s of its %.1f m/s restored", RacerName(i), speed,
                    s_lastGoodSpeed[i]);
            }

            // The sample that led here is suspect - drop it so the next divergence re-seeds cleanly.
            s_haveLastGood[i] = false;
        }
    }

    // Per-frame out-of-bounds bookkeeping for one racer: the countdown, the damage ramp and the elimination.
    void UpdateOutOfBounds(i32 racer, f32 dt)
    {
        Racer& r = H.racers[racer];
        if (!r.alive)
            return;

        mmCar* car = RacerCar(racer);
        if (!car)
            return;

        const Vector3 pos = car->Sim.ICS.Matrix.m3;
        const bool outside = !InsideZone(pos);

        if (!outside)
        {
            if (r.wasOutside)
            {
                BRDebugf("[BR-OOB] %-14s back INSIDE after %.1fs", r.name, r.oobTimer);
                if (racer == 0)
                {
                    Announce("Back inside the zone.", 2.0f);
                    PlaySnd(START_SND_SET);
                }
            }
            r.oobTimer = 0.0f;
            r.wasOutside = false;
            return;
        }

        if (!r.wasOutside)
        {
            r.wasOutside = true;
            BRDebugf("[BR-OOB] %-14s LEFT the zone (%.0fm outside) - %.0fs to live", r.name, DistOutside(pos),
                H.oobLimit);
            if (racer == 0)
            {
                char msg[96];
                arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "OUTSIDE THE ZONE - get back in! (%.0fs)",
                    H.oobLimit);
                Announce(msg, 3.0f);
                PlaySnd(START_SND_READY);
            }
        }

        const f32 before = r.oobTimer;
        r.oobTimer += dt;

        // "Damage out", literally: the car visibly wrecks over the countdown so the elimination is something
        // you can see and hear coming. Capped below MaxDamageScaled on purpose - see kOobDamageCap.
        const f32 maxDmg = car->Sim.MaxDamageScaled;
        if (maxDmg > 0.0f && H.oobLimit > 0.0f)
        {
            const f32 want = maxDmg * kOobDamageCap * (r.oobTimer / H.oobLimit);
            if (want > car->Sim.CurrentDamage)
                car->Sim.CurrentDamage = want;
        }

        // Whole-second ticks, for the player only, so the log and the HUD both show the countdown.
        if (racer == 0)
        {
            const i32 wasLeft = static_cast<i32>(H.oobLimit - before + 0.999f);
            const i32 nowLeft = static_cast<i32>(H.oobLimit - r.oobTimer + 0.999f);
            if (nowLeft != wasLeft && nowLeft > 0)
            {
                BRDebugf("[BR-OOB] you: %d...", nowLeft);
                PlaySnd(START_SND_READY);
            }
        }

        if (r.oobTimer >= H.oobLimit)
            Eliminate(racer, "ran the out-of-bounds timer out");
    }

    // ----- match end -------------------------------------------------------------------------------------

    void ShowPodium()
    {
        if (!H.host || !H.host->Popup.get() || !H.host->Popup->Results.get())
        {
            BRDebugf("[BR-WARN] no results popup - cannot show the placement table");
            H.phase = BR_OVER;
            return;
        }

        PUResults* results = H.host->Popup->Results.get();
        results->ClearNames();

        // Walk places 1..N and emit whoever holds each. The "value" column is survival time in seconds - for
        // the winner that is the whole match.
        for (i32 place = 1; place <= H.numRacers; ++place)
        {
            for (i32 i = 0; i < H.numRacers; ++i)
            {
                if (!H.racers[i].present || H.racers[i].place != place)
                    continue;
                const f32 survived = H.racers[i].alive ? H.clock : H.racers[i].diedAt;
                results->AddName(place, const_cast<char*>(H.racers[i].name), survived);
                break;
            }
        }

        BRDebugf("[BR-ELIM] placement table handed to the results popup (%d racers)", H.numRacers);

        H.host->ShowResults = 1;
        H.host->GameState = 4;    // the circuit's "show results" state
        H.host->GameStateWait = 0.1f; // its case-4 branch fires after decrementing; a small positive value
                                      // gives the popup a comfortable window to come up next frame
        H.phase = BR_OVER;
    }

    void EndMatch()
    {
        if (H.phase != BR_RUNNING)
            return;

        // Whoever is still alive takes 1st. (numAlive can be 0 if the last two damaged out on the same frame,
        // in which case nobody wins and the table just reads from the elimination order.)
        H.winner = -1;
        for (i32 i = 0; i < H.numRacers; ++i)
        {
            if (H.racers[i].alive)
            {
                H.winner = i;
                H.racers[i].place = 1;
                break;
            }
        }

        BRDebugf("[BR-ELIM] ================ MATCH OVER at t=%.1fs ================", H.clock);
        LogBoard("FINAL");

        char msg[96];
        if (H.winner == 0)
            arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "*** LAST CAR STANDING - YOU WIN! ***");
        else if (H.winner > 0)
            arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "%s is the last car standing.", RacerName(H.winner));
        else
            arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "Everybody damaged out. Nobody wins.");

        Announce(msg, kPodiumHold);
        PlaySnd((H.winner == 0) ? START_SND_FINISH_FIRST : START_SND_GAMEOVER);

        // Freeze the field and put the camera on the post-race rig, exactly like a normal circuit finish.
        if (H.player)
        {
            H.player->Hud.StopTimers();
            H.player->Hud.Arrow.SetInterest(nullptr);
            H.player->ForceStop = 1;
            H.player->Car.Sim.EnableDamage = 0;
            if (H.racers[0].alive)
                H.player->SetPostRaceCam();
        }
        for (i32 i = 1; i < H.numRacers; ++i)
        {
            if (aiVehicleOpponent* o = Opp(i))
            {
                o->IsStopped = 1;
                o->Car.Sim.Engine.Throttle = 0.0f;
                o->Car.Sim.Brakes = 1.0f;
            }
        }

        BrWall::SetZone(false, H.curCenter, 0.0f, 0.0f, RacerPos(0), kWallSafeArgb, 1.0f);
        BrWall::SetPickups(nullptr, nullptr, nullptr, 0, 0.0f);
        ClearAllKnockback("match over");
        RemoveKnockbackHook();

        H.endTimer = kPodiumHold;
        H.phase = BR_ENDING;
    }

    // ----- roster / arming -------------------------------------------------------------------------------

    // The circuit's own waypoint gates are irrelevant here and must never fire: a cleared gate would advance
    // the lap counter and eventually end the event under us. Turning the whole route off is cheaper and safer
    // than intercepting each hit (mod_copsrobbers does the same).
    void DisableWaypoints()
    {
        mmWaypoints* wp = H.waypoints;
        if (!wp)
            return;

        wp->Disabled = 1;
        wp->Finished = 0;

        if (wp->Waypoints)
        {
            for (i32 i = 0; i < wp->PositionCount; ++i)
                if (wp->Waypoints[i])
                    wp->Waypoints[i]->Deactivate();
        }

        BRDebugf("[BR] circuit waypoints disabled (%d gates) - no lap can be registered", wp->PositionCount);
    }

    // Hide the circuit race furniture: RACE POSITION, LAP COUNT and LAP TIMES, plus the opponent blips on the
    // minimap. None of them mean anything in this mode - there are no laps, the route is deactivated,
    // "position" is a gate ordering that never advances, and a live readout of where every rival is would
    // hand away the one thing a battle royale is supposed to make you hunt for.
    //
    // SAFETY, because getting this wrong would vandalise every vanilla mode: nothing here edits shared code or
    // a global, and no engine file is touched at all. Every one of these is per-instance state on the mmHUD /
    // mmHudMap belonging to the game object Battle Royale is currently running in:
    //   - mmCircuitHUD is constructed by mmHUD::Init ONLY for mmGameMode::Circuit, and this deactivates that
    //     one instance.
    //   - ShowTimer is an mmHUD field, not a setting.
    //   - RegisterOpponents is the same public call mmGame::Init uses to hand the minimap its icon array;
    //     handing it an empty one makes mmHudMap::DrawOpponents' loop body unreachable.
    //   - the same is true of mmIcons for the world-space icons - it is a member of the mmGame instance.
    // Quitting to the menu destroys that mmHUD/mmHudMap/mmGame, so a subsequent Circuit/Checkpoint/Blitz/
    // Cruise race builds fresh, fully-populated ones and is untouched. The shared mmGame::OppIcons ARRAY is
    // never modified here - only the per-instance pointers/counts that reference it.
    void HideRaceFurniture()
    {
        if (!H.player)
            return;

        mmHUD& hud = H.player->Hud;

        // The big lap/countdown clock.
        hud.ShowTimer = 0;
        hud.TimerCountDown = 0;

        // Standings + lap rows + lap times all live on this one node.
        if (hud.CircuitHud)
            hud.CircuitHud->DeactivateNode();

        // Restyle the board: the stock font at its original size, moved right, with a black outline on every
        // glyph so it stays readable against a bright sky or a pale building. Time Attack shares this board
        // and never calls this, so its look is untouched.
        hud.StyleTaBoard(kBoardX, kBoardY, kBoardW, kBoardH, kBoardRows, kBoardPitch, MM_TEXT_OUTLINE, false);

        // Minimap: the player's own arrow only. NumOpps drops to 0, so no opponent blip is ever drawn.
        H.player->HudMap.RegisterOpponents(nullptr, 0);

        // The 3D world icons floating above rival cars - the place NUMBERS, the arrow MARKERS and the NAME
        // bitmaps. All three are mmIcons, and mmIcons::Update only declares itself to the cull manager when
        // IconCount is non-zero, so zeroing it removes all of them at once and costs nothing per frame.
        // Passing a null font also drops IconMode to 0, which is what suppresses the name bitmaps.
        if (H.host)
            H.host->Icons.RegisterOpponents(nullptr, 0, nullptr);

        BRDebugf("[BR] race furniture hidden (position / laps / lap times / minimap blips / world name+number "
                 "icons); circuitHud=%s",
            hud.CircuitHud ? "deactivated" : "absent");
    }

    void BuildRoster()
    {
        i32 nopp = AIMAP.NumOpponents;
        if (nopp < 0)
            nopp = 0;
        if (nopp > kMaxRacers - 1)
            nopp = kMaxRacers - 1;

        H.numRacers = 1 + nopp;
        H.numAlive = H.numRacers;
        H.nextPlace = H.numRacers;

        for (i32 i = 0; i < H.numRacers; ++i)
        {
            Racer& r = H.racers[i];
            r = Racer {};
            r.present = true;
            r.alive = true;

            if (i == 0)
            {
                const char* who = (MMCURRPLAYER.Loaded && MMCURRPLAYER.PlayerName[0]) ? MMCURRPLAYER.PlayerName
                                                                                      : LocPlayerName;
                arts_snprintf(r.name, sizeof(r.name), ARTS_TRUNCATE, "%s", (who && who[0]) ? who : "Player");
            }
            else
            {
                const char* who = GetRacerName(i - 1);
                arts_snprintf(r.name, sizeof(r.name), ARTS_TRUNCATE, "%s", (who && who[0]) ? who : "Opponent");
            }

            s_lastDest[i] = -1;

            // Never carry a divergence sample across matches - the old one points into the previous arena.
            s_haveLastGood[i] = false;
            s_lastGoodSpeed[i] = 0.0f;
        }

        BRDebugf("[BR] roster built: %d racers (you + %d AI)", H.numRacers, nopp);
    }
} // namespace

// ===== MOD: public interface =================================================================================

bool BattleRoyale::WantCustom()
{
    return SpCustom::Selected() == SpCustom::BattleRoyale;
}

bool BattleRoyale::Active()
{
    return WantCustom() || static_cast<bool>(PARAM_battleroyale);
}

f32 BattleRoyale::KnockbackScaleHook(asBound* striker, asBound* struck)
{
    // Called for EVERY contact the physics resolves, so the early-out has to be the common case.
    if (H.phase != BR_RUNNING)
        return 1.0f;

    const i32 hitter = RacerForBound(striker);
    if (hitter < 0 || H.knockback[hitter] <= 0.0f)
        return 1.0f; // not a racer, or not buffed

    // Only amplify racer-vs-racer. Buffing hits against traffic, props and the city would just fling the
    // scenery around and, worse, feed huge impulses back through the contact chain.
    if (RacerForBound(struck) < 0)
        return 1.0f;

    return kKnockbackScale;
}

bool BattleRoyale::GetZone(Vector3& center, f32& halfX, f32& halfZ, u32& argb)
{
    // Only while a match is actually live. Outside that there is no zone to draw, and the minimap must fall
    // back to drawing nothing rather than to a stale box from the previous match.
    if (H.phase != BR_RUNNING || H.curHalf <= 0.0f)
        return false;

    center = H.curCenter;
    halfX = H.curHalf;
    halfZ = H.curHalf;
    argb = H.wallArgb;
    return true;
}

bool BattleRoyale::OnHitWater()
{
    // WATER = DEATH. Vanilla Circuit answers a dunk by teleporting you to your last cleared CHECKPOINT; this
    // mode has no checkpoints, and an earlier revision of this function fished you out onto the nearest
    // in-zone road instead. Both are wrong now: going in the water ends your match, exactly as if the car had
    // reached max damage.
    //
    // This handler is a BACKSTOP, not the rule. mmGame only reaches it after HitWaterTimer has run for five
    // seconds; the sweep in PreUpdateGame eliminates on contact and clears that timer every frame, so in
    // practice this should never be entered mid-match. It earns its keep in the second branch below: once the
    // player is already dead the vanilla path would drive mmGameSingle into GameState 4 and end the event out
    // from under the spectator camera, so it has to be swallowed rather than forwarded.
    if (H.phase != BR_RUNNING && H.phase != BR_ENDING)
        return false; // pre-race, post-race, or the mode was never armed - let vanilla have it

    HitWaterTimer = 0.0f;

    if (!H.racers[0].alive)
    {
        BRDebugf("[BR-OOB] drown handler reached while already eliminated - swallowed (spectating continues)");
        return true;
    }

    BRDebugf("[BR-ELIM] you hit the water at t=%.1fs - eliminated (drown handler backstop)", H.clock);
    Eliminate(0, "went into the water");
    return true;
}

void BattleRoyale::Begin(mmPlayer* player, mmWaypoints* waypoints, mmGame* host)
{
    if (!Active())
        return;

    H = BrState {};
    H.player = player;
    H.waypoints = waypoints;
    H.host = host;
    H.phase = BR_PENDING;

    H.matchLen = PARAM_br_match.get_or<f32>(kDefaultMatch);
    if (H.matchLen < 30.0f)
        H.matchLen = 30.0f;

    H.startHalf = PARAM_br_size.get_or<f32>(kDefaultStartHalf);
    if (H.startHalf < 60.0f)
        H.startHalf = 60.0f;

    H.finalHalf = PARAM_br_final.get_or<f32>(kDefaultFinalHalf);
    if (H.finalHalf < 15.0f)
        H.finalHalf = 15.0f;
    if (H.finalHalf > H.startHalf * 0.5f)
        H.finalHalf = H.startHalf * 0.5f;

    H.oobLimit = PARAM_br_oob.get_or<f32>(kOobLimit);
    if (H.oobLimit < 1.0f)
        H.oobLimit = 1.0f;

    for (i32 i = 0; i < kMaxRacers; ++i)
        s_lastDest[i] = -1;

    BrWall::Acquire();

    // Hide the lap/position panel from the very first frame, so it never flashes up during the 3-2-1 before
    // the drop gets a chance to hide it. mmHUD::Init has already run by this point (InitHUD is called inside
    // mmGame::Init, and this runs at the end of mmSingleCircuit::Init), so CircuitHud exists.
    HideRaceFurniture();

    BRDebugf("[BR] ================ BATTLE ROYALE ARMED ================");
    BRDebugf("[BR]   arena     : %.0fm half-extent opening -> %.0fm final (+ sudden death to %.0fm)",
        H.startHalf, H.finalHalf, kSuddenDeathHalf);
    BRDebugf("[BR]   schedule  : %.0fs over %d phases (%.0f%% of each spent stable)", H.matchLen, kPhases,
        kHoldFraction * 100.0f);
    BRDebugf("[BR]   OOB rule  : %.1fs outside = eliminated", H.oobLimit);
    BRDebugf("[BR]   field     : %d AI opponent(s)", AIMAP.NumOpponents);

    // Damage IS the health bar in this mode, so a player who has switched damage off in the options has
    // removed one of the two ways to die. That is their setting to make and this does not override it, but it
    // changes the mode enough to be worth a line in the log.
    if (MMSTATE.DisableDamage)
        BRDebugf("[BR-WARN]   DAMAGE IS DISABLED in the options - cars cannot be wrecked, so the ONLY way out "
                 "is the zone timer");
    BRDebugf("[BR]   activated : %s", WantCustom() ? "race menu (Battle royale)" : "-battleroyale flag");
}

void BattleRoyale::PreUpdateGame()
{
    if (!Active() || H.phase == BR_OFF || H.phase == BR_OVER)
        return;

    // Belt and braces on top of DisableWaypoints(): consume any finish latch before mmSingleCircuit::UpdateGame
    // can read it and end the event.
    if (H.waypoints && H.waypoints->Finished)
    {
        BRDebugf("[BR-WARN] mmWaypoints::Finished was set - consumed (the circuit must not end this match)");
        H.waypoints->Finished = 0;
    }

    for (i32 i = 1; i < H.numRacers; ++i)
    {
        if (aiVehicleOpponent* o = Opp(i); o && o->IsFinished)
            o->IsFinished = 0;
    }

    // WRECKED = DEAD. This runs in PreUpdateGame, i.e. BEFORE mmSingleCircuit::UpdateGame, and that ordering
    // is the whole point: vanilla Circuit's case-3 reacts to Player->IsMaxDamaged() by announcing a "damage
    // penalty" and jumping to GameState 7. In a battle royale a wreck is not a penalty, it is the end of your
    // match - so the elimination has to be booked first, and Eliminate() then clears the player's damage so
    // the branch below never sees a wrecked car.
    if (H.phase == BR_RUNNING)
    {
        // WATER = DEATH, and it is consumed HERE rather than in HitWaterHandler. Vanilla only calls that
        // handler once HitWaterTimer has run for five seconds, which is nowhere near "in the water at all" -
        // by then you have already sunk and bobbed about. Clearing the timer every frame while a match is live
        // also guarantees the vanilla drown path can never fire underneath the mode (it would respawn the
        // player, or shove mmGameSingle into GameState 4 and take the spectator camera with it).
        HitWaterTimer = 0.0f;

        for (i32 i = 0; i < H.numRacers && H.phase == BR_RUNNING; ++i)
        {
            if (!H.racers[i].alive)
                continue;

            mmCar* car = RacerCar(i);
            if (!car)
                continue;

            // mmCar::Impact activates the car's mmSplash node the moment it strikes a poly the city marks as
            // water (mmCullCity::IsPolyWater, the Friction == 666 sentinel), and it does so for EVERY car -
            // the player-only bit is HitWaterTimer above. So this one flag is the whole water rule, it covers
            // the bots as well, and it fires on contact. mmSplash::Activate has exactly one call site, that
            // water branch, so an active splash node cannot mean anything else.
            if (car->Sim.Splash.IsNodeActive())
            {
                BRDebugf("[BR-ELIM] %s HIT THE WATER - drowned (same as reaching max damage)", RacerName(i));
                Eliminate(i, "went into the water");
                continue;
            }

            const f32 max_damage = car->Sim.MaxDamageScaled;
            if (max_damage > 0.0f && car->Sim.CurrentDamage >= max_damage)
            {
                BRDebugf("[BR-ELIM] %s WRECKED (damage %.0f >= max %.0f)", RacerName(i), car->Sim.CurrentDamage,
                    max_damage);
                Eliminate(i, "wrecked");
            }
        }
    }
}

void BattleRoyale::PostUpdateGame()
{
    if (!Active() || H.phase == BR_OFF || H.phase == BR_OVER)
        return;

    const f32 dt = Sim()->GetUpdateDelta();

    if (H.phase == BR_PENDING)
    {
        // The circuit's own 3-2-1 owns GameState 0..2 and calls EnableRacers() when it reaches 3. That is the
        // drop: pick the arena, teleport the field into it, and start the zone clock there so the countdown
        // isn't billed against anybody's survival time.
        if (!H.host || H.host->GameState < 3)
            return;

        BuildRoster();
        SampleRoads();

        if (!ChooseArena())
        {
            // No usable road data (a city with no AI map, or -disableai). The mode cannot run. Stand down
            // BEFORE touching anything — the waypoint route is still armed at this point, so the underlying
            // circuit race simply plays out as a normal circuit race instead of becoming unfinishable.
            BRDebugf("[BR-WARN] no arena could be chosen - Battle Royale is standing down for this race "
                     "(the circuit race is left intact)");
            Announce("Battle Royale: this map has no usable road data.", 6.0f);
            H.phase = BR_OVER;
            return;
        }

        // Only now is the mode committed. Disabling the gates HERE (rather than in Begin) does two things:
        // the stand-down path above leaves the circuit untouched, and on a race RESTART this runs after the
        // parent reset cascade's mmWaypoints::Reset(), which re-activates every gate.
        DisableWaypoints();

        DropRacers();
        RouteBotsIntoZone(true);

        // Seed the powerups. Done after the arena is chosen (they must land inside it) and after the drop, so
        // they cannot be placed on top of a car.
        BuildPickupSlots();
        for (i32 p = 0; p < H.numPickupSlots; ++p)
            SpawnPickup(p, "match start");

        // The knockback hook needs the bound table, and both only make sense while a match is live.
        BuildBoundTable();
        PhysKnockbackScale = &BattleRoyale::KnockbackScaleHook;
        BRDebugf("[BR-PWR] knockback physics hook installed (x%.1f impulse to the struck car)", kKnockbackScale);

        H.clock = 0.0f;
        H.curPhase = -1;
        H.curClosing = false;
        H.phase = BR_RUNNING;

        UpdateZone();

        if (H.player)
        {
            // Re-assert after the countdown: a race RESTART cascades through mmCircuitHUD::Reset, which can
            // put the panel back. The drop runs on every match start, so this is the one place guaranteed to
            // execute after any reset.
            HideRaceFurniture();

            s_arrowTarget = H.curCenter;
            H.player->Hud.Arrow.SetInterest(&s_arrowTarget); // the arrow now points at the middle of the zone

            // mmHUD::Init calls Arrow.ActivateNode() for every mode EXCEPT Cruise, and this mode runs as
            // Circuit, so the arrow should already be live - deactivating the waypoints is what stops
            // mmWaypoints::SetArrow() overwriting the interest we just set. Both of those are assumptions
            // about someone else's code, so state the result rather than trusting it, and self-heal if the
            // node did come back inactive.
            if (!H.player->Hud.Arrow.IsNodeActive())
            {
                H.player->Hud.Arrow.ActivateNode();
                BRDebugf("[BR-WARN] the HUD arrow was INACTIVE at the drop - activated it");
            }

            BRDebugf("[BR] HUD arrow -> zone centre (%.0f,%.0f), node active=%d", s_arrowTarget.x,
                s_arrowTarget.z, static_cast<i32>(H.player->Hud.Arrow.IsNodeActive()));
        }

        char msg[128];
        char len[16];
        FormatClock(len, sizeof(len), H.matchLen);
        arts_snprintf(msg, sizeof(msg), ARTS_TRUNCATE, "BATTLE ROYALE - %d cars, one zone. Stay inside it!",
            H.numRacers);
        Announce(msg, 5.0f);
        BRDebugf("[BR] DROP - %d racers in the arena, zone schedule %s", H.numRacers, len);

        if (H.numRacers < 2)
            BRDebugf("[BR-WARN] only %d racer in the field - there is nobody to outlast. Raise OPPONENTS in the "
                     "race menu (this race is a solo zone-survival run).",
                H.numRacers);

        RefreshBoard();
        LogBoard("at the drop");
        return;
    }

    if (H.phase == BR_ENDING)
    {
        H.endTimer -= dt;
        if (H.endTimer <= 0.0f)
            ShowPodium();
        return;
    }

    // --- BR_RUNNING ---
    H.clock += dt;

    UpdateZone();

    // BEFORE any position is read for gameplay: catch a diverged car, or it reads as "outside the zone"
    // (every comparison against NaN is false) and gets eliminated for a fault nobody was told about.
    GuardAgainstNaN();

    // The phase guard is in the loop condition, not after it: an elimination inside UpdateOutOfBounds can end
    // the match, and the racers after it must not keep accruing out-of-bounds time into a finished game.
    for (i32 i = 0; i < H.numRacers && H.phase == BR_RUNNING; ++i)
        UpdateOutOfBounds(i, dt);

    if (H.phase != BR_RUNNING)
        return; // an elimination above ended the match

    H.aiRouteTimer -= dt;
    if (H.aiRouteTimer <= 0.0f)
    {
        RouteBotsIntoZone(false);
        H.aiRouteTimer = kAiRoutePeriod;
    }

    UpdatePickups(dt);
    UpdateKnockback(dt);
    PublishPickups();

    // Publish the wall for this frame and re-declare it to the cull manager. DeclareCullable has to happen
    // every frame (asCullManager::Reset clears the list each update), and it has to happen from the UPDATE
    // pass - which is where this runs.
    {
        const Vector3 viewer = RacerPos(H.racers[0].alive ? 0 : ((H.spectateIdx > 0) ? H.spectateIdx : 0));
        const u32 argb = (!H.racers[0].alive)          ? kWallSafeArgb
            : (H.racers[0].oobTimer > 0.0f)            ? kWallOobArgb
            : (H.curClosing ? kWallClosingArgb : kWallSafeArgb);

        // The pulse swings DOWN from full, never above it: BrWall clamps opacity at 1.0, so a pulse centred on
        // 1.0 would spend half its cycle clipped and only look like it was throbbing on the way down.
        const f32 intensity = H.curClosing
            ? (1.0f - kPulseDepth + kPulseDepth * std::sin(H.clock * kPulseHz * 6.2831853f))
            : 1.0f;

        // NOTE: only the zone is published here. Registering the wall with the cull manager happens later, in
        // Update() - see the ordering note there.
        BrWall::SetZone(true, H.curCenter, H.curHalf, H.curHalf, viewer, argb, intensity);

        // Publish the colour for the minimap box (mmHudMap::DrawWaypoints reads it back through GetZone), so
        // the box and the wall can never disagree about the zone's state.
        H.wallArgb = argb;
    }

    H.boardTimer -= dt;
    if (H.boardTimer <= 0.0f)
    {
        RefreshBoard();
        H.boardTimer = kBoardPeriod;
    }

    H.logBoardTimer -= dt;
    if (H.logBoardTimer <= 0.0f)
    {
        LogBoard("periodic");
        H.logBoardTimer = kLogBoardPeriod;
    }

    H.logWallTimer -= dt;
    if (H.logWallTimer <= 0.0f)
    {
        i32 submitted = 0;
        i32 clipped = 0;
        i32 capped = 0;
        i32 lines = 0;
        BrWall::GetLastStats(submitted, clipped, capped, lines);
        // submitted vs clipped rules out clipping and the whole upstream pipeline; quads vs lines then says
        // WHICH submission path is at fault, because the two take different ones (agiTexSorter vs a direct
        // RAST->LineList). If lines show on screen and quads do not, the tex-sorter path is the problem.
        BRDebugf("[BR-WALL] quads submitted=%d clipped=%d capped=%d | fence lines=%d (zone half %.0fm)",
            submitted, clipped, capped, lines, H.curHalf);
        H.logWallTimer = kLogWallPeriod;
    }
}

void BattleRoyale::Update()
{
    if (!Active() || H.phase == BR_OFF || H.phase == BR_OVER)
        return;

    // Input is polled here (not in UpdateGame) so a spectator switch is picked up the frame it is pressed.
    UpdateSpectateKeys();

    // ---- WHY THE WALL IS REGISTERED HERE AND NOT IN PostUpdateGame ------------------------------------------
    // asCullManager culls in DECLARATION ORDER, and mmCullCity::Cull() renders the entire city. Declaring the
    // wall from PostUpdateGame put it ahead of the city, so every frame the wall was submitted correctly and
    // then painted straight over - the log showed 150-250 quads submitted and 0 clipped while nothing at all
    // appeared on screen, and a fence drawn with the vanilla RAST->LineList path vanished identically. Two
    // unrelated submission paths failing the same way is what ruled out the primitives and pointed here.
    //
    // The ordering falls out of where each Update runs: mmCullCity is a CHILD of the game, so it declares
    // itself during asNode::Update() at the END of mmGame::Update, whereas UpdateGame (and therefore
    // PostUpdateGame) runs before that. This function is called by the body AFTER mmSingleCircuit::Update()
    // has returned - i.e. after that child pass - so declaring here lands the wall behind the city in the cull
    // list, which is where it has to be to draw on top of it.
    if (H.phase == BR_RUNNING && CullMgr())
        CullMgr()->DeclareCullable(BrWall::Cullable());
}

void BattleRoyale::OnReset()
{
    if (!Active())
        return;

    if (H.player)
    {
        H.player->Hud.ShowTaBoard(0);
        H.player->Hud.Arrow.SetInterest(nullptr);
        H.player->SetCamInterest(nullptr);
    }

    BrWall::SetZone(false, Vector3 {}, 0.0f, 0.0f, Vector3 {}, kWallSafeArgb, 1.0f);
    BrWall::SetPickups(nullptr, nullptr, nullptr, 0, 0.0f);
    ClearAllKnockback("race restart");
    RemoveKnockbackHook(); // re-installed at the next drop, once the racer table has been rebuilt

    // RE-ARM for a restart. A race restart calls Reset() but does NOT re-run Init(), so Begin() never fires
    // again - without this the mode would sit in BR_OVER and the restarted race would just be a plain circuit.
    // Keep the player/host/waypoints handles and the tunables; throw away the match.
    if (H.player)
    {
        mmPlayer* player = H.player;
        mmWaypoints* waypoints = H.waypoints;
        mmGame* host = H.host;
        const f32 matchLen = H.matchLen;
        const f32 startHalf = H.startHalf;
        const f32 finalHalf = H.finalHalf;
        const f32 oobLimit = H.oobLimit;

        H = BrState {};
        H.player = player;
        H.waypoints = waypoints;
        H.host = host;
        H.matchLen = matchLen;
        H.startHalf = startHalf;
        H.finalHalf = finalHalf;
        H.oobLimit = oobLimit;
        H.phase = BR_PENDING;

        for (i32 i = 0; i < kMaxRacers; ++i)
            s_lastDest[i] = -1;

        // NOTE: the waypoints are deliberately NOT disabled here. The parent reset cascade runs
        // mmWaypoints::Reset() immediately after this returns, which re-activates every gate — so doing it
        // now would be undone. The drop (the BR_PENDING -> BR_RUNNING transition in PostUpdateGame) is what
        // re-disables them, and that runs after the whole cascade has settled.
        BRDebugf("[BR] OnReset: re-armed for a restart (phase=PENDING, a fresh arena will be picked)");
    }
}

void BattleRoyale::OnShutdown()
{
    ClearAllKnockback("mode teardown");
    RemoveKnockbackHook();
    BrWall::SetPickups(nullptr, nullptr, nullptr, 0, 0.0f);
    BrWall::Release();

    if (H.player)
    {
        H.player->Hud.ShowTaBoard(0);
        H.player->Hud.Arrow.SetInterest(nullptr);
        H.player->SetCamInterest(nullptr);
    }

    H.phase = BR_OFF;
    H.player = nullptr;
    H.waypoints = nullptr;
    H.host = nullptr;
    H.numRacers = 0;
    H.numAlive = 0;
    s_numRoadPts = 0;

    BRDebugf("[BR] ================ BATTLE ROYALE TORN DOWN ================");
}
