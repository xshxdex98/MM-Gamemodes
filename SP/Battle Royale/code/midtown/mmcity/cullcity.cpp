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

define_dummy_symbol(mmcity_cullcity);

#include "cullcity.h"
#include "proplog.h" // PROPLOG: temporary MM2->MM1 prop bring-up instrumentation

#include "agi/dlptmpl.h"
#include "agi/getdlp.h"
#include "agi/pipeline.h"
#include "agi/rsys.h"
#include "agi/texdef.h"
#include "agi/texlib.h"
#include "arts7/camera.h"
#include "data7/mmx.h"
#include "agiworld/getmesh.h"
#include "agiworld/meshlight.h"
#include "agiworld/meshrend.h"
#include "agi/viewport.h"
#include "agiworld/meshset.h"
#include "agiworld/quality.h"
#include "agiworld/texsheet.h"
#include "anim.h"
#include "arts7/cullmgr.h"
#include "arts7/sim.h"
#include "pcwindis/setupdata.h"
#include "data7/memstat.h"
#include "data7/printer.h"
#include "memory/stub.h" // arts_operator_new
#include "localize/localize.h"
#include "mmcityinfo/state.h"
#include "mmgame/mod_wphunt.h" // MOD (NOT vanilla): skip circuit props in the SP "Waypoint Hunt" mode
#include "mmgame/mod_bomb.h"   // MOD (NOT vanilla): skip circuit props in the SP "Bomb Tag" mode too
#include "mmgame/mod_copsrobbers.h" // MOD (NOT vanilla): skip circuit props in the SP "Cops & Robbers" mode too
#include "mmgame/mod_battleroyale.h" // MOD (NOT vanilla): SP "Battle Royale" takes the CRUISE prop set instead
#include "mmdyna/bndtmpl.h"
#include "mmphysics/phys.h"
#include "stream/fsystem.h"
#include "stream/problems.h"
#include "stream/stream.h"
#include "vector7/const.h"
#include "vector7/randmath.h"

#include "agi/physlib.h"
#include "mmdyna/poly.h"

#include "cellrend.h"
#include "inst.h"
#include "instchn.h"
#include "loader.h"
#include "renderweb.h"
#include "sky.h"

#include "agiworld/texsort.h"
#include "arts7/bank.h"
#include "mmeffects/ptx.h"

#ifdef ARTS_DEV_BUILD
// Dev-bank "OrthoFix" software-renderer toggle (still defined in game.asm; AddWidgets is its last reader).
// ?OrthoFix@@3HA
ARTS_IMPORT extern i32 OrthoFix;
#endif

#include <cmath>
#include <cstdlib>
#include <cstring>

static constexpr i32 MAX_HIT_BANGERS = 80;
static constexpr i32 MAX_PARTICLES = 100;
static constexpr i32 CHICAGO_CELL_RUNWAY = 35;

mmCullCity* mmCullCity::Instance = nullptr;

// City-cull tunables and per-frame counters (asm: dd values / dd ? → 0).
f32 BoneScale = 1.2f;
i32 DisableUpper;
f32 EnvVel;
f32 FadeConstant;
f32 FadeScale;
Vector3 PlaneFudge;
#ifdef ARTS_DEV_BUILD
Stream* StaticLog;
#endif
i32 UsePixelFog;

// LodBias dev-bank slider value (asm: anonymous sym_6A8DD4 dd ? → 0), re-homed here. mmCullCity::Update
// pushes it into agiCurState each frame and the dev AddWidgets bank wires a UISlider onto its address
// (that still-asm reader gets EXTERN'd).
// ?LodBias@@3MA
f32 LodBias;

#ifdef ARTS_DEV_BUILD
i32 ambTriCount;
i32 bangerTriCount;
i32 carTriCount;
i32 facadeTriCount;
i32 pedTriCount;
#endif

#ifdef ARTS_DEV_BUILD
// Dev-bank fog/shadow colour-component sliders (asm: anonymous dd globals, re-homed here). The
// mmCullCity::AddWidgets dev bank wires UISliders onto their addresses; fix_fog packs the fog trio
// into mmCullCity::SkyColor and fix_shadow packs the shadow quad into ShadowColor.
// ?FogColorRed@@3HA
i32 FogColorRed;
// ?FogColorGreen@@3HA
i32 FogColorGreen;
// ?FogColorBlue@@3HA
i32 FogColorBlue;
// ?ShadowColorAlpha@@3HA
i32 ShadowColorAlpha = 0xFF;
// ?ShadowColorRed@@3HA
i32 ShadowColorRed;
// ?ShadowColorGreen@@3HA
i32 ShadowColorGreen;
// ?ShadowColorBlue@@3HA
i32 ShadowColorBlue;
#endif

// clang-format off
t_mmEnvSetup mmEnvSetup[4][4] {
    { // Morning
        {"sky_mc", "refl_mc", "shadmap_morneve",  0.002, 0.01,   0.0, 0x000000, 1.00, 1.00, 0.50},
        {"sky_mf", "refl_mf", "shadmap_day",      0.010, 0.01, 200.0, 0xBEB496, 1.00, 1.00, 0.75},
        {"sky_mr", "refl_mr", "shadmap_rainsnow", 0.000, 0.01, 500.0, 0x000000, 0.00, 0.00, 0.00},
        {"sky_ms", "refl_mr", "shadmap_rainsnow", 0.000, 0.01, 200.0, 0xFFFFFF, 0.00, 0.00, 0.00},
    },
    { // Noon
        {"sky_nc", "refl_nc", "shadmap_day",      0.010, 0.01,   0.0, 0x000000, 0.25, 0.70, 1.00},
        {"sky_nf", "refl_nf", "shadmap_day",      0.010, 0.01, 200.0, 0x82B4C3, 0.50, 0.85, 1.00},
        {"sky_nr", "refl_nr", "shadmap_rainsnow", 0.000, 0.01, 500.0, 0x000000, 0.50, 0.50, 0.50},
        {"sky_ns", "refl_nr", "shadmap_rainsnow", 0.000, 0.01, 200.0, 0xFFFFFF, 0.50, 0.50, 0.50},
    },
    { // Sunset
        {"sky_sc", "refl_sc", "shadmap_morneve",  0.002, 0.01,   0.0, 0x000000, 1.00, 0.75, 0.50},
        {"sky_sf", "refl_sf", "shadmap_day",      0.010, 0.01, 200.0, 0x5A283C, 1.00, 0.80, 0.65},
        {"sky_sr", "refl_sr", "shadmap_rainsnow", 0.000, 0.01, 500.0, 0x000000, 0.60, 0.50, 0.40},
        {"sky_ss", "refl_sr", "shadmap_rainsnow", 0.000, 0.01, 200.0, 0xFFFFFF, 0.60, 0.50, 0.40},
    },
    { // Night/Dark
        {"sky_dc", "refl_dc", "shadmap_nite",     0.000, 0.01,   0.0, 0x000000, 0.0, 0.0, 0.1},
        {"sky_df", "refl_df", "shadmap_nite",     0.000, 0.01, 300.0, 0x141414, 10.0f/255.0f, 10.0f/255.0f, 10.0f/255.0f},
        {"sky_dr", "refl_dr", "shadmap_nite",     0.000, 0.01, 500.0, 0x000000, 0.0, 0.0, 0.0},
        {"sky_ds", "refl_dr", "shadmap_nite",     0.000, 0.01, 200.0, 0xFFFFFF, 0.0, 0.0, 0.0},
    },
};
// clang-format on

#ifdef ARTS_DEV_BUILD
void mmRunwayLight::AddWidgets(Bank* /*arg1*/)
{}
#endif

f32 mmRunwayLight::Phase = 0.0f;

// Vertex template for the runway-light billboard card: one quad spanning x:[-1,1], y:[0,1].
static agiMeshCardVertex RunwayLightCard[4] {
    {-1.0f, 0.0f, 0.0f, 0.5f},
    {1.0f, 0.0f, 1.0f, 0.5f},
    {1.0f, 1.0f, 1.0f, 1.0f},
    {-1.0f, 1.0f, 0.0f, 1.0f},
};

