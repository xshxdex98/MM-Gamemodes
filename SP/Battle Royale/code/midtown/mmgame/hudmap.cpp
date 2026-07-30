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

define_dummy_symbol(mmgame_hudmap);

#include "hudmap.h"

#include "agi/bitmap.h"
#include "agi/vertex.h"
#include "agi/dlptmpl.h"
#include "agi/getdlp.h"
#include "agi/pipeline.h"
#include "arts7/bank.h"
#include "arts7/camera.h"
#include "arts7/cullmgr.h"
#include "data7/callback.h"
#include "data7/printer.h"
#include "mmai/aiMap.h"
#include "mmai/aiVehiclePolice.h"
#include "mmcar/car.h"
#include "mmcityinfo/playerdata.h"
#include "mmcityinfo/state.h"
#include "mmgame/game.h"
#include "mmgame/hud.h"
#include "mmgame/mod_wphunt.h" // MOD (NOT vanilla): hide circuit minimap blips in Waypoint Hunt
#include "mmgame/mod_bomb.h"   // MOD (NOT vanilla): draw the Bomb Tag arena ring on the minimap
#include "mmgame/mod_copsrobbers.h" // MOD (NOT vanilla): draw the gold + hideout on the minimap
#include "mmgame/mod_battleroyale.h" // MOD (NOT vanilla): draw the Battle Royale zone box on the minimap
#include "mmgame/player.h"
#include "mmgame/waypoints.h"
#include "mmgame/wpobject.h"
#include "stream/stream.h"
#include "vector7/matrix34.h"

#include <cmath>
#include <cstring>

// Mode to restore when ToggleFullScreen() leaves fullscreen (mode 3).
static i32 HudMapPrevMode;

// ?Tris@@3PATagiVtx@@A — minimap triangle scratch verts (asm: db 960 dup (?) = 30 uninit agiVtx).
agiVtx Tris[30];

// The minimap boots deactivated (DeactivateNode) — a game mode wakes it via Activate()
// once it has a waypoint set. We seed the fullscreen-underlay viewport (1/4,1/4) and the
// WorldToBitmap tuning (origin 16,56; per-axis scale), then build the underlay-draw
// callback that the camera invokes in fullscreen mode (Mode 3) — it just re-runs Cull().
// Everything else (bitmaps, extents, per-mode rects) is filled by Init/ResChanged/SetMode.
mmHudMap::mmHudMap()
{
    Mode = HUD_MAP_NONE;

    WinViewportX = 0.25f;
    WinViewportY = 0.25f;

    TunePosX = 16;
    TunePosY = 56;
    TuneScaleX = 0.9539670944213867f; // 0x3F743958
    TuneScaleY = 0.9049637317657471f; // 0x3F67AE14

    NumOpps = 0;

    DeactivateNode();

    CnrPos3 = nullptr;
    CnrPos2 = nullptr;
    CnrPos1 = nullptr;

    ShowWaypoints = 1;

    CullCallback = new Callback([this] { Cull(); });

    DisableHudmap = 0;
    ShowAllCops = false;
}

mmHudMap::~mmHudMap()
{
#ifndef ARTS_STANDALONE
    if (Icon_Pink)
    {
        Icon_Pink->Release();
        Icon_Pink = nullptr;
    }
#endif
}

