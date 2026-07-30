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

define_dummy_symbol(mmgame_gameman);

#include "gameman.h"

#include "game.h"
#include "gameedit.h"
#include "gamesingle.h"
#include "midtown.h"
#include "multiblitz.h"
#include "multicircuit.h"
#include "multicr.h"
#include "multirace.h"
#include "player.h"
#include "singleblitz.h"
#include "singlecircuit.h"
#include "mmsinglewphunt.h" // MOD: Waypoint Hunt body (subclass of mmSingleCircuit)
#include "mod_wphunt.h"      // MOD: WaypointHunt::WantCustom — dispatch the Custom body
#include "mmsinglebomb.h"    // MOD: Bomb Tag body (subclass of mmSingleCircuit)
#include "mod_bomb.h"        // MOD: BombTag::Active — dispatch the Bomb Tag body
#include "mmsinglecopsrobbers.h" // MOD: Cops & Robbers body (subclass of mmSingleCircuit)
#include "mod_copsrobbers.h"      // MOD: CopsRobbers::Active — dispatch the Cops & Robbers body
#include "mmsingletimeattack.h"   // MOD: Time Attack body (subclass of mmSingleCircuit)
#include "mod_timeattack.h"       // MOD: TimeAttack::Active/PreInit — dispatch the Time Attack body
#include "mmsinglebattleroyale.h" // MOD: Battle Royale body (subclass of mmSingleCircuit)
#include "mod_battleroyale.h"     // MOD: BattleRoyale::Active — dispatch the Battle Royale body
#include "mmmultitimeattack.h"    // MOD: MP Time Attack body (subclass of mmMultiCircuit)
#include "mod_timeattack_mp.h"    // MOD: TimeAttackMP::Active/PreInit — dispatch the MP Time Attack body

#include "data7/ipc.h"
#include "mmcityinfo/citylist.h"
#include "mmcityinfo/vehlist.h"

#include "core/minwin.h"
#include "stream/hfsystem.h"

#include "agi/bitmap.h"
#include "agi/pipeline.h"
#include "agi/print.h"
#include "agi/texdef.h"
#include "agi/viewport.h"
#include "agiworld/meshload.h"
#include "agiworld/meshset.h"
#include "arts7/camera.h"
#include "arts7/cullmgr.h"
#include "arts7/midgets.h"
#include "arts7/sim.h"
#include "mmai/aiMap.h"
#include "data7/cache.h"
#include "localize/localize.h"
#include "memory/stack.h"
#include "mmcar/car.h"
#include "mmcar/mod_flight.h" // MOD (NOT vanilla): flight instrument overlay
#include "mmcar/transmission.h"
#include "mmcity/cullcity.h"
#include "mmcity/inst.h"
#include "mmcityinfo/state.h"
#include "mmdyna/bndtmpl2.h"
#include "mmeffects/card2d.h"
#include "mminput/input.h"
#include "stream/stream.h"
#include "vector7/matrix34.h"
#include "vector7/randmath.h"
#include "vector7/vector3.h"

// ?randcall@@YAXXZ
/*static*/ void randcall()
{
    // Debug-log marker tagged with the FOURCC 'rand' (0x646E6172).
    DebugLog(0x646E6172, nullptr, 0);
}

// ?ResetFadeCard@@3PAVCard2D@@A
Card2D* ResetFadeCard = nullptr;

// Format: "REPLAY44" (bumped: CurrentDamage+SmokePtx replacing sim.Damage)
static constexpr char ReplayMagic[8] = {'R', 'E', 'P', 'L', 'A', 'Y', '4', '4'};

// Initial allocation for the dynamic replay buffer. Grows as needed.
static constexpr u32 ReplayInitialCapacity = 18000;

// Cap to ~30 minutes at 30fps to keep file sizes sane.
static constexpr u32 ReplayMaxCapacity = 54000;

struct mmReplayFrame
{
    f32      UpdateDelta;
    f32      TotalElapsed;
    f32      Speed;               // m/s — drives wheel rotation and engine audio on ghost
    f32      RPM;                 // engine RPM — drives engine audio on ghost
    f32      CurrentDamage;       // sim.CurrentDamage — drives smoke and performance degradation
    f32      SmokePtx;            // sim.SmokePtx — drives damage smoke particle density
    f32      CarFrictionHandling; // surface grip — changes on grass/offroad
    f32      WheelRotFL;          // wheel rotation angles — drive visual spin on ghost
    f32      WheelRotFR;
    f32      WheelRotBL;
    f32      WheelRotBR;
    i8       Steering;            // * (1/127)  => [-1,1]
    u8       Brakes;              // * (1/255)  => [0,1]
    u8       Throttle;            // * (1/255)  => [0,1]
    u8       HandBrake;           // * (1/255)  => [0,1]
    i8       Gear;                // transmission CurrentGear (raw internal value)
    u8       HasCollided;         // non-zero if a collision occurred this frame
    u8       _pad[2];
    Matrix34 CarMatrix;
};

struct mmReplayStartState
{
    Matrix34 CarMatrix;
    Vector3  LinearMomentum;
    Vector3  AngularMomentum;
    i32      Gear;
    f32      Speed; // m/s — restored on race-vs-ghost so transmission picks the right gear
};

static mmReplayStartState ReplayStart {};
static f32 ReplayStartElapsed = 0.0f;

// 0 = watch (player car follows recording), 1 = race (player drives freely, ghost runs)
static i32 GhostMode = 0;

// When true, ghost car has INST_FLAG_COLLIDER set so it physically blocks the player.
// Enabled 5 seconds after race start to avoid spawn-bump.
static bool GhostCollisionEnabled    = false;
static f32  GhostCollisionEnableTime = 0.0f;

// Optional overlays toggled from the replay browser.
static bool ShowGhostTrail     = true;
static bool ShowGhostTelemetry = true;

// Set to true by ResetAndRecord() so recording auto-starts after the reset fires.
static bool PendingRecordAfterReset = false;

// When true, after the next NeedsReset fires the player is teleported to
// ReplayStart and ghost playback begins — so the countdown aligns with the ghost.
static bool PendingRaceVsGhost = false;

// Shift event log — populated during recording, displayed on-screen and written to CSV.
static constexpr i32 MaxShiftEvents = 32;
struct mmShiftEvent
{
    u32 Frame;
    i8  FromGear; // raw internal gear before shift
    i8  ToGear;
    f32 RPM;
    f32 SpeedMPH;
    f32 TimeInPrevGear; // seconds spent in FromGear before shifting
    f32 Elapsed;        // time from recording start
    f32 DistanceM;      // total distance travelled at moment of shift (meters)
};
static mmShiftEvent ShiftLog[MaxShiftEvents] {};
static i32          ShiftCount    = 0;
static i8           LastGear      = -1;
static f32          RecordedDistM = 0.0f;

// Milestone log — triggered at fixed distance (m) and speed (mph) thresholds.
static constexpr f32 DistMilestones[] = { 50.f, 100.f, 150.f, 200.f, 300.f, 400.f, 500.f };
static constexpr f32 SpeedMilestones[] = { 60.f, 80.f, 100.f, 120.f, 140.f, 150.f };
static constexpr i32 MaxMilestones = 32;
struct mmMilestone
{
    char Label[12]; // e.g. "D:100m" or "S:150mph"
    f32  Elapsed;
    f32  DistanceM;
    f32  SpeedMPH;
    f32  RPM;
    i8   Gear;
};
static mmMilestone MilestoneLog[MaxMilestones] {};
static i32         MilestoneCount         = 0;
static u32         DistMilestoneMask      = 0; // bit i set when DistMilestones[i] triggered
static u32         SpeedMilestoneMask     = 0; // bit i set when SpeedMilestones[i] triggered

// Sim->GetElapsed() at the moment StartReplay/StartRaceVsGhost is called.
// Used to seek frames by time rather than incrementing by 1-per-tick.
static f32 PlaybackStartElapsed = 0.0f;

// When true, the user has manually stepped frames and time-based advance is paused.
// Resumes automatically when StartReplay() is called, or when the user un-scrubs.
static bool ReplayScrubbing = false;

// The frame to start/restart from. 0 by default; set with L key during watch.
// StartReplay() begins here, and StartRaceVsGhost() teleports to this frame's position.
static u32 ReplayLoopFrame = 0;

// Index in mmGame::OppIcons where the ghost minimap icon lives (-1 = not registered).
static i32 GhostIconSlot = -1;

mmReplayFrame* ReplayData = nullptr;
static u32 ReplayCapacity = 0;

static void EnsureReplayCapacity(u32 needed)
{
    if (needed <= ReplayCapacity)
        return;

    u32 new_cap = (std::max)(needed, ReplayCapacity * 2);
    new_cap = (std::min)(new_cap, ReplayMaxCapacity);

    auto* new_buf = new mmReplayFrame[new_cap];

    if (ReplayData && ReplayCapacity > 0)
        std::memcpy(new_buf, ReplayData, ReplayCapacity * sizeof(mmReplayFrame));

    delete[] ReplayData;
    ReplayData = new_buf;
    ReplayCapacity = new_cap;
}

i32 ScreenClearCount = 0;

void mmScreenClearFlunky::Update()
{
    // Faithful to the binary: an integer compare of the active viewport height's
    // raw bit pattern (0x3F800000 == 1.0f), not an x87 float compare.
    agiViewport* vp = Viewport();

    if (vp && *reinterpret_cast<i32*>(&vp->GetParams().Height) != 0x3F800000)
    {
        if (ScreenClearCount)
        {
            CULLMGR->DeclareCullable(this);
            --ScreenClearCount;
        }
    }
}

void mmScreenClearFlunky::Cull()
{
    agiViewport* vp = Viewport();
    agiViewParameters& params = vp->GetParams();

    // Snapshot the active rect; restored at the end.
    f32 width = params.Width;
    f32 height = params.Height;
    f32 x = params.X;
    f32 y = params.Y;

    if (width < 1.0f)
    {
        // Partial viewport (e.g. split layouts): blank the whole frame only when a popup is up.
        if (GameMgr()->Current->IsPopupEnabled())
            agiPipeline::CurrentPipe->ClearRect(
                0, 0, agiPipeline::CurrentPipe->GetWidth(), agiPipeline::CurrentPipe->GetHeight(), 0);
    }
    else
    {
        // Full viewport: clear the letterbox bands above and below the active rect to black,
        // then restore the rect and hand the 3D background back to the camera color.
        vp->SetBackground(ORIGIN);

        if (height + y != 1.0f)
        {
            params.Y = height + y;
            params.X = 0.0f;
            params.Width = 1.0f;
            params.Height = 1.0f - (height + y);
            ++agiViewParameters::ViewSerial;
            vp->Clear(1);
        }

        params.X = 0.0f;
        params.Y = 0.0f;
        params.Width = 1.0f;
        params.Height = y;
        ++agiViewParameters::ViewSerial;
        vp->Clear(1);

        params.X = 0.0f;
        params.Y = 0.0f;
        params.Width = 1.0f;
        params.Height = 1.0f;
        ++agiViewParameters::ViewSerial;

        params.X = x;
        params.Y = y;
        params.Width = width;
        params.Height = height;
        ++agiViewParameters::ViewSerial;

        // SetBackground's parameter is non-const for legacy reasons but only reads the color.
        vp->SetBackground(const_cast<Vector3&>(mmCullCity::GetInstance()->Camera->GetBackgroundColor()));
    }
}

