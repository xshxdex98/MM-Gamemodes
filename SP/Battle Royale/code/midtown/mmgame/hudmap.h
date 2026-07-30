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

#include "vector7/vector2.h"

class agiBitmap;
union agiVtx;
class aiMap;
class asCamera;
class mmGame;
class mmHUD;
class mmPlayer;
class mmWaypoints;

struct Point
{
    i32 x;
    i32 y;
};

#define OPP_ICON_1ST 1
#define OPP_ICON_9TH 9
#define OPP_ICON_GOLD 10
#define OPP_ICON_BLANK 11

struct OppIconInfo
{
    u32 Color;
    b32 Enabled;
    Matrix34* Position;

    // Corresponds to OPP_ICON.DDS index + 1
    // 0:   Invalid
    // 1-9: Number 1-9
    // 10:  CnR Gold $
    // 11:  Blank
    i32 Place;
    char Name[16];
    agiBitmap* Bitmap;
};

// check_size(OppIconInfo, 0x24);  // de-ossify pass: asm-free (no asm field/data access; new_/delete_ are C++)

#define HUD_MAP_NONE 0
#define HUD_MAP_SMALL 1
#define HUD_MAP_MEDIUM 2
#define HUD_MAP_LARGE 3

class mmHudMap final : public asNode
{
public:
    // mmPlayer::SetWideFOV mirrors its wide-FOV flag into the minimap.
    friend class mmPlayer;

    // The game modes assign the active waypoint set into the minimap in InitGameObjects.
    friend class mmGameSingle;
    friend class mmSingleBlitz;
    friend class mmSingleCircuit;
    friend class mmMultiRace;
    friend class mmMultiBlitz;
    friend class mmMultiCircuit;
    friend class mmMultiCR;

    // MOD (NOT vanilla): public read accessor so mmHUD's -fakehud dynamic leaderboard can reach the route
    // (Waypoints itself stays private; this just exposes a read-only pointer).
    mmWaypoints* GetWaypoints() const
    {
        return Waypoints;
    }

    // ??0mmHudMap@@QAE@XZ
    mmHudMap();

    // ??1mmHudMap@@UAE@XZ | inline
    ~mmHudMap() override;

    // ?Activate@mmHudMap@@QAEXXZ
    void Activate();

#ifdef ARTS_DEV_BUILD
    // ?AddWidgets@mmHudMap@@UAEXPAVBank@@@Z
    void AddWidgets(Bank* bank) override;
#endif

    // ?Cull@mmHudMap@@UAEXXZ
    void Cull() override;

    // ?Cycle@mmHudMap@@QAEXXZ
    void Cycle();

    // ?Deactivate@mmHudMap@@QAEXXZ
    void Deactivate();

    // ?DrawMisc@mmHudMap@@QAEXXZ
    void DrawMisc();

    // ?GetClass@mmHudMap@@UAEPAVMetaClass@@XZ
    MetaClass* GetClass() override;

    // ?Init@mmHudMap@@QAEXPAVasCamera@@PAVMatrix34@@PAVmmHUD@@PAVmmGame@@PAD@Z
    void Init(asCamera* camera, Matrix34* transform, mmHUD* hud, mmGame* game, char* name);

    // ?RegisterCopsnRobbers@mmHudMap@@QAEXPAPAVVector3@@@Z
    void RegisterCopsnRobbers(Vector3** positions);

    // ?RegisterMisc@mmHudMap@@QAEXPAPAVVector3@@H@Z
    void RegisterMisc(Vector3** positions, i32 count);

    // ?RegisterOpponents@mmHudMap@@QAEXPAUOppIconInfo@@H@Z
    void RegisterOpponents(OppIconInfo* icons, i32 count);

    // ?ResChanged@mmHudMap@@QAEXXZ
    void ResChanged();

    // ?Reset@mmHudMap@@UAEXXZ
    void Reset() override;

    // ?SetMode@mmHudMap@@QAEXH@Z
    void SetMode(i32 mode);

    // ?ToggleFullScreen@mmHudMap@@QAEXXZ
    void ToggleFullScreen();

    // ?ToggleMapRes@mmHudMap@@QAEXXZ
    void ToggleMapRes();

    // ?Update@mmHudMap@@UAEXXZ
    void Update() override;

    void ToggleShowAllCops()
    {
        ShowAllCops ^= true;
    }

    i32 GetMode()
    {
        return Mode;
    }

    // ?DeclareFields@mmHudMap@@SAXXZ
    ARTS_EXPORT static void DeclareFields();

private:
    // ?BitmapToScreen@mmHudMap@@AAEHPAUPoint@@U2@@Z
    b32 BitmapToScreen(Point* point, Point size);