mmRunwayLight::mmRunwayLight(aconst char* name, Vector3& start, Vector3& end)
{
    Start = start;
    End = end;

    f32 length = Start.Dist(End);
    Scale = length * 0.5f;

    // Roughly one light per 15 units of run, plus one.
    f32 light_count = static_cast<f32>(std::floor(length * 0.066666668f) + 1.0);

    f32 inv_count = 1.0f / light_count;
    Step.x = (End.x - Start.x) * inv_count;
    Step.y = (End.y - Start.y) * inv_count;
    Step.z = (End.z - Start.z) * inv_count;

    Texture = reinterpret_cast<i32>(as_raw GetPackedTexture(name, 0));

    Center.x = (Start.x + End.x) * 0.5f;
    Center.y = (Start.y + End.y) * 0.5f;
    Center.z = (Start.z + End.z) * 0.5f;

    NumLights = static_cast<i32>(light_count);

    MeshCard.Init(4, RunwayLightCard, 1, 1, 1);

    SetFlags(INST_FLAG_SHADOW | INST_FLAG_2000);

    InitMeshes("bluelight"_xconst, 0, nullptr, nullptr);

    // Normalize the world scale by the card mesh's modelling radius.
    Scale = Scale / GetMeshSet(3, 0)->Radius;
}

void ARTS_FASTCALL mmRunwayLight::FromMatrix(const Matrix34& /*matrix*/)
{}

Vector3& ARTS_FASTCALL mmRunwayLight::GetPos()
{
    return Center;
}

f32 ARTS_FASTCALL mmRunwayLight::GetScale()
{
    return Scale;
}

Matrix34& ARTS_FASTCALL mmRunwayLight::ToMatrix(Matrix34& out)
{
    out.Identity();
    out.m3 = Start;

    return out;
}

void ARTS_FASTCALL mmUpperInstance::Draw(i32 lod)
{
    if (DisableUpper)
        return;

    Matrix34 transform;
    Viewport()->SetWorld(ToMatrix(transform));

    agiMeshSet* mesh = GetResidentMeshSet(lod, 0, 0);

    if (mesh)
        mesh->DrawLit(StaticLighter, 1, nullptr);
}

void ARTS_FASTCALL mmRunwayLight::Draw(i32 /*lod*/)
{
    if (!(asRenderWeb::PassMask & 1))
        return;

    // One of every four lights is lit each frame, cycling by Phase — the classic runway "rabbit" chase.
    i32 lit_phase = static_cast<i32>(static_cast<f64>(Phase) * 4.0) & 3;

    Vector3 pos = Start;
    agiMeshSet::InitCards(MeshCard);

    for (i32 i = 0; i < NumLights; ++i)
    {
        if ((i & 3) == lit_phase)
        {
            agiCurState.SetTexture(reinterpret_cast<agiTexDef*>(Texture));
            agiMeshSet::DrawCard(pos, 1.0f, 0, 0xFFFFFFFF, 0);
        }
        else
        {
            agiCurState.SetTexture(nullptr);
            agiMeshSet::DrawCard(pos, 0.1f, 0, 0xFF000000, 0);
        }

        pos.x += Step.x;
        pos.y += Step.y;
        pos.z += Step.z;
    }
}

// fix_sun/fix_fill1/fix_fill2 turn a pitch/yaw angle pair (radians, from the lighting config) into a
// unit direction vector: dir = { cos(yaw)*cos(pitch), sin(pitch), sin(yaw)*cos(pitch) }. The original
// computes cos(pitch) once in double precision and reuses it for X and Z.

// ?fix_fill1@@YAXXZ
/*static*/ void fix_fill1()
{
    f64 cos_pitch = std::cos(static_cast<f64>(agiMeshLighterFill1Pitch));
    agiMeshLighterFill1.x = static_cast<f32>(std::cos(static_cast<f64>(agiMeshLighterFill1Yaw)) * cos_pitch);
    agiMeshLighterFill1.y = static_cast<f32>(std::sin(static_cast<f64>(agiMeshLighterFill1Pitch)));
    agiMeshLighterFill1.z = static_cast<f32>(std::sin(static_cast<f64>(agiMeshLighterFill1Yaw)) * cos_pitch);
}

// ?fix_fill2@@YAXXZ
/*static*/ void fix_fill2()
{
    f64 cos_pitch = std::cos(static_cast<f64>(agiMeshLighterFill2Pitch));
    agiMeshLighterFill2.x = static_cast<f32>(std::cos(static_cast<f64>(agiMeshLighterFill2Yaw)) * cos_pitch);
    agiMeshLighterFill2.y = static_cast<f32>(std::sin(static_cast<f64>(agiMeshLighterFill2Pitch)));
    agiMeshLighterFill2.z = static_cast<f32>(std::sin(static_cast<f64>(agiMeshLighterFill2Yaw)) * cos_pitch);
}

// ?fix_sun@@YAXXZ
/*static*/ void fix_sun()
{
    f64 cos_pitch = std::cos(static_cast<f64>(agiMeshLighterSunPitch));
    agiMeshLighterSun.x = static_cast<f32>(std::cos(static_cast<f64>(agiMeshLighterSunYaw)) * cos_pitch);
    agiMeshLighterSun.y = static_cast<f32>(std::sin(static_cast<f64>(agiMeshLighterSunPitch)));
    agiMeshLighterSun.z = static_cast<f32>(std::sin(static_cast<f64>(agiMeshLighterSunYaw)) * cos_pitch);
}

// fix_clip mirrors agiRQ.FarClip onto the camera and derives the distance-fade scale/constant from it.
// Constants from the asm: dbl_61CC90 = 0.8, dbl_61CC98 = 1.0, flt_61CCA0 = 255, flt_61CCA4 = -255.
// ?fix_clip@@YAXXZ
void fix_clip()
{
    mmCullCity::GetInstance()->Camera->Float80() = agiRQ.FarClip;

    f32 v = (agiRQ.FarClip <= ObjectMaxDist) ? agiRQ.FarClip : ObjectMaxDist;
    f64 v_scaled = v * 0.8;
    f64 q = 1.0 / (v - v_scaled);
    FadeScale = static_cast<f32>(q * -255.0f);
    FadeConstant = static_cast<f32>(q * v_scaled * 255.0f - (-255.0f));
}

void parseRGB(u32& out); // forward decl (defined below) for parseARGB

// ?parseARGB@@YAXAAI@Z
/*static*/ void parseARGB(u32& out)
{
    // Alpha is the first token; the remaining three (R,G,B) are consumed by parseRGB.
    i32 alpha = std::atoi(strtok(nullptr, ",\r\n"));
    parseRGB(out);
    out |= alpha << 24;
}

// ?parseFloat@@YAXAAM@Z
/*static*/ void parseFloat(f32& out)
{
    // Continues the caller's strtok sequence; delimiter is comma/CR/LF (asm: off_63E4E0 -> ",\r\n").
    out = static_cast<f32>(std::atof(strtok(nullptr, ",\r\n")));
}

// ?parseRGB@@YAXAAI@Z
/*static*/ void parseRGB(u32& out)
{
    i32 r = std::atoi(strtok(nullptr, ",\r\n"));
    i32 g = std::atoi(strtok(nullptr, ",\r\n"));
    i32 b = std::atoi(strtok(nullptr, ",\r\n"));
    out = (r << 16) | (g << 8) | b;
}

// Parse three whitespace-separated floats (via the strtok-based parseFloat) into a Vector3.
// ?parseVector3@@YAXAAVVector3@@@Z
void parseVector3(Vector3& out)
{
    parseFloat(out.x);
    parseFloat(out.y);
    parseFloat(out.z);
}

