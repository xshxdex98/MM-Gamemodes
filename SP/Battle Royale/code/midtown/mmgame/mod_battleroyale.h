/*
    Open1560 - An Open Source Re-Implementation of Midtown Madness 1 Beta

    MOD (NOT vanilla) — Single-Player "Battle Royale" game mode. THE ENTIRE FILE IS MOD CONTENT.

    THE RULES
      - When the race starts, the mode picks a random SQUARE of the city and drops every racer into it,
        spread out. The square is chosen so that it is DENSE WITH DRIVABLE ROAD: every spawn point is an
        actual road-centre vertex out of the AI map, so nobody is ever dropped in the river, on a rooftop,
        or inside a building.
      - A visible, see-through wall stands on all four sides of that square and SLOWLY CLOSES IN. The zone
        shrinks in phases: hold, shrink, hold, shrink... and its centre drifts toward a road-dense point so
        the endgame is always fought on tarmac.
      - Leave the zone and a 5-second countdown starts. While it runs your car takes damage (you can see and
        hear yourself dying), and at 0 you are ELIMINATED. Drive back inside and the countdown resets.
      - Last car alive wins. When you are eliminated you switch to SPECTATING the survivors - Left/Right
        cycle who you are watching - and the match plays out to a real placement table.

    WHAT THE AI OPPONENTS ARE FOR
      Single-player has no other humans, so the race's own AI opponents ARE the other players. They are
      dropped into the arena alongside you and re-routed through the road graph to stay inside the zone as it
      closes; the same out-of-bounds rule eliminates them. Pick how many with the OPPONENTS roller.

    HOW IT IS LAYERED
      Like the shipped Waypoint Hunt / Bomb Tag / Cops & Robbers / Time Attack modes, Battle Royale rides the
      Circuit pipeline (city + opponents + start grid + intersection-graph aimap all load byte-identically)
      and only overlays its own rules. With the mode off, vanilla Circuit is untouched.

      Deliberately, this mode does NOT park MMSTATE.NumLaps the way Bomb Tag and Time Attack have to. It
      DEACTIVATES the circuit's waypoint gates instead, so no lap can ever be registered and the lap count is
      irrelevant - which side-steps the whole "mmCircuitHUD sized its lap-row array from NumLaps at Init"
      heap-corruption trap rather than having to tiptoe around it.

    Template: mod_timeattack.cpp (phase machine, roster, podium) + mod_copsrobbers.cpp (road-graph BFS
              re-routing of the AI). Same Begin/Update/OnReset shape and the same SpCustom wiring.
    Log     : every line goes to battleroyale_<ts>.log via brdebuglog.h, tagged with [BR*] debug markers.
    Revert  : delete mod_battleroyale.{h,cpp} + mmsinglebattleroyale.{h,cpp} + br_wall.{h,cpp} + brdebuglog.h,
              drop them from premake5.lua, and remove the marked BattleRoyale hooks in gameman.cpp,
              singlecircuit.cpp, sp_custom.h and mmui/racebase.cpp.
*/

#pragma once

class asBound;
class mmGame;
class mmPlayer;
class mmWaypoints;
class Vector3;

namespace BattleRoyale
{
    // True when the mode is armed: the race menu's CUSTOM MODE dropdown pick (WantCustom) OR the
    // `-battleroyale` commandline flag (the quick-test path).
    bool Active();
    bool WantCustom();

    // Call once from the host (Circuit) mode at the end of its Init(), after opponents + player + waypoints
    // all exist. No-op when the mode is off.
    void Begin(mmPlayer* player, mmWaypoints* waypoints, mmGame* host);

    // Call from the body's UpdateGame() BEFORE mmSingleCircuit::UpdateGame(). Consumes mmWaypoints::Finished
    // and every opponent's IsFinished so the underlying circuit can never decide the race is over: in this
    // mode the route is not the objective and the gates are deactivated, but a stray latch would still end
    // the event.
    void PreUpdateGame();

    // Call from the body's UpdateGame() AFTER mmSingleCircuit::UpdateGame(): the zone clock, out-of-bounds
    // timers, eliminations, the AI re-routing, the board and the end-of-match placement table.
    void PostUpdateGame();

    // Call every frame from the body's Update() (after mmSingleCircuit::Update). Polls the spectator keys.
    void Update();

    // Call from the body's Reset() BEFORE mmSingleCircuit::Reset(). A race restart calls Reset() but never
    // re-runs Init(), so Begin() does not fire again - this re-arms the mode for a fresh match.
    void OnReset();

    // Call from the body's DESTRUCTOR (before ~mmSingleCircuit deletes the waypoints).
    void OnShutdown();

    // Call from the body's HitWaterHandler(). Vanilla Circuit respawns a dunked player at their last cleared
    // CHECKPOINT, which in this mode means a teleport to a gate that may be nowhere near the zone. Returns
    // true when the mode handled it (player put back on the nearest road inside the zone); false = let the
    // vanilla handler run.
    bool OnHitWater();

    // The zone as it stands this frame, for the minimap overlay (mmHudMap::DrawWaypoints). `argb` receives the
    // SAME colour the 3D wall is currently drawn in, so the box on the map and the wall in the world can never
    // disagree about the zone's state. Returns false when no zone is live (pre-drop, post-match, mode off), in
    // which case nothing should be drawn. Mirrors BombTag::GetArena.
    bool GetZone(Vector3& center, f32& halfX, f32& halfZ, u32& argb);

    // mmphysics/bound.cpp: the knockback powerup. Installed as PhysKnockbackScale while a match is live.
    // Returns the multiplier for the impulse delivered to `struck` when `striker` hits it — greater than 1
    // only when the striker is a racer holding the skull buff and the struck body is another racer's car.
    // Everything else (traffic, props, the city) gets 1.0, i.e. vanilla.
    f32 KnockbackScaleHook(asBound* striker, asBound* struck);
} // namespace BattleRoyale