// ?ShowGameManagerStats@@YAXXZ
void ShowGameManagerStats()
{
    // TODO: Make these atomic
    Statsf("Meshes: %d paged, %d bytes", MeshesPaged, MeshBytesPaged);
    Statsf("Bounds: %d paged, %d bytes", BoundsPaged, BoundBytesPaged);
    Statsf("Textures: %d paged, %d bytes", TexsPaged, TexBytesPaged);

    u32 objects = 0;
    u32 bytes = 0;
    u32 waste = 0;

    CACHE.GetStatus(objects, bytes, waste);
    Statsf("GEOM: Handles: %u%%; memory: %u%%; wasted: %u%%; evict: %u/%u", objects, bytes, waste,
        CACHE.GetEvictedObjects(), CACHE.GetEvictedBytes());

    TEXCACHE.GetStatus(objects, bytes, waste);
    Statsf("TEX: Handles: %u%%; memory: %u%%; wasted: %u%%; evict: %u/%u", objects, bytes, waste,
        TEXCACHE.GetEvictedObjects(), TEXCACHE.GetEvictedBytes());

    TEXCACHE.ResetEvictionCounter();
    CACHE.ResetEvictionCounter();

    MeshesPaged = 0;
    MeshBytesPaged = 0;
    BoundsPaged = 0;
    BoundBytesPaged = 0;
    TexsPaged = 0;
    TexBytesPaged = 0;
}

// ---------------------------------------------------------------------------
// mmGhostCar — a replay-driven car that is fully decoupled from physics.
//
// The ICS is fully constrained so physics integration never moves it.
// INST_FLAG_MOVER is cleared so the physics manager never registers it as a
// collidable, making the ghost pass through the player with no collision.
// Each Update() the ICS matrix is snapped to the recorded frame directly,
// then PostUpdate() runs to position the visual model in the scene graph.
// ---------------------------------------------------------------------------

mmGhostCar::mmGhostCar() = default;

mmGhostCar::~mmGhostCar()
{
    Shutdown();
}

void mmGhostCar::Init(aconst char* car_name, aconst char* /*map_name*/)
{
    if (Initialized)
        return;

    Car.Init(car_name, CAR_TYPE_OPPONENT, 0);
    Car.Reset();

    // Freeze all physics DOF — MoveICS() will never translate or rotate it.
    Car.Sim.ICS.Constraints |= ICS_CONSTRAIN_ALL;

    // Remove mover/collider flags so the physics manager ignores this car
    // entirely. This prevents the ghost from pushing or colliding with anything.
    Car.Model.ClearFlags(INST_FLAG_MOVER | INST_FLAG_COLLIDER);

    // Null the impact callback so stray geometry hits produce no response.
    Car.Sim.Bound.Callback    = nullptr;
    Car.Sim.field_36C.Callback = nullptr;
    Car.Sim.field_3A8.Callback = nullptr;

    // Attach the car into our scene subtree so mmCarModel gets culled + drawn.
    AddChild(&Car);

    Initialized = true;
    Displayf("mmGhostCar: initialised for '%s'", car_name);
}

void mmGhostCar::Shutdown()
{
    if (!Initialized)
        return;

    RemoveChild(&Car);
    Initialized = false;
}

void mmGhostCar::Reset()
{
    asNode::Reset();
    // Keep this node active so Update() continues to be called by the scene
    // graph. Visibility is controlled by activating/deactivating the Car child.
    if (Initialized)
        Car.DeactivateNode();
}

void mmGhostCar::Update()
{
    if (!Initialized || !ReplayData)
        return;

    mmGameManager* mgr = GameMgr();

    if (!mgr->IsInReplay() || GhostMode == 0)
    {
        Car.DeactivateNode();
        return;
    }

    u32 total = mgr->GetPendingFrames();
    if (total == 0)
    {
        Car.DeactivateNode();
        return;
    }

    // Clamp to last frame so the ghost stays visible after its recording ends.
    u32 frame = mgr->GetFrame();
    if (frame >= total)
        frame = total - 1;

    Car.ActivateNode();

    // Manage collision flag: enabled only after the grace period has elapsed.
    // Bound.Callback stays null so the ghost itself never reacts to impacts —
    // only the player receives the physics response when they hit the ghost.
    if (GhostCollisionEnabled && Sim()->GetElapsed() >= GhostCollisionEnableTime)
        Car.Model.Flags |= INST_FLAG_COLLIDER;
    else
        Car.Model.ClearFlags(INST_FLAG_COLLIDER);

    const mmReplayFrame& rf = ReplayData[frame];

    // Snap ICS to the recorded world transform.
    // With ICS_CONSTRAIN_ALL set, MoveICS() will not drift this away.
    Car.Sim.ICS.Matrix           = rf.CarMatrix;
    Car.Sim.ICS.LinearMomentum   = {};
    Car.Sim.ICS.AngularMomentum  = {};
    Car.Sim.ICS.LinearVelocity   = {};
    Car.Sim.ICS.AngularVelocity  = {};

    // Feed kinematics so wheels, engine audio, and physics track the recording.
    Car.Sim.Speed                = rf.Speed;
    Car.Sim.SpeedMPH             = rf.Speed * 2.23694f;
    Car.Sim.Engine.RPM           = rf.RPM;
    Car.Sim.CurrentDamage        = rf.CurrentDamage;
    Car.Sim.SmokePtx             = rf.SmokePtx;
    Car.Sim.CarFrictionHandling  = rf.CarFrictionHandling;
    Car.Sim.FrontLeft.Rotation   = rf.WheelRotFL;
    Car.Sim.FrontRight.Rotation  = rf.WheelRotFR;
    Car.Sim.BackLeft.Rotation    = rf.WheelRotBL;
    Car.Sim.BackRight.Rotation   = rf.WheelRotBR;
    Car.Sim.HasCollided          = rf.HasCollided;
    Car.Sim.Steering             = static_cast<f32>(rf.Steering)  / 127.0f;
    Car.Sim.Brakes               = static_cast<f32>(rf.Brakes)    / 255.0f;
    Car.Sim.HandBrake            = static_cast<f32>(rf.HandBrake) / 255.0f;
    Car.Sim.Engine.Throttle      = static_cast<f32>(rf.Throttle)  / 255.0f;
    Car.Sim.Trans.SetCurrentGear(rf.Gear);

    // Run the scene-graph update (mmCar::Update → OverSample → mmCarSim physics,
    // wheels, audio). The fully-constrained ICS means none of this moves the car.
    asNode::Update();

    // PostUpdate is normally called by mmPhysExec::DoUpdateAll for registered
    // movers — but the ghost is not registered (INST_FLAG_MOVER cleared), so we
    // must call it ourselves. This is what places the model into the cull city
    // scene graph via CullCity()->ReparentObject(&Model), making it visible.
    Car.PostUpdate();
}

// ---------------------------------------------------------------------------
// mmReplayBrowser — MIDGETS-based in-game replay file browser.
//
// Press F12 to open. The MIDGETS panel (Ctrl+M widget system) is repurposed
// to show a list of replay_*.rpl files found in the working directory.
// Each file gets two buttons: "Race" (StartRaceVsGhost) and "Watch" (StartReplay).
// Files are sorted newest-first by filename (YYYYMMDD_HHMMSS order = alpha order).
// ---------------------------------------------------------------------------

static constexpr usize ReplayBrowserMaxFiles = 128;

struct ReplayFileEntry
{
    char     Path[64] {};
    char     Label[80] {};
    FILETIME WriteTime {};
};

// File-static storage so Bank button lambdas can safely reference entries by index.
static ReplayFileEntry BrowserEntries[ReplayBrowserMaxFiles] {};
static i32             BrowserEntryCount = 0;