// Configure the renderer for the active time-of-day + weather: load the sky/sphere/shadow textures for
// the current mmEnvSetup cell, set up the environment-map matrix, seed the per-time-of-day sun/fill light
// angles and per-weather particle/friction state, optionally override all of it from tune/lighting.csv,
// then push the resulting sky color to the camera/viewport and relight the world. Transcribed 1:1 from the
// binary; the IDA dump's friendly field names map to: SunHeading->agiMeshLighterSunYaw (etc.),
// SnowFrictionStart->SnowFrictionMax, SnowTotalElapsed->SnowFrictionStartTime, SpewRateLimit->SpewTimeLimit.
void mmCullCity::InitTimeOfDayAndWeather()
{
    i32 time_of_day = static_cast<i32>(MMSTATE.TimeOfDay);
    i32 weather = static_cast<i32>(MMSTATE.Weather);
    t_mmEnvSetup* env = &mmEnvSetup[time_of_day][weather];

    // Texture parameters reused for all three loads; a function-local static (the binary lazily constructs
    // it once and registers an atexit destructor — exactly MSVC's local-static codegen).
    static agiTexParameters BackgroundTexParams;

    // --- Shadow map ---
    BackgroundTexParams.Flags = 6;
    if (agiCurState.GetMaxTextures() > 1)
        BackgroundTexParams.Flags = 0x86;
    strcpy(BackgroundTexParams.Name, env->ShadowMap);
    _strupr(BackgroundTexParams.Name);
    agiTexLib.Add(BackgroundTexParams);
    ShadowMap = as_raw GetPackedTexture(xconst(env->ShadowMap), 0);
    if (!ShadowMap)
        Quitf("Shadow map '%s' is missing.", env->ShadowMap);
    ShadowMap->Tex.Props |= 4u;

    // --- Sphere map ---
    strcpy(BackgroundTexParams.Name, env->SphereMap);
    _strupr(BackgroundTexParams.Name);
    agiTexLib.Add(BackgroundTexParams);
    SphereMap = as_raw GetPackedTexture(xconst(env->SphereMap), 0);
    if (!SphereMap)
        Quitf("Sphere map '%s' is missing.", env->SphereMap);
    SphereMap->Tex.Props |= 2u;

    // --- Sky backdrop ---
    BackgroundTexParams.Flags &= ~0x80u;
    strcpy(BackgroundTexParams.Name, env->Sky);
    _strupr(BackgroundTexParams.Name);
    agiTexLib.Add(BackgroundTexParams);
    agiTexDef* sky_texture = as_raw GetPackedTexture(xconst(env->Sky), 0);
    if (!sky_texture)
        Quitf("Backdrop texture '%s' is missing.", env->Sky);
    Sky.SetTexture(sky_texture);

    // Environment-map matrix (sky height scales the basis; m1 is a 0.1x diagonal blend).
    EnvVel = env->EnvVel;
    f32 sky_height = env->SkyHeight;
    EnvMatrix.m0.Set(sky_height, 0.0f, 0.0f);
    f32 sky_height_blend = static_cast<f32>(sky_height * 0.1);
    EnvMatrix.m1.Set(sky_height_blend, sky_height_blend, 0.0f);
    EnvMatrix.m2.Set(0.0f, sky_height, 0.0f);
    Sky.RotationSpeed = EnvVel * 0.5f;

    // Default lighting angles (radians); per-time-of-day cases tweak the sun pitch + min light below.
    agiMeshLighterSunYaw = 0.0f;
    agiMeshLighterFill1Yaw = -2.5f;
    agiMeshLighterFill2Yaw = 2.5f;
    agiMeshLighterFill1Pitch = 0.44999999f;
    agiMeshLighterFill2Pitch = 0.5f;
    agiMeshLighterMin = 0.5f;

    SkyColor = env->SkyColor;
    FogEnd = env->FogEnd;
    UseFogEnd2 = 0;
    FogEnd2 = 0.25f;

    mmInstance::ShowLights = 0;
    mmSky::Color = static_cast<u32>(-1);
    SphMapColor = static_cast<u32>(-1);
    DisableFogOnAlphaGlow = 0;
    if (!GetRendererInfo().AdditiveBlending)
        SphMapColor = 0;
    UsePixelFog = (GetRendererInfo().SpecialFlags >> 4) & 1;

    switch (time_of_day)
    {
        case 0:
            agiMeshLighterSunPitch = 0.69999999f;
            mmSky::Color = 0xFFC0C0C0;
            break;
        case 1:
            agiMeshLighterSunPitch = 1.3962635f;
            agiMeshLighterMin = 0.75f;
            break;
        case 2:
            agiMeshLighterSunPitch = 2.6179938f;
            mmInstance::ShowLights = 1;
            DisableFogOnAlphaGlow = 1;
            break;
        case 3:
            mmInstance::DynamicLighter = agiConeLighter;
            agiMeshLighterMin = 0.5f;
            mmInstance::ShowLights = 1;
            DisableFogOnAlphaGlow = 1;
            break;
        default: break;
    }

    Particles.ClearNodeFlag(1);
    EnableSlide = 1;
    switch (weather)
    {
        case 0:
            WeatherFriction = 1.0f;
            break;
        case 1:
            WeatherFriction = 1.0f;
            DisableFogOnAlphaGlow = 0;
            break;
        case 2:
            WeatherFriction = RainFriction;
            BirthRule = &RainBirthRule;
            RainBirthRule.SpewTimeLimit = 0.0f;
            Particles.SetNodeFlag(1);
            break;
        case 3:
            EnableSlide = 0;
            WeatherFriction = SnowFrictionMax;
            SnowFrictionStartTime = ARTSPTR->GetElapsed();
            BirthRule = &SnowBirthRule;
            SnowBirthRule.SpewTimeLimit = 0.0f;
            Particles.SetNodeFlag(1);
            break;
        default: break;
    }

    // Optional override of all the lighting values from tune/lighting.csv (matched on time-of-day + weather).
    {
        Ptr<Stream> stream {as_ptr arts_fopen("tune/lighting.csv"_xconst, "r"_xconst)};
        if (stream)
        {
            char line[256];
            arts_fgets(line, 256, stream.get()); // skip the header row
            if (arts_fgets(line, 256, stream.get()))
            {
                bool found = false;
                do
                {
                    i32 row_time = atoi(strtok(line, ",\r\n"));
                    i32 row_weather = atoi(strtok(nullptr, ",\r\n"));
                    if (row_time == time_of_day && row_weather == weather)
                    {
                        found = true;
                        break;
                    }
                } while (arts_fgets(line, 256, stream.get()));

                if (found)
                {
                    Displayf("Pulling lighting info from file...");
                    parseFloat(agiMeshLighterSunYaw);
                    parseFloat(agiMeshLighterSunPitch);
                    parseVector3(agiMeshLighterSunColor);
                    parseFloat(agiMeshLighterFill1Yaw);
                    parseFloat(agiMeshLighterFill1Pitch);
                    parseVector3(agiMeshLighterFill1Color);
                    parseFloat(agiMeshLighterFill2Yaw);
                    parseFloat(agiMeshLighterFill2Pitch);
                    parseVector3(agiMeshLighterFill2Color);
                    parseVector3(agiMeshLighterAmbient);
                    FogEnd = static_cast<f32>(atoi(strtok(nullptr, ",\r\n")));
                    parseRGB(SkyColor);
                    parseARGB(ShadowColor);
                }
            }
        }
    }

    // Push the (possibly overridden) sky color to the camera + viewport as the background clear color.
    // 1/255 as the binary stores it (bit-exact double; keep the literal, do NOT use 1.0/255.0).
    constexpr f64 kInv255 = 0.00392156862745098;
    u32 sky_color = SkyColor;
    Vector3 bg_color;
    bg_color.x = static_cast<f32>(static_cast<f64>((sky_color >> 16) & 0xFF) * kInv255);
    bg_color.y = static_cast<f32>(static_cast<f64>((sky_color >> 8) & 0xFF) * kInv255);
    bg_color.z = static_cast<f32>(static_cast<f64>(sky_color & 0xFF) * kInv255);
    Camera->BackgroundColor() = bg_color;
    RenderWeb.Viewport->SetBackground(bg_color);

    Particles.SetTexture((weather != 3) ? "fxparticle02"_xconst : "particles"_xconst);
    Particles.SetBirthRule(BirthRule);
    agiMeshLighterConeRange2 = FogEnd * FogEnd;

    fix_sun();
    fix_fill1();
    fix_fill2();
    fix_lighting();
    fix_clip();
    RelightEverything();
    agiMeshLighterUpdateColors();
    UseMMX = HaveMMX;
}

// ?ShowRenderStats@@YAXXZ
/*static*/ void ShowRenderStats()
{
    Statsf("Big:%-4dOverflow:%-4dNoPool:%-4dEnvMap:%d", agiTexSorter::BigPoolFlushes,
        agiTexSorter::OverflowFlushes, agiTexSorter::OutOfPoolFlushes, EnvMapFlushes);
    Statsf("GeoCalls:%-4dTris:%-4d", agiTexSorter::GeometryCalls, agiTexSorter::TotalTris);
    Statsf("Upper:%-4d Pass1:%-4d Pass2:%-4d Pass3:%-4d Pass4:%-4d = %d", upperCount, pass1Count, pass2Count,
        pass3Count, pass4Count, pass1Count + pass2Count + pass3Count + pass4Count);
    Statsf("Bang:%-4dFacd%-4dCrMdl:%-4dAmbi:%-4dPed:%-4d = %d", bangerTriCount, facadeTriCount, carTriCount,
        ambTriCount, pedTriCount, pedTriCount + ambTriCount + carTriCount + facadeTriCount + bangerTriCount);
    Statsf("Max Occ: %d in room %d", WorstCount, WorstRoom);
    WorstCount = 0;
    Statsf("OpenAreas:%-4d/%-4d Roads:%-4d/%-4d Intersections:%-4d/%-4d", CellTypeCount[0], CellTriCount[0],
        CellTypeCount[1], CellTriCount[1], CellTypeCount[2], CellTriCount[2]);

    CellTriCount[0] = 0;
    CellTriCount[1] = 0;
    CellTriCount[2] = 0;
    CellTypeCount[0] = 0;
    CellTypeCount[1] = 0;
    CellTypeCount[2] = 0;
    agiTexSorter::BigPoolFlushes = 0;
    agiTexSorter::OverflowFlushes = 0;
    agiTexSorter::OutOfPoolFlushes = 0;
    agiTexSorter::GeometryCalls = 0;
    agiTexSorter::TotalTris = 0;
    EnvMapFlushes = 0;
    upperCount = 0;
    pass4Count = 0;
    pass3Count = 0;
    pass2Count = 0;
    pass1Count = 0;
    pedTriCount = 0;
    ambTriCount = 0;
    carTriCount = 0;
    facadeTriCount = 0;
    bangerTriCount = 0;
}

