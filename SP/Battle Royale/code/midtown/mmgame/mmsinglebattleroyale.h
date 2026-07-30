/*
    Open1560 - An Open Source Re-Implementation of Midtown Madness 1 Beta

    MOD (NOT vanilla) — Single-Player "Battle Royale" game body. THE ENTIRE FILE IS MOD CONTENT.

    mmSingleBattleRoyale subclasses mmSingleCircuit to REUSE its entire, battle-tested race-loading pipeline
    (city + AI opponents + start grid + intersection-graph aimap) and adds the mode as a thin overlay.

    Same minimal-subclass constraints as the shipped mmSingleWPHunt / mmSingleBomb / mmSingleTimeAttack: NO new
    fields, NO new virtuals, NO own metaclass (mmSingleCircuit uses a binary-side ARTS_IMPORT metaclass with a
    pinned vtable). It only overrides existing virtuals; all mode state lives in mod_battleroyale.cpp's static
    BrState. Created by mmGameManager via plain `new` when BattleRoyale::Active().

    UpdateGame is WRAPPED rather than replaced, in this strict order:

        BattleRoyale::PreUpdateGame();   // swallow any finish latch, so the circuit never ends the match
        mmSingleCircuit::UpdateGame();   // the untouched vanilla circuit frame
        BattleRoyale::PostUpdateGame();  // zone, out-of-bounds, eliminations, board, placement table

    Unlike Time Attack and Bomb Tag this mode needs NO PreInit: it does not park MMSTATE.NumLaps. It
    deactivates the circuit's waypoint gates instead, so no lap can ever be registered and the lap count never
    matters — which side-steps the "mmCircuitHUD sized its lap-row array at Init" heap trap entirely.

    Revert: delete this file pair + the gameman dispatch branch and the BattleRoyale::Begin call in
    singlecircuit.cpp.
*/

#pragma once

#include "singlecircuit.h"

// MOD (NOT vanilla): the Battle Royale body. Reuses mmSingleCircuit's loading; overrides the frame hooks.
class mmSingleBattleRoyale : public mmSingleCircuit
{
public:
    mmSingleBattleRoyale() = default;

    // Tears the mode down (wall texture, HUD board, camera interest) while the player and waypoints it holds
    // are still alive — this runs BEFORE ~mmSingleCircuit.
    ~mmSingleBattleRoyale() override;

    // Vanilla circuit frame (via the parent) + the mode's per-frame input overlay (the spectator keys).
    void Update() override;

    // Wraps the vanilla circuit game step so the mode gets first and last look — see the header comment.
    void UpdateGame() override;

    // Driving into the water must not hand you the vanilla "respawn at the last cleared checkpoint" teleport:
    // there are no checkpoints in this mode and that spot can be right across the city, outside the zone.
    void HitWaterHandler() override;

    // Re-arm the mode BEFORE the parent reset cascade runs, so a race restart starts a fresh match (with a
    // freshly chosen arena) instead of leaving a dead mode on a plain circuit race.
    void Reset() override;
};