static void ScanReplayFiles()
{
    BrowserEntryCount = 0;

    WIN32_FIND_DATAA fd {};
    HANDLE h = FindFirstFileA(FQN("replay_*.rpl"), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;

    do
    {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        if (BrowserEntryCount >= static_cast<i32>(ReplayBrowserMaxFiles))
            break;

        ReplayFileEntry& e = BrowserEntries[BrowserEntryCount];
        arts_strcpy(e.Path, fd.cFileName);
        e.WriteTime = fd.ftLastWriteTime;

        // Label = filename stem with "replay_" prefix and ".rpl" suffix stripped.
        // e.g. "replay_swift_robin_0512_1430.rpl" → "swift_robin_0512_1430"
        // Also append approximate duration derived from file size.
        const char* stem = fd.cFileName;
        if (std::strncmp(stem, "replay_", 7) == 0)
            stem += 7;

        LARGE_INTEGER sz;
        sz.LowPart  = fd.nFileSizeLow;
        sz.HighPart = static_cast<LONG>(fd.nFileSizeHigh);
        i32 approx_frames = static_cast<i32>((sz.QuadPart > 72) ? (sz.QuadPart - 72) / 68 : 0);
        i32 approx_secs   = approx_frames / 30;

        // Copy stem, drop ".rpl" extension, append duration.
        arts_strcpy(e.Label, stem);
        char* ext = std::strstr(e.Label, ".rpl");
        if (ext) *ext = '\0';
        char dur[16];
        arts_sprintf(dur, "  (~%ds)", approx_secs);
        arts_strcat(e.Label, dur);

        ++BrowserEntryCount;
    } while (FindNextFileA(h, &fd));

    FindClose(h);

    // Insertion sort: newest write time first.
    for (i32 i = 1; i < BrowserEntryCount; ++i)
    {
        ReplayFileEntry key = BrowserEntries[i];
        i32 j = i - 1;
        while (j >= 0 && CompareFileTime(&BrowserEntries[j].WriteTime, &key.WriteTime) < 0)
        {
            BrowserEntries[j + 1] = BrowserEntries[j];
            --j;
        }
        BrowserEntries[j + 1] = key;
    }
}

class mmReplayBrowser final : public asNode
{
public:
    void AddWidgets(Bank* bank) override
    {
        ScanReplayFiles();

        bank->SetLabel("Replay Browser");

        if (BrowserEntryCount == 0)
        {
            bank->AddTitle("No replays found (record with F7, stop with F8)");
            return;
        }

        {
            const u32 loop = ReplayLoopFrame;
            const u32 total = GameMgr()->GetPendingFrames();
            CStringBuffer<64> loop_str;
            if (loop > 0 && total > 0)
                loop_str = arts_formatf<64>(" | loop@%u/%u", loop, total - 1);
            else if (total > 0)
                loop_str = arts_formatf<64>(" | %u frames", total);
            bank->AddTitle(arts_formatf<128>("%d replay(s)  |  F7=Rec  F8=Stop  F9=Race  F10=Watch%s", BrowserEntryCount, loop_str.get()));
        }

        bank->AddButton(
            arts_formatf<64>("  [Ghost Collision: %s]  (5s grace, F3=toggle)", GhostCollisionEnabled ? "ON" : "OFF"),
            [] { GameMgr()->SetGhostCollision(!GhostCollisionEnabled); GameMgr()->OpenReplayBrowser(); });

        bank->AddButton(
            arts_formatf<32>("  [Ghost Trail: %s]", ShowGhostTrail ? "ON" : "OFF"),
            [] { ShowGhostTrail = !ShowGhostTrail; GameMgr()->OpenReplayBrowser(); });

        bank->AddButton(
            arts_formatf<32>("  [Telemetry: %s]", ShowGhostTelemetry ? "ON" : "OFF"),
            [] { ShowGhostTelemetry = !ShowGhostTelemetry; GameMgr()->OpenReplayBrowser(); });

        for (i32 i = 0; i < BrowserEntryCount; ++i)
        {
            // Timestamp label (non-interactive).
            bank->AddTitle(BrowserEntries[i].Label);

            // Race vs Ghost — player drives, ghost follows recording.
            bank->AddButton("  [Race vs Ghost]", [i] {
                GameMgr()->LoadAndRace(BrowserEntries[i].Path);
                MIDGETSPTR->Toggle();
            });

            // Watch Replay — player car follows recording path.
            bank->AddButton("  [Watch Replay]", [i] {
                GameMgr()->LoadReplay(BrowserEntries[i].Path);
                MIDGETSPTR->Toggle();
            });
        }
    }
};

static mmReplayBrowser ReplayBrowserNode {};

// ---------------------------------------------------------------------------
// mmGameManager
// ---------------------------------------------------------------------------

mmGameManager* mmGameManager::Instance = nullptr;

namespace
{
    // sym_6A6D30 — the original kept the inter-process game message queue in an anonymous global,
    // constructed as raw BSS and Init()'d/Shutdown()'d by the manager ctor/dtor. ipcMessageQueue
    // has a trivial (= default) ctor, so a zero-initialized file-static is byte-identical.
    ipcMessageQueue GameMessageQueue;
} // namespace

mmGameManager::mmGameManager()
{
    CULLMGR->AddPage(Callback(ShowGameManagerStats));

    AddChild(new mmScreenClearFlunky());

    (new mmVehList())->LoadAll();
    (new mmCityList())->LoadAll();
    CityListPtr->SetCurrentCity(CityName);

    Instance = this;

    ReplayState = 0;
    NeedsReset = 0;
    PendingFrames = 0;
    Frame = 0;
    GameSingle = nullptr;
    MultiRace = nullptr;
    MultiCR = nullptr;
    SingleCircuit = nullptr;
    SingleBlitz = nullptr;
    GameEdit = nullptr;
    MultiCircuit = nullptr;
    MultiBlitz = nullptr;

    ReplayBitmap = as_raw agiPipeline::CurrentPipe->GetBitmap("replay", 0.0f, 0.0f, 1);

    Current = nullptr;

    i32 mode = static_cast<i32>(MMSTATE.GameMode);

    if (MMSTATE.NetworkStatus == mmNetworkStatus::None)
    {
        switch (mode)
        {
            case 0:
            case 1:
                GameSingle = new mmGameSingle();
                GameSingle->Init();
                Current = GameSingle;
                break;

            case 3:
                // MOD (NOT vanilla): the "Custom → Waypoint Hunt" front-end pick runs on the Circuit pipeline
                // (enum stays Circuit so all the city/opponent/aimap loading is byte-identical), but with its
                // OWN body class mmSingleWPHunt (subclass of mmSingleCircuit) when WantCustom() is set. Vanilla
                // Circuit (flag off) makes a plain mmSingleCircuit exactly as before.
                // MOD (NOT vanilla): "Custom Mods" dispatch — the SpCustom button pick (or a -bombtag/-wphunt
                // flag) selects the body class; plain Circuit otherwise. Each Active() = its WantCustom() | flag.
                if (CopsRobbers::Active())
                    SingleCircuit = new mmSingleCopsRobbers();
                else if (BombTag::Active())
                    SingleCircuit = new mmSingleBomb();
                else if (WaypointHunt::Active())
                    SingleCircuit = new mmSingleWPHunt();
                else if (TimeAttack::Active())
                {
                    // MOD: Time Attack must set MMSTATE.NumLaps (laps per timed run) BEFORE Init(), because
                    // Init sizes the circuit HUD's lap-row array from it. Setting it afterwards is exactly the
                    // allocation/use mismatch that corrupted the heap in Bomb Tag's first build.
                    TimeAttack::PreInit();
                    SingleCircuit = new mmSingleTimeAttack();
                }
                else if (BattleRoyale::Active())
                {
                    // MOD: no PreInit here on purpose. Battle Royale does NOT park MMSTATE.NumLaps the way
                    // Time Attack and Bomb Tag have to — it deactivates the circuit's waypoint gates instead,
                    // so no lap can ever be registered and the lap count never matters. That side-steps the
                    // "mmCircuitHUD sized its lap-row array from NumLaps at Init" heap trap entirely.
                    SingleCircuit = new mmSingleBattleRoyale();
                }
                else
                    SingleCircuit = new mmSingleCircuit();
                SingleCircuit->Init();
                Current = SingleCircuit;
                break;

            case 4:
                SingleBlitz = new mmSingleBlitz();
                SingleBlitz->Init();
                Current = SingleBlitz;
                break;

            case 5:
                GameEdit = new mmGameEdit();
                GameEdit->Init();
                Current = GameEdit;
                break;

            default: // 2 (and >5): no game mode is created
                break;
        }
    }
    else if (MMSTATE.NetworkStatus == mmNetworkStatus::Direct || MMSTATE.NetworkStatus == mmNetworkStatus::Lobby)
    {
        switch (mode)
        {
            case 0:
            case 1:
                MultiRace = new mmMultiRace();
                MultiRace->Init();
                Current = MultiRace;
                break;

            case 2:
                MultiCR = new mmMultiCR();
                MultiCR->Init();
                Current = MultiCR;
                break;

            case 3:
                // MOD (NOT vanilla): MP "Time Attack" runs on the Circuit pipeline (session + net objects +
                // grid + waypoints load byte-identically) with its own body class when this client has the
                // mode armed. Selection is PER CLIENT for now (the host's pick is not networked yet), so a
                // client without it just plays the normal MP Circuit race. Same PreInit-before-Init ordering
                // as single-player: NumLaps must be parked before the HUD sizes its lap-row array.
                if (TimeAttackMP::Active())
                {
                    TimeAttackMP::PreInit();
                    MultiCircuit = new mmMultiTimeAttack();
                }
                else
                {
                    MultiCircuit = new mmMultiCircuit();
                }
                MultiCircuit->Init();
                Current = MultiCircuit;
                break;

            case 4:
                MultiBlitz = new mmMultiBlitz();
                MultiBlitz->Init();
                Current = MultiBlitz;
                break;

            default: // >4: no game mode is created
                break;
        }
    }
    else // NetworkStatus < 0 or > 2: fall back to single race
    {
        GameSingle = new mmGameSingle();
        Current = GameSingle;
        GameSingle->Init();
    }

    if (Current)
        AddChild(Current);

    Current->SetIconsState();

    LogRandomCalls = randcall;
    GameMessageQueue.Init(2, 0);

    ResetFadeCard = new Card2D();
    ResetFadeCard->SetDimensions(0.0f, 0.0f, 1.0f, 1.0f);
}

mmGameManager::~mmGameManager()
{
    delete ResetFadeCard;

    GameMessageQueue.Shutdown();

    RemoveAllChildren();

    delete GameSingle;
    delete MultiRace;
    delete MultiCR;
    delete SingleCircuit;
    delete SingleBlitz;
    delete GameEdit;
    delete MultiCircuit;
    delete MultiBlitz;

    GameSingle = nullptr;
    MultiRace = nullptr;
    MultiCR = nullptr;
    SingleCircuit = nullptr;
    SingleBlitz = nullptr;
    GameEdit = nullptr;
    MultiCircuit = nullptr;
    MultiBlitz = nullptr;
    Current = nullptr;

    delete VehicleListPtr;
    Instance = nullptr;

    DebugLogShutdown();
}

void mmGameManager::OpenReplayBrowser()
{
    // Show more lines so multiple replay entries fit without scrolling.
    MIDGETSPTR->SetVisibleLines(15);
    MIDGETSPTR->Open(&ReplayBrowserNode);
}

void mmGameManager::SetGhostCollision(bool enabled)
{
    GhostCollisionEnabled = enabled;
    if (GhostCar)
        GhostCar->Car.Model.ClearFlags(INST_FLAG_COLLIDER); // re-applied by Update() after delay
    if (Current)
        Current->Player->Hud.SetMessage(
            LOC_TEXT(enabled ? "Ghost Collision: ON  (5s grace on race start)" : "Ghost Collision: OFF"), 3.0f);
}

bool mmGameManager::IsGhostCollisionEnabled() const
{
    return GhostCollisionEnabled;
}

void mmGameManager::BeDone()
{
    MMSTATE.GameState = mmGameState::Menus;
}

// ---------------------------------------------------------------------------
// Helper: draw a single-char wide-bar indicator.
// barChar fills [0..filled] columns, remainder stays as background dots.
// ---------------------------------------------------------------------------
static void DrawInputBar(i32 x, i32 y, u32 color, f32 value, i32 total_cols)
{
    i32 filled = static_cast<i32>(std::abs(value) * total_cols + 0.5f);
    filled     = (std::min)(filled, total_cols);
    char buf[33];
    for (i32 i = 0; i < total_cols; ++i)
        buf[i] = (i < filled) ? '#' : '.';
    buf[total_cols] = '\0';
    agiPrint(x, y, color, buf);
}

void mmGameManager::Cull()
{
    if (!Current || !Current->Player)
        return;

    // MOD (NOT vanilla): flight instrument overlay. Drawn here because this is an established agiPrintf
    // slot that runs every frame with a valid player; the call is inert unless the player is flying.
    VehDyn::DrawPlayerFlightHud();

    // Re-register in the print pass here too — belt-and-suspenders in case
    // the binary's imported constructor registered us only in a different pass.
    if (ReplayState == 1 || ReplayState == 2)
        CullMgr()->DeclarePrint(this);

    // Ghost trail — only during replay+race mode.
    if (ReplayState == 2 && ShowGhostTrail && GhostMode != 0 && GhostCar && ReplayData && PendingFrames > 1)
    {
        static constexpr i32 TrailSampleStep = 8;
        static constexpr i32 TrailSegsBehind = 20;
        static constexpr i32 TrailSegsAhead  = 40;
        static constexpr f32 TrailWidth       = 0.4f;
        static constexpr i32 MaxSegs          = TrailSegsBehind + TrailSegsAhead;

        Vector3 seg_starts[MaxSegs];
        Vector3 seg_ends[MaxSegs];
        f32     seg_widths[MaxSegs];
        u32     seg_colors[MaxSegs];
        i32     seg_count = 0;

        for (i32 i = 1; i <= TrailSegsBehind; ++i)
        {
            i32 f0 = static_cast<i32>(Frame) - i * TrailSampleStep;
            i32 f1 = static_cast<i32>(Frame) - (i - 1) * TrailSampleStep;
            if (f0 < 0) break;
            f32 alpha             = 1.0f - static_cast<f32>(i) / (TrailSegsBehind + 1);
            u32 a                 = static_cast<u32>(alpha * 160.0f) & 0xFF;
            seg_starts[seg_count] = ReplayData[f0].CarMatrix.m3;
            seg_ends  [seg_count] = ReplayData[f1].CarMatrix.m3;
            seg_widths[seg_count] = TrailWidth * alpha;
            seg_colors[seg_count] = (a << 24) | 0x808080;
            ++seg_count;
        }

        for (i32 i = 0; i < TrailSegsAhead; ++i)
        {
            i32 f0 = static_cast<i32>(Frame) + i * TrailSampleStep;
            i32 f1 = static_cast<i32>(Frame) + (i + 1) * TrailSampleStep;
            if (f1 >= static_cast<i32>(PendingFrames)) break;
            f32 alpha             = 1.0f - static_cast<f32>(i) / TrailSegsAhead;
            u32 a                 = static_cast<u32>(alpha * 200.0f) & 0xFF;
            seg_starts[seg_count] = ReplayData[f0].CarMatrix.m3;
            seg_ends  [seg_count] = ReplayData[f1].CarMatrix.m3;
            seg_widths[seg_count] = TrailWidth * (0.3f + 0.7f * alpha);
            seg_colors[seg_count] = (a << 24) | 0xFFDD00;
            ++seg_count;
        }

        if (seg_count > 0)
            agiMeshSet::DrawWideLines(seg_starts, seg_ends, seg_widths, seg_colors, seg_count);
    }

    // Telemetry overlay.
    // State 1 = recording (live player), state 2 = replay (ghost watch or race vs ghost).
    if (!ShowGhostTelemetry)
        return;
    if (ReplayState != 1 && ReplayState != 2)
        return;

    // In watch mode (state==2, GhostMode==0) source data from the recorded frame.
    // In all other cases (recording, race vs ghost) source from the live player sim.
    bool use_frame = (ReplayState == 2 && GhostMode == 0 && ReplayData && Frame < PendingFrames);

    f32 steer, throttle, brake, handbrake_f;
    f32 rpm, torque, hp, speed_mph, damage;
    f32 opt_rpm, max_rpm;
    f32 lat_fl, lat_fr, lat_bl, lat_br;   // lateral (cornering) slip
    f32 lon_fl, lon_fr, lon_bl, lon_br;   // longitudinal (drive/brake) slip
    f32 opt_slip_fl, opt_slip_fr, opt_slip_bl, opt_slip_br;
    f32 load_fl, load_fr, load_bl, load_br;
    f32 susp_fl, susp_fr, susp_bl, susp_br;
    bool on_fl, on_fr, on_bl, on_br;
    bool spinning;
    bool gear_changing;
    f32  time_in_gear;
    f32  surface_grip;
    bool collided;
    f32  spin_timer;
    const char* gear_str;
    char gear_buf[4] {};

    if (use_frame)
    {
        const mmReplayFrame& rf = ReplayData[Frame];
        steer       = static_cast<f32>(rf.Steering)  / 127.0f;
        throttle    = static_cast<f32>(rf.Throttle)  / 255.0f;
        brake       = static_cast<f32>(rf.Brakes)    / 255.0f;
        handbrake_f = static_cast<f32>(rf.HandBrake) / 255.0f;
        rpm         = rf.RPM;
        torque      = 0.0f;
        hp          = 0.0f;
        opt_rpm     = 0.0f;
        max_rpm     = 8000.0f;
        speed_mph   = rf.Speed * 2.23694f;
        damage      = rf.CurrentDamage;
        lat_fl = lat_fr = lat_bl = lat_br = 0.0f;
        lon_fl = lon_fr = lon_bl = lon_br = 0.0f;
        opt_slip_fl = opt_slip_fr = opt_slip_bl = opt_slip_br = 0.0f;
        load_fl = load_fr = load_bl = load_br = 0.0f;
        susp_fl = susp_fr = susp_bl = susp_br = 0.0f;
        on_fl = on_fr = on_bl = on_br = true;
        spinning     = false;
        gear_changing = false;
        time_in_gear  = 0.0f;
        surface_grip = rf.CarFrictionHandling;
        collided     = rf.HasCollided != 0;
        spin_timer   = 0.0f;
        if      (rf.Gear == 0) gear_str = "R";
        else if (rf.Gear == 1) gear_str = "N";
        else { arts_sprintf(gear_buf, "%d", rf.Gear - 1); gear_str = gear_buf; }
    }
    else
    {
        mmCarSim& sim = Current->Player->Car.Sim;
        steer       = GameInput()->GetSteering();
        throttle    = GameInput()->GetThrottle();
        brake       = GameInput()->GetBrakes();
        handbrake_f = GameInput()->GetHandBrake();
        rpm         = sim.Engine.RPM;
        torque      = sim.Engine.Torque;
        hp          = sim.Engine.Horsepower;
        opt_rpm     = sim.Engine.OptRPM;
        max_rpm     = sim.Engine.MaxRPM > 0.0f ? sim.Engine.MaxRPM : 8000.0f;
        speed_mph   = sim.SpeedMPH;
        damage      = sim.CurrentDamage;
        lat_fl = std::abs(sim.FrontLeft.LatSlipPercent);
        lat_fr = std::abs(sim.FrontRight.LatSlipPercent);
        lat_bl = std::abs(sim.BackLeft.LatSlipPercent);
        lat_br = std::abs(sim.BackRight.LatSlipPercent);
        lon_fl = std::abs(sim.FrontLeft.LongSlipPercent);
        lon_fr = std::abs(sim.FrontRight.LongSlipPercent);
        lon_bl = std::abs(sim.BackLeft.LongSlipPercent);
        lon_br = std::abs(sim.BackRight.LongSlipPercent);
        opt_slip_fl = sim.FrontLeft.OptimumSlipPercent;
        opt_slip_fr = sim.FrontRight.OptimumSlipPercent;
        opt_slip_bl = sim.BackLeft.OptimumSlipPercent;
        opt_slip_br = sim.BackRight.OptimumSlipPercent;
        load_fl = sim.FrontLeft.CurrentLoad;
        load_fr = sim.FrontRight.CurrentLoad;
        load_bl = sim.BackLeft.CurrentLoad;
        load_br = sim.BackRight.CurrentLoad;
        susp_fl = sim.FrontLeft.Suspension;
        susp_fr = sim.FrontRight.Suspension;
        susp_bl = sim.BackLeft.Suspension;
        susp_br = sim.BackRight.Suspension;
        on_fl   = sim.FrontLeft.OnGround  != 0;
        on_fr   = sim.FrontRight.OnGround != 0;
        on_bl   = sim.BackLeft.OnGround   != 0;
        on_br   = sim.BackRight.OnGround  != 0;
        spinning      = sim.SpinState != 0;
        gear_changing = sim.Trans.GearChanged != 0;
        time_in_gear  = sim.Trans.TimeInGear;
        surface_grip  = sim.CarFrictionHandling;
        collided      = sim.HasCollided != 0;
        spin_timer    = sim.SpinStartTimer;
        if      (sim.Trans.IsReverse()) gear_str = "R";
        else if (sim.Trans.IsNeutral()) gear_str = "N";
        else { arts_sprintf(gear_buf, "%d", sim.Trans.GetCurrentGear()); gear_str = gear_buf; }
    }

    i32 x0 = 8;
    i32 lh = agiFontHeight + 2;
    static constexpr i32 BarCols = 16;
    // Anchor near the top of the screen so the right-side shift/milestone log
    // has plenty of room to grow downward without clipping off the bottom.
    i32 y0 = 4;

    // Row 0: mode + speed + gear (yellow during gear change, cyan on collision)
    {
        u32 row0_col  = collided ? 0xFF00FFFF : 0xFFFFFFFF;
        u32 gear_col  = gear_changing ? 0xFFFFFF00 : row0_col;
        const char* mode_label = (ReplayState == 1) ? "REC" : (GhostMode == 0 ? "GHOST" : "RACE");
        agiPrintf(x0, y0, row0_col, "%s  %.0f mph", mode_label, speed_mph);
        agiPrintf(x0 + 14 * agiFontWidth, y0, gear_col, "G%s%s  %.2fs",
            gear_str, gear_changing ? "~" : "", time_in_gear);
    }

    // Row 1: steering centred bar (left of centre = left, right = right)
    {
        char buf[BarCols * 2 + 1];
        for (i32 i = 0; i < BarCols * 2; ++i) buf[i] = '.';
        buf[BarCols * 2] = '\0';
        if (steer < 0.0f)
        {
            i32 fill = static_cast<i32>(std::abs(steer) * BarCols + 0.5f);
            for (i32 i = BarCols - fill; i < BarCols; ++i) buf[i] = '#';
        }
        else
        {
            i32 fill = static_cast<i32>(steer * BarCols + 0.5f);
            for (i32 i = BarCols; i < BarCols + fill; ++i) buf[i] = '#';
        }
        agiPrintf(x0, y0 + lh,                    0xFFFFFFFF, "Str");
        agiPrint (x0 + 4 * agiFontWidth, y0 + lh, 0xFF88DDFF, buf);
    }

    // Row 2: throttle
    agiPrintf(x0, y0 + 2 * lh, 0xFFFFFFFF, "Thr");
    DrawInputBar(x0 + 4 * agiFontWidth, y0 + 2 * lh, 0xFF00FF44, throttle, BarCols);

    // Row 3: brake
    agiPrintf(x0, y0 + 3 * lh, 0xFFFFFFFF, "Brk");
    DrawInputBar(x0 + 4 * agiFontWidth, y0 + 3 * lh, 0xFFFF4444, brake, BarCols);

    // Row 4: handbrake + surface grip on same line
    {
        bool hb      = handbrake_f > 0.05f;
        u32 grip_col = surface_grip < 0.7f ? 0xFFFF8800 : (surface_grip < 0.9f ? 0xFFFFDD44 : 0xFF606060);
        agiPrintf(x0, y0 + 4 * lh, hb ? 0xFFFF4444 : 0xFF606060, "HB %s", hb ? "ON" : "--");
        agiPrintf(x0 + 7 * agiFontWidth, y0 + 4 * lh, grip_col, "Surf %.2f%s",
            surface_grip, surface_grip < 0.85f ? " LOW" : "");
    }

    // Row 5: RPM bar — '|' marks OptRPM (peak power), turns red past it
    {
        f32 rpm_frac = (std::min)(rpm / max_rpm, 1.0f);
        i32 filled   = static_cast<i32>(rpm_frac * BarCols + 0.5f);
        i32 opt_pos  = (opt_rpm > 0.0f) ? static_cast<i32>(opt_rpm / max_rpm * BarCols + 0.5f) : -1;
        char bar[BarCols + 1];
        for (i32 i = 0; i < BarCols; ++i)
            bar[i] = (i == opt_pos) ? '|' : (i < filled ? '#' : '.');
        bar[BarCols] = '\0';
        u32 rpm_col = (rpm > opt_rpm && opt_rpm > 0.0f) ? 0xFFFF2222 : 0xFFFF8800;
        agiPrintf(x0, y0 + 5 * lh, 0xFFFFFFFF, "RPM");
        agiPrint (x0 + 4 * agiFontWidth, y0 + 5 * lh, rpm_col, bar);
        agiPrintf(x0 + (4 + BarCols + 1) * agiFontWidth, y0 + 5 * lh, rpm_col, "%.0f/%.0f", rpm, max_rpm);
    }

    // Row 6: torque + HP (live only; blue tint when negative = engine braking)
    if (!use_frame)
    {
        u32 tq_col = torque < 0.0f ? 0xFF88AAFF : 0xFFFFFFFF;
        agiPrintf(x0, y0 + 6 * lh, tq_col, "Tq %.0fNm  HP %.0f", torque, hp);
    }

    // Row 7: damage bar scaled against MaxDamageScaled
    {
        f32 max_dmg  = use_frame ? 1000.0f : Current->Player->Car.Sim.MaxDamageScaled;
        if (max_dmg <= 0.0f) max_dmg = 1000.0f;
        f32 dmg_frac = (std::min)(damage / max_dmg, 1.0f);
        u32 dmg_col  = dmg_frac > 0.5f ? 0xFFFF4444 : 0xFFFFDD44;
        agiPrintf(x0, y0 + 7 * lh, 0xFFFFFFFF, "Dmg");
        DrawInputBar(x0 + 4 * agiFontWidth, y0 + 7 * lh, dmg_col, dmg_frac, BarCols);
        agiPrintf(x0 + (4 + BarCols + 1) * agiFontWidth, y0 + 7 * lh, dmg_col, "%.1f%%", dmg_frac * 100.0f);
    }

    // Row 8: spin warning (only when active)
    if (spinning)
        agiPrintf(x0, y0 + 8 * lh, 0xFFFF4444, "!! SPIN !!  %.1fs", spin_timer);

    // Rows 9-12: one wheel per row — FL FR BL BR
    // Each row: label  contact  [slip bar with |=opt]  susp:x.xx  ld:xxxx
    {
        // Scale: bars fill to 100% at 3x OptimumSlipPercent.
        // At exactly opt slip the tire is at peak grip — bar is 1/3 full.
        // Sliding well past opt fills the bar and turns red.
        // Falls back to a fixed 0.3 scale if opt_slip isn't set by the binary yet.
        static constexpr i32 HalfCols = 8; // 8 cols each for lat and lon
        auto make_bar = [](f32 slip, f32 opt_slip, char* buf) {
            f32 scale  = (opt_slip > 0.01f) ? (opt_slip * 3.0f) : 0.3f;
            f32 frac   = (std::min)(slip / scale, 1.0f);
            i32 filled = static_cast<i32>(frac * HalfCols + 0.5f);
            // '|' at 1/3 of bar = exactly opt_slip
            i32 opt_pos = HalfCols / 3;
            for (i32 i = 0; i < HalfCols; ++i)
                buf[i] = (i == opt_pos) ? '|' : (i < filled ? '#' : '.');
            buf[HalfCols] = '\0';
        };
        // Colour: green at grip, yellow past opt, red at full slide.
        auto slip_col2 = [](f32 slip, f32 opt_slip) -> u32 {
            f32 scale = (opt_slip > 0.01f) ? (opt_slip * 3.0f) : 0.3f;
            f32 t     = (std::min)(slip / scale, 1.0f);
            u32 r     = static_cast<u32>(t * 255.0f) & 0xFF;
            u32 g     = static_cast<u32>((1.0f - t) * 255.0f) & 0xFF;
            return 0xFF000000 | (r << 16) | (g << 8);
        };
        auto draw_whl = [&](i32 row, const char* label, bool on,
                            f32 lat, f32 lon, f32 opt_slip, f32 load, f32 susp) {
            i32 y       = y0 + row * lh;
            i32 xlatbar = x0 + 5 * agiFontWidth;
            i32 xlonbar = xlatbar + (HalfCols + 2) * agiFontWidth;
            i32 xafter  = xlonbar + (HalfCols + 1) * agiFontWidth;
            char lat_bar[HalfCols + 1], lon_bar[HalfCols + 1];
            make_bar(lat, opt_slip, lat_bar);
            make_bar(lon, opt_slip, lon_bar);
            agiPrintf(x0,    y, 0xFFAAAAAA, "%s %c", label, on ? 'O' : '_');
            agiPrint (xlatbar, y, slip_col2(lat, opt_slip), lat_bar); // lateral  = cornering
            agiPrint (xlonbar, y, slip_col2(lon, opt_slip), lon_bar); // longit.  = accel/brake
            if (!use_frame)
                agiPrintf(xafter, y, 0xFF888888, "sp:%.2f ld:%.0f", susp, load);
        };

        draw_whl(9,  "FL", on_fl, lat_fl, lon_fl, opt_slip_fl, load_fl, susp_fl);
        draw_whl(10, "FR", on_fr, lat_fr, lon_fr, opt_slip_fr, load_fr, susp_fr);
        draw_whl(11, "BL", on_bl, lat_bl, lon_bl, opt_slip_bl, load_bl, susp_bl);
        draw_whl(12, "BR", on_br, lat_br, lon_br, opt_slip_br, load_br, susp_br);
    }

    // Right-side panel — always visible during recording/replay.
    // Header: live timer + current gear. Body: shift log.
    {
        i32 sw = Pipe()->GetWidth();
        // Fixed pixel margin from right edge — wide enough for all columns plus safe margin.
        static constexpr i32 PanelWidth = 38; // chars wide
        i32 xr = sw - (PanelWidth + 4) * agiFontWidth;
        i32 yr = y0;

        // Live elapsed time from recording/playback start.
        f32 live_elapsed = Sim()->GetElapsed() - ReplayStartElapsed;
        // Total distance in meters, convert to feet for display (1m = 3.281ft).
        f32 dist_ft = RecordedDistM * 3.281f;

        // Row 0: live timer + current gear + time in gear.
        {
            i32 mins = static_cast<i32>(live_elapsed) / 60;
            f32 secs = live_elapsed - mins * 60.0f;
            u32 gear_col = gear_changing ? 0xFFFFFF00 : 0xFFFFFFFF;
            agiPrintf(xr, yr, 0xFFFFFFFF, "%d:%06.3f", mins, secs);
            agiPrintf(xr + 9 * agiFontWidth, yr, gear_col,
                "G%s  in:%.3fs", gear_str, time_in_gear);
        }

        // Row 1: distance travelled.
        agiPrintf(xr, yr + lh, 0xFF88AAFF, "dist %.1fm  %.1fft",
            RecordedDistM, dist_ft);

        // Row 2: separator + column header.
        agiPrintf(xr, yr + 2 * lh, 0xFF666666, "--------------------------------------");
        agiPrintf(xr, yr + 3 * lh, 0xFF999999, " T(s)    G->G   RPM     mph  TinG   dist");

        // Rows 4+: shift log entries, newest at bottom, up to 11 visible.
        static constexpr i32 MaxVisible = 11;
        i32 first = (std::max)(0, ShiftCount - MaxVisible);
        for (i32 i = first; i < ShiftCount; ++i)
        {
            const mmShiftEvent& ev = ShiftLog[i];
            i32 row       = 4 + (i - first);
            i32 from_disp = ev.FromGear <= 1 ? ev.FromGear : ev.FromGear - 1;
            i32 to_disp   = ev.ToGear   <= 1 ? ev.ToGear   : ev.ToGear   - 1;
            u32 col = (ev.ToGear > ev.FromGear) ? 0xFFCCFFCC : 0xFFFFAA44;
            agiPrintf(xr, yr + row * lh, col,
                "%7.3f  %d->%d  %5.0f  %5.1f  %.3f  %.1f",
                ev.Elapsed, from_disp, to_disp,
                ev.RPM, ev.SpeedMPH, ev.TimeInPrevGear, ev.DistanceM);
        }

        // Milestone section — shown below shift log.
        if (MilestoneCount > 0)
        {
            i32 base_row = 4 + (std::min)(ShiftCount, MaxVisible) + 1;
            agiPrintf(xr, yr + base_row * lh, 0xFF666666, "--------------------------------------");
            agiPrintf(xr, yr + (base_row + 1) * lh, 0xFF999999, " Milestone    T(s)    dist(m)   mph");
            static constexpr i32 MaxMilesVisible = 8;
            i32 mfirst = (std::max)(0, MilestoneCount - MaxMilesVisible);
            for (i32 i = mfirst; i < MilestoneCount; ++i)
            {
                const mmMilestone& m = MilestoneLog[i];
                i32 mrow = base_row + 2 + (i - mfirst);
                // Distance milestones cyan, speed milestones yellow.
                u32 mcol = (m.Label[0] == 'D') ? 0xFF88DDFF : 0xFFFFFF44;
                agiPrintf(xr, yr + mrow * lh, mcol,
                    " %-10s %6.3f  %7.1f  %5.1f",
                    m.Label, m.Elapsed, m.DistanceM, m.SpeedMPH);
            }
        }
    }
}

void mmGameManager::Reset()
{
    // Actual reset is handled in Update()
    NeedsReset = true;
    ReplayState = 0;
    PendingFrames = 0;
    GhostMode = 0;
    GhostCollisionEnableTime = 0.0f;
    PendingRaceVsGhost = false;
    PendingRecordAfterReset = false;
    ReplayScrubbing = false;
    ReplayLoopFrame = 0;
    if (GhostCar)
        GhostCar->Car.Model.ClearFlags(INST_FLAG_COLLIDER);

    // Hide ghost minimap icon and restore arrow to default (waypoints).
    if (GhostIconSlot >= 0)
        mmGame::OppIcons[GhostIconSlot].Enabled = false;

    if (Current && Current->Player)
    {
        Current->Player->Hud.Arrow.SetInterest(nullptr);
        Current->Player->Car.Model.PaintJobIndex = MMSTATE.CurrentColor;
    }
}

void mmGameManager::ResetRaceOnly()
{
    // Trigger the game-tree reset (player car re-constrained, countdown plays)
    // WITHOUT clearing replay/ghost state — so a loaded ghost keeps running.
    NeedsReset = true;
    PendingRecordAfterReset = false;
    PendingRaceVsGhost = false;

    if (Current && Current->Player)
        Current->Player->Car.Model.PaintJobIndex = MMSTATE.CurrentColor;
}

void mmGameManager::ScrubReplay(i32 delta)
{
    if (ReplayState != 2 || GhostMode != 0 || PendingFrames == 0 || !ReplayData)
        return;

    ReplayScrubbing = true;

    // Clamp within [0, PendingFrames-1].
    const i32 clamped = static_cast<i32>(Frame) + delta;
    Frame = static_cast<u32>(std::max(0, std::min(clamped, static_cast<i32>(PendingFrames) - 1)));

    // Sync PlaybackStartElapsed so that resuming playback continues from here.
    PlaybackStartElapsed = Sim()->GetElapsed() - ReplayData[Frame].TotalElapsed;
}

void mmGameManager::SetReplayLoopFrame()
{
    if (ReplayState != 2 || GhostMode != 0 || PendingFrames == 0)
        return;

    ReplayLoopFrame = Frame;

    if (Current && Current->Player)
    {
        Current->Player->Hud.SetMessage(
            LOC_TEXT(arts_formatf<64>("Loop point set: frame %u  [L=Clear  F9=Race from here  F10=Watch from here]", ReplayLoopFrame)),
            3.0f);
    }
}

void mmGameManager::ClearReplayLoopFrame()
{
    ReplayLoopFrame = 0;

    if (Current && Current->Player)
        Current->Player->Hud.SetMessage(LOC_TEXT("Loop point cleared"), 2.0f);
}

u32 mmGameManager::GetReplayLoopFrame() const
{
    return ReplayLoopFrame;
}

void mmGameManager::Update()
{
    ScreenClearCount = 3;

    if (ReplayState == 1 || ReplayState == 2)
        CullMgr()->DeclarePrint(this);

    if (NeedsReset)
    {
        gRandSeed = 1;

        // Save replay state before asNode::Reset() — some game mode subclasses
        // (mmSingleBlitz, mmSingleCircuit) call GameMgr()->Reset() internally
        // which would wipe ReplayState/PendingFrames/GhostMode.
        // We restore them immediately after so ghost playback survives a race reset.
        u32  savedReplayState   = ReplayState;
        u32  savedPendingFrames = PendingFrames;
        i32  savedGhostMode     = GhostMode;
        bool savedPendingRace   = PendingRaceVsGhost;
        bool savedPendingRec    = PendingRecordAfterReset;

        Frame = 0;
        asNode::Reset();
        NeedsReset = false;

        // Restore — if GameMgr()->Reset() fired during asNode::Reset() it set
        // NeedsReset=true again; clear that to avoid a double-reset loop.
        NeedsReset            = false;
        ReplayState           = savedReplayState;
        PendingFrames         = savedPendingFrames;
        GhostMode             = savedGhostMode;
        PendingRaceVsGhost    = savedPendingRace;
        PendingRecordAfterReset = savedPendingRec;

        Current->Player->Camera.FadeIn(1.0f, 0);

        if (PendingRaceVsGhost)
        {
            PendingRaceVsGhost = false;
            ReplayScrubbing    = false;

            // If a loop frame is set, start the ghost and player from that point.
            // Otherwise start from the very beginning of the recording.
            const bool hasLoop = (ReplayLoopFrame > 0 && ReplayLoopFrame < PendingFrames);
            Frame = hasLoop ? ReplayLoopFrame : 0;

            if (Current && Current->Player)
            {
                mmCarSim& sim = Current->Player->Car.Sim;
                if (hasLoop)
                {
                    const mmReplayFrame& lf = ReplayData[Frame];
                    sim.ICS.Matrix          = lf.CarMatrix;
                    sim.ICS.LinearMomentum  = {};
                    sim.ICS.AngularMomentum = {};
                    sim.Speed               = lf.Speed;
                    sim.SpeedMPH            = lf.Speed * 2.23694f;
                    sim.Trans.SetCurrentGear(lf.Gear);
                }
                else
                {
                    sim.ICS.Matrix          = ReplayStart.CarMatrix;
                    sim.ICS.LinearMomentum  = ReplayStart.LinearMomentum;
                    sim.ICS.AngularMomentum = ReplayStart.AngularMomentum;
                    sim.Speed               = ReplayStart.Speed;
                    sim.SpeedMPH            = ReplayStart.Speed * 2.23694f;
                    sim.Trans.SetCurrentGear(ReplayStart.Gear);
                }
                sim.ICS.LinearVelocity  = {};
                sim.ICS.AngularVelocity = {};
            }

            ReplayState = 2;
            GhostMode   = 1;
            PlaybackStartElapsed     = Sim()->GetElapsed() - ReplayData[Frame].TotalElapsed;
            GhostCollisionEnableTime = Sim()->GetElapsed() + 5.0f;

            if (GhostIconSlot >= 0 && Current && Current->Player)
            {
                mmGame::OppIcons[GhostIconSlot].Enabled = true;
                Current->Player->HudMap.RegisterOpponents(mmGame::OppIcons, GhostIconSlot + 1);
            }
            if (GhostCar && Current && Current->Player)
                Current->Player->Hud.Arrow.SetInterest(&GhostCar->Car.Sim.ICS.Matrix.m3);

            if (Current && Current->Player)
            {
                CStringBuffer<64> hint = "Race vs Ghost!  [F9=Restart  F10=Watch]";
                if (hasLoop)
                    hint = arts_formatf<64>("Race vs Ghost from frame %u!  [F9=Restart  F10=Watch]", ReplayLoopFrame);
                Current->Player->Hud.SetMessage(LOC_TEXT(hint.get()), 1e30f);
            }
        }
        else if (PendingRecordAfterReset)
        {
            PendingRecordAfterReset = false;
            StartRecording();
        }
        else if (savedGhostMode == 1 && savedReplayState == 2)
        {
            // Plain race reset (F4) while ghost was running — re-enable icon/arrow
            // that mmGameManager::Reset() may have cleared during asNode::Reset().
            if (GhostIconSlot >= 0 && Current && Current->Player)
            {
                mmGame::OppIcons[GhostIconSlot].Enabled = true;
                Current->Player->HudMap.RegisterOpponents(mmGame::OppIcons, GhostIconSlot + 1);
            }
            if (GhostCar && Current && Current->Player)
                Current->Player->Hud.Arrow.SetInterest(&GhostCar->Car.Sim.ICS.Matrix.m3);
        }
    }

    DebugLog('dees', &gRandSeed, sizeof(gRandSeed));

    if (ReplayState == 2 && ReplayData && Frame < PendingFrames)
    {
        // Advance the frame index by elapsed wall time so playback speed is
        // independent of actual tick rate (fixes ghost appearing faster/slower
        // than the player car when framerate differs from recording framerate).
        // Scrub mode (user stepped frames manually) suspends this until resumed.
        if (!ReplayScrubbing)
        {
            f32 playback_elapsed = Sim()->GetElapsed() - PlaybackStartElapsed;
            while (Frame + 1 < PendingFrames && ReplayData[Frame + 1].TotalElapsed <= playback_elapsed)
                ++Frame;
        }

        const mmReplayFrame& rf = ReplayData[Frame];

        if (Current && Current->Player)
        {
            if (GhostMode == 0)
            {
                // Watch mode: player car follows the recording exactly.
                mmCarSim& sim           = Current->Player->Car.Sim;
                sim.ICS.Matrix               = rf.CarMatrix;
                sim.ICS.LinearMomentum       = {};
                sim.ICS.AngularMomentum      = {};
                sim.Speed                    = rf.Speed;
                sim.SpeedMPH                 = rf.Speed * 2.23694f;
                sim.Engine.RPM               = rf.RPM;
                sim.CurrentDamage            = rf.CurrentDamage;
                sim.SmokePtx                 = rf.SmokePtx;
                sim.CarFrictionHandling      = rf.CarFrictionHandling;
                sim.FrontLeft.Rotation       = rf.WheelRotFL;
                sim.FrontRight.Rotation      = rf.WheelRotFR;
                sim.BackLeft.Rotation        = rf.WheelRotBL;
                sim.BackRight.Rotation       = rf.WheelRotBR;
                sim.HasCollided              = rf.HasCollided;
                sim.Trans.SetCurrentGear(rf.Gear);
            }
            // Race mode (GhostMode == 1): player drives freely, ghost car carries the recording.
        }

        if (Current && Current->Player)
        {
            f32 elapsed = rf.TotalElapsed;
            i32 mins    = static_cast<i32>(elapsed) / 60;
            i32 secs    = static_cast<i32>(elapsed) % 60;
            i32 ms      = static_cast<i32>((elapsed - static_cast<i32>(elapsed)) * 100.0f);

            if (GhostMode == 1 && GhostCar)
            {
                // Delta: positive = player behind ghost, negative = player ahead.
                f32 player_elapsed = Sim()->GetElapsed() - PlaybackStartElapsed;
                f32 delta          = player_elapsed - rf.TotalElapsed;
                f32 abs_delta      = std::abs(delta);
                i32 d_secs         = static_cast<i32>(abs_delta);
                i32 d_cs           = static_cast<i32>((abs_delta - d_secs) * 100.0f);
                const char* dsign  = delta >= 0.0f ? "+" : "-";
                Current->Player->Hud.SetMessage2(
                    LOC_TEXT(arts_formatf<64>("Ghost %d:%02d.%02d  %s%d.%02d", mins, secs, ms, dsign, d_secs, d_cs)));
            }
            else
            {
                if (ReplayScrubbing)
                {
                    // Show frame counter and loop point while scrubbing.
                    CStringBuffer<64> loop_str;
                    if (ReplayLoopFrame > 0)
                        loop_str = arts_formatf<64>("  loop@%u", ReplayLoopFrame);
                    Current->Player->Hud.SetMessage2(LOC_TEXT(
                        arts_formatf<64>("|| %d:%02d.%02d  [%u/%u]%s", mins, secs, ms, Frame, PendingFrames - 1, loop_str.get())));
                }
                else
                {
                    Current->Player->Hud.SetMessage2(
                        LOC_TEXT(arts_formatf<32>("Replay %d:%02d.%02d", mins, secs, ms)));
                }
            }

        }

        // Replay/ghost finished when we've reached the last recorded frame.
        // If a loop point is set (watch mode only), rewind there instead of stopping.
        if (Frame + 1 >= PendingFrames)
        {
            const bool wasRacing = (GhostMode == 1);

            if (!wasRacing && ReplayLoopFrame > 0 && ReplayLoopFrame < PendingFrames)
            {
                // Auto-loop back to the marked frame.
                Frame = ReplayLoopFrame;
                ReplayScrubbing      = false;
                PlaybackStartElapsed = Sim()->GetElapsed() - ReplayData[Frame].TotalElapsed;
            }
            else
            {
                ReplayState = 0;
                GhostMode   = 0;
                ReplayScrubbing = false;

                if (GhostIconSlot >= 0)
                    mmGame::OppIcons[GhostIconSlot].Enabled = false;

                if (Current && Current->Player)
                {
                    Current->Player->Hud.Arrow.SetInterest(nullptr);
                    Current->Player->Hud.SetMessage2(LOC_TEXT(""));
                    const char* hint = wasRacing
                        ? "Ghost finished  [F9=Restart  F10=Watch]"
                        : "Replay finished  [F10=Replay again  F9=Race it]";
                    Current->Player->Hud.SetMessage(LOC_TEXT(hint), 1e30f);
                    Current->Player->Car.Model.PaintJobIndex = MMSTATE.CurrentColor;
                }
            }
        }

        asNode::Update();
    }
    else if (ReplayState == 1)
    {
        // Grow buffer on demand (but never past ReplayMaxCapacity).
        if (Frame >= ReplayCapacity)
        {
            if (Frame < ReplayMaxCapacity)
                EnsureReplayCapacity(Frame + 1);
            else
                Frame = ReplayMaxCapacity - 1;
        }

        mmReplayFrame& rf = ReplayData[Frame];

        f32 relElapsed  = Sim()->GetElapsed() - ReplayStartElapsed;
        rf.UpdateDelta  = Sim()->GetUpdateDelta();
        rf.TotalElapsed = relElapsed;
        rf.Steering     = static_cast<i8>(GameInput()->GetSteering()  * 127.0f);
        rf.Brakes       = static_cast<u8>(GameInput()->GetBrakes()    * 255.0f);
        rf.Throttle     = static_cast<u8>(GameInput()->GetThrottle()  * 255.0f);
        rf.HandBrake    = static_cast<u8>(GameInput()->GetHandBrake() * 255.0f);

        if (Current && Current->Player)
        {
            mmCarSim& sim = Current->Player->Car.Sim;
            rf.CarMatrix            = sim.ICS.Matrix;
            rf.Speed                = sim.Speed;
            rf.RPM                  = sim.Engine.RPM;
            rf.CurrentDamage        = sim.CurrentDamage;
            rf.SmokePtx             = sim.SmokePtx;
            rf.CarFrictionHandling  = sim.CarFrictionHandling;
            rf.WheelRotFL           = sim.FrontLeft.Rotation;
            rf.WheelRotFR           = sim.FrontRight.Rotation;
            rf.WheelRotBL           = sim.BackLeft.Rotation;
            rf.WheelRotBR           = sim.BackRight.Rotation;
            rf.HasCollided          = static_cast<u8>(sim.HasCollided != 0 ? 1 : 0);
            rf.Gear                 = static_cast<i8>(sim.Trans.CurrentGear);

            // Accumulate distance from speed (m/s * dt = meters).
            RecordedDistM += sim.Speed * Sim()->GetUpdateDelta();

            // Check distance and speed milestones.
            auto log_milestone = [&](const char* label) {
                if (MilestoneCount >= MaxMilestones) return;
                mmMilestone& m = MilestoneLog[MilestoneCount++];
                arts_strcpy(m.Label, label);
                m.Elapsed   = relElapsed;
                m.DistanceM = RecordedDistM;
                m.SpeedMPH  = sim.SpeedMPH;
                m.RPM       = sim.Engine.RPM;
                m.Gear      = static_cast<i8>(sim.Trans.CurrentGear);
            };
            for (u32 i = 0; i < ARTS_SIZE(DistMilestones); ++i)
            {
                if (!(DistMilestoneMask & (1u << i)) && RecordedDistM >= DistMilestones[i])
                {
                    DistMilestoneMask |= (1u << i);
                    char label[12];
                    arts_sprintf(label, "D:%.0fm", DistMilestones[i]);
                    log_milestone(label);
                }
            }
            for (u32 i = 0; i < ARTS_SIZE(SpeedMilestones); ++i)
            {
                if (!(SpeedMilestoneMask & (1u << i)) && sim.SpeedMPH >= SpeedMilestones[i])
                {
                    SpeedMilestoneMask |= (1u << i);
                    char label[12];
                    arts_sprintf(label, "S:%.0fmph", SpeedMilestones[i]);
                    log_milestone(label);
                }
            }

            // Detect upshifts and downshifts — log each gear change.
            i8 cur_gear = static_cast<i8>(sim.Trans.CurrentGear);
            if (LastGear != -1 && cur_gear != LastGear && ShiftCount < MaxShiftEvents)
            {
                mmShiftEvent& ev   = ShiftLog[ShiftCount++];
                ev.Frame           = Frame;
                ev.FromGear        = LastGear;
                ev.ToGear          = cur_gear;
                ev.RPM             = sim.Engine.RPM;
                ev.SpeedMPH        = sim.SpeedMPH;
                ev.TimeInPrevGear  = sim.Trans.TimeInGear;
                ev.Elapsed         = relElapsed;
                ev.DistanceM       = RecordedDistM;
            }
            LastGear = cur_gear;

            i32 mins = static_cast<i32>(relElapsed) / 60;
            i32 secs = static_cast<i32>(relElapsed) % 60;
            i32 ms   = static_cast<i32>((relElapsed - static_cast<i32>(relElapsed)) * 100.0f);
            Current->Player->Hud.SetMessage2(
                LOC_TEXT(arts_formatf<32>("REC %d:%02d.%02d", mins, secs, ms)));
        }

        asNode::Update();

        if (Frame < ReplayMaxCapacity - 1)
            ++Frame;
    }
    else
    {
        asNode::Update();
    }
}

void mmGameManager::StartRecording()
{
    if (ReplayCapacity == 0)
        EnsureReplayCapacity(ReplayInitialCapacity);

    Frame = 0;
    ReplayState = 1;
    ReplayStartElapsed = Sim()->GetElapsed();
    ShiftCount        = 0;
    LastGear          = -1;
    RecordedDistM     = 0.0f;
    MilestoneCount    = 0;
    DistMilestoneMask = 0;
    SpeedMilestoneMask = 0;

    if (Current && Current->Player)
    {
        mmCarSim& sim                = Current->Player->Car.Sim;
        ReplayStart.CarMatrix        = sim.ICS.Matrix;
        ReplayStart.LinearMomentum   = sim.ICS.LinearMomentum;
        ReplayStart.AngularMomentum  = sim.ICS.AngularMomentum;
        ReplayStart.Gear             = sim.Trans.CurrentGear;
        ReplayStart.Speed            = sim.Speed;
        LastGear                     = static_cast<i8>(sim.Trans.CurrentGear);

        Current->Player->Hud.SetMessage(LOC_TEXT("Recording..."), 2.0f);
    }
}

static const char* const ReplayAdjectives[] = {
    "swift", "turbo", "wild", "clean", "lucky", "rapid", "nitro", "slick",
    "bold", "dusty", "crazy", "smooth", "rusty", "flying", "rubber", "epic",
};

static const char* const ReplayNouns[] = {
    "robin", "eagle", "rocket", "ghost", "wheel", "cobra", "falcon", "piston",
    "racer", "viper", "comet", "bullet", "bandit", "baron", "hornet", "titan",
};

static const char* PickReplayWord(const char* const* table, usize count, u32 seed)
{
    return table[seed % count];
}

void mmGameManager::StopRecording()
{
    if (ReplayState != 1)
        return;

    PendingFrames = Frame;
    ReplayState = 0;

    if (Current && Current->Player)
        Current->Player->Hud.SetMessage2(LOC_TEXT(""));

    // Always overwrite session.rpl for quick F9/F11 access.
    SaveReplay("session.rpl"_xconst);

    // Generate a memorable name: "<adj>_<noun>_MMDD_HHMM"
    SYSTEMTIME st;
    GetLocalTime(&st);
    u32 seed = static_cast<u32>(st.wSecond) + static_cast<u32>(st.wMinute) * 60
             + static_cast<u32>(st.wHour) * 3600 + static_cast<u32>(st.wDay) * 86400;
    const char* adj  = PickReplayWord(ReplayAdjectives, ARTS_SIZE(ReplayAdjectives), seed);
    const char* noun = PickReplayWord(ReplayNouns, ARTS_SIZE(ReplayNouns), seed / ARTS_SIZE(ReplayAdjectives));

    char timed_path[64];
    arts_sprintf(timed_path, "replay_%s_%s_%02d%02d_%02d%02d.rpl",
        adj, noun, st.wMonth, st.wDay, st.wHour, st.wMinute);
    SaveReplay(timed_path);

    // Show the generated name on the HUD so the player knows what to look for.
    if (Current && Current->Player)
        Current->Player->Hud.SetMessage(
            LOC_TEXT(arts_formatf<64>("Saved: %s_%s", adj, noun)), 4.0f);

    Displayf("mmGameManager: saved replay to '%s'", timed_path);

    // Write shift log CSV alongside the replay file.
    if (ShiftCount > 0)
    {
        char csv_path[64];
        arts_sprintf(csv_path, "shifts_%s_%s_%02d%02d_%02d%02d.csv",
            adj, noun, st.wMonth, st.wDay, st.wHour, st.wMinute);

        Ptr<Stream> csv { arts_fopen(csv_path, "w") };
        if (csv)
        {
            // Header
            csv->PutString("elapsed_s,frame,from_gear,to_gear,rpm,speed_mph,time_in_prev_gear_s,distance_m\n");
            for (i32 i = 0; i < ShiftCount; ++i)
            {
                const mmShiftEvent& ev = ShiftLog[i];
                i32 from_disp = ev.FromGear <= 1 ? ev.FromGear : ev.FromGear - 1;
                i32 to_disp   = ev.ToGear   <= 1 ? ev.ToGear   : ev.ToGear   - 1;
                csv->Printf("%.3f,%u,%d,%d,%.0f,%.2f,%.3f,%.1f\n",
                    ev.Elapsed, ev.Frame, from_disp, to_disp,
                    ev.RPM, ev.SpeedMPH, ev.TimeInPrevGear, ev.DistanceM);
            }
            Displayf("mmGameManager: shift log written to '%s' (%d events)", csv_path, ShiftCount);
        }

        // Also dump to Displayf console for immediate reading.
        Displayf("--- Shift log (%d shifts) ---", ShiftCount);
        Displayf("  T(s)    Frm  G->G   RPM     mph  TinG    dist(m)");
        for (i32 i = 0; i < ShiftCount; ++i)
        {
            const mmShiftEvent& ev = ShiftLog[i];
            i32 from_disp = ev.FromGear <= 1 ? ev.FromGear : ev.FromGear - 1;
            i32 to_disp   = ev.ToGear   <= 1 ? ev.ToGear   : ev.ToGear   - 1;
            Displayf("  %6.3f  %4u  %d->%d  %5.0f  %5.1f  %.3f  %.1f",
                ev.Elapsed, ev.Frame, from_disp, to_disp,
                ev.RPM, ev.SpeedMPH, ev.TimeInPrevGear, ev.DistanceM);
        }
        Displayf("----------------------------");
    }

    // Write milestone log CSV.
    if (MilestoneCount > 0)
    {
        char mcsv_path[64];
        arts_sprintf(mcsv_path, "miles_%s_%s_%02d%02d_%02d%02d.csv",
            adj, noun, st.wMonth, st.wDay, st.wHour, st.wMinute);
        Ptr<Stream> mcsv { arts_fopen(mcsv_path, "w") };
        if (mcsv)
        {
            mcsv->PutString("label,elapsed_s,distance_m,speed_mph,rpm,gear\n");
            for (i32 i = 0; i < MilestoneCount; ++i)
            {
                const mmMilestone& m = MilestoneLog[i];
                i32 g = m.Gear <= 1 ? m.Gear : m.Gear - 1;
                mcsv->Printf("%s,%.3f,%.2f,%.2f,%.0f,%d\n",
                    m.Label, m.Elapsed, m.DistanceM, m.SpeedMPH, m.RPM, g);
            }
            Displayf("mmGameManager: milestone log written to '%s' (%d events)", mcsv_path, MilestoneCount);
        }

        Displayf("--- Milestone log ---");
        Displayf("  Label      T(s)    dist(m)   mph    RPM   G");
        for (i32 i = 0; i < MilestoneCount; ++i)
        {
            const mmMilestone& m = MilestoneLog[i];
            i32 g = m.Gear <= 1 ? m.Gear : m.Gear - 1;
            Displayf("  %-10s %6.3f  %7.2f  %5.1f  %5.0f  %d",
                m.Label, m.Elapsed, m.DistanceM, m.SpeedMPH, m.RPM, g);
        }
        Displayf("---------------------");
    }

    // If the browser was already open, refresh it so the new file appears immediately.
    if (MIDGETSPTR && MIDGETSPTR->IsOpen())
        OpenReplayBrowser();
}

void mmGameManager::StartReplay()
{
    if (PendingFrames == 0)
        return;

    // Start from loop point if set, otherwise from the beginning.
    Frame = (ReplayLoopFrame > 0 && ReplayLoopFrame < PendingFrames) ? ReplayLoopFrame : 0;
    ReplayState      = 2;
    GhostMode        = 0;
    ReplayScrubbing  = false;
    PlaybackStartElapsed = Sim()->GetElapsed() - ReplayData[Frame].TotalElapsed;

    if (Current && Current->Player)
    {
        mmCarSim& sim = Current->Player->Car.Sim;

        if (Frame == 0)
        {
            sim.ICS.Matrix          = ReplayStart.CarMatrix;
            sim.ICS.LinearMomentum  = ReplayStart.LinearMomentum;
            sim.ICS.AngularMomentum = ReplayStart.AngularMomentum;
            sim.Speed               = ReplayStart.Speed;
            sim.SpeedMPH            = ReplayStart.Speed * 2.23694f;
            sim.Trans.SetCurrentGear(ReplayStart.Gear);
        }
        else
        {
            // Snap to the loop frame's recorded state.
            const mmReplayFrame& lf = ReplayData[Frame];
            sim.ICS.Matrix          = lf.CarMatrix;
            sim.ICS.LinearMomentum  = {};
            sim.ICS.AngularMomentum = {};
            sim.Speed               = lf.Speed;
            sim.SpeedMPH            = lf.Speed * 2.23694f;
            sim.Trans.SetCurrentGear(lf.Gear);
        }
        sim.ICS.LinearVelocity  = {};
        sim.ICS.AngularVelocity = {};

        Current->Player->Car.Model.PaintJobIndex = (MMSTATE.CurrentColor + 1) % 8;

        CStringBuffer<64> hint = "Replaying...  [F10=Restart  F9=Race it]";
        if (ReplayLoopFrame > 0)
            hint = arts_formatf<64>("Replaying from frame %u  [F10=Restart  F9=Race it  L=Clear loop]", ReplayLoopFrame);
        Current->Player->Hud.SetMessage(LOC_TEXT(hint.get()), 1e30f);
    }
}

void mmGameManager::StartRaceVsGhost()
{
    if (PendingFrames == 0)
        return;

    // Trigger a full race reset so the countdown plays — the ghost and player
    // both wait at the start line. After asNode::Reset() fires in Update(),
    // PendingRaceVsGhost is handled to teleport the player and start playback.
    PendingRaceVsGhost = true;
    PendingRecordAfterReset = false;
    NeedsReset = true;

    if (Current && Current->Player)
        Current->Player->Hud.SetMessage(LOC_TEXT("Get ready...  Race vs Ghost!"), 1e30f);
}

void mmGameManager::ResetAndRecord()
{
    Reset();
    PendingRecordAfterReset = true;
}

void mmGameManager::LoadReplayData(aconst char* path)
{
    Frame = 0;

    Ptr<Stream> file {arts_fopen(path, "r")};

    if (!file)
    {
        Errorf("Couldn't load replay '%s'", path);
        return;
    }

    char magic[8];
    file->Read(magic, sizeof(magic));

    u32 frame_size = 0;
    file->Read(&frame_size, sizeof(frame_size));

    if (std::memcmp(magic, ReplayMagic, 8) != 0 || frame_size != sizeof(mmReplayFrame))
    {
        Errorf("Version mismatch on '%s', cannot load (expected REPLAY40 with frame size %u, got size %u).",
            path, static_cast<u32>(sizeof(mmReplayFrame)), frame_size);
        return;
    }

    u32 frame_count = 0;
    file->Read(&frame_count, sizeof(frame_count));

    if (frame_count == 0 || frame_count > ReplayMaxCapacity)
    {
        Errorf("Replay '%s' has invalid frame count %u.", path, frame_count);
        return;
    }

    file->Read(&ReplayStart, sizeof(ReplayStart));
    EnsureReplayCapacity(frame_count);
    file->Read(ReplayData, sizeof(mmReplayFrame) * frame_count);
    Frame = frame_count;
    PendingFrames = frame_count;

    Displayf("mmGameManager: loaded %u replay frames from '%s'", frame_count, path);
}

void mmGameManager::LoadReplay(aconst char* path)
{
    LoadReplayData(path);
    if (Frame > 0)
    {
        if (Current && Current->Player)
            Current->Player->Hud.SetMessage(LOC_TEXT("Replay loaded"), 2.0f);
        StartReplay();
    }
}

void mmGameManager::LoadAndRace(aconst char* path)
{
    LoadReplayData(path);
    if (Frame > 0)
    {
        if (Current && Current->Player)
            Current->Player->Hud.SetMessage(LOC_TEXT("Ghost loaded"), 2.0f);
        StartRaceVsGhost();
    }
}

void mmGameManager::SaveReplay(aconst char* path)
{
    if (Frame == 0)
    {
        Warningf("mmGameManager::SaveReplay: no frames to save.");
        return;
    }

    Ptr<Stream> file {arts_fopen(path, "w")};

    if (!file)
    {
        Errorf("Couldn't write replay '%s'...", path);
        return;
    }

    u32 frame_size  = sizeof(mmReplayFrame);
    u32 frame_count = Frame;

    file->Write(ReplayMagic, 8);
    file->Write(&frame_size,  sizeof(frame_size));
    file->Write(&frame_count, sizeof(frame_count));
    file->Write(&ReplayStart, sizeof(ReplayStart));
    file->Write(ReplayData, sizeof(mmReplayFrame) * frame_count);

    Displayf("mmGameManager: saved %u replay frames to '%s'", frame_count, path);

    if (Current && Current->Player)
        Current->Player->Hud.SetMessage(LOC_TEXT("Replay saved"), 2.0f);
}

void mmGameManager::InitGhostCar(aconst char* car_name, aconst char* map_name)
{
    GhostIconSlot = -1;

    if (!GhostCar)
    {
        GhostCar = arnew mmGhostCar();
        AddChild(GhostCar.get());
    }

    GhostCar->Init(car_name, map_name);

    // Use a paint job different from the player's selected color.
    // MMSTATE.CurrentColor is set by the UI color picker; cycle past it.
    GhostCar->Car.Model.PaintJobIndex = (MMSTATE.CurrentColor + 1) % 8;

    // Claim a minimap icon slot for the ghost (just past the AI opponents).
    // Don't call RegisterOpponents here — InitHUD hasn't run yet, so any
    // call we make would be overwritten. We register lazily in StartRaceVsGhost.
    if (Current)
    {
        i32 opp_count = Current->HasAIMap ? AIMAP.NumOpponents : 0;
        if (opp_count < static_cast<i32>(mmGame::MaxOpponents))
        {
            GhostIconSlot = opp_count;
            OppIconInfo& icon = mmGame::OppIcons[GhostIconSlot];
            icon = {};
            icon.Color    = 0xFF00FFFF; // Cyan — in the DrawOpponents color switch
            icon.Enabled  = false;
            icon.Position = &GhostCar->Car.Sim.ICS.Matrix;
            icon.Place    = OPP_ICON_BLANK;
            arts_strcpy(icon.Name, "Ghost");
        }
    }
}

f32 mmGameManager::GetSteering()
{
    if (MIDGETSPTR && MIDGETSPTR->IsOpen()) return 0.0f;
    if (GhostMode == 0 && ReplayState == 2 && ReplayData && Frame < PendingFrames)
        return static_cast<f32>(ReplayData[Frame].Steering) / 127.0f;
    return GameInput()->GetSteering();
}

f32 mmGameManager::GetThrottle()
{
    if (MIDGETSPTR && MIDGETSPTR->IsOpen()) return 0.0f;
    if (GhostMode == 0 && ReplayState == 2 && ReplayData && Frame < PendingFrames)
        return static_cast<f32>(ReplayData[Frame].Throttle) / 255.0f;
    return GameInput()->GetThrottle();
}

f32 mmGameManager::GetBrakes()
{
    if (MIDGETSPTR && MIDGETSPTR->IsOpen()) return 0.0f;
    if (GhostMode == 0 && ReplayState == 2 && ReplayData && Frame < PendingFrames)
        return static_cast<f32>(ReplayData[Frame].Brakes) / 255.0f;
    return GameInput()->GetBrakes();
}

// ?mmGameManagerMetaClass@@3VMetaClass@@A
ARTS_IMPORT extern MetaClass mmGameManagerMetaClass;

MetaClass* mmGameManager::GetClass()
{
    return &mmGameManagerMetaClass;
}

#ifdef ARTS_DEV_BUILD
void mmGameManager::AddWidgets(Bank* bank)
{
    asNode::AddWidgets(bank);
}
#endif

void mmGameManager::DeclareFields()
{
    asNode::DeclareFields();
}

// Phase 3 (de-ossify, POC): the metaclass allocate/free thunks. The binary's `new_mmGameManager`/
// `delete_mmGameManager` hard-code the element size (0x5C) — porting them to C++ uses sizeof(mmGameManager)
// instead, so the asm no longer pins this struct's size (its check_size can later be dropped). MSVC array
// new[]/delete[] reproduce the exact binary ABI (4-byte count prefix + the same ARTS heap via the global
// operator new[] override). These are the `allocate`/`free` callbacks the asm-resident MetaClass passes.

// ?new_mmGameManager@@YAPAXH@Z
ARTS_EXPORT void* new_mmGameManager(i32 count)
{
    return new mmGameManager[count];
}

// ?delete_mmGameManager@@YAXPAXH@Z
ARTS_EXPORT void delete_mmGameManager(void* ptr, i32 /*flags*/)
{
    delete[] static_cast<mmGameManager*>(ptr);
}