void mmCullCity::Cull()
{
    if (FogEnd == 0.0f || agiCurState.GetDrawMode() == agiDrawDepth)
    {
        agiCurState.SetFogMode(agiFogMode::None);
        agiMeshSet::SetFog(0.0, 0);
    }
    else
    {
        agiCurState.SetFogMode(UsePixelFog ? agiFogMode::Pixel : agiFogMode::Vertex);
        agiCurState.SetFogColor(SkyColor);

        f32 fog_end = FogEnd;

        if (!agiCurState.GetSoftwareRendering())
            fog_end = std::min(fog_end, agiRQ.FarClip);

        if (UsePixelFog)
        {
            agiMeshSet::SetFog(0.0f, 0);
            agiCurState.SetFogStart(1.0f);
            agiCurState.SetFogEnd(fog_end);
        }
        else if (UseFogEnd2)
        {
            agiMeshSet::SetFog(FogEnd2, UseFogEnd2);
        }
        else
        {
            agiMeshSet::SetFog(fog_end, 0);
        }
    }
}

static agiMeshCardVertex RainMeshCard[4] {
    {-0.1f, 2.0f, 0.4f, 1.0f},
    {-0.1f, -2.0f, 0.4f, 0.0f},
    {0.1f, -2.0f, 0.6f, 0.0f},
    {0.1f, 2.0f, 0.6f, 1.0f},
};

void mmCullCity::Init(char* name, asCamera* camera)
{
    IsSnowing = MMSTATE.Weather == mmWeather::Snow;
    CityName = name;

    TEXSHEET.SetUseAlternate((MMSTATE.TimeOfDay == mmTimeOfDay::Sunset) || (MMSTATE.TimeOfDay == mmTimeOfDay::Night));

    switch (MMSTATE.Weather)
    {
        case mmWeather::Rain: TextureSuffix = "_fall"_xconst; break;
        case mmWeather::Snow: TextureSuffix = "_win"_xconst; break;
        default: TextureSuffix = nullptr; break;
    }

    StaticLog = as_raw arts_fopen(arts_formatf<64>("%s_static.csv", name), "w");

    Loader()->BeginTask(LOC_STRING(MM_IDS_LOADING_CITY_LAYOUT));

    DLPTemplate* city_dlp = nullptr;
    DLPTemplate* lm_dlp = nullptr;

    if (DevelopmentMode)
    {
        city_dlp = GetDLPTemplate(arts_formatf<128>("%scity", name));
        lm_dlp = GetDLPTemplate(arts_formatf<128>("%slm", name));
    }

    ARTS_MEM_STAT("mmCullCity::Init");

    InitProblems();

    Camera = camera;
    AddChild(&BangerDataManager);
    AddChild(&BangerActiveManager);
    AddChild(&BangerManager);
    AddChild(&field_34AF0);
    AddChild(&PHYS);
    AddChild(&RenderWeb);
    AddChild(&Particles);

    Particles.Init(
        MAX_PARTICLES, 4, 4, 4, (MMSTATE.Weather == mmWeather::Rain) ? RainMeshCard : agiMeshSet::DefaultQuad);

    SnowBirthRule.SetName("SnowRule");
    AddChild(&SnowBirthRule);
    SnowBirthRule.Load();

    RainBirthRule.SetName("RainRule");
    AddChild(&RainBirthRule);
    RainBirthRule.Load();

    BirthRule = nullptr;

    Sky.Init("mmsky"_xconst);
    Loader()->EndTask();

    {
        ARTS_MEM_STAT("mmCullCity.WEB");
        RenderWeb.Load(name, 1);
    }

    HitIdBound = RenderWeb.HitIdBound;
    BuildingChain.Init(RenderWeb.MaxCells);
    ObjectsChain.Init(RenderWeb.MaxCells);
    ShadowChain.Init(RenderWeb.MaxCells);

    InitObjectDetail();

    StartOfBangers = static_cast<mmInstance*>(mmInstanceHeap.GetHead());

    LoadBangers(name);

    // Original (retail) game-mode-specific ambient props.
    switch (MMSTATE.GameMode)
    {
        case mmGameMode::Cruise: LoadBangers(arts_formatf<64>("%s_roam", name)); break;
        case mmGameMode::Checkpoint: LoadBangers(arts_formatf<64>("%s_r%d", name, MMSTATE.EventId)); break;
        case mmGameMode::CnR: LoadBangers(arts_formatf<64>("%s_cops", name)); break;
        case mmGameMode::Circuit:
            // MOD (NOT vanilla): in the custom modes (Waypoint Hunt / Bomb Tag / Cops & Robbers) skip the circuit's
            // decorative props (CHICAG_C<N>.BNG — race gates/banners) so the arena isn't cluttered. Vanilla loads them.
            //
            // MOD (NOT vanilla): Battle Royale goes further and takes the CRUISE prop set instead. Those
            // circuit props are not only clutter here, they are the physical roadblocks that wall off the side
            // streets to keep you on the race route — exactly the wrong thing for a mode whose arena is a
            // random square of open city. Loading `%s_roam` in their place gives the same free-roam city
            // Cruise mode has, which is what the mode wants, without leaving the Circuit pipeline (and so
            // without losing the AI opponents, which only the race data spawns).
            //
            // NOTE: Time Attack is deliberately NOT in either list — its circuit IS the track, so it keeps the
            // race dressing.
            if (BattleRoyale::Active())
                LoadBangers(arts_formatf<64>("%s_roam", name));
            else if (!WaypointHunt::Active() && !BombTag::Active() && !CopsRobbers::Active())
                LoadBangers(arts_formatf<64>("%s_c%d", name, MMSTATE.EventId));
            break;
        case mmGameMode::Blitz: LoadBangers(arts_formatf<64>("%s_b%d", name, MMSTATE.EventId)); break;
    }

    // Open1560 extension (Props-in-AmaPro): additional condition-specific prop sets, loaded on top.
    switch (MMSTATE.Difficulty)
    {
        case mmSkillLevel::Amateur: LoadBangers(arts_formatf<64>("%s_amateur", name)); break;
        case mmSkillLevel::Professional: LoadBangers(arts_formatf<64>("%s_pro", name)); break;
    }

    switch (MMSTATE.TimeOfDay)
    {
        case mmTimeOfDay::Morning: LoadBangers(arts_formatf<64>("%s_morning", name)); break;
        case mmTimeOfDay::Noon: LoadBangers(arts_formatf<64>("%s_noon", name)); break;
        case mmTimeOfDay::Sunset: LoadBangers(arts_formatf<64>("%s_sunset", name)); break;
        case mmTimeOfDay::Night: LoadBangers(arts_formatf<64>("%s_night", name)); break;
    }

    switch (MMSTATE.Weather)
    {
        case mmWeather::Sun: LoadBangers(arts_formatf<64>("%s_sun", name)); break;
        case mmWeather::Fog: LoadBangers(arts_formatf<64>("%s_fog", name)); break;
        case mmWeather::Rain: LoadBangers(arts_formatf<64>("%s_rain", name)); break;
        case mmWeather::Snow: LoadBangers(arts_formatf<64>("%s_snow", name)); break;
    }

    switch (MMSTATE.InputType)
    {
        case mmInputType::Mouse: LoadBangers(arts_formatf<64>("%s_mouse", name)); break;
        case mmInputType::Keyboard: LoadBangers(arts_formatf<64>("%s_keyboard", name)); break;
        case mmInputType::Joystick: LoadBangers(arts_formatf<64>("%s_joystick", name)); break;
        case mmInputType::Gamepad: LoadBangers(arts_formatf<64>("%s_gamepad", name)); break;
        case mmInputType::Wheel2Axis: LoadBangers(arts_formatf<64>("%s_wheel", name)); break;
    }

    EndOfBangers = new mmYInstance();

    LoadFacades(name);

    EnableSphereCull = CHICAGO;

    if (CHICAGO)
    {
        Vector3 pos_1 = {995.782, 0.173, 1188.804};
        Vector3 pos_2 = {995.782, 0.173, 742.411};
        Vector3 pos_3 = {1015.383, 0.173, 1188.805};
        Vector3 pos_4 = {1015.383, 0.173, 742.411};

        BuildingChain.Parent(new mmRunwayLight("fxltglow"_xconst, pos_1, pos_2), CHICAGO_CELL_RUNWAY);
        BuildingChain.Parent(new mmRunwayLight("fxltglow"_xconst, pos_3, pos_4), CHICAGO_CELL_RUNWAY);
    }

    InitTimeOfDayAndWeather();

    if (IsSnowing)
        InitSnowTextures();

    BangerMgr()->Init(MAX_HIT_BANGERS);

    if (city_dlp && city_dlp->Release())
        Errorf("Someone is still holding a ref on the city's template");

    if (lm_dlp)
        lm_dlp->Release();

    CullMgr()->AddPage(ShowRenderStats);

    if (StaticLog)
    {
        delete StaticLog;
    }
}