void mmHudMap::Init(asCamera* camera, Matrix34* transform, mmHUD* hud, mmGame* game, char* name)
{
    Transform = transform;
    Player = game->Player.get();
    Hud = hud;
    Camera = camera;
    Waypoints = game->GetWaypoints();

    // Two map images: "<name>320" (lo-res) and "<name>640" (hi-res).
    for (i32 i = 0; i < 2; ++i)
    {
        Resolutions[i] = as_raw Pipe()->GetBitmap(arts_formatf<64>("%s%d", name, i != 0 ? 640 : 320), 0.0f, 0.0f, 0);

        if (!Resolutions[i])
        {
            DisableHudmap = 1;
            Errorf("Missing hud bitmap '%s_%d', disabling hudmap", name, i);
            Deactivate();
            MMSTATE.HudmapMode = 0;
            return;
        }
    }

    Current = GetCurrentMap();

    // Map extents come from city/<name>.ext (minX minZ maxX maxZ); if absent, derive them
    // from the city geometry's bound box and cache the file for next time.
    if (Ptr<Stream> file {arts_fopen(arts_formatf<64>("city/%s.ext", name), "r")})
    {
        arts_fscanf(file.get(), "%f %f %f %f", &MinX.x, &MinX.y, &MaxX.x, &MaxX.y);
    }
    else
    {
        Warningf("mmHudMap: '%s' not found - using city geometry to calc map extents",
            arts_formatf<64>("city/%s.ext", name));

        DLPTemplate* tmpl = GetDLPTemplate(arts_formatf<64>("%s_hitid", name));

        if (!tmpl)
        {
            Errorf("mmHudMap: '%s' not found", name);
            return;
        }

        Vector3 min;
        Vector3 max;

        if (!tmpl->BoundBox(min, max, "MAP"_xconst))
        {
            Errorf("Not able to get extents");
            return;
        }

        tmpl->Release();

        MinX.x = min.x;
        MinX.y = min.z;
        MaxX.x = max.x;
        MaxX.y = max.z;

        if (Ptr<Stream> out {arts_fopen(arts_formatf<64>("city/%s.ext", name), "w")})
            arts_fprintf(out.get(), "%f %f %f %f\n", MinX.x, MinX.y, MaxX.x, MaxX.y);
    }

    Displayf("City extents are (%f,%f) -- (%f,%f)", MinX.x, MinX.y, MaxX.x, MaxX.y);

    ScaleX = static_cast<f32>(Current->GetWidth()) / (MaxX.x - MinX.x);
    ScaleY = static_cast<f32>(Current->GetHeight()) / (MaxX.y - MinX.y);

    if (MMSTATE.GameMode != mmGameMode::CnR)
    {
        Dot_Hideout = as_raw Pipe()->GetBitmap("red_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
        Dot_Bank = as_raw Pipe()->GetBitmap("blue_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
        Dot_Gold = as_raw Pipe()->GetBitmap("green_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
        Dot_Grey = as_raw Pipe()->GetBitmap("grey_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
        Dot_Yellow = as_raw Pipe()->GetBitmap("yellow_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
        Dot_Finish = as_raw Pipe()->GetBitmap("finish_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    }
    else if (MMSTATE.CRGameClass == mmCRGameClass::RobberTeams)
    {
        Dot_Hideout = as_raw Pipe()->GetBitmap("red_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
        Dot_Bank = as_raw Pipe()->GetBitmap("blue_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
        Dot_Gold = as_raw Pipe()->GetBitmap("gold_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    }
    else // FreeForAll / CopsRobbers
    {
        Dot_Hideout = as_raw Pipe()->GetBitmap("hideout_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
        Dot_Bank = as_raw Pipe()->GetBitmap("bank_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
        Dot_Gold = as_raw Pipe()->GetBitmap("gold_dot", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    }

    Icon_Player = as_raw Pipe()->GetBitmap("icon_player", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    Icon_Blue = as_raw Pipe()->GetBitmap("icon_blue", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    Icon_Green = as_raw Pipe()->GetBitmap("icon_green", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    Icon_Red = as_raw Pipe()->GetBitmap("icon_red", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    Icon_Yellow = as_raw Pipe()->GetBitmap("icon_yellow", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    Icon_Orange = as_raw Pipe()->GetBitmap("icon_orange", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    Icon_Purple = as_raw Pipe()->GetBitmap("icon_purple", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    Icon_Cyan = as_raw Pipe()->GetBitmap("icon_cyan", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
    Icon_Cop = as_raw Pipe()->GetBitmap("icon_cop", 0.0f, 0.0f, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);

    ResChanged();

    // Easter egg: the "Barney Fife" profile reveals all cops on the map.
    if (!std::strcmp(MMCURRPLAYER.GetName(), "Barney Fife"))
    {
        CHEATING = true;
        ShowAllCops = true;
    }

    // ===== TEMP TEST HACK (ACTIVE — reveal all MP cops on the minimap for testing) =============
    // Reveals every cop on the minimap in multiplayer (same effect as the "Barney Fife" easter egg).
    // Kept ON at the user's request while testing the MP cop path (#103+ density MOD).
    // COMMENT THIS BLOCK OUT before a real/shippable build.
    if (MMSTATE.NetworkStatus != mmNetworkStatus::None)
    {
        Displayf("[COPMPDBG] TEMP HACK: ShowAllCops=true (MP minimap reveal active)");
        ShowAllCops = true;
    }
    // =========================================================================================
}

void mmHudMap::Cull()
{
    Pipe()->CopyBitmap(MapDstX, MapDstY, Current, MapSrcX, MapSrcY, MapWidth, MapHeight);

    DrawMisc();
    DrawCops();
    DrawOpponents();
    DrawWaypoints();
    DrawOrientedBitmap(Transform, Icon_Player);

    if (MMSTATE.GameMode == mmGameMode::CnR)
        DrawCopsnRobbers();

    if (Mode == 3)
        Pipe()->ClearBorder(MapDstX, MapDstY, MapWidth, MapHeight, 0);
}

void mmHudMap::DrawOpponents()
{
    for (i16 i = 0; i < NumOpps; ++i)
    {
        const OppIconInfo& icon = OppIcons[i];

        if (!icon.Enabled || !icon.Position)
            continue;

        agiBitmap* bitmap = nullptr;

        switch (icon.Color)
        {
            case 0xFF0000EF: bitmap = Icon_Blue; break;
            case 0xFF00EF00: bitmap = Icon_Green; break;
            case 0xFFEF0000: bitmap = Icon_Red; break;
            case 0xFFFFFF00: bitmap = Icon_Yellow; break;
            case 0xFFFF5A00: bitmap = Icon_Orange; break;
            case 0xFFB400FF: bitmap = Icon_Purple; break;
            case 0xFF00FFFF: bitmap = Icon_Cyan; break;
            case 0xFFFF0390:
#ifndef ARTS_STANDALONE
                if (Icon_Pink == nullptr)
                {
                    // TODO: Move to mmHudMap::Init
                    // icon_grey is actually pink
                    Icon_Pink = as_raw Pipe()->GetBitmap("icon_grey", 0.0, 0.0, BITMAP_TRANSPARENT | BITMAP_OFFSCREEN);
                }
#endif

                bitmap = Icon_Pink;
                break;

            default:
                // MOD (upstream issue #74 — raised opponent limits): opponents 8..127 get a GENERATED hex colour
                // (see mmGame ctor) with no named arrow bitmap, so they fell through with bitmap == nullptr →
                // INVISIBLE on the minimap. Draw a small square marker filled with their EXACT hex colour so the
                // minimap marker matches the 3D place-icon's colour (Option 2: ClearRect is the only tinting 2D
                // primitive — approximate square shape, not a directional arrow). bitmap stays null → no blit.
                DrawColoredMarker(icon.Position, icon.Color);
                break;
        }

        if (bitmap)
            DrawOrientedBitmap(icon.Position, bitmap);
    }
}

void mmHudMap::Update()
{
    NumTris = 0;
    Current = GetCurrentMap();

    if (!Current)
        return;

    Point center = WorldToBitmap(&Transform->m3);
    i32 x = center.x;
    i32 y = center.y;

    // Center the camera viewport window over the player within the (larger) map texture,
    // clamping the source rect so it never runs past either texture edge. X and Y are symmetric.
    i32 map_w = Current->GetWidth();

    if (ViewportWidth <= map_w)
    {
        MapWidth = ViewportWidth;
        MapDstX = ViewportX;

        f64 half = static_cast<f64>(ViewportWidth) * 0.5;

        if (static_cast<f64>(x) >= half && static_cast<f64>(map_w - x) >= half)
            MapSrcX = static_cast<i32>(static_cast<f64>(x) - half);
        else
            MapSrcX = (static_cast<f64>(x) >= static_cast<f64>(map_w) * 0.5) ? (map_w - ViewportWidth) : 0;
    }
    else
    {
        MapDstX = static_cast<i32>(static_cast<f64>(ViewportX) - static_cast<f64>(ViewportWidth - map_w) * -0.5);
        MapWidth = map_w;
        MapSrcX = 0;
    }

    i32 map_h = Current->GetHeight();

    if (ViewportHeight <= map_h)
    {
        MapHeight = ViewportHeight;
        MapDstY = ViewportY;

        f64 half = static_cast<f64>(ViewportHeight) * 0.5;

        if (static_cast<f64>(y) >= half && static_cast<f64>(map_h - y) >= half)
            MapSrcY = static_cast<i32>(static_cast<f64>(y) - half);
        else
            MapSrcY = (static_cast<f64>(y) >= static_cast<f64>(map_h) * 0.5) ? (map_h - ViewportHeight) : 0;
    }
    else
    {
        MapDstY = static_cast<i32>(static_cast<f64>(ViewportY) - static_cast<f64>(ViewportHeight - map_h) * -0.5);
        MapHeight = map_h;
        MapSrcY = 0;
    }

    // Fullscreen mode (3) blits directly in Cull; other active modes go through the cull manager.
    if (Mode && Mode != 3)
        CULLMGR->DeclareBitmap(this, Current);
}

void mmHudMap::DrawCops()
{
    for (i32 i = 0; i < AIMAP.NumPolice; ++i)
    {
        if (AIMAP.Police(i)->InPersuit() || ShowAllCops)
        {
            aiVehiclePolice* police = AIMAP.Police(i);
            DrawOrientedBitmap(&police->Car.Sim.ICS.Matrix, Icon_Cop);
        }
    }
}

void mmHudMap::DrawWaypoints()
{
    // MOD (NOT vanilla): in SP "Cops & Robbers", draw the GOLD (amber when loose, cyan when carried) and the
    // HIDEOUT (green) on the minimap so you can navigate the heist. No-op for other modes.
    if (CopsRobbers::Active())
    {
        auto dot = [&](const Vector3& wp, u32 color, i32 sz) {
            Vector3 p = wp;
            Point c = WorldToBitmap(&p);
            i32 x0 = c.x - sz / 2;
            i32 y0 = c.y - sz / 2;
            i32 x1 = x0 + sz;
            i32 y1 = y0 + sz;
            if (x0 < MapSrcX)
                x0 = MapSrcX;
            if (y0 < MapSrcY)
                y0 = MapSrcY;
            if (x1 > MapSrcX + MapWidth)
                x1 = MapSrcX + MapWidth;
            if (y1 > MapSrcY + MapHeight)
                y1 = MapSrcY + MapHeight;
            if (x0 < x1 && y0 < y1)
                Pipe()->ClearRect(x0 + MapDstX - MapSrcX, y0 + MapDstY - MapSrcY, x1 - x0, y1 - y0, color);
        };
        Vector3 hideout;
        if (CopsRobbers::GetHideout(hideout))
            dot(hideout, 0xFF30FF30u, 7); // green = deliver here
        Vector3 gold;
        bool playerCarry = false;
        if (CopsRobbers::GetGold(gold, playerCarry))
            dot(gold, playerCarry ? 0xFF30FFFFu : 0xFFFFC000u, 5); // amber loose / cyan carried
        return;
    }

    // MOD (NOT vanilla): in SP "Bomb Tag", draw the confined-arena boundary as a ring of dots on the minimap so
    // the player can see the play zone. No-op for vanilla / other modes.
    if (BombTag::Active())
    {
        Vector3 center;
        f32 radius = 0.0f;
        if (BombTag::GetArena(center, radius) && radius > 1.0f)
        {
            constexpr i32 kPts = 36; // dots around the ring
            for (i32 i = 0; i < kPts; ++i)
            {
                const f32 a = static_cast<f32>(i) * (6.2831853f / static_cast<f32>(kPts));
                Vector3 wp {center.x + std::cos(a) * radius, center.y, center.z + std::sin(a) * radius};
                Point c = WorldToBitmap(&wp);
                constexpr i32 kSz = 3;
                i32 x0 = c.x - kSz / 2;
                i32 y0 = c.y - kSz / 2;
                i32 x1 = x0 + kSz;
                i32 y1 = y0 + kSz;
                if (x0 < MapSrcX)
                    x0 = MapSrcX;
                if (y0 < MapSrcY)
                    y0 = MapSrcY;
                if (x1 > MapSrcX + MapWidth)
                    x1 = MapSrcX + MapWidth;
                if (y1 > MapSrcY + MapHeight)
                    y1 = MapSrcY + MapHeight;
                if (x0 < x1 && y0 < y1)
                    Pipe()->ClearRect(x0 + MapDstX - MapSrcX, y0 + MapDstY - MapSrcY, x1 - x0, y1 - y0, 0xFFFF3030u);
            }
        }
        return; // Bomb Tag doesn't use the circuit checkpoint blips
    }

    // MOD (NOT vanilla): in SP "Battle Royale", draw the shrinking zone as a hollow BOX on the minimap. This
    // is the cue that answers "where is the zone and how close am I" at a glance — the 3D wall alone cannot,
    // because at the opening size most of it is over the horizon.
    //
    // Four thin filled rects via Pipe()->ClearRect, the same primitive and the same map-rect clipping the
    // Bomb Tag ring above and DrawColoredMarker use. The colour comes from the mode, which hands back the
    // exact colour the 3D wall is currently using, so the box and the wall can never disagree about the
    // zone's state (calm / closing / you-are-outside).
    if (BattleRoyale::Active())
    {
        Vector3 center;
        f32 half_x = 0.0f;
        f32 half_z = 0.0f;
        u32 color = 0;

        if (BattleRoyale::GetZone(center, half_x, half_z, color) && half_x > 1.0f && half_z > 1.0f)
        {
            constexpr i32 kEdge = 2; // edge thickness in minimap pixels

            // WorldToBitmap takes a non-const Vector3*, so the corners have to be mutable locals.
            Vector3 lo {center.x - half_x, center.y, center.z - half_z};
            Vector3 hi {center.x + half_x, center.y, center.z + half_z};

            Point p0 = WorldToBitmap(&lo);
            Point p1 = WorldToBitmap(&hi);

            // WorldToBitmap carries the map's own axis scaling, which is not guaranteed to keep lo < hi.
            if (p0.x > p1.x)
            {
                const i32 t = p0.x;
                p0.x = p1.x;
                p1.x = t;
            }
            if (p0.y > p1.y)
            {
                const i32 t = p0.y;
                p0.y = p1.y;
                p1.y = t;
            }

            // One edge, clipped to the map source rect then blitted into the map's screen rect. An edge that
            // falls outside the visible window clips away entirely — which is what we want: with a 680 m
            // opening zone you only see an edge once you are near it, and the box tightens into view as the
            // zone closes.
            const auto edge = [this, color](i32 x0, i32 y0, i32 x1, i32 y1) {
                if (x0 < MapSrcX)
                    x0 = MapSrcX;
                if (y0 < MapSrcY)
                    y0 = MapSrcY;
                if (x1 > MapSrcX + MapWidth)
                    x1 = MapSrcX + MapWidth;
                if (y1 > MapSrcY + MapHeight)
                    y1 = MapSrcY + MapHeight;
                if (x0 >= x1 || y0 >= y1)
                    return; // fully off the map window

                Pipe()->ClearRect(x0 + MapDstX - MapSrcX, y0 + MapDstY - MapSrcY, x1 - x0, y1 - y0, color);
            };

            edge(p0.x, p0.y, p1.x, p0.y + kEdge); // top
            edge(p0.x, p1.y - kEdge, p1.x, p1.y); // bottom
            edge(p0.x, p0.y, p0.x + kEdge, p1.y); // left
            edge(p1.x - kEdge, p0.y, p1.x, p1.y); // right
        }

        return; // the circuit's checkpoint blips are meaningless here - the route is deactivated
    }

    // MOD (NOT vanilla): in the SP "Waypoint Hunt" mode, replace the circuit's own checkpoint blips with a single
    // dot at the current hunt gate. No-op for vanilla. See mod_wphunt.cpp.
    if (WaypointHunt::Active())
    {
        Vector3 gate;
        bool playerReached = false;
        if (WaypointHunt::GetGate(gate, playerReached))
        {
            // Yellow = still to hit. Once YOU drive THROUGH the gate this round it turns DARK GREEN. Only one dot
            // is drawn (at the current gate), so a new round automatically replaces it with a fresh yellow one.
            Point center = WorldToBitmap(&gate);
            if (playerReached)
            {
                // MOD [Fix A]: the named "green_dot" bitmap is LIGHT green and reads the same as the rest of the
                // HUD; ClearRect is the only minimap primitive that can tint, so fill a DARK-green square instead
                // (clipped to the map rect, like DrawColoredMarker).
                constexpr i32 kSz = 7;
                i32 x0 = center.x - kSz / 2;
                i32 y0 = center.y - kSz / 2;
                i32 x1 = x0 + kSz;
                i32 y1 = y0 + kSz;
                if (x0 < MapSrcX)
                    x0 = MapSrcX;
                if (y0 < MapSrcY)
                    y0 = MapSrcY;
                if (x1 > MapSrcX + MapWidth)
                    x1 = MapSrcX + MapWidth;
                if (y1 > MapSrcY + MapHeight)
                    y1 = MapSrcY + MapHeight;
                if (x0 < x1 && y0 < y1)
                    Pipe()->ClearRect(x0 + MapDstX - MapSrcX, y0 + MapDstY - MapSrcY, x1 - x0, y1 - y0, 0xFF006400u);
            }
            else if (Dot_Yellow)
            {
                DrawClipped(Dot_Yellow, center, static_cast<f32>(Dot_Yellow->GetWidth()),
                    static_cast<f32>(Dot_Yellow->GetHeight()), 0.0f, 0.0f);
            }
        }
        return;
    }

    if (!Waypoints || !ShowWaypoints)
        return;

    i32 current_waypoint = Waypoints->CurrentWaypoint;

    for (i32 i = 0; i < Waypoints->PositionCount; ++i)
    {
        Vector3 position = Waypoints->Waypoints[i]->Position;
        Point center = WorldToBitmap(&position);

        agiBitmap* dot;

        if (MMSTATE.GameMode == mmGameMode::Circuit)
        {
            if (i)
            {
                if (Waypoints->Waypoints[i]->Initialized)
                    dot = Dot_Grey;
                else if (current_waypoint == i)
                    dot = Dot_Yellow;
                else
                    dot = Dot_Gold;
            }
            else
            {
                dot = Dot_Finish;
            }
        }
        else
        {
            i32 last = Waypoints->PositionCount - 1;

            if (i >= last)
            {
                // The final dot is the checkered flag — except an unclosed circuit in a
                // non-blitz mode skips it (the "lap" never returns to the start).
                if (Waypoints->LastWaypoint != last && MMSTATE.GameMode != mmGameMode::Blitz)
                    continue;

                dot = Dot_Finish;
            }
            else if (Waypoints->Waypoints[i]->Initialized)
            {
                dot = Dot_Grey;
            }
            else if (current_waypoint == i)
            {
                dot = Dot_Yellow;
            }
            else
            {
                dot = Dot_Gold;
            }
        }

        f32 height = static_cast<f32>(dot->GetHeight());
        f32 width = static_cast<f32>(dot->GetWidth());
        DrawClipped(dot, center, width, height, 0.0f, 0.0f);
    }
}

agiBitmap* mmHudMap::GetCurrentMap()
{
    return Resolutions[MMSTATE.MapRes];
}

void mmHudMap::Activate()
{
    // In fullscreen mode the map is drawn as the camera's underlay layer.
    if (Mode == 3)
        Camera->SetUnderlayCB(GetCurrentMap(), CullCallback);

    ActivateNode();
}

void mmHudMap::Deactivate()
{
    if (Mode == 3)
        Camera->SetUnderlayCB(nullptr, nullptr);

    DeactivateNode();
}

void mmHudMap::RegisterOpponents(OppIconInfo* icons, i32 count)
{
    NumOpps = static_cast<i16>(count);
    OppIcons = icons;
}

void mmHudMap::RegisterCopsnRobbers(Vector3** positions)
{
    CnrPos1 = positions[0];
    CnrPos2 = positions[1];
    CnrPos3 = positions[2];
}

void mmHudMap::RegisterMisc(Vector3** positions, i32 count)
{
    NumMiscPositions = count;
    for (i32 i = 0; i < count; ++i)
        MiscPositions[i] = positions[i];
}

void mmHudMap::ToggleMapRes()
{
    // Flip between the two minimap resolutions and rescale world->bitmap accordingly.
    MMSTATE.MapRes = static_cast<i8>(MMSTATE.MapRes == 0);

    Current = GetCurrentMap();
    if (Current)
    {
        ScaleX = static_cast<f32>(Current->GetWidth()) / (MaxX.x - MinX.x);
        ScaleY = static_cast<f32>(Current->GetHeight()) / (MaxX.y - MinX.y);
    }
}

void mmHudMap::ResChanged()
{
    WidthDiv160 = static_cast<i32>(Pipe()->GetWidth() * 0.00625f);  // width / 160
    HeightDiv32 = static_cast<i32>(Pipe()->GetHeight() * 0.03125f); // height / 32
}

// Maps a world position onto the minimap bitmap's pixel space (XZ plane).
Point mmHudMap::WorldToBitmap(Vector3* pos)
{
    i32 origin_x = MMSTATE.MapRes ? TunePosX : TunePosX / 2;
    i32 x = origin_x + static_cast<i32>((pos->x - MinX.x) * TuneScaleX * ScaleX);

    i32 origin_y = MMSTATE.MapRes ? TunePosY : TunePosY / 2;
    i32 y = origin_y + static_cast<i32>((pos->z - MinX.y) * TuneScaleY * ScaleY);

    return Point {x, y};
}

// Converts a bitmap-space point (with half-extents `size`) to screen space, returning 0 if it
// falls outside the visible map rect; otherwise rewrites `point` in place to screen coords.
b32 mmHudMap::BitmapToScreen(Point* point, Point size)
{
    i32 half_w = size.x / 2 + 1;
    i32 half_h = size.y / 2 + 1;

    if (point->x - half_w < MapSrcX)
        return 0;

    i32 y = point->y;

    if (y - half_h < MapSrcY)
        return 0;

    if (point->x + half_w > MapSrcX + MapWidth || y + half_h > MapSrcY + MapHeight)
        return 0;

    point->x += MapDstX - MapSrcX;
    point->y = y + MapDstY - MapSrcY;
    return 1;
}

// Blits `src` centered on `center` (bitmap space), clipping against the map rect.
void mmHudMap::DrawClipped(agiBitmap* src, Point center, f32 width, f32 height, f32 src_x, f32 src_y)
{
    f32 cx = static_cast<f32>(center.x);
    f32 cy = static_cast<f32>(center.y);

    i32 left = static_cast<i32>(cx - width * 0.5f);
    i32 top = static_cast<i32>(cy - height * 0.5f);
    i32 right = static_cast<i32>(cx - width * -0.5f);
    i32 bottom = static_cast<i32>(cy - height * -0.5f);

    if (left <= MapSrcX || top >= MapSrcY + MapHeight || bottom <= MapSrcY)
        return;

    f32 draw_w = width;
    f32 draw_h = height;
    i32 clip_src_y = static_cast<i32>(src_y);

    if (top < MapSrcY)
    {
        clip_src_y = static_cast<i32>(MapSrcY + src_y - top);
        draw_h = height - static_cast<f32>(clip_src_y);
        top = MapSrcY;
    }

    if (right > MapSrcX + MapWidth)
        draw_w = width - static_cast<f32>(right - MapSrcX - MapWidth);

    if (bottom > MapSrcY + MapHeight)
        draw_h = draw_h - static_cast<f32>(bottom - MapSrcY - MapHeight);

    if (draw_w != 0.0f && draw_h != 0.0f)
        Pipe()->CopyClippedBitmap(left + MapDstX - MapSrcX, top + MapDstY - MapSrcY, src,
            static_cast<i32>(src_x), clip_src_y, static_cast<i32>(draw_w), static_cast<i32>(draw_h));
}

// Picks one of 8 rotation frames (stacked vertically in `src`) from the matrix heading, then blits it.
void mmHudMap::DrawOrientedBitmap(Matrix34* matrix, agiBitmap* src)
{
    // BUGFIX: the binary computes atan2(-m2.x, --m2.z) — that's a DOUBLE negation on the z
    // term (decompiler artifact for -(-m2.z)) = +m2.z. The original port collapsed `--` to a
    // single `-`, adding a spurious negation on the north/south (z) axis → the player arrow
    // pointed the wrong way for N/S while E/W (the x term) stayed correct. Restore +m2.z.
    f32 heading = std::atan2(-matrix->m2.x, matrix->m2.z) * 57.295776f;

    if (heading <= 0.0f)
        heading += 360.0f;

    i32 frame;

    if (heading >= 337.5f || heading < 22.5f)
        frame = 0;
    else if (heading < 67.5f)
        frame = 1;
    else if (heading < 112.5f)
        frame = 2;
    else if (heading < 157.5f)
        frame = 3;
    else if (heading < 202.5f)
        frame = 4;
    else if (heading < 247.5f)
        frame = 5;
    else if (heading < 292.5f)
        frame = 6;
    else
        frame = 7;

    f32 frame_height = static_cast<f32>(src->GetHeight() / 8);
    f32 frame_src_y = static_cast<f32>(frame * (src->GetHeight() / 8));

    Point center = WorldToBitmap(&matrix->m3);
    DrawClipped(src, center, static_cast<f32>(src->GetWidth()), frame_height, 0.0f, frame_src_y);
}

// MOD (upstream issue #74 — Option 2): minimap marker for opponents whose generated hex colour has no named arrow
// bitmap (opponent 8..127). Mirrors DrawClipped's centring + map-rect clipping, but fills a small coloured square
// (Pipe()->ClearRect — the only tinting 2D primitive available on the minimap overlay) at the world position's
// minimap location, so the marker matches the opponent's 3D place-icon colour EXACTLY. Approximate square shape.
void mmHudMap::DrawColoredMarker(Matrix34* matrix, u32 color)
{
    constexpr i32 kMarker = 5; // square size in minimap pixels

    Point center = WorldToBitmap(&matrix->m3);
    i32 x0 = center.x - kMarker / 2;
    i32 y0 = center.y - kMarker / 2;
    i32 x1 = x0 + kMarker;
    i32 y1 = y0 + kMarker;

    // Clip the square to the map source rect (bitmap space) so it never spills over the rest of the HUD.
    if (x0 < MapSrcX)
        x0 = MapSrcX;
    if (y0 < MapSrcY)
        y0 = MapSrcY;
    if (x1 > MapSrcX + MapWidth)
        x1 = MapSrcX + MapWidth;
    if (y1 > MapSrcY + MapHeight)
        y1 = MapSrcY + MapHeight;
    if (x0 >= x1 || y0 >= y1)
        return; // fully off the map window

    Pipe()->ClearRect(x0 + MapDstX - MapSrcX, y0 + MapDstY - MapSrcY, x1 - x0, y1 - y0, color);
}

void mmHudMap::DrawMisc()
{
    for (i32 i = 0; i < NumMiscPositions; ++i)
    {
        Point p = WorldToBitmap(MiscPositions[i]);
        DrawClipped(Dot_Gold, p, static_cast<f32>(Dot_Gold->GetWidth()), static_cast<f32>(Dot_Gold->GetHeight()), 0.0f, 0.0f);
    }
}

void mmHudMap::DrawCopsnRobbers()
{
    if (!CnrPos1)
        return;

    Point gold = WorldToBitmap(CnrPos1);
    DrawClipped(Dot_Gold, gold, static_cast<f32>(Dot_Gold->GetWidth()), static_cast<f32>(Dot_Gold->GetHeight()), 0.0f, 0.0f);

    Point bank = WorldToBitmap(CnrPos2);
    DrawClipped(Dot_Bank, bank, static_cast<f32>(Dot_Bank->GetWidth()), static_cast<f32>(Dot_Bank->GetHeight()), 0.0f, 0.0f);

    Point hideout = WorldToBitmap(CnrPos3);
    DrawClipped(Dot_Hideout, hideout, static_cast<f32>(Dot_Hideout->GetWidth()), static_cast<f32>(Dot_Hideout->GetHeight()), 0.0f, 0.0f);
}

void mmHudMap::Reset()
{
    // Both branches of the original (gated on MMSTATE.Difficulty) are identical —
    // each re-applies the saved HudmapMode — so this collapses to one SetMode call.
    WideFov = MMSTATE.WideFov;
    SetMode(MMSTATE.HudmapMode);
}

void mmHudMap::SetMode(i32 mode)
{
    if (static_cast<u32>(mode) > 3)
        return;

    Mode = mode;
    MMSTATE.HudmapMode = static_cast<i8>(mode);

    switch (Mode)
    {
        case 0: // Off
            Player->SetWideFOV(MMSTATE.WideFov);

            if (MMSTATE.DashView && !Player->InPreRaceCam && !Player->InAutoCam)
            {
                Player->Hud.ActivateDash();
                DashHidden = 0;
            }

            Camera->SetUnderlayCB(nullptr, nullptr);
            Deactivate();
            break;

        case 1: // Small (bottom-right corner)
            Player->SetWideFOV(MMSTATE.WideFov);

            if (MMSTATE.DashView && !Player->InPreRaceCam && !Player->InAutoCam)
            {
                Player->Hud.ActivateDash();
                DashHidden = 0;
            }

            ViewportWidth = static_cast<i32>(Pipe()->GetWidth() * WinViewportX);
            ViewportHeight = static_cast<i32>(Pipe()->GetHeight() * WinViewportY);
            ViewportX = Pipe()->GetWidth() - ViewportWidth;
            ViewportY = Pipe()->GetHeight() - ViewportHeight;
            Activate();
            break;

        case 2: // Split screen (map fills bottom half)
            Activate();

            if (Player->WideFov)
            {
                WideFov = 1;
            }
            else
            {
                Player->ToggleWideFOV();
                MMSTATE.WideFov = 0;
            }

            if (!Player->InPreRaceCam && !Player->InAutoCam)
            {
                if (Player->Hud.IsDashActive())
                {
                    DashHidden = 1;
                    Player->Hud.ToggleDash();
                    MMSTATE.DashView = 1;
                }
                else
                {
                    DashHidden = 0;
                }
            }

            // Make the cockpit HUD bitmaps transparent so the split map reads cleanly.
            for (i32 i = 0; i < 11; ++i)
            {
                if (agiBitmap* bitmap = Player->Hud.Bitmaps[i])
                    bitmap->SetTransparency(true);
            }

            ViewportX = 0;
            ViewportY = static_cast<i32>(Pipe()->GetHeight() * 0.5f);
            ViewportWidth = Pipe()->GetWidth();
            ViewportHeight = static_cast<i32>(Pipe()->GetHeight() * 0.5f);
            Pipe()->ClearAll(0);
            Camera->SetViewport(0.0f, 0.5f, 1.0f, 0.5f, 1);
            break;

        case 3: // Fullscreen
            Activate();

            WideFov = Player->WideFov ? 1 : 0;

            ViewportX = 0;
            ViewportY = 0;
            ViewportWidth = Pipe()->GetWidth();
            ViewportHeight = Pipe()->GetHeight();
            Pipe()->ClearAll(0);
            Camera->SetViewport(1.0f - WinViewportX, 0.0f, WinViewportX, WinViewportY, 1);
            Camera->SetUnderlayCB(GetCurrentMap(), CullCallback);
            break;
    }
}

void mmHudMap::Cycle()
{
    if (!DisableHudmap)
        SetMode((Mode + 1) % 3);
}

void mmHudMap::ToggleFullScreen()
{
    if (DisableHudmap)
        return;

    if (Mode == 3)
    {
        SetMode(HudMapPrevMode);
    }
    else
    {
        HudMapPrevMode = Mode;
        SetMode(3);
    }
}

// ?mmHudMapMetaClass@@3VMetaClass@@A
ARTS_IMPORT extern MetaClass mmHudMapMetaClass;

MetaClass* mmHudMap::GetClass()
{
    return &mmHudMapMetaClass;
}

#ifdef ARTS_DEV_BUILD
void mmHudMap::AddWidgets(Bank* bank)
{
    asNode::AddWidgets(bank);
    current_bank_->AddSlider("WinViewportX", &WinViewportX, 0.0f, 1.0f, 0.01f);
    current_bank_->AddSlider("WinViewportY", &WinViewportY, 0.0f, 1.0f, 0.01f);
    current_bank_->AddSlider("TunePosX", &TunePosX, -300, 300, 1.0f);
    current_bank_->AddSlider("TunePosY", &TunePosY, -300, 300, 1.0f);
    current_bank_->AddSlider("TuneScaleX", &TuneScaleX, 0.1f, 20.0f, 0.001f);
    current_bank_->AddSlider("TuneScaleY", &TuneScaleY, 0.1f, 20.0f, 0.001f);
}
#endif

void mmHudMap::DeclareFields()
{
    asNode::DeclareFields();
}

// Phase 3a (de-ossify): metaclass alloc/free thunks ported from asm (new_mmHudMap/delete_mmHudMap).
// ?new_mmHudMap@@YAPAXH@Z
ARTS_EXPORT void* new_mmHudMap(i32 count)
{
    return new mmHudMap[count];
}

// ?delete_mmHudMap@@YAXPAXH@Z
ARTS_EXPORT void delete_mmHudMap(void* ptr, i32 /*flags*/)
{
    delete[] static_cast<mmHudMap*>(ptr);
}
