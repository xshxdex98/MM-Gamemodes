/*
    Open1560 - An Open Source Re-Implementation of Midtown Madness 1 Beta

    MOD (NOT vanilla) — Single-Player "Battle Royale" game body. THE ENTIRE FILE IS MOD CONTENT.
    See mmsinglebattleroyale.h for the design rationale and why UpdateGame is wrapped rather than replaced.
*/

define_dummy_symbol(mmgame_mmsinglebattleroyale); // MOD

#include "mmsinglebattleroyale.h"

#include "mod_battleroyale.h"

mmSingleBattleRoyale::~mmSingleBattleRoyale()
{
    // Runs BEFORE ~mmSingleCircuit (which deletes Waypoints), so the mode's handles are still valid here.
    BattleRoyale::OnShutdown();
}

void mmSingleBattleRoyale::Update()
{
    // Run the full vanilla Circuit frame first (via the parent), then layer the mode on top.
    // BattleRoyale::Update() is a no-op unless the mode is armed (BattleRoyale::Active()).
    mmSingleCircuit::Update();
    BattleRoyale::Update();
}

void mmSingleBattleRoyale::UpdateGame()
{
    // ORDER IS LOAD-BEARING. PreUpdateGame consumes mmWaypoints::Finished (and each opponent's IsFinished) so
    // the vanilla circuit below can never decide the race is over — in this mode the route is not the
    // objective and its gates are deactivated, but one stray latch would still end the event mid-match.
    BattleRoyale::PreUpdateGame();
    mmSingleCircuit::UpdateGame();
    BattleRoyale::PostUpdateGame();
}

void mmSingleBattleRoyale::HitWaterHandler()
{
    // OnHitWater returns true only while a match is actually live; otherwise (pre-race, post-race, or the mode
    // not armed at all) fall through to the vanilla checkpoint respawn so nothing else changes.
    if (BattleRoyale::OnHitWater())
        return;

    mmSingleCircuit::HitWaterHandler();
}

void mmSingleBattleRoyale::Reset()
{
    // Re-arm the mode FIRST, then let the normal circuit reset cascade run — so the restarted race comes back
    // as Battle Royale (with a freshly chosen arena), not as a plain circuit with a dead overlay.
    BattleRoyale::OnReset();
    mmSingleCircuit::Reset();
}