void mmCullCity::InitSnowTextures()
{
    // Two passes: pass 1 counts the snowable textures and allocates the parallel arrays; pass 2 fills
    // them with each destination texture, its shared "SNOW" overlay source, and the integer width/height
    // ratios used to tile the overlay across the (usually larger) destination.
    for (i32 state = 1; state <= 2; ++state)
    {
        SnowTextureCount = 0;

        for (i32 i = 0; i < TEXSHEET.GetPropCount(); ++i)
        {
            agiTexProp* prop = TEXSHEET.GetProp(i);

            if (!(prop->Flags & agiTexProp::Snowable))
                continue;

            agiTexDef* texture = as_raw GetPackedTexture(prop->Name, 0);

            if (!texture)
                continue;

            if (state == 2)
            {
                SnowTexturesDst[SnowTextureCount] = texture;
                SnowTexturesSrc[SnowTextureCount] = as_raw GetPackedTexture("SNOW"_xconst, 0);

                if (agiTexDef* source = SnowTexturesSrc[SnowTextureCount])
                {
                    ShowTextureWidthRatios[SnowTextureCount] =
                        static_cast<i8>(SnowTexturesDst[SnowTextureCount]->GetWidth() / source->GetWidth());

                    if (!ShowTextureWidthRatios[SnowTextureCount])
                        ShowTextureWidthRatios[SnowTextureCount] = 1;

                    SnowTextureHeightRatios[SnowTextureCount] =
                        static_cast<i8>(SnowTexturesDst[SnowTextureCount]->GetHeight() / source->GetHeight());

                    if (!SnowTextureHeightRatios[SnowTextureCount])
                        SnowTextureHeightRatios[SnowTextureCount] = 1;
                }
            }

            ++SnowTextureCount;
        }

        if (state == 1)
        {
            SnowTexturesDst = new agiTexDef*[SnowTextureCount];
            SnowTexturesSrc = new agiTexDef*[SnowTextureCount];
            ShowTextureWidthRatios = new i8[SnowTextureCount];
            SnowTextureHeightRatios = new i8[SnowTextureCount];
        }
    }

    Displayf("%d snow textures detected.", SnowTextureCount);

    CurrentSnowTexture = 0;

    // Sunset/Night start fully snowed-in: prime the per-frame fade so the snow is already settled.
    if (MMSTATE.TimeOfDay == mmTimeOfDay::Night)
    {
        for (i32 i = 0; i < 10000; ++i)
            UpdateSnowTextures();
    }
}

void mmCullCity::UpdateSnowTextures()
{
    if (!SnowTextureCount)
        return;

    SnowFrictionMax = 0.75f;
    SnowFrictionMin = 0.5f;
    SnowFrictionBlendSpeed = 60.0f;

    // Road friction eases from 0.75 down to 0.5 over the first 60s of a fresh snowfall.
    f32 since_start = Sim()->GetElapsed() - SnowFrictionStartTime;

    if (since_start < 60.0f)
        WeatherFriction = 0.75f - (1.0f - (60.0f - since_start) * 0.016666668f) * 0.25f;
    else
        WeatherFriction = 0.5f;

    agiTexDef* source = SnowTexturesSrc[CurrentSnowTexture];
    agiTexDef* dest = SnowTexturesDst[CurrentSnowTexture];

    agiTexLock src_lock;
    agiTexLock dst_lock;

    // Each frame splats one random pixel of the "SNOW" overlay across a tile grid of the destination
    // texture, gradually whitening it. The grid is sized by the precomputed dst/src dimension ratios.
    if (source && dest && source->Lock(src_lock))
    {
        if (dest->Lock(dst_lock))
        {
            i32 src_x = (static_cast<i32>(src_lock.Width) - 1) & irand();
            i32 src_y = (static_cast<i32>(src_lock.Height) - 1) & irand();

            if (src_x < static_cast<i32>(dst_lock.Width) && src_y < static_cast<i32>(dst_lock.Height))
            {
                i32 src_w = static_cast<i32>(src_lock.Width);
                i32 src_h = static_cast<i32>(src_lock.Height);
                i32 height_ratio = SnowTextureHeightRatios[CurrentSnowTexture];
                i32 width_ratio = ShowTextureWidthRatios[CurrentSnowTexture];

                if (src_lock.ColorModel->PixelSize == 2)
                {
                    const u16* src_pixel = reinterpret_cast<const u16*>(
                        static_cast<char*>(src_lock.Surface) + 2 * src_x + src_lock.Pitch * src_y);

                    for (i32 ty = 0; ty < height_ratio; ++ty)
                    {
                        for (i32 tx = 0; tx < width_ratio; ++tx)
                        {
                            i32 x = src_x + src_w * tx;
                            *reinterpret_cast<u16*>(static_cast<char*>(dst_lock.Surface) + 2 * x +
                                dst_lock.Pitch * (src_y + src_h * ty)) = *src_pixel;
                        }
                    }
                }
                else
                {
                    const u8* src_pixel =
                        static_cast<const u8*>(src_lock.Surface) + src_x + src_lock.Pitch * src_y;

                    for (i32 ty = 0; ty < height_ratio; ++ty)
                    {
                        for (i32 tx = 0; tx < width_ratio; ++tx)
                        {
                            i32 x = src_x + src_w * tx;
                            *(static_cast<u8*>(dst_lock.Surface) + dst_lock.Pitch * (src_y + src_h * ty) + x) =
                                *src_pixel;
                        }
                    }
                }
            }

            dest->Unlock(dst_lock);
        }

        source->Unlock(src_lock);
    }

    if (++CurrentSnowTexture == SnowTextureCount)
        CurrentSnowTexture = 0;
}

void mmCullCity::Update()
{
    if (!ARTSPTR->IsFullUpdate())
    {
        Errorf("Hey!  Some hoser is oversampling.");
        return;
    }

    if (RenderWeb.Debug)
        agiRQ.TexturedSky = 0;
    if (!dxiInfo[dxiRendererChoice].SmoothAlpha)
        agiRQ.EnvMap = 0;

    CULLMGR->DeclareCullable(this);

    if (ARTSPTR->IsPaused())
    {
        // While paused, suspend particle emission (weather >= 2 = rain/snow) across the node update.
        if (static_cast<i32>(MMSTATE.Weather) >= 2)
            Particles.DeactivateNode();
        asNode::Update();
        if (static_cast<i32>(MMSTATE.Weather) >= 2)
            Particles.ActivateNode();
    }
    else
    {
        f32 seconds = ARTSPTR->GetUpdateDelta();
        EnvMatrix.m3.x = seconds * EnvVel + EnvMatrix.m3.x;
        EnvMatrix.m3.y = EnvMatrix.m3.y - seconds * EnvVel * -2.0f;
        mmRunwayLight::Phase = seconds + mmRunwayLight::Phase;

        if (static_cast<i32>(MMSTATE.Weather) == 3)
        {
            Vector3 wind;
            wind.x = static_cast<f32>(std::sin(static_cast<double>(ARTSPTR->GetElapsed()))) * 2.0f;
            wind.y = 0.0f;
            wind.z = 0.0f;
            Particles.SetWind(wind);
            UpdateSnowTextures();
        }

        if (Particles.IsNodeActive())
        {
            Vector3 offset;
            offset.x = 0.0f;
            offset.y = 2.0f;
            offset.z = -10.0f;
            offset.Dot(offset, *Camera->GetCameraMatrix());
            BirthRule->Position = offset;
        }

        mmAnimInstState::PreUpdate(seconds);
        asNode::Update();
    }

    if (Particles.IsNodeActive())
    {
        i16 hit_id = GetHitId(Camera->GetCameraMatrix()->m3);
        if ((GetRoomFlags(hit_id) & 1) == 0)
        {
            // PATCH (reimpl): silently skip when the particle list is full instead of Abortf-ing
            // (the pre-patch binary aborted on PtxCount == 64).
            if (RenderWeb.PtxCount != 64)
                RenderWeb.Particles[RenderWeb.PtxCount++] = &Particles;
        }
    }

    agiCurState.SetLodBias(LodBias);
}