    // ?DrawClipped@mmHudMap@@AAEXPAVagiBitmap@@UPoint@@MMMM@Z
    void DrawClipped(agiBitmap* src, Point center, f32 width, f32 height, f32 src_x, f32 src_y);

    // ?DrawCops@mmHudMap@@AAEXXZ
    void DrawCops();

    // ?DrawCopsnRobbers@mmHudMap@@AAEXXZ
    void DrawCopsnRobbers();

    // ?DrawOpponents@mmHudMap@@AAEXXZ
    void DrawOpponents();

    // ?DrawOrientedBitmap@mmHudMap@@AAEXPAVMatrix34@@PAVagiBitmap@@@Z
    void DrawOrientedBitmap(Matrix34* matrix, agiBitmap* src);

    // MOD (upstream #74): fill a small hex-coloured square at the world position's minimap location — the tinted
    // marker for opponents 8..127 whose generated hex colour has no named arrow bitmap (matches the 3D icon).
    void DrawColoredMarker(Matrix34* matrix, u32 color);

    // ?DrawWaypoints@mmHudMap@@AAEXXZ
    void DrawWaypoints();

    // ?GetCurrentMap@mmHudMap@@AAEPAVagiBitmap@@XZ
    agiBitmap* GetCurrentMap();

    // ?WorldToBitmap@mmHudMap@@AAE?AUPoint@@PAVVector3@@@Z
    Point WorldToBitmap(Vector3* pos);

    [[deprecated("Use AIMAP")]] aiMap* AiMap;
    mmWaypoints* Waypoints;
    b32 ShowWaypoints; // gates DrawWaypoints; set true at construction
    Vector3* MiscPositions[100];
    i32 NumMiscPositions;
    Vector3* CnrPos1;
    Vector3* CnrPos2;
    Vector3* CnrPos3;
    b32 WideFov;
    i32 DashHidden; // set when SetMode toggled the cockpit dash off (mode 2)
    mmPlayer* Player;
    OppIconInfo* OppIcons;
    i32 WidthDiv160;  // CurrentPipe width / 160 (set in ResChanged)
    i32 HeightDiv32;  // CurrentPipe height / 32

    // 3 | Fullscreen
    i32 Mode;

    Matrix34* Transform;
    mmHUD* Hud;
    agiBitmap* Resolutions[2];
    agiBitmap* Current;
    i32 field_1FC;
    i32 field_200;
    i32 field_204;
    i32 field_208;
    i32 field_20C;
    i32 field_210;
    i32 field_214;
    i32 field_218;
    i16 NumOpps;
    i16 field_21E;
    Vector2 MinX;
    Vector2 MaxX;
    f32 ScaleX;
    f32 ScaleY;
    i32 ViewportWidth;  // active camera viewport rect (pixels), set per-mode in SetMode
    i32 ViewportHeight;
    i32 ViewportX;
    i32 ViewportY;
    i32 MapSrcX;
    i32 MapSrcY;
    i32 MapWidth;
    i32 MapHeight;
    i32 MapDstX;
    i32 MapDstY;

    agiBitmap* Dot_Hideout;
    agiBitmap* Dot_Bank;
    agiBitmap* Dot_Gold;
    agiBitmap* Dot_Grey;
    agiBitmap* Dot_Yellow;
    agiBitmap* Dot_Finish;

    agiBitmap* Icon_Player;
    agiBitmap* Icon_Cop;

    agiBitmap* Icon_Blue;
    agiBitmap* Icon_Green;
    agiBitmap* Icon_Red;
    agiBitmap* Icon_Yellow;
    agiBitmap* Icon_Orange;
    agiBitmap* Icon_Purple;
    agiBitmap* Icon_Cyan;

#ifndef ARTS_STANDALONE
    static inline
#endif
        agiBitmap* Icon_Pink {};

    asCamera* Camera;
    b32 ShowAllCops;
    f32 WinViewportX;
    f32 WinViewportY;
    Callback* CullCallback;
    i32 TunePosX; // map blit origin + per-axis scale, used by WorldToBitmap
    i32 TunePosY;
    f32 TuneScaleX;
    f32 TuneScaleY;
    i32 NumTris; // count in the global Tris[] batch (oriented-triangle path)
    i16 DisableHudmap;
};

// check_size(mmHudMap, 0x2C8);  // de-ossify pass: asm-free (no asm field/data access; new_/delete_ are C++)

// ?Tris@@3PATagiVtx@@A
extern agiVtx Tris[30];