void mmCullCity::InitObjectDetail()
{
    // Particle density scales with the object/terrain-detail quality level
    // (agiRQ.TerrainQuality, 0=low .. 3=very high).
    static const f32 ParticleMultiplierTable[4] = {0.25f, 0.5f, 0.75f, 1.0f};

    EnableSubClip = 0;
    ParticleMultiplier = ParticleMultiplierTable[agiRQ.TerrainQuality];
    fix_clip();
}

void mmCullCity::ReparentObject(mmInstance* inst)
{
    if (asPortalCell* cell = RenderWeb.GetStartCell(inst->GetPos(), 0, nullptr))
    {
        if (inst->ChainId == -1)
        {
            ObjectsChain.Parent(inst, cell->CellIndex);
        }
        else if (i16 cell_id = cell->CellIndex; cell_id != inst->ChainId)
        {
            ObjectsChain.Reparent(inst, cell_id);
        }
    }
}

b32 mmCullCity::IsPolyWater(mmPolygon* poly)
{
    if (!poly)
        return 0;

    if (poly->MtlIndex == 0)
        return 0;

    // 0x44268000 is the bit pattern of 666.0f - the sentinel friction value used to tag water surfaces.
    static constexpr f32 kWaterFrictionSentinel = 666.0f;
    agiPhysParameters& params = agiPhysLib[poly->MtlIndex];

    return (params.Friction == kWaterFrictionSentinel) ? 1 : 0;
}

i16 mmCullCity::GetHitId(Vector3& pos)
{
    if (asPortalCell* cell = RenderWeb.GetStartCell(pos, nullptr, nullptr))
        return static_cast<i16>(cell->CellIndex);

    return 0;
}

i16 mmCullCity::GetRoomFlags(i16 cell_id)
{
    if (asPortalCell* cell = RenderWeb.GetCell(cell_id))
        return static_cast<mmCellRenderer*>(cell->CellRenderer)->RoomFlags;

    return 0;
}

void mmCullCity::ToggleSky()
{
    agiRQ.TexturedSky ^= 1;
}

void mmCullCity::RelightEverything()
{
    BuildingChain.RelightEverything();

    for (i32 i = 0; i < RenderWeb.MaxCells; ++i)
    {
        if (asPortalCell* cell = RenderWeb.GetCell(i))
        {
            if (mmCellRenderer* renderer = static_cast<mmCellRenderer*>(cell->CellRenderer))
                renderer->Relight();
        }
    }
}

void mmCullCity::Reset()
{
    asNode::Reset();

    // Directly iterating over the instance heep? EEK!
    for (mmInstance* inst = StartOfBangers; inst != EndOfBangers;
        inst = reinterpret_cast<mmInstance*>(reinterpret_cast<char*>(inst) + inst->SizeOf()))
    {
        if (inst->TestFlags(INST_FLAG_40) && !inst->TestFlags(INST_FLAG_UNHIT_BANGER) &&
            inst->SizeOf() == sizeof(mmUnhitBangerInstance))
        {
            inst->Reset();
        }
    }

    if (IsSnowing)
    {
        for (i32 i = 0; i < SnowTextureCount; ++i)
        {
            if (agiTexDef* tex = SnowTexturesDst[i])
            {
                tex->EndGfx();
                tex->SafeBeginGfx();
            }
        }

        if (MMSTATE.TimeOfDay == mmTimeOfDay::Night)
        {
            for (i32 i = 0; i < 10000; ++i)
                UpdateSnowTextures();
        }

        SnowFrictionStartTime = Sim()->GetElapsed();
    }

    Pipe()->Defragment();
}

static mem::cmd_param PARAM_conelighter {"conelighter", "Use agiConeLighter"};

struct BinaryFacade
{
    u16 Room;
    u16 Flags;
    Vector3 Start;
    Vector3 End;
    Vector3 Sides;
    f32 Scale;
};

// check_size(BinaryFacade, 0x2C);  // de-ossify pass: asm-free

void mmCullCity::LoadFacades(char* city_name)
{
    ARTS_MEM_STAT("mmCullCity facades");

    Loader()->BeginTask(LOC_STRING(MM_IDS_LOADING_FACADES));

    Ptr<Stream> stream = as_ptr OpenFile(city_name, "city", ".fcd", 0, nullptr, 0, "facade file");

    if (!stream)
    {
        Displayf("No facade file for '%s'", city_name);
        Loader()->EndTask(0.61f);
        return;
    }

    i32 count = 0;
    stream->Read(&count, sizeof(count));

    BinaryFacade fcd {};
    char facade_name[32];

    for (i32 i = 0; i < count; ++i)
    {
        stream->Read(&fcd, sizeof(fcd));

        char* p = facade_name;
        i32 ch;

        do
        {
            ch = stream->GetCh();
            *p++ = static_cast<char>(ch);
        } while (ch);

        AddInstance(fcd.Room, facade_name, nullptr, fcd.Flags, &fcd.Start, &fcd.End, &fcd.Sides, fcd.Scale);
    }

    Loader()->EndTask(0.61f);
}

void mmCullCity::AddInstance(
    i32 room, char* name, char* part, i32 flags, Vector3* start, Vector3* end, Vector3* sides, f32 scale)
{
    // Sailboats only exists in non-snowy weather
    if (!strcmp(name, "tpsailboat") && MMSTATE.Weather == mmWeather::Snow)
        return;

    if (flags & INST_INIT_FLAG_STATIC)
    {
        mmInstance* inst = nullptr;
        i32 is_valid = 0;

        if (flags & INST_INIT_FLAG_SHEAR)
        {
            auto* shear = new mmShearInstance();
            is_valid = shear->Init(name, *start, *end, scale, 0, nullptr);
            inst = shear;
        }
        else if (flags & INST_INIT_FLAG_BUILDING)
        {
            auto* building = new mmBuildingInstance();
            is_valid = building->Init(name, *start, *end, *sides);
            inst = building;

            if (flags & INST_INIT_FLAG_UPPER)
            {
                auto* upper = new mmUpperInstance();
                Vector3 zero_offset {};
                upper->Init(name, *start, *end, zero_offset, flags, "UPPER"_xconst);
                Matrix34 mat;
                upper->FromMatrix(inst->ToMatrix(mat));
                ObjectsChain.Parent(upper, 200);
            }
        }
        else
        {
            auto* facade = new mmFacadeInstance();
            is_valid = facade->InitFacade(name, *start, *end, scale, flags, *sides);
            inst = facade;
        }

        if (is_valid)
        {
            BuildingChain.Parent(inst, static_cast<i16>(room));
        }
        else
        {
            RegisterProblem("Missing STATIC instance", name, arts_formatf<32>("Group INST%02d", room));
        }
    }
    else
    {
        // Non-static: banger object
        mmBangerData* bng_data = BangerDataMgr()->GetBangerData(name, part);

        // PROPLOG: banger load entry + the data gate. If bngData==NULL no banger is ever created.
        PropLogf("[BANGER-ADD] name='%s' room=%d flags=0x%X pos=(%.2f,%.2f,%.2f) bngData=%s", name, room, flags,
            start ? start->x : 0.0f, start ? start->y : 0.0f, start ? start->z : 0.0f,
            bng_data ? "OK" : "NULL(NO BANGER CREATED!)");

        // Bluelight is a special effect handled elsewhere
        if (bng_data && strcmp(name, "bluelight"))
        {
            auto* banger = new mmUnhitBangerInstance();
            banger->Init(name, *start, *end, flags, part);

            // Trailer needs terrain collision
            if (!strcmp(name, "tp_trailer"))
                banger->Flags |= INST_FLAG_TERRAIN;
        }
    }
}

void fix_lighting()
{
    if (PARAM_conelighter)
    {
        mmInstance::DynamicLighter = agiConeLighter;
        mmInstance::StaticLighter = agiConeLighter;
        return;
    }

    switch (agiRQ.LightQuality)
    {
        case AGI_QUALITY_LOW:
            mmInstance::StaticLighter = nullptr;
            mmInstance::DynamicLighter = nullptr;
            break;
        case AGI_QUALITY_MEDIUM:
            mmInstance::DynamicLighter = agiMeshLighterQuarter;
            mmInstance::StaticLighter = agiMeshLighterQuarter;
            break;
        case AGI_QUALITY_HIGH:
            mmInstance::DynamicLighter = agiMeshLighterQuarter;
            mmInstance::StaticLighter = agiMeshLighterTriple;
            break;
        case AGI_QUALITY_VERY_HIGH:
            mmInstance::DynamicLighter = agiMeshLighterTriple;
            mmInstance::StaticLighter = agiMeshLighterTriple;
            break;

        default: Quitf("agiRQ.LightQuality = %d", agiRQ.LightQuality);
    }

    if (agiCurState.GetSoftwareRendering())
        mmInstance::StaticLighter = nullptr;
}

#ifdef ARTS_DEV_BUILD
// Packs the dev-bank fog colour sliders (R,G,B) into the cull-city's 24-bit SkyColor.
void fix_fog()
{
    mmCullCity::GetInstance()->SkyColor = (FogColorRed << 16) | (FogColorGreen << 8) | FogColorBlue;
}

// Packs the dev-bank shadow colour sliders (A,R,G,B) into the 32-bit ShadowColor (default A = 0xFF).
void fix_shadow()
{
    ShadowColor = (ShadowColorAlpha << 24) | (ShadowColorRed << 16) | (ShadowColorGreen << 8) | ShadowColorBlue;
}

// The dev "Bank" tweak panel for the whole city renderer: every renderer/lighting/weather tunable wired to a
// slider/toggle/colour widget on its global's address. Transcribed 1:1 from the binary; the IDA dump's
// decompiler vtable names map to the Bank overloads as: AddVector1->AddVector(Vector3*),
// AddSlider2->AddSlider(i32*), AddColor1->AddColor(Vector3*). The dump's friendly globals map to the real
// exported symbols (SkyScale, FogR/G/B->FogColor{Red,Green,Blue}, ShadowAlpha/R/G/B->ShadowColor*,
// Sun/Fill Heading->agiMeshLighter*Yaw, Sun/Fill Pitch->agiMeshLighter*Pitch). The friction sliders map by
// offset: SnowFrictionTime->SnowFrictionBlendSpeed, SnowFrictionStart->SnowFrictionMax, ->SnowFrictionMin.
void mmCullCity::AddWidgets(Bank* bank)
{
    asNode::AddWidgets(bank);

    if (HaveMMX)
        bank->AddToggle("Use MMX", &UseMMX, 0);

    bank->AddVector("PlaneFudge", &PlaneFudge, -50.0f, 50.0f, 0.0099999998f);
    bank->AddSlider("BoneScale", &BoneScale, 0.0099999998f, 9.0f, 0.0099999998f);
    bank->AddToggle("UsePixelFog", &UsePixelFog, 0);
    bank->AddSlider("SkyScale", &SkyScale, -100.0f, 100.0f, 0.0099999998f);
    bank->AddSlider("DepthScale", &agiMeshSet::DepthScale, 0.0f, 0.5f, 0.001f);
    bank->AddSlider("ShadowZBias", &ShadowZBias, -1.0f, 1.0f, 0.001f);
    bank->AddToggle("EnableSlide", &EnableSlide, 0);
    bank->AddSlider("ObjectMaxDist", &ObjectMaxDist, 100.0f, 1600.0f, 10.0f);

    bank->PushSection("Renderer (debug)", true);
    bank->AddToggle("MULTIPASS", &MULTIPASS, 0);
    bank->AddToggle("ZREAD", &ZREAD, 0);
    bank->AddToggle("ZWRITE", &ZWRITE, 0);
    bank->AddToggle("EnableSubClip", &EnableSubClip, 0);
    bank->AddToggle("Front2Back", &Front2Back, 0);
    // Phase 2: removed the agisw software-raster debug toggles (LODBIAS/FLIPLOD/QUADS/BACKFACE/BADEDGE/FLIPWINDING).
    bank->AddToggle("OrthoFix", &OrthoFix, 0);
    bank->PopSection();

    bank->PushSection("LOD Tuning", true);
    bank->AddSlider("InvLodFactor", &asRenderWeb::InvLodFactor, 0.0f, 1000.0f, 0.0f);

    bank->PushSection(" FACADES Low Detail ", true);
    bank->AddSlider("VLow Dist", mmInstance::LodTable[0][0], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Low Dist", &mmInstance::LodTable[0][0][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &mmInstance::LodTable[0][0][2], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" FACADES Med Detail ", true);
    bank->AddSlider("VLow Dist", mmInstance::LodTable[0][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Low Dist", &mmInstance::LodTable[0][1][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &mmInstance::LodTable[0][1][2], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" FACADES High Detail ", true);
    bank->AddSlider("VLow Dist", mmInstance::LodTable[0][2], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Low Dist", &mmInstance::LodTable[0][2][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &mmInstance::LodTable[0][2][2], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" BANGERS Low Detail ", true);
    bank->AddSlider("VLow Dist", mmInstance::LodTable[1][0], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Low Dist", &mmInstance::LodTable[1][0][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &mmInstance::LodTable[1][0][2], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" BANGERS Med Detail ", true);
    bank->AddSlider("VLow Dist", mmInstance::LodTable[1][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Low Dist", &mmInstance::LodTable[1][1][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &mmInstance::LodTable[1][1][2], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" BANGERS High Detail ", true);
    bank->AddSlider("VLow Dist", mmInstance::LodTable[1][2], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Low Dist", &mmInstance::LodTable[1][2][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &mmInstance::LodTable[1][2][2], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" UPPERS Low Detail ", true);
    bank->AddSlider("VLow Dist", mmInstance::LodTable[2][0], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Low Dist", &mmInstance::LodTable[2][0][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &mmInstance::LodTable[2][0][2], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" UPPERS Med Detail ", true);
    bank->AddSlider("VLow Dist", mmInstance::LodTable[2][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Low Dist", &mmInstance::LodTable[2][1][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &mmInstance::LodTable[2][1][2], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" UPPERS High Detail ", true);
    bank->AddSlider("VLow Dist", mmInstance::LodTable[2][2], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Low Dist", &mmInstance::LodTable[2][2][1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &mmInstance::LodTable[2][2][2], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" TERRAIN Low Detail ", true);
    bank->AddSlider("Low Dist", StaticTerrainLodTable[0], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &StaticTerrainLodTable[0][1], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" TERRAIN Med Detail ", true);
    bank->AddSlider("Low Dist", StaticTerrainLodTable[1], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &StaticTerrainLodTable[1][1], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PushSection(" TERRAIN High Detail ", true);
    bank->AddSlider("Low Dist", StaticTerrainLodTable[2], 0.0f, 1000.0f, 1.0f);
    bank->AddSlider("Med Dist", &StaticTerrainLodTable[2][1], 0.0f, 1000.0f, 1.0f);
    bank->PopSection();
    bank->PopSection();

    bank->PushSection("Perf Tweaks", true);
    bank->AddToggle("Clip Facade Side", &EnableFacadeSideClipping, 0);
    bank->AddToggle("Label Instances", &LabelInstances, 0);
    bank->AddToggle("Normals on Instances", &NormalsOnInstances, 0);
    bank->AddToggle("Show Lights", &mmInstance::ShowLights, 0);
    bank->AddToggle("Env Mapping", &agiRQ.EnvMap, 0);
    bank->AddToggle("Sphere Mapping", &agiRQ.SphMap, 0);
    bank->AddToggle("Textured Sky", &agiRQ.TexturedSky, 0);
    bank->AddSlider("Shadows", &agiRQ.Shadow, 0, 3, 1.0f);
    bank->AddToggle("Tex Sorting", &EnableTexSorting, 0);
    bank->AddToggle("Ptx Sorting", &EnablePtxSorting, 0);
    bank->AddToggle("Sphere Cull", &EnableSphereCull, 0);
    bank->AddToggle("Disable Upper", &DisableUpper, 0);
    bank->AddSlider("Light Quality", &agiRQ.LightQuality, 0, 3, 1.0f, fix_lighting);
    bank->AddToggle("Cached Poly Test", &EnableCachedPoly, 0);
    bank->PopSection();

    bank->PushSection("TOD and Weather", true);
    bank->AddSlider("Time of Day", reinterpret_cast<i32*>(&MMSTATE.TimeOfDay), 0, 3, 1.0f,
        Callback(static_cast<Callback::Member0>(&mmCullCity::InitTimeOfDayAndWeather), this));
    // Phase 2: the "InvGamma" dev slider was removed with agisw (swLutInvGamma was a software-LUT global).
    bank->AddSlider("Fog R", &FogColorRed, 0, 255, 1.0f, fix_fog);
    bank->AddSlider("Fog G", &FogColorGreen, 0, 255, 1.0f, fix_fog);
    bank->AddSlider("Fog B", &FogColorBlue, 0, 255, 1.0f, fix_fog);
    bank->AddSlider("Shadow Alpha", &ShadowColorAlpha, 0, 255, 1.0f, fix_shadow);
    bank->AddSlider("Shadow R", &ShadowColorRed, 0, 255, 1.0f, fix_shadow);
    bank->AddSlider("Shadow G", &ShadowColorGreen, 0, 255, 1.0f, fix_shadow);
    bank->AddSlider("Shadow B", &ShadowColorBlue, 0, 255, 1.0f, fix_shadow);
    bank->AddSlider("FogEnd", &FogEnd, 0.0f, 1000.0f, 10.0f);
    bank->AddSlider("Weather", reinterpret_cast<i32*>(&MMSTATE.Weather), 0, 3, 1.0f,
        Callback(static_cast<Callback::Member0>(&mmCullCity::InitTimeOfDayAndWeather), this));
    bank->AddSlider("WeatherFriction", &WeatherFriction, 0.0f, 1.0f, 0.1f);
    bank->AddSlider("RainFriction", &RainFriction, 0.0f, 1.0f, 0.0099999998f);
    bank->AddSlider("SnowFrictionTime", &SnowFrictionBlendSpeed, 0.0f, 1.0f, 0.0099999998f);
    bank->AddSlider("SnowFrictionStart", &SnowFrictionMax, 0.0f, 1.0f, 0.0099999998f);
    bank->AddSlider("SnowFrictionEnd", &SnowFrictionMin, 0.0f, 1.0f, 0.0099999998f);
    bank->PopSection();

    bank->PushSection("City Lighting", true);
    bank->AddColor("Specular Color", &agiMeshLighterSpecularColor);
    bank->AddSlider("Specular Exp", &agiMeshLighterSpecularExponent, 0.1f, 100.0f, 0.1f);
    bank->AddSlider("Sun Heading", &agiMeshLighterSunYaw, -PI, PI, 0.1f, fix_sun);
    bank->AddSlider("Sun Pitch", &agiMeshLighterSunPitch, 0.0f, HALF_PI, 0.1f, fix_sun);
    bank->AddSlider("Fill 1 Heading", &agiMeshLighterFill1Yaw, -PI, PI, 0.1f, fix_fill1);
    bank->AddSlider("Fill 1 Pitch", &agiMeshLighterFill1Pitch, 0.0f, HALF_PI, 0.1f, fix_fill1);
    bank->AddSlider("Fill 2 Heading", &agiMeshLighterFill2Yaw, -PI, PI, 0.1f, fix_fill2);
    bank->AddSlider("Fill 2 Pitch", &agiMeshLighterFill2Pitch, 0.0f, HALF_PI, 0.1f, fix_fill2);
    bank->AddColor("Sun Color", &agiMeshLighterSunColor, agiMeshLighterUpdateColors);
    bank->AddColor("Fill 1 Color", &agiMeshLighterFill1Color, agiMeshLighterUpdateColors);
    bank->AddColor("Fill 2 Color", &agiMeshLighterFill2Color, agiMeshLighterUpdateColors);
    bank->AddColor("Ambient Color", &agiMeshLighterAmbient, agiMeshLighterUpdateColors);
    bank->PopSection();

    bank->AddSlider("D3D Lod bias", &LodBias, -8.0f, 8.0f, 0.25f);

    bank->PushSection("Buildings", true);
    BuildingChain.AddWidgets(bank);
    bank->PopSection();
    bank->PushSection("Props", true);
    ObjectsChain.AddWidgets(bank);
    bank->PopSection();
    bank->PushSection("TexSorter", true);
    TexSorter.AddWidgets(bank);
    bank->PopSection();
}
#endif

void mmCullCity::LoadBangers(char* city_suffix)
{
    ARTS_MEM_STAT("mmCullCity bangers");

    Loader()->BeginTask(LOC_STRING(MM_IDS_LOADING_CITY_LAYOUT), 0.2f); // MM_IDS_LOADING_BANGERS

    char filename[64];
    arts_sprintf(filename, "city/%s.bng", city_suffix);

    Ptr<Stream> stream = as_ptr arts_fopen(filename, "r");

    if (stream)
    {
        i32 banger_count = 0;
        stream->Read(&banger_count, sizeof(i32));

        Displayf("***** %d bangers in city", banger_count);

        for (i32 i = 0; i < banger_count; ++i)
        {
            BinaryBanger banger;
            char name[32];

            stream->Read(&banger, sizeof(BinaryBanger));

            char* name_ptr = name;
            i32 ch;
            do
            {
                ch = stream->GetCh();
                *name_ptr++ = static_cast<char>(ch);
            } while (ch != '\0' && ch != -1);

            AddInstance(banger.Room, name, nullptr, banger.Flags, &banger.Start, &banger.End, nullptr, 0.0f);
        }

        Loader()->EndTask(0.34f);
    }
}

// ?mmCullCityMetaClass@@3VMetaClass@@A
ARTS_IMPORT extern MetaClass mmCullCityMetaClass;

MetaClass* mmCullCity::GetClass()
{
    return &mmCullCityMetaClass;
}

void mmCullCity::DeclareFields()
{
    asNode::DeclareFields();
}

mmCullCity::mmCullCity()
{
    // The embedded sub-nodes (banger managers, sky, render web, tex sorter, the three instance chains,
    // field_34AF0, particles, the two birth rules) auto-construct as value members — the binary's
    // explicit per-member ctor calls are compiler-generated, and mmBangerManager's own ctor publishes
    // its singleton. Only the non-member-ctor setup is reproduced here.
    SetNodeFlag(NODE_FLAG_UPDATE_PAUSED);

    if (Instance)
        Quitf("Already have a CullCity");
    Instance = this;

    // One big bump-allocated arena backing every dynamic instance. MOD: grown 0xB9000 -> 0x200000
    // (740KB -> 2MB) for big generated maps (many facades/props) + the larger sloped-facade instances.
    mmInstanceHeap.Init(operator new(0x200000), 0x200000);

    WeatherFriction = 1.0f;
    RainFriction = 0.75f;
    SnowFrictionMax = 0.75f;
    SnowFrictionMin = 0.5f;
    SnowFrictionBlendSpeed = 60.0f;
    SnowFrictionStartTime = 0.0f;
    EnvMatrix.m3.Set(0.0f, 0.0f, 0.0f);

    if (agiCurState.GetSoftwareRendering())
    {
        agiRQ.EnvMap = 0;
        agiRQ.SphMap = 0;
        agiMeshSet::DepthScale = 0.495f;
    }
    else
    {
        agiMeshSet::DepthScale = 0.499f;
    }

    ShadowZBias = 0.005f;
}

mmCullCity::~mmCullCity()
{
    Displayf("%d bytes remaining in instance heap", static_cast<i32>(mmInstanceHeap.GetRemaining()));
    mmInstanceHeap.Kill();

    mmInstance::ResetAll();
    TEXSHEET.Kill();
    Instance = nullptr;

    // HitIdBound (Rc) and CityName (ConstString) are freed by their own member destructors; the binary
    // inlines those frees earlier but the net effect (one release / one free) is identical.

    // Delete field_34AF0's child nodes explicitly (the binary tears them down before the base dtor runs).
    while (asNode* child = field_34AF0.GetChildNode())
        delete child;

    DumpProblems();
}

mmCullCity* mmCullCity::GetInstance()
{
    return Instance;
}

// Phase 3a (de-ossify): metaclass alloc/free thunks ported from asm (new_mmCullCity/delete_mmCullCity).
// ?new_mmCullCity@@YAPAXH@Z
ARTS_EXPORT void* new_mmCullCity(i32 count)
{
    return new mmCullCity[count];
}

// ?delete_mmCullCity@@YAXPAXH@Z
ARTS_EXPORT void delete_mmCullCity(void* ptr, i32 /*flags*/)
{
    delete[] static_cast<mmCullCity*>(ptr);
}
