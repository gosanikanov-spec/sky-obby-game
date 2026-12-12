// Sky Obby: a multiplayer 3D obstacle course written in C++ with raylib.
//
//   ./obby                        play alone
//   ./obby host [name]            run a server on this Mac and play on it
//   ./obby server [port]          run only the server (no window)
//   ./obby join <address> [name]  join a server
//
// Rendering: HDR scene with physically based lighting (GGX), soft sun shadows,
// procedural materials (concrete, moss, wood, metal, fabric, skin, rock, lava) with
// surface detail, screen-space ambient occlusion, bloom, sun rays, ACES tone mapping,
// color grading, vignette, film grain and FXAA.

#include "platform.h"   // must come before raylib.h
#include "raylib.h"
#include "rlgl.h"
#include "raymath.h"
#include "net.h"
#include "portmap.h"
#include "discord.h"
#include "body_mesh.h"
#include "sound.h"
#include "voxel.h"
#include <csignal>
#include <vector>
#include <cmath>
#include <ctime>
#include <thread>
#include <algorithm>
#include <string>
#include <map>
#include <cstring>
#include <cstdint>

// ---------- settings ----------
struct Settings {
    int quality = 2;   // 0 low, 1 medium, 2 high: world detail (grass, embers, lava) and the preset below
    float renderScale = 1.0f;
    int shadows = 2;   // 0 off, 1 low, 2 high
    bool ao = true, bloom = true, rays = true, film = true, aa = true;
    bool vsync = true, fullscreen = false, showFps = false;
    int fpsCap = 3;
    float fov = 65, sens = 1.0f, volume = 0.8f;
    bool internet = false, discordOn = true;
    std::string name, lastJoin, serverName, discordAppId;
};
static const int FPS_CAPS[] = {30, 60, 120, 144, 0};
static const char* FPS_NAMES[] = {"30", "60", "120", "144", "Unlimited"};
static const char* SHADOW_NAMES[] = {"Off", "Low", "High"};
static const char* QUALITY_NAMES[] = {"Low", "Medium", "High"};
static Settings cfg;
static void ApplyQuality(int q) {
    cfg.quality = q;
    const float scale[3] = {0.75f, 0.9f, 1.0f};
    cfg.renderScale = scale[q];
    cfg.shadows = q == 2 ? 2 : 1;
    cfg.ao = q >= 1; cfg.rays = q >= 1; cfg.bloom = true; cfg.aa = true;
}

// ---------- tuning ----------
static const float G = 72.0f;
static const float DT = 1.0f / 240.0f;
static const float WALK = 5.8f;
static const float JUMP = 18.5f;
static const float ACCEL = 160.0f;
static const float BOUNCE_LAUNCH = 37.0f;
static const float PLAYER_MASS = 70.0f, CRATE_MASS = 60.0f;
static const float KILL_Y = -8.0f;
static const float RESPAWN_TIME = 1.6f;
static const float SHADOW_HALF = 36.0f;

enum Kind { NORMAL, BOUNCE, FALLING, CONVEYOR, CHECKPOINT, GOAL, WALL, KILL };
enum Pattern {
    P_CONCRETE = 0, P_LAVA = 1, P_NEON = 2, P_SKY = 3, P_CLOUD = 4, P_PLASTIC = 5, P_SKIN = 6, P_FABRIC = 7,
    P_HAIR = 8, P_EYE = 9, P_METAL = 10, P_WOOD = 11, P_RUBBER = 12, P_MOSSY = 13, P_GOLD = 14, P_ROCK = 15, P_GLOW = 16, P_CLIFF = 17, P_BODY = 18, P_GRASS = 19, P_MAGMA = 20, P_PAD = 21, P_GHOST = 22, P_VOLCANO = 23, P_SMOKE = 24, P_PORTAL = 25, P_TERRAIN = 26, P_LEAVES = 27, P_GOLF = 28, P_SNOW = 29, P_VOXEL = 30, P_TECH = 31
};

struct Platform {
    Vector3 base{}, size{};
    Kind kind = NORMAL;
    Color color{};
    int pat = P_CONCRETE;
    Vector3 axis{};
    float amp = 0, speed = 0, phase = 0;
    Vector3 belt{};
    int cp = -1;
    int level = -1;   // -1 the lobby, else the level it belongs to
    Vector3 pos{}, vel{};
    int fallState = 0;
    bool stayGone = false;   // a falling tile that does not come back until the game restarts
    bool noShadow = false;   // casts no sun shadow (the lobby roof, so the hall stays bright)
    float fallTimer = 0;
};
struct Spinner { Vector3 c; float len, thick, height, omega, angle; bool dynamic = false; };   // dynamic: speed changes, angle is integrated
struct Pendulum { Vector3 pivot; float len, radius, amp, freq, phase, theta, omega; };
struct Crate { Vector3 pos, vel, spawn, half; bool grounded; Vector3 groundVel; };
struct Solid { Vector3 c, h, vel, belt; Kind kind; int src, idx; };
struct Hit { int s, axis, sign; };
struct Particle { Vector3 pos, vel; float life, maxLife, size, gravity; Color color; bool glow; };
struct Look { Color shirt, pants, skin, hair, shoe; };
// A flying bit after a death: an ellipsoid, or (bone >= 0) one part of the player's body,
// drawn with base (its pose at the moment of death) and turned about its center.
struct Piece { Vector3 pos, vel, radii, axis; float ang, spin; Color color; int pat; float life;
               int bone = -1; Matrix base = MatrixIdentity(); Vector3 center0{}; Look look{}; };
struct Blob { Vector3 p, r; };

struct Pose {
    Vector3 pos;
    float facing, walk, amt, vy;
    bool grounded, tumbling;
    Vector3 tAxis;
    float tAngle;
};

struct Player {
    int level = -1;   // -1 in the lobby
    Vector3 pos{}, vel{}, half{0.35f, 0.9f, 0.35f};
    bool grounded = false;
    Vector3 groundVel{};
    int groundSrc = -1, groundIdx = -1;
    float coyote = 0, jumpBuf = 0, facing = 0, walk = 0;
    float tumble = 0, tumbleAngle = 0;
    Vector3 tumbleAxis{1, 0, 0};
    float dead = 0;
    Vector3 spawn{};
    int checkpoint = 0, deaths = 0;
    float time = 0;
    bool finished = false;
};

static std::vector<Platform> plats;
static std::vector<Spinner> spinners;
static std::vector<Pendulum> pends;
static std::vector<Crate> crates;
static std::vector<Solid> solids;
static std::vector<Particle> particles;
static std::vector<Piece> pieces;
static Player pl;
static float worldTime = 0;
static float toastTimer = 0;
static const char* toastText = "";
static net::Client* client = nullptr;

static const Color SHIRTS[] = {{58, 92, 150, 255}, {160, 52, 50, 255}, {62, 128, 78, 255}, {196, 146, 46, 255},
                               {112, 70, 150, 255}, {44, 140, 150, 255}, {190, 92, 132, 255}, {92, 92, 98, 255},
                               {210, 110, 50, 255}, {40, 60, 110, 255}, {150, 160, 60, 255}, {230, 230, 230, 255}};
static Look LookFor(int id) {
    Color skins[] = {{214, 162, 128, 255}, {176, 120, 86, 255}, {120, 80, 56, 255}, {232, 190, 160, 255}};
    Color hairs[] = {{44, 30, 22, 255}, {20, 18, 18, 255}, {120, 80, 40, 255}, {170, 130, 70, 255}};
    int i = id < 0 ? 0 : id;
    return {SHIRTS[i % 12], {52, 70, 104, 255}, skins[i % 4], hairs[(i / 2) % 4], {235, 235, 238, 255}};
}

// ---------- helpers ----------
static float& Comp(Vector3& v, int a) { return a == 0 ? v.x : (a == 1 ? v.y : v.z); }
static float CompC(const Vector3& v, int a) { return a == 0 ? v.x : (a == 1 ? v.y : v.z); }
static float Rand(float a, float b) { return a + (b - a) * (GetRandomValue(0, 10000) / 10000.0f); }

static bool Overlap(Vector3 ac, Vector3 ah, Vector3 bc, Vector3 bh) {
    const float e = 1e-4f;
    return fabsf(ac.x - bc.x) < ah.x + bh.x - e && fabsf(ac.y - bc.y) < ah.y + bh.y - e &&
           fabsf(ac.z - bc.z) < ah.z + bh.z - e;
}

static void MoveAxis(Vector3& pos, Vector3 half, int axis, float d, int skipSrc, int skipIdx, std::vector<Hit>& hits) {
    Comp(pos, axis) += d;
    for (int i = 0; i < (int)solids.size(); i++) {
        const Solid& s = solids[i];
        if (s.src == skipSrc && s.idx == skipIdx) continue;
        if (!Overlap(pos, half, s.c, s.h)) continue;
        float push = CompC(half, axis) + CompC(s.h, axis);
        if (CompC(pos, axis) >= CompC(s.c, axis)) { Comp(pos, axis) = CompC(s.c, axis) + push; hits.push_back({i, axis, 1}); }
        else                                      { Comp(pos, axis) = CompC(s.c, axis) - push; hits.push_back({i, axis, -1}); }
    }
}

// The lobby and three levels share one world, side by side.
struct Level { const char* name; int startPlat; int stages; Color color; Vector3 portal; };
// The lobby hall: centre (z), half sizes and roof height.
static const float LOBBY_CZ = -55, LOBBY_HX = 33, LOBBY_HZ = 20, LOBBY_ROOF = 9;
static const float FRONT_Z = LOBBY_CZ + LOBBY_HZ - 3, BACK_Z = LOBBY_CZ - LOBBY_HZ + 3;   // the two rows of portals
static const int OPEN_WORLD = 3, GOLF = 4, SKI = 5;
static const int LAVA_RISE = 6, FALLING_FLOOR = 7, SWEEPER = 8, SKY_DIVE = 9, TARGET_THROW = 10, CREATIVE = 11;
static const int BOUNCE_CLIMB = 12, METEOR = 13, COIN_RUSH = 14, COLOR_FLOOR = 15, BASKETBALL = 16, NUM_LEVELS = 17;
static bool IsMini(int level) { return (level >= LAVA_RISE && level <= TARGET_THROW) || (level >= BOUNCE_CLIMB && level <= BASKETBALL); }
static int MiniIndex(int level) { return level <= TARGET_THROW ? level - LAVA_RISE : level - BOUNCE_CLIMB + 5; }   // slot in the best scores
static bool IsThrowGame(int level) { return level == TARGET_THROW; }
static const float MINI_Z = -250;   // the minigame arenas sit in a row behind the lobby
static Level levels[NUM_LEVELS] = {{"Easy", 0, 5, {80, 230, 120, 255}, {20, 0, FRONT_Z}},     // +x is on your left as you face the courses
                                   {"Medium", 0, 8, {255, 190, 60, 255}, {12, 0, FRONT_Z}},
                                   {"Hard", 0, 7, {255, 80, 60, 255}, {4, 0, FRONT_Z}},
                                   {"Open World", 0, 0, {80, 200, 255, 255}, {-4, 0, FRONT_Z}},
                                   {"Golf", 0, 0, {170, 255, 120, 255}, {-12, 0, FRONT_Z}},
                                   {"Ski", 0, 0, {225, 240, 255, 255}, {-20, 0, FRONT_Z}},
                                   {"Lava Rise", 0, 0, {255, 120, 40, 255}, {30, 0, BACK_Z}},
                                   {"Falling Floor", 0, 0, {190, 120, 255, 255}, {24, 0, BACK_Z}},
                                   {"Sweeper", 0, 0, {255, 230, 90, 255}, {18, 0, BACK_Z}},
                                   {"Sky Dive", 0, 0, {120, 220, 255, 255}, {12, 0, BACK_Z}},
                                   {"Target Throw", 0, 0, {255, 110, 160, 255}, {6, 0, BACK_Z}},
                                   {"Creative", 0, 0, {130, 220, 90, 255}, {0, 0, BACK_Z}},
                                   {"Bounce Climb", 0, 0, {255, 90, 220, 255}, {-6, 0, BACK_Z}},
                                   {"Meteor Shower", 0, 0, {255, 140, 60, 255}, {-12, 0, BACK_Z}},
                                   {"Coin Rush", 0, 0, {255, 215, 70, 255}, {-18, 0, BACK_Z}},
                                   {"Color Floor", 0, 0, {120, 255, 200, 255}, {-24, 0, BACK_Z}},
                                   {"Basketball", 0, 0, {255, 150, 70, 255}, {-30, 0, BACK_Z}}};
static bool HasGhost(int level) { return (level >= 0 && level < 3) || level == SKI; }
static int lobbyPlat = 0, buildLevel = -1;
static const Vector3 PORTAL_HALF = {1.4f, 1.9f, 0.45f};

static int Add(float x, float top, float z, float sx, float sy, float sz, Kind k, Color c, int pat = -1) {
    Platform p;
    p.level = buildLevel;
    p.base = {x, top - sy * 0.5f, z};
    p.size = {sx, sy, sz};
    p.kind = k;
    p.color = c;
    p.pos = p.base;
    if (pat >= 0) p.pat = pat;
    else switch (k) {
        case CHECKPOINT: p.pat = P_MOSSY; break;
        case KILL: p.pat = P_MAGMA; break;
        case BOUNCE: p.pat = P_PAD; break;
        case CONVEYOR: p.pat = P_RUBBER; break;
        case GOAL: p.pat = P_GOLD; break;
        default: p.pat = P_CONCRETE;
    }
    plats.push_back(p);
    return (int)plats.size() - 1;
}

static void Mover(int i, float amp, float speed, float phase) {
    plats[i].axis = {1, 0, 0}; plats[i].amp = amp; plats[i].speed = speed; plats[i].phase = phase;
}

static Vector3 SpawnOn(const Platform& p) { return {p.base.x, p.base.y + p.size.y * 0.5f + pl.half.y + 0.01f, p.base.z}; }
static Vector3 BobPos(const Pendulum& q) { return {q.pivot.x + q.len * sinf(q.theta), q.pivot.y - q.len * cosf(q.theta), q.pivot.z}; }
static Vector3 BobVel(const Pendulum& q) { return {q.len * cosf(q.theta) * q.omega, q.len * sinf(q.theta) * q.omega, 0}; }

static void Burst(Vector3 at, int n, Color c, float speed, float up, float size, float life, float gravity, bool glow = false) {
    for (int i = 0; i < n; i++) {
        float a = Rand(0, 2 * PI), s = Rand(0.3f, 1.0f) * speed;
        particles.push_back({at, {cosf(a) * s, Rand(0.2f, 1.0f) * up, sinf(a) * s}, life, life, size * Rand(0.6f, 1.2f), gravity, c, glow});
    }
}

static void Toast(const char* t) { toastText = t; toastTimer = 1.8f; }

// ---------- level ----------
static void BuildMedium() {
    const Color moss = {88, 140, 52, 255}, stone = {160, 158, 152, 255}, blue = {70, 120, 190, 255};
    const Color pink = {255, 70, 200, 255}, orange = {214, 140, 70, 255}, belt = {40, 40, 44, 255};
    const Color wall = {176, 172, 164, 255}, wood = {150, 104, 64, 255}, gold = {255, 200, 80, 255};
    const Color red = {255, 30, 24, 255};

    plats[Add(0, 0, 0, 10, 1, 10, CHECKPOINT, moss)].cp = 0;
    Add(0, 0.4f, 7, 2, 1, 2, NORMAL, stone);
    Add(1.2f, 0.8f, 11, 2, 1, 2, NORMAL, stone);
    Add(-1.2f, 1.2f, 15, 2, 1, 2, NORMAL, stone);
    Add(0, 1.6f, 19, 2, 1, 2, NORMAL, stone);

    plats[Add(0, 1.6f, 25, 6, 1, 6, CHECKPOINT, moss)].cp = 1;
    Mover(Add(0, 1.6f, 31, 3, 0.6f, 3, NORMAL, blue, P_METAL), 3.0f, 1.0f, 0.0f);
    Mover(Add(0, 1.6f, 35, 3, 0.6f, 3, NORMAL, blue, P_METAL), 3.0f, 1.3f, 2.0f);
    Mover(Add(0, 1.6f, 39, 3, 0.6f, 3, NORMAL, blue, P_METAL), 3.0f, 1.6f, 4.0f);

    plats[Add(0, 1.6f, 44, 6, 1, 4, CHECKPOINT, moss)].cp = 2;
    Add(0, 1.6f, 54, 3, 1, 16, NORMAL, stone);
    Add(0, 2.0f, 49, 3, 0.4f, 0.5f, KILL, red);
    Add(0, 2.0f, 53, 3, 0.4f, 0.5f, KILL, red);
    Add(-0.75f, 2.2f, 56.5f, 1.5f, 0.6f, 0.6f, KILL, red);
    Add(0.75f, 2.2f, 59.5f, 1.5f, 0.6f, 0.6f, KILL, red);

    plats[Add(0, 1.6f, 66, 6, 1, 6, CHECKPOINT, moss)].cp = 3;
    Add(0, 1.6f, 77, 12, 1, 12, NORMAL, stone);
    Add(0, 4.1f, 77, 1, 2.5f, 1, WALL, {120, 122, 128, 255}, P_METAL);
    spinners.push_back({{0, 2.0f, 77}, 11.6f, 0.45f, 0.45f, 1.8f, 0});

    plats[Add(0, 1.6f, 88, 6, 1, 6, CHECKPOINT, moss)].cp = 4;
    Add(0, 1.6f, 101, 2.6f, 1, 16, NORMAL, wood, P_WOOD);
    for (int i = 0; i < 3; i++) pends.push_back({{0, 8.8f, 96.0f + i * 5}, 5.8f, 0.85f, 1.0f, 2.1f, i * 2.1f, 0, 0});

    plats[Add(0, 1.6f, 114, 6, 1, 6, CHECKPOINT, moss)].cp = 5;
    Add(0, 0.6f, 119.5f, 3, 0.4f, 3, BOUNCE, pink);
    Add(0, 8, 126.5f, 5, 1, 5, NORMAL, stone);
    float fx[5] = {0, 1, -1, 0.5f, -0.5f};
    for (int i = 0; i < 5; i++) Add(fx[i], 8, 131.5f + i * 3, 2, 0.5f, 2, FALLING, orange);

    plats[Add(0, 8, 149, 6, 1, 6, CHECKPOINT, moss)].cp = 6;
    Add(0, 8, 158, 8, 1, 10, NORMAL, stone);
    Add(0, 10.8f, 163.5f, 12, 2.8f, 1, WALL, wall);
    crates.push_back({{2, 8.6f, 156}, {}, {2, 8.6f, 156}, {0.6f, 0.6f, 0.6f}, false, {}});
    crates.push_back({{-2, 8.6f, 159}, {}, {-2, 8.6f, 159}, {0.6f, 0.6f, 0.6f}, false, {}});

    plats[Add(0, 8, 168, 8, 1, 8, CHECKPOINT, moss)].cp = 7;
    plats[Add(0, 8, 181.5f, 3, 0.6f, 16, CONVEYOR, belt)].belt = {0, 0, -3.5f};
    Add(0, 8.7f, 177.5f, 3, 0.7f, 0.6f, WALL, wall);
    Add(0, 8.5f, 184, 3, 0.5f, 0.5f, KILL, red);

    Add(0, 8, 194, 8, 1, 6, GOAL, gold);
}

static const Color C_MOSS = {88, 140, 52, 255}, C_STONE = {160, 158, 152, 255}, C_BLUE = {70, 120, 190, 255}, C_PINK = {255, 70, 200, 255};
static const Color C_ORANGE = {214, 140, 70, 255}, C_BELT = {40, 40, 44, 255}, C_WOOD = {150, 104, 64, 255}, C_GOLD = {255, 200, 80, 255};
static const Color C_RED = {255, 30, 24, 255};

// Easy: wide platforms, small gaps, slow movers, kill bricks you can walk around.
static void BuildEasy() {
    const float X = 80;
    plats[levels[0].startPlat = Add(X, 0, 0, 10, 1, 10, CHECKPOINT, C_MOSS)].cp = 0;
    Add(X, 0, 8, 4, 1, 4, NORMAL, C_STONE);
    Add(X + 1.5f, 0.4f, 13.5f, 4, 1, 4, NORMAL, C_STONE);
    Add(X - 1.5f, 0.8f, 19, 4, 1, 4, NORMAL, C_STONE);
    Add(X, 1.2f, 24.5f, 4, 1, 4, NORMAL, C_STONE);

    plats[Add(X, 1.2f, 32, 8, 1, 8, CHECKPOINT, C_MOSS)].cp = 1;
    Mover(Add(X, 1.2f, 39, 4, 0.6f, 4, NORMAL, C_BLUE, P_METAL), 1.5f, 0.6f, 0.0f);
    Mover(Add(X, 1.2f, 44.5f, 4, 0.6f, 4, NORMAL, C_BLUE, P_METAL), 1.5f, 0.7f, 2.0f);

    plats[Add(X, 1.2f, 52, 8, 1, 8, CHECKPOINT, C_MOSS)].cp = 2;
    Add(X, 1.2f, 63, 5, 1, 14, NORMAL, C_STONE);
    Add(X - 1.25f, 1.5f, 60, 2.5f, 0.3f, 0.5f, KILL, C_RED);
    Add(X + 1.25f, 1.5f, 65, 2.5f, 0.3f, 0.5f, KILL, C_RED);

    plats[Add(X, 1.2f, 75, 8, 1, 8, CHECKPOINT, C_MOSS)].cp = 3;
    Add(X, 0.4f, 81.5f, 3, 0.4f, 3, BOUNCE, C_PINK);
    Add(X, 8, 88.5f, 6, 1, 6, NORMAL, C_STONE);

    plats[Add(X, 8, 97, 8, 1, 8, CHECKPOINT, C_MOSS)].cp = 4;
    Add(X, 8, 105, 3, 1, 3, NORMAL, C_STONE);
    Add(X + 1.2f, 8, 109.5f, 3, 1, 3, NORMAL, C_STONE);
    Add(X, 8, 114, 3, 1, 3, NORMAL, C_STONE);
    Add(X, 8, 120, 8, 1, 6, GOAL, C_GOLD);
}

// Hard: small stones and long jumps, fast movers, a spinner between narrow beams, falling tiles,
// a pendulum gauntlet, a fast backwards conveyor and tiny stones to the finish.
static void BuildHard() {
    const float X = -80;
    plats[levels[2].startPlat = Add(X, 0, 0, 8, 1, 8, CHECKPOINT, C_MOSS)].cp = 0;
    float sx[5] = {0, 2, -1, 1.5f, 0};
    for (int i = 0; i < 5; i++) Add(X + sx[i], 0.4f + i * 0.5f, 7 + i * 4.2f, 1.4f, 1, 1.4f, NORMAL, C_STONE);

    plats[Add(X, 2.4f, 30, 5, 1, 5, CHECKPOINT, C_MOSS)].cp = 1;
    Mover(Add(X, 2.4f, 35.5f, 2, 0.6f, 2, NORMAL, C_BLUE, P_METAL), 3.5f, 2.0f, 0.0f);
    Mover(Add(X, 2.4f, 39.5f, 2, 0.6f, 2, NORMAL, C_BLUE, P_METAL), 3.5f, 2.4f, 1.5f);
    Mover(Add(X, 2.4f, 43.5f, 2, 0.6f, 2, NORMAL, C_BLUE, P_METAL), 3.5f, 2.8f, 3.0f);

    plats[Add(X, 2.4f, 49, 5, 1, 4, CHECKPOINT, C_MOSS)].cp = 2;
    Add(X, 2.4f, 54.5f, 1.2f, 1, 5, NORMAL, C_STONE);
    Add(X, 2.7f, 54.5f, 1.2f, 0.3f, 0.4f, KILL, C_RED);
    Add(X, 2.4f, 60.5f, 6, 1, 6, NORMAL, C_STONE);
    Add(X, 4.9f, 60.5f, 1, 2.5f, 1, WALL, {120, 122, 128, 255}, P_METAL);
    spinners.push_back({{X, 2.8f, 60.5f}, 5.6f, 0.4f, 0.4f, 3.0f, 0});
    Add(X, 2.4f, 67, 1.2f, 1, 6, NORMAL, C_STONE);
    Add(X, 2.7f, 67, 1.2f, 0.3f, 0.4f, KILL, C_RED);

    plats[Add(X, 2.4f, 74, 5, 1, 5, CHECKPOINT, C_MOSS)].cp = 3;
    float fx[6] = {0, 1, -1, 0.8f, -0.8f, 0};
    for (int i = 0; i < 6; i++) Add(X + fx[i], 2.4f, 79.5f + i * 3, 1.6f, 0.5f, 1.6f, FALLING, C_ORANGE);

    plats[Add(X, 2.4f, 100, 5, 1, 5, CHECKPOINT, C_MOSS)].cp = 4;
    Add(X, 2.4f, 114, 1.8f, 1, 22, NORMAL, C_WOOD, P_WOOD);
    for (int i = 0; i < 4; i++) pends.push_back({{X, 9.6f, 106.5f + i * 5.5f}, 5.8f, 0.85f, 1.1f, 2.6f, i * 1.6f, 0, 0});

    plats[Add(X, 2.4f, 130, 5, 1, 5, CHECKPOINT, C_MOSS)].cp = 5;
    Add(X, 1.4f, 135.5f, 2.5f, 0.4f, 2.5f, BOUNCE, C_PINK);
    Add(X, 9, 142, 3, 1, 3, NORMAL, C_STONE);
    plats[Add(X, 9, 152, 2.4f, 0.6f, 14, CONVEYOR, C_BELT)].belt = {0, 0, -4.0f};
    Add(X, 9.4f, 149, 2.4f, 0.4f, 0.5f, KILL, C_RED);
    Add(X, 9.4f, 155, 2.4f, 0.4f, 0.5f, KILL, C_RED);

    plats[Add(X, 9, 164, 5, 1, 5, CHECKPOINT, C_MOSS)].cp = 6;
    Add(X, 9.5f, 168.5f, 1, 1, 1, NORMAL, C_STONE);
    Add(X + 1.5f, 10, 172.5f, 1, 1, 1, NORMAL, C_STONE);
    Add(X - 1, 10.5f, 176.5f, 1, 1, 1, NORMAL, C_STONE);
    Add(X + 0.5f, 11, 180.5f, 1, 1, 1, NORMAL, C_STONE);
    Add(X, 11, 186, 6, 1, 5, GOAL, C_GOLD);
}

// The lobby: a grassy plaza with a portal to each level.
static void BuildLobby() {
    lobbyPlat = Add(0, 0, LOBBY_CZ, LOBBY_HX * 2, 1.2f, LOBBY_HZ * 2, NORMAL, {40, 44, 52, 255}, P_TECH);   // modes ahead, minigames behind
    for (auto& l : levels) {   // portal frames: two pillars and a lintel
        Vector3 c = l.portal;
        Add(c.x - 1.85f, 5.0f, c.z, 0.7f, 5.0f, 0.7f, WALL, {58, 62, 72, 255}, P_METAL);
        Add(c.x + 1.85f, 5.0f, c.z, 0.7f, 5.0f, 0.7f, WALL, {58, 62, 72, 255}, P_METAL);
        Add(c.x, 5.6f, c.z, 4.4f, 0.6f, 0.8f, WALL, {58, 62, 72, 255}, P_METAL);
    }
    // the hall: solid lower and upper walls around a band of windows, a roof, and columns
    const Color wallC = {46, 50, 58, 255};
    const float W = LOBBY_HX + 0.3f, Z0 = LOBBY_CZ - LOBBY_HZ - 0.3f, Z1 = LOBBY_CZ + LOBBY_HZ + 0.3f;
    for (float x : {-W, W}) {
        Add(x, 3.0f, LOBBY_CZ, 0.6f, 3.0f, LOBBY_HZ * 2 + 1.2f, WALL, wallC, P_METAL);                  // below the windows
        Add(x, LOBBY_ROOF, LOBBY_CZ, 0.6f, LOBBY_ROOF - 7.5f, LOBBY_HZ * 2 + 1.2f, WALL, wallC, P_METAL);  // above them
    }
    for (float z : {Z0, Z1}) {
        Add(0, 3.0f, z, LOBBY_HX * 2 + 1.2f, 3.0f, 0.6f, WALL, wallC, P_METAL);
        Add(0, LOBBY_ROOF, z, LOBBY_HX * 2 + 1.2f, LOBBY_ROOF - 7.5f, 0.6f, WALL, wallC, P_METAL);
    }
    for (float x = -LOBBY_HX + 6; x <= LOBBY_HX - 6; x += 6)   // window frames
        for (float z : {Z0, Z1}) Add(x, 7.5f, z, 0.35f, 4.5f, 0.6f, WALL, wallC, P_METAL);
    for (float z = LOBBY_CZ - LOBBY_HZ + 6; z <= LOBBY_CZ + LOBBY_HZ - 6; z += 7)
        for (float x : {-W, W}) Add(x, 7.5f, z, 0.6f, 4.5f, 0.35f, WALL, wallC, P_METAL);
    plats[Add(0, LOBBY_ROOF + 0.6f, LOBBY_CZ, LOBBY_HX * 2 + 1.8f, 0.6f, LOBBY_HZ * 2 + 1.8f, WALL, {40, 44, 52, 255}, P_METAL)].noShadow = true;   // the roof
    for (float x : {-LOBBY_HX + 2, LOBBY_HX - 2})   // columns, floor to roof
        for (float z : {LOBBY_CZ - LOBBY_HZ + 1.5f, LOBBY_CZ, LOBBY_CZ + LOBBY_HZ - 1.5f}) Add(x, LOBBY_ROOF, z, 0.9f, LOBBY_ROOF, 0.9f, WALL, {50, 54, 62, 255}, P_METAL);
}

// ---------- minigames ----------
static float miniBest[10] = {}, miniScore = 0, lavaRiseY = -14, miniStartY = 0;
static int skyPad = -1, targetPlat = -1, sweepSpin[2] = {-1, -1};
static std::vector<Vector3> skyRings;
static std::vector<bool> skyRingHit;
static int skyRingsHit = 0, throwIdx = 0;
static Vector3 throwBall{}, throwVel{};
static bool throwFlying = false, throwCharging = false;
static float throwCharge = 0, throwAimYaw = 0, throwSwing = 0, throwWait = 0;
static const float LAVA_X = 300, FLOOR_X = 150, SWEEP_X = 0, SKY_X = -150, THROW_X = -300;
static const float SKY_TOP = 300;

// Lava Rise: a spiral tower to climb while the lava comes up after you.
static void BuildLavaRise() {
    plats[levels[LAVA_RISE].startPlat = Add(LAVA_X, 2, MINI_Z - 12, 8, 1, 8, NORMAL, C_STONE)].cp = 0;   // beside the tower
    Add(LAVA_X, 110, MINI_Z, 3, 108, 3, WALL, {90, 84, 80, 255}, P_ROCK);   // the core of the tower
    for (int i = 0; i < 72; i++) {
        float a = -PI / 2 + i * 0.55f, top = 2 + 1.5f * (i + 1);   // starts next to the start pad
        bool rest = i % 12 == 11;
        float sz = rest ? 4.0f : 2.6f;
        Add(LAVA_X + cosf(a) * 7, top, MINI_Z + sinf(a) * 7, sz, 0.6f, sz, i == 71 ? GOAL : NORMAL, i == 71 ? C_GOLD : rest ? C_MOSS : C_STONE, rest ? P_MOSSY : -1);
    }
}
// Falling Floor: three floors of tiles that drop once stepped on.
static void BuildFallingFloor() {
    Color cols[3] = {{120, 170, 255, 255}, {190, 120, 255, 255}, {255, 150, 90, 255}};
    for (int layer = 0; layer < 3; layer++)
        for (int j = 0; j < 9; j++)
            for (int i = 0; i < 9; i++) {
                int t = Add(FLOOR_X + (i - 4) * 2.35f, 24 - layer * 10.0f, MINI_Z + (j - 4) * 2.35f, 2.2f, 0.5f, 2.2f, FALLING, cols[layer], P_PLASTIC);
                plats[t].stayGone = true;
                if (layer == 0 && i == 4 && j == 4) levels[FALLING_FLOOR].startPlat = t;
            }
}
// Sweeper: a round of spinning bars that keep speeding up.
static void BuildSweeper() {
    levels[SWEEPER].startPlat = Add(SWEEP_X, 4, MINI_Z, 22, 1, 22, NORMAL, C_STONE);
    Add(SWEEP_X, 6.5f, MINI_Z, 1.2f, 2.5f, 1.2f, WALL, {120, 122, 128, 255}, P_METAL);
    sweepSpin[0] = (int)spinners.size();
    spinners.push_back({{SWEEP_X, 4.4f, MINI_Z}, 21, 0.45f, 0.45f, 1.3f, 0, true});
    sweepSpin[1] = (int)spinners.size();
    spinners.push_back({{SWEEP_X, 400, MINI_Z}, 21, 0.45f, 0.45f, -1.0f, PI / 2, true});   // waits up high until it joins
}
// Sky Dive: a platform high in the sky, rings on the way down, a target to land on.
static void BuildSkyDive() {
    levels[SKY_DIVE].startPlat = Add(SKY_X, SKY_TOP, MINI_Z, 8, 1, 8, NORMAL, C_STONE);
    skyPad = Add(SKY_X, 4, MINI_Z + 60, 16, 1, 16, NORMAL, {205, 205, 210, 255}, P_METAL);
    SetRandomSeed(31);
    for (int i = 0; i < 10; i++) {
        float t = (i + 1) / 11.0f;
        skyRings.push_back({SKY_X + Rand(-12, 12), SKY_TOP - 30 - i * 25.0f, MINI_Z + 60 * t + Rand(-6, 6)});
    }
    skyRingHit.assign(skyRings.size(), false);
}
// Target Throw: ten throws at a target that moves further away each time.
static void BuildTargetThrow() {
    levels[TARGET_THROW].startPlat = Add(THROW_X, 4, MINI_Z, 8, 1, 8, NORMAL, C_STONE);
    targetPlat = Add(THROW_X, 4, MINI_Z + 18, 10, 1, 10, NORMAL, {235, 235, 235, 255}, P_METAL);
}

// ---- the second row of minigames ----
static const float MINI_Z2 = -350, BOUNCE_X = 300, METEOR_X = 150, COIN_X = 0, COLOR_X = -150, HOOP_X = -300;
struct Meteor { Vector3 target; float y, speed; };
static std::vector<Meteor> meteors;
static float meteorTimer = 0;
static std::vector<Vector3> coinSpots, coins;
static std::vector<int> colorTiles;   // platform index of each Color Floor tile
static std::vector<int> tileColor;
static int colorTarget = 0, colorPhase = 0, colorRound = 0;
static float colorTimer = 0;
static const Color PALETTE[5] = {{235, 60, 60, 255}, {250, 210, 50, 255}, {70, 200, 90, 255}, {60, 130, 240, 255}, {170, 90, 230, 255}};
static const char* PALETTE_NAMES[5] = {"Red", "Yellow", "Green", "Blue", "Purple"};
static int courtPlat = -1;
static float throwBaseYaw = 0;
static Vector3 hoopRim{};

// ---- Basketball: 1 on 1 or 3 on 3 against the CPU, or 1 on 1 against another player online ----
static const float BB_R = 0.17f, RIM_R = 0.45f, BB_G = 14, BB_GAME = 120;
static const float DUNK_GATHER = 0.16f, DUNK_SLAM = 0.62f, DUNK_END = 0.95f;
enum { BB_HELD, BB_SHOT, BB_LOOSE, BB_DEAD, BB_PASS };
enum { ACT_DRIBBLE, ACT_SHOOT };
enum { BK_YOU, BK_CPU, BK_REMOTE };
// What a player's arms are doing.
struct HoopSide { int action = ACT_DRIBBLE; float meter = 0, dunkT = -1, follow = 0, swipe = 0, dribble = 0; int dunkType = 0; Vector3 dunkFrom{}; bool slammed = false; };
// Everyone on the court. Index 0 is you; in 1 on 1, index 1 is the CPU or your online opponent;
// in 3 on 3, 1 and 2 are your teammates and 3, 4, 5 the other team.
struct Baller {
    int team = 0, kind = BK_CPU, guard = -1, reactTo = -1;
    Vector3 pos{}, vel{}, goal{};   // feet on the court (yours come from the player)
    float facing = 0, walk = 0, jumpY = 0, jumpV = 0, react = -1, planT = 0, swipeT = 1, thinkT = 0;
    bool drive = false, grounded = true;
    HoopSide a;
    Look look{};
    std::string name = "CPU";
};
static std::vector<Baller> bb(2);
static bool bb3 = false;                   // three on three
static int bbOppId = -1;                   // the online opponent's id; -1 against the CPU
static std::string bbOppName = "CPU";
static int bbState = BB_HELD, bbHolder = 0, bbOwner = 0, bbCheckTo = 0, bbPts = 2, bbStreak = 0, bbOppScore = 0, bbAssist = -1;
static Vector3 bbBall{}, bbVel{};
static bool bbHeld = false, bbPrevHeld = false, bbStealReq = false, bbStealSend = false, bbPassReq = false, bbCallReq = false;
static bool bbScored = false, bbTouched = false, bbDunkShot = false, bbNeedClear = false, bbWaitingHost = false;
static float bbWait = 0, bbShotClock = 24, bbGameClock = BB_GAME, bbSpin = 0, bbStealCool = 0, bbFlexT = 9, bbShake = 0, bbCallT = 0;
static int bbPassTo = -1;   // a pass in the air
static unsigned bbPassChecked = 0;
static float bbPassT = 0, bbPassDur = 1, bbPassH = 0.4f;
static Vector3 bbPassFrom{};
static bool bbPassOop = false;
static char bbFeedback[40] = "";
static Color bbFeedbackColor = {255, 255, 255, 255}, bbMeterColor = {255, 255, 255, 255};
static float bbFeedbackT = 0, bbMeterShow = 0, bbMeterVal = 0, bbMeterWin = 0.085f;
static uint32_t bbSeq = 0;
static uint8_t bbGame = 0, bbLatestGame = 0;
static uint16_t bbCheckSeq = 0, bbFbSeq = 0, bbFbSeen = 0;
static float bbSendT = 0, bbResendT = 0;
static net::HoopMsg bbLastAuth{};

static float CourtTop() { return plats[courtPlat].pos.y + plats[courtPlat].size.y * 0.5f; }
static bool BbOnline() { return bbOppId >= 0; }
static int BbN() { return (int)bb.size(); }
static Vector3 Feet(int i) {
    if (i == 0) return {pl.pos.x, pl.pos.y - pl.half.y, pl.pos.z};
    return {bb[i].pos.x, bb[i].pos.y + bb[i].jumpY, bb[i].pos.z};
}
static Vector3 Hands(int i) { Vector3 f = Feet(i); return {f.x, f.y + pl.half.y + (bb[i].a.dunkT >= 0 ? 1.1f : 0.45f), f.z}; }
static bool Air(int i) { return i == 0 ? !pl.grounded : bb[i].kind == BK_REMOTE ? !bb[i].grounded : bb[i].jumpY > 0.05f; }
static float Facing(int i) { return i == 0 ? pl.facing : bb[i].facing; }
static int TeamOf(int i) { return i < 0 || i >= BbN() ? -1 : bb[i].team; }
static int FirstOf(int team) { for (int i = 0; i < BbN(); i++) if (bb[i].team == team) return i; return 0; }
// The referee: whoever has the ball, or touched it last, decides what happens to it.
static bool BbAuthority() { return !BbOnline() || bbHolder == 0 || (bbHolder < 0 && bbOwner == 0); }
static void BbRoster() {   // who is on the court, in which jersey
    bool three = bb3 && !BbOnline();
    int n = three ? 6 : 2;
    static const char* NAMES[6] = {"You", "Jet", "Milo", "Blaze", "Knox", "Vega"};
    Color skins[] = {{214, 162, 128, 255}, {176, 120, 86, 255}, {120, 80, 56, 255}, {232, 190, 160, 255}};
    Color hairs[] = {{44, 30, 22, 255}, {20, 18, 18, 255}, {120, 80, 40, 255}, {170, 130, 70, 255}};
    bb.assign(n, Baller());
    for (int i = 0; i < n; i++) {
        Baller& b = bb[i];
        b.team = three ? (i < 3 ? 0 : 1) : i;
        b.kind = i == 0 ? BK_YOU : BbOnline() ? BK_REMOTE : BK_CPU;
        b.guard = three ? (i + 3) % 6 : 1 - i;
        Color jersey = b.team == 0 ? Color{40, 90, 200, 255} : Color{200, 40, 46, 255};
        b.look = {jersey, jersey, skins[(i * 3 + 1) % 4], hairs[(i + 1) % 4], {240, 240, 240, 255}};
        b.name = three ? NAMES[i] : i == 0 ? "You" : bbOppName;
    }
}
static void BbPlaceForCheck(int team) {   // the team with the ball spread around the arc, each defender in front of their man
    static const Vector2 OFF[3] = {{0, -8.5f}, {-5.4f, -5.6f}, {5.4f, -5.6f}};
    float top = CourtTop();
    std::vector<Vector3> spot(BbN());
    int k = 0;
    for (int i = 0; i < BbN(); i++) if (bb[i].team == team) { spot[i] = {hoopRim.x + OFF[k % 3].x, top, hoopRim.z + OFF[k % 3].y}; k++; }
    for (int i = 0; i < BbN(); i++) {
        if (bb[i].team == team) continue;
        Vector3 m = spot[bb[i].guard];
        spot[i] = Vector3Add(m, Vector3Scale(Vector3Normalize({hoopRim.x - m.x, 0, hoopRim.z - m.z}), 2.3f));
    }
    for (int i = 0; i < BbN(); i++) {
        Baller& b = bb[i];
        Vector3 look = b.team == team ? Vector3{hoopRim.x, top, hoopRim.z} : spot[b.guard];
        float face = atan2f(look.x - spot[i].x, look.z - spot[i].z);
        if (i == 0) { pl.pos = {spot[i].x, top + pl.half.y + 0.01f, spot[i].z}; pl.vel = {0, 0, 0}; pl.facing = face; }
        else if (b.kind == BK_CPU) { b.pos = spot[i]; b.vel = {0, 0, 0}; b.facing = face; b.jumpY = b.jumpV = 0; b.planT = 0.6f + i * 0.3f; b.react = -1; b.drive = false; b.goal = spot[i]; }
        b.a = HoopSide();
    }
}
static void BbCheckBall(int team) {   // a new possession for a team, from the top of the key
    bbState = BB_HELD; bbHolder = bbOwner = FirstOf(team); bbWait = 0; bbShotClock = 24; bbNeedClear = false; bbAssist = -1;
    bbCheckSeq++;
    BbPlaceForCheck(team);
}
static void BbNewGame(int first) {
    BbRoster();
    miniScore = 0; bbOppScore = 0; bbStreak = 0; bbGameClock = BB_GAME; bbFeedbackT = bbMeterShow = 0;
    bbHeld = bbPrevHeld = bbStealReq = bbPassReq = bbCallReq = false; bbWaitingHost = false;
    BbCheckBall(first);
}

// Bounce Climb: pads spiralling up into the sky, each one launching you to the next.
static void BuildBounceClimb() {
    levels[BOUNCE_CLIMB].startPlat = Add(BOUNCE_X, 2, MINI_Z2 - 12, 7, 1, 7, NORMAL, C_STONE);
    float top = 1.5f;
    for (int i = 0; i < 22; i++, top += 7) {
        float a = -PI / 2 + i * 0.85f;
        Add(BOUNCE_X + cosf(a) * 5, top, MINI_Z2 + sinf(a) * 5, 3, 0.4f, 3, BOUNCE, C_PINK);
    }
    float a = -PI / 2 + 22 * 0.85f;
    Add(BOUNCE_X + cosf(a) * 5, top, MINI_Z2 + sinf(a) * 5, 6, 0.6f, 6, GOAL, C_GOLD);
}
// Meteor Shower: an open arena that meteors keep hitting.
static void BuildMeteor() { levels[METEOR].startPlat = Add(METEOR_X, 4, MINI_Z2, 22, 1, 22, NORMAL, C_STONE); }
// Coin Rush: a floor and raised platforms to run over, collecting coins.
static void BuildCoinRush() {
    levels[COIN_RUSH].startPlat = Add(COIN_X, 4, MINI_Z2, 26, 1, 26, NORMAL, C_STONE);
    struct B { float x, top, z, s; } boxes[] = {{-7, 6, -7, 5}, {7, 6, -7, 5}, {-7, 6, 7, 5}, {7, 6, 7, 5}, {0, 8.5f, 0, 4},
                                                {0, 5, -7, 2.5f}, {0, 5, 7, 2.5f}, {-7, 5, 0, 2.5f}, {7, 5, 0, 2.5f}};
    for (auto& b : boxes) Add(COIN_X + b.x, b.top, MINI_Z2 + b.z, b.s, b.top - 4, b.s, NORMAL, C_STONE);
    for (auto& b : boxes)   // coin spots on each box, and around the floor
        for (int k = 0; k < 3; k++) coinSpots.push_back({COIN_X + b.x + Rand(-b.s, b.s) * 0.3f, b.top + 0.9f, MINI_Z2 + b.z + Rand(-b.s, b.s) * 0.3f});
    for (int k = 0; k < 30; k++) {
        float x = Rand(-12, 12), z = Rand(-12, 12);
        bool free = true;
        for (auto& b : boxes) if (fabsf(x - b.x) < b.s / 2 + 0.6f && fabsf(z - b.z) < b.s / 2 + 0.6f) free = false;
        if (free) coinSpots.push_back({COIN_X + x, 4.9f, MINI_Z2 + z});
    }
}
// Color Floor: 8 x 8 coloured tiles; when the time runs out, every tile not of the called colour drops.
static void BuildColorFloor() {
    for (int j = 0; j < 8; j++)
        for (int i = 0; i < 8; i++) colorTiles.push_back(Add(COLOR_X + (i - 3.5f) * 2.7f, 4, MINI_Z2 + (j - 3.5f) * 2.7f, 2.6f, 0.6f, 2.6f, NORMAL, WHITE, P_PLASTIC));
    levels[COLOR_FLOOR].startPlat = colorTiles[27];
    tileColor.assign(colorTiles.size(), 0);
}
// Basketball: a wooden court and a hoop at one end.
static void BuildBasketball() {
    courtPlat = levels[BASKETBALL].startPlat = Add(HOOP_X, 4, MINI_Z2 + 2, 16, 1, 16, NORMAL, {176, 122, 74, 255}, P_WOOD);   // a half court
    hoopRim = {HOOP_X, 4 + 3.05f, MINI_Z2 + 8};
    Add(HOOP_X, 4 + 4.1f, MINI_Z2 + 8.75f, 1.8f, 1.05f, 0.08f, WALL, {240, 240, 240, 255}, P_PLASTIC);   // backboard
    Add(HOOP_X, 4 + 4.0f, MINI_Z2 + 8.85f, 0.2f, 4.0f, 0.12f, WALL, {60, 62, 68, 255}, P_METAL);          // pole
}

static void ColorFloorRound() {   // new colours and a new colour to find
    for (size_t k = 0; k < colorTiles.size(); k++) {
        tileColor[k] = GetRandomValue(0, 4);
        plats[colorTiles[k]].color = PALETTE[tileColor[k]];
        plats[colorTiles[k]].pos = plats[colorTiles[k]].base;
    }
    colorTarget = GetRandomValue(0, 4);
    for (int k = 0; k < 4; k++) { int t = GetRandomValue(0, (int)colorTiles.size() - 1); tileColor[t] = colorTarget; plats[colorTiles[t]].color = PALETTE[colorTarget]; }
    colorPhase = 0;
    colorTimer = fmaxf(1.4f, 4.0f - colorRound * 0.25f);
}
static void BuildLevel() {
    buildLevel = -1; BuildLobby();
    buildLevel = BOUNCE_CLIMB; BuildBounceClimb();
    buildLevel = METEOR; BuildMeteor();
    buildLevel = COIN_RUSH; BuildCoinRush();
    buildLevel = COLOR_FLOOR; BuildColorFloor();
    buildLevel = BASKETBALL; BuildBasketball();
    buildLevel = LAVA_RISE; BuildLavaRise();
    buildLevel = FALLING_FLOOR; BuildFallingFloor();
    buildLevel = SWEEPER; BuildSweeper();
    buildLevel = SKY_DIVE; BuildSkyDive();
    buildLevel = TARGET_THROW; BuildTargetThrow();
    buildLevel = 0; BuildEasy();
    buildLevel = 1; BuildMedium();
    buildLevel = 2; BuildHard();
    buildLevel = -1;
    levels[1].startPlat = 0;
    for (int i = 0; i < (int)plats.size(); i++) if (plats[i].level == 1 && plats[i].kind == CHECKPOINT && plats[i].cp == 0) levels[1].startPlat = i;
}

static bool SpawnBodyPieces(Vector3 pos, float facing, Vector3 vel, const Look& lk);
static void SpawnDebris(Vector3 pos, float facing, Vector3 vel, const Look& lk) {
    if (SpawnBodyPieces(pos, facing, vel, lk)) { Burst(pos, 20, {255, 255, 255, 255}, 6, 8, 0.05f, 0.7f, 20, true); return; }
    Matrix yaw = MatrixRotateY(facing);
    struct Bit { Vector3 at, radii; Color c; int pat; };
    Bit bits[] = {
        {{0, 0.75f, 0}, {0.09f, 0.11f, 0.1f}, lk.skin, P_SKIN},       {{0, 0.33f, 0}, {0.16f, 0.2f, 0.1f}, lk.shirt, P_FABRIC},
        {{0, 0.03f, 0}, {0.16f, 0.11f, 0.1f}, lk.pants, P_FABRIC},    {{-0.22f, 0.3f, 0}, {0.045f, 0.26f, 0.045f}, lk.skin, P_SKIN},
        {{0.22f, 0.3f, 0}, {0.045f, 0.26f, 0.045f}, lk.skin, P_SKIN}, {{-0.09f, -0.45f, 0}, {0.065f, 0.4f, 0.065f}, lk.pants, P_FABRIC},
        {{0.09f, -0.45f, 0}, {0.065f, 0.4f, 0.065f}, lk.pants, P_FABRIC},
    };
    for (auto& b : bits) {
        Vector3 at = Vector3Add(pos, Vector3Transform(b.at, yaw));
        Vector3 out = Vector3Normalize({b.at.x + Rand(-0.5f, 0.5f), 0.4f, Rand(-0.5f, 0.5f)});
        Vector3 v = Vector3Add(Vector3Scale(vel, 0.4f), Vector3Scale(out, Rand(4, 9)));
        v.y += Rand(6, 12);
        pieces.push_back({at, v, b.radii, Vector3Normalize({Rand(-1, 1), Rand(-1, 1), Rand(-1, 1)}), 0, Rand(-10, 10), b.c, b.pat, RESPAWN_TIME});
    }
    Burst(pos, 20, {255, 255, 255, 255}, 6, 8, 0.05f, 0.7f, 20, true);
}

static Look MyLook() { return LookFor(client ? client->myId : 0); }

static void Respawn() {
    pl.pos = pl.spawn;
    pl.vel = {0, 0, 0};
    pl.grounded = false;
    pl.tumble = 0;
    pl.dead = 0;
}

static std::string MiniPath() { return SettingsDir() + "/minigames.cfg"; }
static void SaveMiniBests() {
    if (FILE* f = fopen(MiniPath().c_str(), "w")) {
        for (float b : miniBest) fprintf(f, "%g\n", b);
        fclose(f);
    }
}
static void LoadMiniBests() {
    if (FILE* f = fopen(MiniPath().c_str(), "r")) {
        for (float& b : miniBest) if (fscanf(f, "%f", &b) != 1) break;
        fclose(f);
    }
}
static bool miniNewBest = false;
// End a minigame round: keep the score, and the best if it is better.
static void FinishMini() {
    if (pl.finished || !IsMini(pl.level)) return;
    if (pl.level == FALLING_FLOOR || pl.level == SWEEPER || pl.level == METEOR) miniScore = pl.time;   // survival time
    pl.finished = true;
    if (pl.level == COLOR_FLOOR) for (int k : colorTiles) plats[k].pos = plats[k].base;   // the floor comes back for the finish screen
    meteors.clear();
    float& best = miniBest[MiniIndex(pl.level)];
    miniNewBest = miniScore > best && miniScore > 0;
    if (miniNewBest) { best = miniScore; SaveMiniBests(); sfx::Play(sfx::GOAL, 0.8f); }
}

static void Die() {
    if (pl.finished) { Respawn(); return; }   // after the finish, falling just puts you back (it used to fall forever)
    if (pl.dead > 0) return;
    pl.dead = RESPAWN_TIME;
    pl.deaths++;
    SpawnDebris(pl.pos, pl.facing, pl.vel, MyLook());
    sfx::Play(sfx::DEATH, 0.8f, Rand(0.92f, 1.08f));
    if (pl.pos.y < KILL_Y + 0.5f) {   // fell into the lava: a glowing splash where it lands
        Vector3 at = {pl.pos.x + pl.vel.x * 0.15f, -11.4f, pl.pos.z + pl.vel.z * 0.15f};
        Burst(at, 45, {255, 120, 30, 255}, 5, 11, 0.12f, 1.4f, 22, true);
        Burst(at, 25, {255, 200, 90, 255}, 2.5f, 16, 0.08f, 1.0f, 26, true);
        sfx::Play(sfx::SPLASH, 0.9f, Rand(0.9f, 1.1f));
    }
    if (IsMini(pl.level) && !IsThrowGame(pl.level)) FinishMini();   // in a minigame a fall ends the round
}

// ---------- open world state (its movement is further down) ----------
static float Fbm3(Vector3 p, int oct, int seed);
static float Ridged3(Vector3 p, int oct, int seed);
static const float OW_CZ = 1300, OW_HALF = 600;        // centre (z) and half-size of the open world
static const float OW_RUN = 13, OW_ACCEL = 34, OW_MAX = 75, OW_DRAG = 0.0009f, OW_G = 50;   // floatier than the obby

static float OwHeight(float x, float z) {
    float u = x, v = z - OW_CZ;
    float hills = (Fbm3({u * 0.0035f, 0, v * 0.0035f}, 4, 3) - 0.47f) * 150;
    float dunes = (Fbm3({u * 0.013f + 5, 0, v * 0.013f}, 3, 9) - 0.47f) * 26;
    float ridge = Ridged3({u * 0.006f, 0, v * 0.006f}, 3, 21) * 26;
    float h = 32 + hills + dunes + ridge;
    float river = fabsf(Fbm3({u * 0.003f + 11, 0, v * 0.003f + 3}, 3, 33) - 0.47f);
    float carve = Clamp((0.065f - river) / 0.04f, 0, 1);
    carve = carve * carve * (3 - 2 * carve);
    h = h + (-30 - h) * carve;                                   // lava rivers cut through
    float edge = fmaxf(fabsf(u), fabsf(v)) - (OW_HALF - 60);
    float drop = Clamp(edge / 50, 0, 1);
    return h + (-30 - h) * drop * drop;                          // the land falls away at the edges
}
static Vector3 OwNormal(float x, float z) {
    const float e = 0.6f;
    float dx = OwHeight(x + e, z) - OwHeight(x - e, z), dz = OwHeight(x, z + e) - OwHeight(x, z - e);
    return Vector3Normalize({-dx, 2 * e, -dz});
}

// ---------- golf and ski grounds ----------
static const float GOLF_CX = -1000, GOLF_CZ = 500, GOLF_HALF = 240;
static const float SKI_CX = 1150, SKI_CZ = 900, SKI_HALF = 330;

struct GolfHole { Vector2 tee, cup; int par; float greenH, teeH; };
static GolfHole golfHoles[3] = {{{-120, -150}, {-40, -60}, 3, 0, 0}, {{-10, -40}, {100, -120}, 3, 0, 0}, {{120, -70}, {60, 140}, 4, 0, 0}};
static float GolfBase(float u, float v) {
    return 6 + (Fbm3({u * 0.012f, 0, v * 0.012f}, 3, 51) - 0.47f) * 16 + (Fbm3({u * 0.04f, 0, v * 0.04f}, 2, 52) - 0.47f) * 2.5f;
}
static float GolfHeight(float x, float z) {
    float u = x - GOLF_CX, v = z - GOLF_CZ;
    float h = GolfBase(u, v);
    for (auto& g : golfHoles) {   // greens and tees are flat-ish, with a gentle tilt on the greens
        float dg = Vector2Distance({u, v}, g.cup), dt = Vector2Distance({u, v}, g.tee);
        float kg = Clamp((16 - dg) / 7, 0, 1), kt = Clamp((7 - dt) / 3, 0, 1);
        kg = kg * kg * (3 - 2 * kg); kt = kt * kt * (3 - 2 * kt);
        h += (g.greenH + (u - g.cup.x) * 0.012f + (v - g.cup.y) * 0.006f - h) * kg;
        h += (g.teeH - h) * kt;
    }
    float edge = Clamp((sqrtf(u * u + v * v) - 205) / 25, 0, 1);   // the island ends in cliffs over the lava
    return h + (-30 - h) * edge * edge;
}
static int GolfLie(float x, float z) {   // 0 green, 1 fairway or tee, 2 rough
    Vector2 p = {x - GOLF_CX, z - GOLF_CZ};
    int lie = 2;
    for (auto& g : golfHoles) {
        if (Vector2Distance(p, g.cup) < 12) return 0;
        Vector2 ab = Vector2Subtract(g.cup, g.tee);
        float t = Clamp(Vector2DotProduct(Vector2Subtract(p, g.tee), ab) / Vector2DotProduct(ab, ab), 0, 1);
        if (Vector2Distance(p, Vector2Add(g.tee, Vector2Scale(ab, t))) < 14) lie = 1;
    }
    return lie;
}

static const float SKI_KICKERS[3] = {-120, 40, 170};
static float SkiHeight(float x, float z) {
    float u = x - SKI_CX, v = z - SKI_CZ;
    float t = Clamp((v + 290) / 550, 0, 1);                       // 0 at the top, 1 at the bottom
    float h = 30 + 230 * powf(1 - t, 1.15f);
    float wall = fmaxf(0.0f, fabsf(u) - 45);
    h += powf(wall, 1.6f) * 0.08f;                                // valley walls keep you on the mountain
    h += (Fbm3({u * 0.02f, 0, v * 0.02f}, 3, 61) - 0.47f) * 7;   // rolls and moguls
    for (float k : SKI_KICKERS) {                                 // jumps: a ramp up, then a sharp lip
        float d = v - k, w = Clamp((12 - fabsf(u)) / 4, 0, 1);
        if (d > -14 && d < 0) h += 3.2f * (d + 14) / 14 * w;
        else if (d >= 0 && d < 3) h += 3.2f * (1 - d / 3) * (1 - d / 3) * w;
    }
    return h;
}
struct Gate { float u, v; int state; };   // state: 0 ahead, 1 passed, 2 missed
static std::vector<Gate> gates;
static float skiYaw = 0, skiTurn = 0;
static bool skiBrake = false, skiPush = false;
static int gatesPassed = 0;

static Vector3 golfBall{}, golfVel{}, golfRest{};
static bool golfMoving = false, golfCharging = false, golfHoled = false;
static int golfHole = 0, golfClub = 0, golfStrokes[3] = {0, 0, 0};
static float golfCharge = 0, golfNext = 0, golfAimYaw = 0, golfSwing = 0, golfFlight = 0;
static const float BALL_R = 0.12f, GOLF_G = 22;

// The ground under any point of a level that has terrain.
static float GroundHeight(int level, float x, float z);
static Vector3 GroundNormal(int level, float x, float z) {
    const float e = 0.6f;
    float dx = GroundHeight(level, x + e, z) - GroundHeight(level, x - e, z), dz = GroundHeight(level, x, z + e) - GroundHeight(level, x, z - e);
    return Vector3Normalize({-dx, 2 * e, -dz});
}

struct Tree { Vector3 base; float h, r; Color leaves; };   // a pine: trunk radius r
struct Boulder { Vector3 pos; float r; int model; float yaw; };
static std::vector<Tree> trees;
static std::vector<Boulder> boulders;
struct Orb { Vector3 pos; float respawn; };
static std::vector<Orb> orbs;
static Vector3 owStart = {0, 40, OW_CZ - 480};
static float owTopSpeed = 0, owPopupTimer = 0, owSafeTimer = 0;
static int owOrbs = 0, owCombo = 0;
static char owPopup[48] = "";
static bool owDive = false;

static float GroundHeight(int level, float x, float z) {
    return level == GOLF ? GolfHeight(x, z) : level == SKI ? SkiHeight(x, z) : OwHeight(x, z);
}

static void OwPopup(const char* t) { snprintf(owPopup, sizeof owPopup, "%s", t); owPopupTimer = 1.4f; }

// ---------- best-run ghost ----------
// The run is sampled every GHOST_DT seconds of run time; the fastest finished run is kept and replayed.
struct GhostFrame { Pose pose; bool dead; int checkpoint; };
static const float GHOST_DT = 0.05f;
static char splitText[32] = "";
static float splitTimer = 0;
static bool splitAhead = false;
static std::vector<GhostFrame> ghostRec, ghostBests[6], ghostNone;
static float ghostTimes[6] = {0, 0, 0, 0, 0, 0}, ghostTimeNone = 0;
// the best run of the level being played (empty in the lobby)
static bool HasGhost(int level);
static std::vector<GhostFrame>& GhostBest() { return HasGhost(pl.level) ? ghostBests[pl.level] : (ghostNone.clear(), ghostNone); }
static float& GhostBestTime() { return HasGhost(pl.level) ? ghostTimes[pl.level] : (ghostTimeNone = 0); }
static bool showGhost = true, newBest = false;

static void FullReset() {
    ghostRec.clear();
    newBest = false;
    for (auto& p : plats) { p.pos = p.base; p.vel = {0, 0, 0}; p.fallState = 0; }
    for (auto& c : crates) { c.pos = c.spawn; c.vel = {0, 0, 0}; c.grounded = false; }
    pieces.clear();
    pl.checkpoint = 0;
    pl.spawn = pl.level == OPEN_WORLD ? owStart
             : pl.level == SKI ? Vector3{SKI_CX, SkiHeight(SKI_CX, SKI_CZ - 280) + pl.half.y + 0.05f, SKI_CZ - 280}
             : pl.level == GOLF ? Vector3{GOLF_CX + golfHoles[0].tee.x - 1, golfHoles[0].teeH + pl.half.y + 0.05f, GOLF_CZ + golfHoles[0].tee.y}
             : pl.level >= 0 ? SpawnOn(plats[levels[pl.level].startPlat]) : Vector3{6, 0.6f + pl.half.y + 0.01f, LOBBY_CZ + 9};
    owCombo = 0;
    skiYaw = 0; gatesPassed = 0;
    for (auto& g : gates) g.state = 0;
    golfHole = 0; golfMoving = golfCharging = golfHoled = false; golfCharge = 0;
    for (int& st : golfStrokes) st = 0;
    golfBall = {GOLF_CX + golfHoles[0].tee.x, golfHoles[0].teeH + BALL_R, GOLF_CZ + golfHoles[0].tee.y};
    golfRest = golfBall; golfVel = {0, 0, 0};
    // minigames
    miniScore = 0; miniNewBest = false; lavaRiseY = -14; miniStartY = pl.spawn.y;
    skyRingsHit = 0; skyRingHit.assign(skyRings.size(), false);
    throwIdx = 0; throwFlying = false; throwCharging = false; throwWait = 0; throwAimYaw = 0;
    if (targetPlat >= 0) { plats[targetPlat].base.z = MINI_Z + 18; plats[targetPlat].pos = plats[targetPlat].base; }
    meteors.clear(); meteorTimer = 1.5f;
    coins.clear();
    for (int k = 0; k < 8 && !coinSpots.empty(); k++) coins.push_back(coinSpots[GetRandomValue(0, (int)coinSpots.size() - 1)]);
    if (!colorTiles.empty()) { colorRound = 0; ColorFloorRound(); }
    throwBaseYaw = 0;
    if (sweepSpin[0] >= 0) {
        spinners[sweepSpin[0]].omega = 1.3f; spinners[sweepSpin[0]].angle = 0;
        spinners[sweepSpin[1]].c.y = 400; spinners[sweepSpin[1]].angle = PI / 2;
    }
    if (pl.level == SWEEPER) pl.spawn.z -= 7;   // start at the edge, clear of the bar and the pillar
    if (pl.level == COIN_RUSH) pl.spawn.z -= 10.5f;
    bbStreak = 0; bbFeedbackT = bbMeterShow = 0; bbHeld = bbPrevHeld = false;
    if (pl.level == BASKETBALL) {
        if (BbOnline() && client && client->myId > bbOppId) {   // the guest: join the host's next game, or wait for it
            BbNewGame(1);
            if (bbLatestGame != bbGame) bbGame = bbLatestGame, bbSeq = 0; else bbWaitingHost = true;
        } else {
            if (BbOnline()) { bbGame = (uint8_t)(std::max(bbGame, bbLatestGame) + 1); bbSeq = 0; }
            BbNewGame(0);
        }
        pl.spawn = pl.pos;
    }   // at the edge, clear of the tower in the middle
    if (pl.level == BOUNCE_CLIMB || pl.level == METEOR || pl.level == COIN_RUSH) miniStartY = pl.spawn.y;
    if (pl.level == CREATIVE) {   // on top of the middle of the island
        int x = vox::NX / 2, z = vox::NZ / 2 - 6, y = vox::NY - 1;
        while (y > 0 && !vox::Solid(x, y, z)) y--;
        pl.spawn = Vector3Add(vox::Corner(x, y + 1, z), {0.5f, pl.half.y + 0.05f, 0.5f});
    }
    pl.facing = 0;
    pl.deaths = 0;
    pl.time = 0;
    pl.finished = false;
    Respawn();
}

static void StartLevel(int i) {
    pl.level = i;
    FullReset();
    Toast(levels[i].name);
}

static void GoToLobby() {
    pl.level = -1;
    FullReset();
}

// ---------- simulation ----------
static void StepWorld() {
    worldTime += DT;
    for (auto& p : plats) {
        if (p.kind == FALLING) {
            if (p.fallState == 1) {
                p.fallTimer -= DT;
                if (p.fallTimer <= 0) { p.fallState = 2; p.fallTimer = 3.0f; p.vel = {0, 0, 0}; }
            } else if (p.fallState == 2) {
                p.vel.y -= G * DT;
                p.pos.y += p.vel.y * DT;
                p.fallTimer -= DT;
                if (p.stayGone && p.pos.y < p.base.y - 1.5f) p.fallTimer = 0;   // gone before it can carry you through the floors below
                if (p.fallTimer <= 0) {
                    if (p.stayGone) { p.fallState = 3; p.pos.y = -200; p.vel = {0, 0, 0}; }
                    else { p.fallState = 0; p.pos = p.base; p.vel = {0, 0, 0}; }
                }
            }
        } else if (p.amp > 0) {
            float s = worldTime * p.speed + p.phase;
            p.pos = Vector3Add(p.base, Vector3Scale(p.axis, p.amp * sinf(s)));
            p.vel = Vector3Scale(p.axis, p.amp * p.speed * cosf(s));
        }
    }
    for (auto& s : spinners) s.angle = s.dynamic ? fmodf(s.angle + s.omega * DT, 2 * PI) : fmodf(s.omega * worldTime, 2 * PI);
    for (auto& q : pends) {
        q.theta = q.amp * sinf(worldTime * q.freq + q.phase);
        q.omega = q.amp * q.freq * cosf(worldTime * q.freq + q.phase);
    }
}

static void BuildSolids() {
    solids.clear();
    for (int i = 0; i < (int)plats.size(); i++) {
        const Platform& p = plats[i];
        if (p.pos.y < KILL_Y - 5) continue;
        solids.push_back({p.pos, Vector3Scale(p.size, 0.5f), p.vel, p.belt, p.kind, 0, i});
    }
    for (int i = 0; i < (int)crates.size(); i++)
        solids.push_back({crates[i].pos, crates[i].half, crates[i].vel, {0, 0, 0}, NORMAL, 1, i});
}

static void StartFall(int idx) {
    Platform& p = plats[idx];
    if (p.kind == FALLING && p.fallState == 0) { p.fallState = 1; p.fallTimer = 0.45f; }
}

static void TriggerFall(const Solid& s, bool byPlayer) {
    if (s.src != 0) return;
    Platform& p = plats[s.idx];
    if (p.kind != FALLING || p.fallState != 0) return;
    StartFall(s.idx);
    if (byPlayer && client) client->SendTrigger(s.idx);
}

static void StepCrates() {
    for (int k = 0; k < (int)crates.size(); k++) {
        Crate& c = crates[k];
        c.vel.y -= G * DT;
        if (c.grounded) {
            float rx = c.vel.x - c.groundVel.x, rz = c.vel.z - c.groundVel.z;
            float l = sqrtf(rx * rx + rz * rz), dec = 0.35f * G * DT;
            if (l <= dec) { rx = 0; rz = 0; } else { rx -= rx / l * dec; rz -= rz / l * dec; }
            c.vel.x = c.groundVel.x + rx;
            c.vel.z = c.groundVel.z + rz;
        }
        std::vector<Hit> hits;
        c.grounded = false;
        Vector3 d = Vector3Scale(c.vel, DT);
        MoveAxis(c.pos, c.half, 1, d.y, 1, k, hits);
        MoveAxis(c.pos, c.half, 0, d.x, 1, k, hits);
        MoveAxis(c.pos, c.half, 2, d.z, 1, k, hits);
        for (auto& h : hits) {
            const Solid& s = solids[h.s];
            if (h.axis == 1 && h.sign > 0) {
                float impact = s.vel.y - c.vel.y;
                if (s.kind == BOUNCE && impact > 3) { c.vel.y = s.vel.y + impact * 0.7f; continue; }
                c.grounded = true;
                c.groundVel = Vector3Add(s.vel, s.belt);
                c.vel.y = s.vel.y;
                TriggerFall(s, false);
            } else if (h.axis == 1) {
                if (c.vel.y > s.vel.y) c.vel.y = s.vel.y;
            } else {
                float& v = Comp(c.vel, h.axis);
                float sv = CompC(s.vel, h.axis);
                if ((v - sv) * (-h.sign) > 0) v = sv;
            }
        }
        if (c.pos.y < KILL_Y) { c.pos = c.spawn; c.vel = {0, 0, 0}; }
        for (auto& s : solids) if (s.src == 1 && s.idx == k) { s.c = c.pos; s.vel = c.vel; }
    }
}

static void Fling(Vector3 n, Vector3 hitVel, float power) {
    if (pl.tumble > 0.6f) return;
    Vector3 v = Vector3Add(Vector3Scale(hitVel, power), Vector3Scale(n, 9));
    pl.vel = {v.x, 15, v.z};
    pl.grounded = false;
    pl.tumble = 1.0f;
    pl.tumbleAxis = Vector3Normalize({n.z + 0.01f, 0, -n.x});
    Burst(pl.pos, 10, {255, 220, 140, 255}, 5, 5, 0.04f, 0.4f, 10, true);
}

static void CollideSpinners() {
    for (auto& s : spinners) {
        if (fabsf(pl.pos.y - s.c.y) >= pl.half.y + s.height * 0.5f) continue;
        Vector3 u = {cosf(s.angle), 0, sinf(s.angle)}, w = {-sinf(s.angle), 0, cosf(s.angle)};
        float dx = pl.pos.x - s.c.x, dz = pl.pos.z - s.c.z;
        float lx = dx * u.x + dz * u.z, lz = dx * w.x + dz * w.z;
        float cx = Clamp(lx, -s.len / 2, s.len / 2), cz = Clamp(lz, -s.thick / 2, s.thick / 2);
        float ex = lx - cx, ez = lz - cz, dist = sqrtf(ex * ex + ez * ez), r = pl.half.x;
        if (dist >= r) continue;
        float nx, nz, pen;
        if (dist > 1e-5f) { nx = ex / dist; nz = ez / dist; pen = r - dist; }
        else { nx = 0; nz = lz >= 0 ? 1.0f : -1.0f; pen = r + s.thick / 2 - fabsf(lz); }
        Vector3 n = {nx * u.x + nz * w.x, 0, nx * u.z + nz * w.z};
        pl.pos.x += n.x * pen;
        pl.pos.z += n.z * pen;
        float px = cx * u.x + cz * w.x, pz = cx * u.z + cz * w.z;
        Fling(n, {-s.omega * pz, 0, s.omega * px}, 1.8f);
    }
}

static void CollidePendulums() {
    for (auto& q : pends) {
        Vector3 b = BobPos(q);
        Vector3 mn = Vector3Subtract(pl.pos, pl.half), mx = Vector3Add(pl.pos, pl.half);
        Vector3 cp = {Clamp(b.x, mn.x, mx.x), Clamp(b.y, mn.y, mx.y), Clamp(b.z, mn.z, mx.z)};
        Vector3 d = Vector3Subtract(cp, b);
        float dist = Vector3Length(d);
        if (dist >= q.radius) continue;
        Vector3 n = dist > 1e-4f ? Vector3Scale(d, 1.0f / dist) : Vector3Normalize(Vector3Subtract(pl.pos, b));
        pl.pos = Vector3Add(pl.pos, Vector3Scale(n, q.radius - dist));
        Fling(Vector3Normalize({n.x, 0, n.z + 1e-4f}), BobVel(q), 1.6f);
    }
}

// =====================================================================
//                    OPEN WORLD: momentum running over terrain
// =====================================================================
// Rolling hills, ridges and lava rivers north of the volcano. Slopes speed you up or slow you
// down, crests launch you, landing smoothly along a downslope gives speed and a hard flat landing
// costs it, diving drops you fast, and glowing orbs give a burst of speed.
// Trees and boulders are solid: bump off them and lose some speed.
static void CollideProps() {
    auto Bump = [&](Vector3 away, float depth) {
        pl.pos = Vector3Add(pl.pos, Vector3Scale(away, depth));
        float into = Vector3DotProduct(pl.vel, away);
        if (into < 0) {
            pl.vel = Vector3Subtract(pl.vel, Vector3Scale(away, into * 1.3f));
            if (into < -10) { pl.vel = Vector3Scale(pl.vel, 0.7f); owCombo = 0; OwPopup("Bonk!"); sfx::Play(sfx::LAND, 0.6f, 1.3f); }
        }
    };
    for (auto& t : trees) {
        float dx = pl.pos.x - t.base.x, dz = pl.pos.z - t.base.z, rr = t.r + 0.35f;
        if (fabsf(dx) > rr || fabsf(dz) > rr || pl.pos.y - pl.half.y > t.base.y + t.h) continue;
        float d = sqrtf(dx * dx + dz * dz);
        if (d < rr && d > 1e-4f) Bump({dx / d, 0, dz / d}, rr - d);
    }
    for (auto& b : boulders) {
        Vector3 d = Vector3Subtract(pl.pos, b.pos);
        float rr = b.r + 0.5f, len = Vector3Length(d);
        if (len < rr && len > 1e-4f) Bump(Vector3Scale(d, 1.0f / len), rr - len);
    }
}

static void StepOpenWorld(Vector3 wish, bool jumpHeld) {
    bool input = wish.x != 0 || wish.z != 0;
    Vector3 n = OwNormal(pl.pos.x, pl.pos.z);
    Vector3 v = pl.vel;
    if (pl.grounded) {
        Vector3 gt = Vector3Subtract({0, -OW_G, 0}, Vector3Scale(n, -OW_G * n.y));   // gravity along the slope
        float uphill = Vector3DotProduct(v, gt) < 0 ? 0.5f : 1.0f;                  // climbing costs less than descending gives
        v = Vector3Add(v, Vector3Scale(gt, DT * uphill));
        Vector3 wt = Vector3Subtract(wish, Vector3Scale(n, Vector3DotProduct(wish, n)));
        float speed = Vector3Length(v);
        if (input) {
            if (speed < OW_RUN) v = Vector3Add(v, Vector3Scale(wt, OW_ACCEL * DT));
            else {   // at speed, input steers rather than adds
                Vector3 dir = Vector3Scale(v, 1.0f / speed);
                Vector3 to = Vector3Normalize(wt);
                float k = fminf(1.0f, 3.0f * DT);
                v = Vector3Scale(Vector3Normalize(Vector3Lerp(dir, to, k)), speed);
            }
        } else if (n.y > 0.97f) {   // coasting to a stop on the flat
            float drop = fminf(speed, 4.0f * DT);
            if (speed > 0) v = Vector3Scale(v, (speed - drop) / speed);
        }
        if (pl.jumpBuf > 0 || jumpHeld) {
            v.y = fmaxf(v.y, 0.0f) + JUMP * 0.95f;
            pl.jumpBuf = 0;
            pl.grounded = false;
            Burst(Vector3Subtract(pl.pos, {0, pl.half.y, 0}), 6, {200, 196, 190, 255}, 2.5f, 1.5f, 0.05f, 0.35f, 0);
            sfx::Play(sfx::JUMP, 0.55f, Rand(0.94f, 1.06f));
        }
    } else {
        v.y -= OW_G * DT * (owDive ? 3.2f : 1.0f);
        float hs = sqrtf(v.x * v.x + v.z * v.z);
        if (input) {   // a little air control
            if (hs < OW_RUN) { v.x += wish.x * 12 * DT; v.z += wish.z * 12 * DT; }
            else {
                float k = fminf(1.0f, 1.2f * DT);
                Vector3 dir = {v.x / hs, 0, v.z / hs};
                Vector3 nd = Vector3Normalize(Vector3Lerp(dir, wish, k));
                v.x = nd.x * hs; v.z = nd.z * hs;
            }
        }
    }
    float speed = Vector3Length(v);
    v = Vector3Scale(v, fmaxf(0.0f, 1.0f - OW_DRAG * speed * DT));   // air drag grows with speed
    if (speed > OW_MAX) v = Vector3Scale(v, OW_MAX / speed);

    pl.pos = Vector3Add(pl.pos, Vector3Scale(v, DT));
    float h = OwHeight(pl.pos.x, pl.pos.z), feet = pl.pos.y - pl.half.y;
    n = OwNormal(pl.pos.x, pl.pos.z);
    if (pl.grounded) {
        if (feet <= h + 0.06f) {   // still on the ground: stay on it, moving along it
            pl.pos.y = h + pl.half.y;
            float vn = Vector3DotProduct(v, n);
            if (vn < 0) v = Vector3Subtract(v, Vector3Scale(n, vn));
        } else pl.grounded = false;   // the ground fell away faster than gravity: launched off a crest
    } else if (feet <= h) {
        pl.pos.y = h + pl.half.y;
        float vn = Vector3DotProduct(v, n);
        Vector3 vt = Vector3Subtract(v, Vector3Scale(n, vn));
        float in = Vector3Length(v), along = Vector3Length(vt);
        Vector3 downhill = Vector3Subtract({0, -1, 0}, Vector3Scale(n, -n.y));
        float down = Vector3Length(downhill) > 0.05f && along > 0.1f ? Vector3DotProduct(Vector3Normalize(vt), Vector3Normalize(downhill)) : 0;
        if (-vn > 7) {
            if (n.y < 0.985f && down > 0.45f && along > in * 0.7f) {   // matched the slope: keep the speed and add some
                vt = Vector3Scale(Vector3Normalize(vt), along + -vn * 0.4f + 2);
                owCombo++;
                OwPopup(owCombo > 1 ? TextFormat("Perfect landing  x%d", owCombo) : "Perfect landing");
                Burst(Vector3Subtract(pl.pos, {0, pl.half.y, 0}), 18, {120, 220, 255, 255}, 5, 3, 0.05f, 0.6f, 10, true);
                sfx::Play(sfx::BOUNCE, 0.5f, 1.5f);
            } else if (along < in * 0.55f) {   // hit the ground flat: lose speed
                vt = Vector3Scale(vt, 0.7f);
                owCombo = 0;
                OwPopup("Hard landing");
                sfx::Play(sfx::LAND, Clamp(-vn / 40, 0.35f, 1.0f), Rand(0.9f, 1.1f));
            } else owCombo = 0;
        }
        v = vt;
        pl.grounded = true;
    }
    pl.vel = v;
    pl.groundVel = {0, 0, 0};
    pl.groundSrc = -1;
    owTopSpeed = fmaxf(owTopSpeed, Vector3Length(v));
    pl.coyote = pl.grounded ? 0.08f : pl.coyote - DT;
    pl.jumpBuf -= DT;

    // remember solid ground to respawn on
    owSafeTimer -= DT;
    if (pl.grounded && owSafeTimer <= 0 && h > 4 && n.y > 0.85f) {
        bool solid = true;   // only well away from cliffs and lava
        for (int k = 0; k < 8 && solid; k++)
            solid = OwHeight(pl.pos.x + cosf(k * PI / 4) * 10, pl.pos.z + sinf(k * PI / 4) * 10) > 3;
        if (solid) pl.spawn = Vector3Add(pl.pos, {0, 0.3f, 0});
        owSafeTimer = 0.5f;
    }

    for (auto& o : orbs) {   // boost orbs
        if (o.respawn > 0) continue;
        if (Vector3Distance(o.pos, pl.pos) < 2.4f) {
            o.respawn = 25;
            owOrbs++;
            float hs = sqrtf(pl.vel.x * pl.vel.x + pl.vel.z * pl.vel.z);
            Vector3 dir = hs > 1 ? Vector3{pl.vel.x / hs, 0, pl.vel.z / hs} : Vector3{sinf(pl.facing), 0, cosf(pl.facing)};
            pl.vel = Vector3Add(pl.vel, Vector3Scale(dir, 10));
            pl.vel.y = fmaxf(pl.vel.y, 4.0f);
            Burst(o.pos, 30, {120, 230, 255, 255}, 6, 5, 0.06f, 0.8f, 6, true);
            sfx::Play(sfx::CHECKPOINT, 0.5f, 1.6f);
            OwPopup("Boost!");
        }
    }
    CollideProps();
    if (pl.pos.y < KILL_Y) Die();
}

// Skiing: the skis point where you steer, the edges grip so sideways motion turns into speed
// along them, the slope pulls you down, S snowplows, W skates when slow.
static void StepSki(bool jumpHeld) {
    float speed = Vector3Length(pl.vel);
    skiYaw += skiTurn * (1.5f + 1.2f / (1 + speed * 0.15f)) * DT;
    Vector3 n = GroundNormal(SKI, pl.pos.x, pl.pos.z), v = pl.vel;
    Vector3 hd = {sinf(skiYaw), 0, cosf(skiYaw)};
    if (pl.grounded) {
        hd = Vector3Normalize(Vector3Subtract(hd, Vector3Scale(n, Vector3DotProduct(hd, n))));
        Vector3 lat = Vector3Normalize(Vector3CrossProduct(n, hd));
        const float SKI_G = 30;
        Vector3 gt = Vector3Subtract({0, -SKI_G, 0}, Vector3Scale(n, -SKI_G * n.y));
        v = Vector3Add(v, Vector3Scale(gt, DT));
        float vf = Vector3DotProduct(v, hd), vl = Vector3DotProduct(v, lat);
        float grip = skiBrake ? 4.0f : 7.0f;
        float lost = vl * (1 - expf(-grip * DT));
        vl -= lost;
        if (vf > 0) vf += fabsf(lost) * 0.5f;                                   // carving keeps much of the speed
        if (skiBrake) vf -= copysignf(fminf(fabsf(vf), 9 * DT), vf);           // snowplow
        if (pl.finished) { vf -= copysignf(fminf(fabsf(vf), 14 * DT), vf); vl *= 0.95f; }   // stop in the finish area
        if (skiPush && vf < 7) vf += 6 * DT;                                    // skating
        vf -= copysignf(fminf(fabsf(vf), 0.5f * DT), vf);                       // snow friction
        v = Vector3Add(Vector3Scale(hd, vf), Vector3Scale(lat, vl));
        if (fabsf(lost) > 0.02f && speed > 8 && GetRandomValue(0, 3) == 0)     // snow spray off the edges
            Burst(Vector3Subtract(pl.pos, {0, pl.half.y, 0}), 2, {245, 250, 255, 255}, 2.5f, 2.0f, 0.06f, 0.5f, 6);
        if (pl.jumpBuf > 0 || jumpHeld) {
            v.y = fmaxf(v.y, 0.0f) + JUMP * 0.7f;
            pl.jumpBuf = 0;
            pl.grounded = false;
            sfx::Play(sfx::JUMP, 0.45f, 0.9f);
        }
    } else v.y -= OW_G * DT;
    speed = Vector3Length(v);
    v = Vector3Scale(v, fmaxf(0.0f, 1.0f - 0.005f * speed * DT));   // air drag: about 170 km/h straight down
    if (speed > 55) v = Vector3Scale(v, 55 / speed);

    Vector3 prev = pl.pos;
    pl.pos = Vector3Add(pl.pos, Vector3Scale(v, DT));
    float h = SkiHeight(pl.pos.x, pl.pos.z), feet = pl.pos.y - pl.half.y;
    n = GroundNormal(SKI, pl.pos.x, pl.pos.z);
    if (pl.grounded) {
        if (feet <= h + 0.06f) {
            pl.pos.y = h + pl.half.y;
            float vn = Vector3DotProduct(v, n);
            if (vn < 0) v = Vector3Subtract(v, Vector3Scale(n, vn));
        } else pl.grounded = false;   // off a lip
    } else if (feet <= h) {
        pl.pos.y = h + pl.half.y;
        float vn = Vector3DotProduct(v, n);
        v = Vector3Subtract(v, Vector3Scale(n, vn));
        if (-vn > 12) sfx::Play(sfx::LAND, Clamp(-vn / 40, 0.3f, 0.9f), 1.1f);
        pl.grounded = true;
    }
    pl.vel = v;
    pl.groundVel = {0, 0, 0};
    pl.facing = skiYaw;
    pl.jumpBuf -= DT;
    CollideProps();

    // gates and the finish line, crossed downhill
    float pv = prev.z - SKI_CZ, cv = pl.pos.z - SKI_CZ, cu = pl.pos.x - SKI_CX;
    for (auto& g : gates)
        if (g.state == 0 && pv < g.v && cv >= g.v) {
            if (fabsf(cu - g.u) <= 2.3f) { g.state = 1; gatesPassed++; sfx::Play(sfx::STEP, 0.6f, 2.2f); }
            else { g.state = 2; pl.time += 2; OwPopup("Missed gate  +2s"); sfx::Play(sfx::DEATH, 0.4f, 1.4f); }
        }
    if (!pl.finished && pv < 250 && cv >= 250) {
        pl.finished = true;
        sfx::Play(sfx::GOAL, 0.8f);
        for (Color c : {Color{255, 210, 60, 255}, Color{90, 200, 255, 255}}) Burst(Vector3Add(pl.pos, {0, 1, 0}), 30, c, 7, 14, 0.05f, 1.8f, 16, true);
    }
}

// Golf: the ball flies, bounces and rolls over the island; the player stands beside it.
static void NextGolfHole() {
    golfHole++;
    golfHoled = false;
    if (golfHole >= 3) { golfHole = 2; pl.finished = true; sfx::Play(sfx::GOAL, 0.8f); return; }
    GolfHole& g = golfHoles[golfHole];
    golfBall = {GOLF_CX + g.tee.x, g.teeH + BALL_R, GOLF_CZ + g.tee.y};
    golfRest = golfBall; golfVel = {0, 0, 0}; golfMoving = false;
}

static void StepGolf() {
    if (golfHoled) { golfNext -= DT; if (golfNext <= 0) NextGolfHole(); }
    if (golfMoving) {
        Vector3 v = golfVel;
        float h = GolfHeight(golfBall.x, golfBall.z);
        Vector3 n = GroundNormal(GOLF, golfBall.x, golfBall.z);
        bool onGround = golfBall.y - BALL_R <= h + 0.002f;
        int lie = GolfLie(golfBall.x, golfBall.z);
        float speed = Vector3Length(v);
        if (onGround) {
            golfBall.y = h + BALL_R;
            float vn = Vector3DotProduct(v, n);
            if (vn < -1.5f) {   // bounce, softer on the green
                float rest = lie == 0 ? 0.2f : lie == 1 ? 0.3f : 0.15f;
                v = Vector3Subtract(v, Vector3Scale(n, vn * (1 + rest)));
                v = Vector3Scale(v, lie == 2 ? 0.6f : 0.8f);
            } else {   // roll: down the slope, slowed by the grass
                if (vn < 0) v = Vector3Subtract(v, Vector3Scale(n, vn));
                Vector3 gt = Vector3Subtract({0, -GOLF_G, 0}, Vector3Scale(n, -GOLF_G * n.y));
                v = Vector3Add(v, Vector3Scale(gt, DT));
                float fr = lie == 0 ? 1.8f : lie == 1 ? 3.5f : 7.0f;
                float sp = Vector3Length(v);
                if (sp > fr * DT) v = Vector3Scale(v, (sp - fr * DT) / sp);
                else v = {0, 0, 0};
                if (Vector3Length(v) < 0.5f && Vector3Length(gt) < fr * 1.8f) v = {0, 0, 0};   // grass holds a slow ball
            }
        } else {
            v.y -= GOLF_G * DT;
            v = Vector3Scale(v, 1 - 0.002f * speed * DT);
        }
        golfBall = Vector3Add(golfBall, Vector3Scale(v, DT));
        golfVel = v;
        GolfHole& g = golfHoles[golfHole];
        Vector3 cup = {GOLF_CX + g.cup.x, g.greenH, GOLF_CZ + g.cup.y};
        if (!golfHoled && Vector2Distance({golfBall.x, golfBall.z}, {cup.x, cup.z}) < 0.32f && Vector3Length(v) < 3.5f && golfBall.y < cup.y + 0.5f) {
            golfHoled = true;
            golfMoving = false;
            golfBall = Vector3Add(cup, {0, -0.15f, 0});
            int d = golfStrokes[golfHole] - g.par;
            Toast(golfStrokes[golfHole] == 1 ? "Hole in one!" : d <= -2 ? "Eagle!" : d == -1 ? "Birdie!" : d == 0 ? "Par" : d == 1 ? "Bogey" : "Double bogey");
            sfx::Play(sfx::CHECKPOINT, 0.8f);
            Burst(Vector3Add(cup, {0, 0.3f, 0}), 40, {255, 255, 255, 255}, 4, 8, 0.05f, 1.0f, 14, true);
            golfNext = 2.5f;
        } else if (golfBall.y < KILL_Y) {   // into the lava: one stroke penalty, back where it was
            golfStrokes[golfHole]++;
            golfBall = golfRest; golfVel = {0, 0, 0}; golfMoving = false;
            Toast("Lava!  +1 stroke");
            sfx::Play(sfx::SPLASH, 0.7f);
        } else if ((onGround && Vector3Length(golfVel) < 0.12f) || (golfFlight += DT) > 12) {
            golfMoving = false; golfVel = {0, 0, 0}; golfRest = golfBall;
        }
    }
    // the player stands beside the ball, side-on to the shot
    Vector3 side = {cosf(golfAimYaw), 0, -sinf(golfAimYaw)};
    Vector3 at = Vector3Add(golfMoving || golfHoled ? golfRest : golfBall, Vector3Scale(side, 0.75f));
    pl.pos = {at.x, GolfHeight(at.x, at.z) + pl.half.y, at.z};
    pl.vel = {0, 0, 0};
    pl.grounded = true;
    pl.facing = golfAimYaw - PI / 2;
}

// Target Throw: the player stands still and throws; the ball scores where it first lands on the target.
static void StepThrow() {
    Platform& tp = plats[targetPlat];
    if (throwFlying) {
        throwVel.y -= GOLF_G * DT;
        throwBall = Vector3Add(throwBall, Vector3Scale(throwVel, DT));
        float top = tp.pos.y + tp.size.y * 0.5f;
        bool onTarget = fabsf(throwBall.x - tp.pos.x) <= tp.size.x * 0.5f && fabsf(throwBall.z - tp.pos.z) <= tp.size.z * 0.5f;
        if (throwVel.y < 0 && throwBall.y - BALL_R <= top && throwBall.y > top - 1 && onTarget) {
            float d = Vector2Distance({throwBall.x, throwBall.z}, {tp.pos.x, tp.pos.z});
            int pts = d < 0.8f ? 50 : d < 2.0f ? 25 : d < 3.5f ? 10 : 5;
            miniScore += pts;
            OwPopup(pts == 50 ? "Bullseye!  +50" : TextFormat("+%d", pts));
            sfx::Play(pts >= 25 ? sfx::CHECKPOINT : sfx::STEP, 0.7f, pts == 50 ? 1.3f : 1.6f);
            Burst(throwBall, 20, {255, 255, 255, 255}, 3, 4, 0.05f, 0.6f, 10, true);
            throwFlying = false; throwWait = 1.2f;
        } else if (throwBall.y < KILL_Y) { OwPopup("Miss"); throwFlying = false; throwWait = 1.2f; }
    } else if (throwWait > 0) {
        throwWait -= DT;
        if (throwWait <= 0) {   // next throw, with the target further away
            throwIdx++;
            if (throwIdx >= 10) FinishMini();
            else { tp.base.z = MINI_Z + 18 + throwIdx * 4.0f; tp.pos = tp.base; }
        }
    }
    Platform& start = plats[levels[TARGET_THROW].startPlat];
    pl.pos = {start.pos.x, start.pos.y + start.size.y * 0.5f + pl.half.y, start.pos.z + 2};
    pl.vel = {0, 0, 0}; pl.grounded = true;
    pl.facing = throwAimYaw;
}

static void BbFeedback(const char* t, Color c) { snprintf(bbFeedback, sizeof bbFeedback, "%s", t); bbFeedbackColor = c; bbFeedbackT = 1.6f; bbFbSeq++; }
static const Color BB_GOOD = {120, 220, 255, 255}, BB_BAD = {255, 80, 70, 255};
static void BbTurnover(const char* why, int team) {   // dead ball: that team takes it out at the top
    bbState = BB_DEAD; bbHolder = -1; bbWait = 1.4f; bbCheckTo = team;
    if (team != 0) bbStreak = 0;
    BbFeedback(why, team == 0 ? BB_GOOD : BB_BAD);
    sfx::Play(sfx::DEATH, 0.25f, 1.6f);
    for (auto& b : bb) b.a.action = ACT_DRIBBLE;
}
static float BbRimDist(int i) { Vector3 f = Feet(i); return Vector2Distance({f.x, f.z}, {hoopRim.x, hoopRim.z}); }
static float ContestBy(int i, int j) {   // how closely j guards i
    Vector3 a = Feet(i), d = Feet(j);
    Vector3 toDef = {d.x - a.x, 0, d.z - a.z}, toRim = {hoopRim.x - a.x, 0, hoopRim.z - a.z};
    float dist = Vector3Length(toDef), c = Clamp(1 - (dist - 0.8f) / 1.8f, 0, 1);
    if (dist > 0.01f && Vector3DotProduct(Vector3Scale(toDef, 1 / dist), Vector3Normalize(toRim)) < 0.3f) c *= 0.4f;   // beaten, or behind
    if (Air(j)) c = fminf(1, c * 1.3f);
    return c;
}
static float BbContest(int i) {   // 0 open, 1 someone in their face
    float c = 0;
    for (int j = 0; j < BbN(); j++) if (bb[j].team != bb[i].team) c = fmaxf(c, ContestBy(i, j));
    return c;
}
static float BbWindow() {   // half the width of your perfect-release window
    float d = BbRimDist(0);
    return 0.085f * (1 - 0.45f * BbContest(0)) * (d > 8.5f ? 0.55f : d > 7.4f ? 0.8f : d < 2.5f ? 1.6f : 1.0f) * (bbStreak >= 3 ? 1.3f : 1.0f);
}
static void BbAlert(int shooter) {   // defenders close by go up to contest
    for (int j = 0; j < BbN(); j++)
        if (bb[j].kind == BK_CPU && bb[j].team != bb[shooter].team && Vector2Distance({Feet(j).x, Feet(j).z}, {Feet(shooter).x, Feet(shooter).z}) < 3.2f) {
            bb[j].react = Rand(0.1f, 0.22f); bb[j].reactTo = shooter;
        }
}
static void BbLaunch(int s, bool make, bool airball) {   // the ball leaves s's hands toward the rim
    Vector3 f = Feet(s);
    float fc = Facing(s);
    Vector3 from = {f.x + sinf(fc) * 0.25f, f.y + pl.half.y + 1.15f, f.z + cosf(fc) * 0.25f};
    bb[s].a.action = ACT_DRIBBLE; bb[s].a.follow = 0.6f;
    bbBall = from; bbHolder = -1; bbScored = bbDunkShot = false;
    for (int j = 0; j < BbN(); j++) {
        if (bb[j].team == bb[s].team) continue;
        Vector3 d = Feet(j);
        if (Air(j) && Vector2Distance({d.x, d.z}, {f.x, f.z}) < 1.25f && ContestBy(s, j) > 0.6f && Rand(0, 1) < 0.3f) {   // swatted
            Vector3 away = Vector3Normalize({f.x - hoopRim.x + Rand(-1, 1), 0, f.z - hoopRim.z + Rand(-1, 1)});
            bbVel = {away.x * 5, 2.5f, away.z * 5};
            bbState = BB_LOOSE; bbOwner = j; bbTouched = true;
            if (s == 0) bbStreak = 0;
            BbFeedback(bb[s].team == 0 ? "BLOCKED!" : "REJECTED!", bb[s].team == 0 ? BB_BAD : BB_GOOD);
            sfx::Play(sfx::LAND, 0.8f, 0.7f);
            return;
        }
    }
    Vector3 target = hoopRim;
    if (make) { target.x += Rand(-0.06f, 0.06f); target.z += Rand(-0.06f, 0.06f); }
    else if (airball) target = Vector3Add(target, Vector3Scale(Vector3Normalize({from.x - hoopRim.x, 0, from.z - hoopRim.z}), Rand(0.9f, 1.5f)));
    else { float a = Rand(0, 2 * PI), r = Rand(0.42f, 0.62f); target.x += cosf(a) * r; target.z += sinf(a) * r; }   // off the rim
    float dist = Vector2Distance({from.x, from.z}, {hoopRim.x, hoopRim.z}), T = 0.55f + dist * 0.09f;
    Vector3 dl = Vector3Subtract(target, from);
    bbVel = {dl.x / T, (dl.y + 0.5f * BB_G * T * T) / T, dl.z / T};
    bbState = BB_SHOT; bbOwner = s; bbTouched = false;
    bbPts = BbRimDist(s) > 6.75f ? 3 : 2;
    sfx::Play(sfx::JUMP, 0.45f, 1.35f);
}
static void BbRelease() {   // your jumper: grade the timing, then let it fly
    float m = bb[0].a.meter, contest = BbContest(0), w = BbWindow(), e = m - 0.9f, ae = fabsf(e), prob;
    bool green = ae < w, airball = false;
    const char* grade;
    Color gc;
    if (green) { prob = 1; grade = "EXCELLENT"; gc = {90, 255, 120, 255}; }
    else if (ae < 2.2f * w) { prob = 0.55f; grade = e < 0 ? "Slightly Early" : "Slightly Late"; gc = {255, 225, 80, 255}; }
    else if (ae < 4 * w) { prob = 0.25f; grade = e < 0 ? "Early" : "Late"; gc = {255, 150, 60, 255}; }
    else { prob = 0.05f; airball = Rand(0, 1) < 0.5f; grade = e < 0 ? "Very Early" : "Very Late"; gc = {255, 80, 70, 255}; }
    if (!green) prob *= 1 - 0.4f * contest;
    BbFeedback(contest > 0.6f ? TextFormat("%s / Contested", grade) : contest > 0.25f ? TextFormat("%s / Lightly Contested", grade) : TextFormat("%s / Wide Open", grade), gc);
    bbMeterShow = 1.0f; bbMeterVal = m; bbMeterWin = w; bbMeterColor = gc;
    BbLaunch(0, Rand(0, 1) < prob, airball);
    if (green) sfx::Play(sfx::CHECKPOINT, 0.35f, 2.1f);
}
static void CpuRelease(int i) {
    float d = BbRimDist(i), prob = (d < 2.5f ? 0.68f : d < 6.75f ? 0.5f : 0.37f) * (1 - 0.6f * BbContest(i));
    BbLaunch(i, Rand(0, 1) < prob, Rand(0, 1) < 0.04f);
}
static void BbTrySteal(int thief, float chance) {   // a swipe at the ball
    int victim = bbHolder;
    if (victim < 0 || bb[victim].team == bb[thief].team || bbState != BB_HELD || bb[victim].a.action == ACT_SHOOT || bb[victim].a.dunkT >= 0) return;
    Vector3 a = Feet(thief), b = Feet(victim);
    if (Vector2Distance({a.x, a.z}, {b.x, b.z}) > 1.3f || Rand(0, 1) > chance) return;
    bbHolder = bbOwner = thief; bbNeedClear = true; bbShotClock = 24; bbAssist = -1;
    if (victim == 0) bbStreak = 0;
    BbFeedback(bb[thief].team == 0 ? (thief == 0 ? "Stolen! Take it back" : "Stolen!") : "Stolen!", bb[thief].team == 0 ? BB_GOOD : BB_BAD);
    sfx::Play(sfx::LAND, 0.6f, 1.6f);
}
static void BbStartDunk(int s) {
    HoopSide& h = bb[s].a;
    h.dunkT = 0; h.dunkFrom = Feet(s); h.dunkFrom.y = CourtTop(); h.slammed = false; h.dunkType = GetRandomValue(0, 2); h.action = ACT_DRIBBLE;
    BbAlert(s);
    sfx::Play(sfx::JUMP, 0.6f, 0.9f);
}
static bool BbCanOop(int to) { Vector3 f = Feet(to); return BbRimDist(to) < 4.2f && f.z < hoopRim.z - 0.3f && bb[to].a.dunkT < 0 && !bbNeedClear; }
static void BbPass(int from, int to, bool lob) {   // a bounce-free chest pass, or a lob; to a cutter near the rim, an alley-oop
    bbPassFrom = Hands(from); bbPassTo = to; bbPassT = 0; bbPassChecked = 0;
    float d = Vector3Distance(bbPassFrom, Hands(to));
    bbPassOop = lob && BbCanOop(to);
    if (bbPassOop) { BbStartDunk(to); bbPassDur = DUNK_SLAM - 0.08f; bbPassH = 1.3f; }   // they take off as you throw it
    else { bbPassDur = 0.18f + d / 15.0f; bbPassH = lob ? 1.5f : 0.12f + d * 0.03f; }
    bbState = BB_PASS; bbHolder = -1; bbOwner = from;
    bb[from].a.follow = 0.3f; bb[from].a.action = ACT_DRIBBLE;
    bbBall = bbPassFrom;
    sfx::Play(sfx::JUMP, 0.35f, 1.7f);
}
static void StepPass() {   // the ball on its way to a teammate; a defender in the lane can pick it off
    bbPassT += DT;
    float u = fminf(bbPassT / bbPassDur, 1);
    Vector3 to = Hands(bbPassTo), p = Vector3Lerp(bbPassFrom, to, u);
    p.y += 4 * bbPassH * u * (1 - u);
    bbVel = Vector3Scale(Vector3Subtract(p, bbBall), 1 / DT);
    bbBall = p;
    bbSpin += 12 * DT;
    for (int j = 0; j < BbN(); j++) {
        bool lob = bbPassH > 1;   // a lob is only within reach at the far end
        if (bb[j].team == bb[bbOwner].team || (bbPassChecked & (1u << j)) || u < (lob ? 0.6f : 0.15f) || u > 0.9f) continue;
        Vector3 f = Feet(j);
        if (Vector2Distance({p.x, p.z}, {f.x, f.z}) < 0.6f && p.y < f.y + (Air(j) ? 2.9f : 2.3f)) {
            bbPassChecked |= 1u << j;
            if (Rand(0, 1) < (lob ? 0.3f : 0.4f)) {
                bbState = BB_HELD; bbHolder = bbOwner = j; bbNeedClear = true; bbShotClock = 24; bbAssist = -1;
                if (bbPassOop) bb[bbPassTo].a.dunkT = -1;
                BbFeedback(bb[j].team == 0 ? "Picked off!" : "Intercepted!", bb[j].team == 0 ? BB_GOOD : BB_BAD);
                sfx::Play(sfx::LAND, 0.6f, 1.6f);
                return;
            }
        }
    }
    if (u >= 1) {   // caught
        bbAssist = bbOwner;
        bbState = BB_HELD; bbHolder = bbOwner = bbPassTo;
        if (bbPassOop) BbFeedback(bb[bbPassTo].team == 0 ? "ALLEY-OOP!" : "Alley-oop...", bb[bbPassTo].team == 0 ? Color{255, 200, 60, 255} : BB_BAD);
        sfx::Play(sfx::STEP, 0.5f, 1.2f);
    }
}
// The dunk: a gather step, take off, wind it up, throw it down, hang on the rim, drop.
static void StepDunk(int s) {
    HoopSide& h = bb[s].a;
    if (h.dunkT < 0) return;
    float top = CourtTop();
    Vector3 d0 = Vector3Normalize({hoopRim.x - h.dunkFrom.x, 0, hoopRim.z - h.dunkFrom.z});
    Vector3 step = Vector3Add(h.dunkFrom, Vector3Scale(d0, 0.7f));
    Vector3 hang = {hoopRim.x - d0.x * 0.5f, hoopRim.y - 0.8f - pl.half.y, hoopRim.z - d0.z * 0.5f};
    h.dunkT += DT;
    float t = h.dunkT;
    Vector3 feet;
    if (t < DUNK_GATHER) feet = Vector3Lerp(h.dunkFrom, step, t / DUNK_GATHER);
    else if (t < DUNK_SLAM) {
        float u = (t - DUNK_GATHER) / (DUNK_SLAM - DUNK_GATHER), e = u * u * (3 - 2 * u);
        feet = Vector3Add(Vector3Lerp(step, hang, e), {0, sinf(PI * u) * 0.75f, 0});
    } else {
        float k = t - DUNK_SLAM, sw = sinf(k * 10) * expf(-k * 4) * 0.12f;
        feet = Vector3Add(hang, {-d0.x * sw, -k * 0.15f, -d0.z * sw});
    }
    feet.y = fmaxf(feet.y, top);
    float face = atan2f(d0.x, d0.z);
    Baller& b = bb[s];
    if (s == 0) { pl.pos = {feet.x, feet.y + pl.half.y, feet.z}; pl.vel = {0, 0, 0}; pl.facing = face; }
    else { b.pos = {feet.x, top, feet.z}; b.jumpY = feet.y - top; b.jumpV = 0; b.vel = {0, 0, 0}; b.facing = face; }
    if (t >= DUNK_SLAM && !h.slammed) {
        h.slammed = true;
        if (bbHolder == s) {
            bbHolder = -1; bbOwner = s;
            int blocker = -1;
            for (int j = 0; j < BbN(); j++) {
                Vector3 df = Feet(j);
                if (bb[j].team != b.team && Air(j) && Vector2Distance({df.x, df.z}, {hoopRim.x, hoopRim.z}) < 2.4f && df.y > top + 0.25f) blocker = j;
            }
            if (blocker >= 0 && Rand(0, 1) < 0.45f) {
                bbBall = Vector3Add(feet, {0, pl.half.y * 2 + 0.3f, 0});
                bbVel = {-d0.x * 6 + Rand(-2, 2), 3, -d0.z * 6 + Rand(-2, 2)};
                bbState = BB_LOOSE; bbOwner = blocker; bbTouched = true;
                if (s == 0) bbStreak = 0;
                BbFeedback(b.team == 0 ? "BLOCKED AT THE RIM!" : "REJECTED AT THE RIM!", b.team == 0 ? BB_BAD : BB_GOOD);
                sfx::Play(sfx::LAND, 0.8f, 0.7f);
            } else {
                bbBall = {hoopRim.x, hoopRim.y + 0.3f, hoopRim.z};
                bbVel = {0, -7, 0};
                bbState = BB_SHOT; bbTouched = true; bbScored = false; bbDunkShot = true; bbPts = 2;
                bbFlexT = 0; bbShake = b.team == 0 ? 0.45f : 0.2f;
                sfx::Play(sfx::LAND, 1.0f, 0.7f);
                sfx::Play(sfx::BOUNCE, 0.5f, 0.6f);
            }
        }
    }
    if (t >= DUNK_END) {
        h.dunkT = -1;
        if (s == 0) pl.vel = {-d0.x * 1.5f, 0, -d0.z * 1.5f}; else b.vel = {-d0.x * 1.5f, 0, -d0.z * 1.5f};
    }
}
static void BbBallPhysics(bool auth) {
    Vector3 prev = bbBall;
    float top = CourtTop();
    bbVel.y -= BB_G * DT;
    bbBall = Vector3Add(bbBall, Vector3Scale(bbVel, DT));
    bbSpin += Vector3Length(bbVel) * DT * 3;
    Vector3 h = {bbBall.x - hoopRim.x, 0, bbBall.z - hoopRim.z};   // the rim: a hoop of metal the ball bounces off
    float hl = Vector3Length(h);
    Vector3 q = hl > 0.001f ? Vector3Add(hoopRim, Vector3Scale(h, RIM_R / hl)) : Vector3Add(hoopRim, {RIM_R, 0, 0});
    Vector3 dq = Vector3Subtract(bbBall, q);
    float dl = Vector3Length(dq);
    if (dl < BB_R + 0.03f && dl > 0.0001f) {
        Vector3 n = Vector3Scale(dq, 1 / dl);
        bbBall = Vector3Add(q, Vector3Scale(n, BB_R + 0.03f));
        float vn = Vector3DotProduct(bbVel, n);
        if (vn < 0) {
            bbVel = Vector3Scale(Vector3Subtract(bbVel, Vector3Scale(n, 1.5f * vn)), 0.62f);
            if (vn < -1.0f) sfx::Play(sfx::LAND, 0.45f, 1.9f);
            bbTouched = true;
        }
    }
    float face = hoopRim.z + 0.71f;   // the backboard
    if (bbBall.z + BB_R > face && prev.z + BB_R <= face + 0.05f && bbVel.z > 0 && fabsf(bbBall.x - hoopRim.x) < 0.9f &&
        bbBall.y > hoopRim.y - 0.05f && bbBall.y < hoopRim.y + 1.05f) {
        bbBall.z = face - BB_R; bbVel.z = -bbVel.z * 0.6f;
        sfx::Play(sfx::LAND, 0.4f, 1.3f);
        bbTouched = true;
    }
    if (auth && bbState == BB_SHOT && !bbScored && prev.y > hoopRim.y && bbBall.y <= hoopRim.y && hl < RIM_R - 0.1f) {   // through the net
        bbScored = true;
        int team = bb[bbOwner].team;
        bool mine = bbOwner == 0, ours = team == 0;
        if (ours) miniScore += bbPts; else bbOppScore += bbPts;
        if (mine) bbStreak++; else if (!ours) bbStreak = 0;
        const char* who = bb[bbOwner].name.c_str();
        if (bbDunkShot) OwPopup(mine ? "SLAM DUNK!  +2" : ours ? TextFormat("%s throws it down  +2", who) : bb3 ? TextFormat("%s dunks  +2", who) : TextFormat("%s dunks on you  +2", who));
        else if (mine) OwPopup(!bbTouched ? TextFormat("SWISH!  +%d", bbPts) : TextFormat("Bucket!  +%d", bbPts));
        else OwPopup(TextFormat("%s scores  +%d", who, bbPts));
        if (ours && !mine && bbAssist == 0) BbFeedback("Assist!", BB_GOOD);
        else if (mine && bbStreak == 3) BbFeedback("You're heating up!", {255, 150, 40, 255});
        sfx::Play(sfx::GOAL, 0.45f, 1.3f);
        Burst(Vector3Add(hoopRim, {0, -0.3f, 0}), 26, mine && bbStreak >= 3 ? Color{255, 120, 30, 255} : Color{255, 255, 255, 255}, 2.5f, 1.5f, 0.04f, 0.6f, 6, true);
        bbVel.x *= 0.25f; bbVel.z *= 0.25f; bbVel.y *= 0.5f;   // the net catches it
        if (bbFlexT > 0.3f) bbFlexT = 0.6f;                    // and swings
        bbWait = 1.5f; bbCheckTo = 1 - team;                   // the other team gets the ball
    }
    bool onCourt = fabsf(bbBall.x - hoopRim.x) < 8 && bbBall.z > hoopRim.z - 14 && bbBall.z < hoopRim.z + 2;
    if (onCourt && bbBall.y - BB_R < top && bbVel.y < 0 && prev.y - BB_R >= top - 0.3f) {   // the floor
        bbBall.y = top + BB_R;
        if (bbVel.y < -1.2f) sfx::Play(sfx::STEP, 0.4f, 1.45f);
        bbVel.y = -bbVel.y * 0.72f;
        bbVel.x *= 0.93f; bbVel.z *= 0.93f;
        if (fabsf(bbVel.y) < 0.5f) bbVel.y = 0;
        if (auth && bbState == BB_SHOT && !bbScored) { bbState = BB_LOOSE; if (bbOwner == 0) bbStreak = 0; }
    }
    if (onCourt && bbBall.y < top + BB_R + 0.02f) { float k = expf(-1.6f * DT); bbVel.x *= k; bbVel.z *= k; }   // rolling to a stop
    if (auth && bbState != BB_DEAD && bbWait <= 0 && (bbBall.y < top - 2 || (!onCourt && bbBall.y < top + 0.5f)))
        BbTurnover("Out of bounds", 1 - bb[bbOwner].team);
}
static bool BbLive() { return bbState == BB_LOOSE || (bbState == BB_SHOT && bbTouched && !bbScored && bbBall.y < hoopRim.y - 0.5f); }
static void BbPickups() {   // a loose ball, or a rebound off the rim, goes to whoever gets to it first
    if (!BbLive()) return;
    int best = -1;
    float bd = 0.8f;
    for (int s = 0; s < BbN(); s++) {
        if (bb[s].a.dunkT >= 0) continue;
        Vector3 f = Feet(s);
        float d = Vector2Distance({bbBall.x, bbBall.z}, {f.x, f.z});
        if (d < bd && bbBall.y < f.y + 2.4f) { bd = d; best = s; }
    }
    if (best < 0) return;
    bool offensive = bb[best].team == bb[bbOwner].team, ours = bb[best].team == 0;
    bbState = BB_HELD; bbHolder = best; bbAssist = -1;
    const char* who = bb[best].name.c_str();
    if (offensive) {
        if (bbTouched) bbShotClock = fmaxf(bbShotClock, 14);
        BbFeedback(best == 0 ? "Offensive rebound" : ours ? TextFormat("%s with the board", who) : TextFormat("%s gets it back", who), ours ? BB_GOOD : BB_BAD);
    } else {
        bbShotClock = 24; bbNeedClear = true;
        BbFeedback(best == 0 ? "Rebound! Take it back" : TextFormat("%s rebound", who), ours ? BB_GOOD : BB_BAD);
    }
    bbOwner = best;
    sfx::Play(sfx::STEP, 0.5f, 1.3f);
}
static int BbPassTarget() {   // the teammate you are facing (or the nearest)
    int best = -1;
    float bs = -1e9f;
    Vector3 me = Feet(0), fwd = {sinf(pl.facing), 0, cosf(pl.facing)};
    for (int t = 1; t < BbN(); t++) {
        if (bb[t].team != bb[0].team) continue;
        Vector3 f = Feet(t), d = {f.x - me.x, 0, f.z - me.z};
        float l = Vector3Length(d), sc = (l > 0.01f ? Vector3DotProduct(Vector3Scale(d, 1 / l), fwd) : 0) - l * 0.04f;
        if (sc > bs) { bs = sc; best = t; }
    }
    return best;
}
static void StepMe() {   // your controls: dribble, shoot, dunk, pass; without the ball, call for it or swipe at it
    HoopSide& h = bb[0].a;
    bool pressed = bbHeld && !bbPrevHeld, released = !bbHeld && bbPrevHeld;
    bbPrevHeld = bbHeld;
    Vector3 toRim = {hoopRim.x - pl.pos.x, 0, hoopRim.z - pl.pos.z};
    float rimD = Vector3Length(toRim);
    Vector3 dir = rimD > 0.01f ? Vector3Scale(toRim, 1 / rimD) : Vector3{0, 0, 1};
    if (bbHolder == 0 && bbState == BB_HELD && h.dunkT < 0) {
        float speed = Vector2Length({pl.vel.x, pl.vel.z}), toward = Vector2DotProduct({pl.vel.x, pl.vel.z}, {dir.x, dir.z});
        float u0 = fmodf(h.dribble, 1);
        h.dribble += DT * (1.9f + 1.4f * fminf(speed / WALK, 1));
        if (h.action != ACT_SHOOT && u0 < 0.5f && fmodf(h.dribble, 1) >= 0.5f) sfx::Play(sfx::STEP, 0.3f, Rand(1.5f, 1.6f));
        if (h.action != ACT_SHOOT && bbPassReq) {
            int t = BbPassTarget();
            if (t < 0) BbFeedback("No teammates: press T for 3 on 3", {255, 225, 80, 255});
            else BbPass(0, t, BbCanOop(t));
        } else if (h.action != ACT_SHOOT && pressed) {
            if (bbNeedClear) BbFeedback("Take it back past the arc first", {255, 225, 80, 255});
            else if (rimD < 3.6f && toward > 2.5f && pl.pos.z < hoopRim.z - 0.2f) BbStartDunk(0);   // driving at the rim: take off
            else if (pl.grounded) {   // rise up for a jumper
                h.action = ACT_SHOOT; h.meter = 0; pl.vel.y = 6.0f;
                BbAlert(0);
                sfx::Play(sfx::JUMP, 0.4f, 1.1f);
            }
        }
        if (h.action == ACT_SHOOT) {
            h.meter += DT / 0.55f;
            pl.facing = atan2f(dir.x, dir.z);
            pl.vel.x *= 0.9f; pl.vel.z *= 0.9f;
            if (pl.vel.y > -20) pl.vel.y += (G - 17) * DT;   // a floaty jump shot
            if (released || h.meter >= 1.3f) BbRelease();
        }
        if (bbHolder == 0) bbBall = Vector3Add(pl.pos, {dir.x * 0.3f, -0.2f, dir.z * 0.3f});
    }
    bbPassReq = false;
    if (bbCallReq) {   // a teammate has it: ask for it
        bbCallReq = false;
        if (bbHolder > 0 && bb[bbHolder].team == 0) { bbCallT = 1.5f; BbFeedback("Ball!", BB_GOOD); }
    }
    bbCallT -= DT;
    if (bbStealReq) {
        bbStealReq = false;
        if (bbHolder >= 0 && bb[bbHolder].team != 0 && bbStealCool <= 0) {
            h.swipe = 0.35f; bbStealCool = 0.7f;
            sfx::Play(sfx::JUMP, 0.3f, 1.8f);
            if (BbOnline()) bbStealSend = true; else BbTrySteal(0, 0.3f);
        }
    }
}
static void CpuWithBall(int i, Vector3& target, float& maxSp, bool& moving) {   // dribble to a spot or at the rim; pass, shoot or dunk
    Baller& b = bb[i];
    HoopSide& h = b.a;
    float top = CourtTop();
    Vector3 rim = {hoopRim.x, top, hoopRim.z}, toRim = {rim.x - b.pos.x, 0, rim.z - b.pos.z};
    float rd = Vector3Length(toRim);
    h.dribble += DT * 2.6f;
    if (h.action == ACT_SHOOT) {
        h.meter += DT / 0.55f;
        b.facing = atan2f(toRim.x, toRim.z);
        moving = false;
        if (h.meter >= 0.9f) CpuRelease(i);
        return;
    }
    b.planT -= DT; b.thinkT -= DT;
    if (bbNeedClear) {
        Vector3 out = Vector3Normalize({b.pos.x - rim.x + 0.01f, 0, b.pos.z - rim.z - 0.01f});
        if (out.z > -0.2f) out = Vector3Normalize({out.x, 0, -0.6f});
        b.goal = Vector3Add(rim, Vector3Scale(out, 7.6f));
        b.drive = false;
    } else if (b.planT <= 0 && b.planT > -0.05f) {
        static const Vector2 SPOTS[] = {{0, -8}, {-5.2f, -5.6f}, {5.2f, -5.6f}, {-2.4f, -4.4f}, {2.4f, -4.4f}, {-6.9f, 0.3f}, {6.9f, 0.3f}, {-3.5f, -2.0f}, {3.5f, -2.0f}};
        b.drive = Rand(0, 1) < 0.38f;
        Vector2 sp = b.drive ? Vector2{Rand(-0.6f, 0.6f), -1.0f} : SPOTS[GetRandomValue(0, 8)];
        b.goal = {rim.x + sp.x, top, rim.z + sp.y};
        b.planT = Rand(1.2f, 2.6f);
    }
    target = b.goal; maxSp = 5.3f;
    if (b.thinkT <= 0 && BbN() > 2) {   // look for a pass
        b.thinkT = 0.4f;
        int best = -1;
        float bs = 0;
        bool oop = false;
        for (int t = 0; t < BbN(); t++) {
            if (t == i || bb[t].team != b.team || bb[t].a.dunkT >= 0) continue;
            float open = 1 - BbContest(t), sc = open;
            bool canOop = t != 0 && bb[t].drive && BbCanOop(t) && open > 0.4f;
            if (canOop) sc += 0.6f;
            if (t == 0 && bbCallT > 0) sc += 2;
            if (sc > bs) { bs = sc; best = t; oop = canOop || (t == 0 && bbCallT > 0 && BbCanOop(0)); }
        }
        bool pressured = BbContest(i) > 0.55f;
        if (best >= 0 && ((best == 0 && bbCallT > 0) || (oop && Rand(0, 1) < 0.6f) || (pressured && bs > 0.5f && Rand(0, 1) < 0.5f) || (bs > 0.7f && Rand(0, 1) < 0.15f))) {
            if (best == 0) bbCallT = 0;
            BbPass(i, best, oop);
            return;
        }
    }
    float atGoal = Vector2Distance({b.pos.x, b.pos.z}, {b.goal.x, b.goal.z});
    bool shoot = false;
    if (!bbNeedClear) {
        if (b.drive && rd < 3.2f) { if (BbContest(i) < 0.75f || Rand(0, 1) < 0.5f) { BbStartDunk(i); return; } else shoot = true; }
        else if (!b.drive && atGoal < 0.6f && bbShotClock < 22.5f && (BbContest(i) < 0.45f || b.planT < 0.3f)) shoot = true;   // a moment into the possession
        else if (b.planT < -1.0f || bbShotClock < 2.5f) shoot = true;
    }
    if (shoot && b.jumpY <= 0) { h.action = ACT_SHOOT; h.meter = 0; b.jumpV = 6; BbAlert(i); }
    if (b.planT < -1.5f) b.planT = 0;
}
static void StepCpu(int i) {   // a computer player: with the ball, off it on offence, on defence, after a rebound
    Baller& b = bb[i];
    HoopSide& h = b.a;
    float top = CourtTop();
    Vector3 rim = {hoopRim.x, top, hoopRim.z}, target = b.pos;
    float maxSp = 5.0f;
    bool moving = h.dunkT < 0;
    int ht = TeamOf(bbHolder);
    if (h.dunkT >= 0) {}
    else if (bbHolder == i && bbState == BB_HELD) CpuWithBall(i, target, maxSp, moving);
    else if (BbLive()) {   // the closest on each team chases the ball; the others crash the boards or get back
        int nearest = -1;
        float nd = 1e9f;
        for (int t = 0; t < BbN(); t++) {
            if (bb[t].team != b.team) continue;
            float d = Vector2Distance({Feet(t).x, Feet(t).z}, {bbBall.x, bbBall.z});
            if (d < nd) { nd = d; nearest = t; }
        }
        if (nearest == i) { target = {bbBall.x, top, bbBall.z}; maxSp = 5.4f; }
        else target = Vector3Add(rim, Vector3Scale(Vector3Subtract(b.pos, rim), 0.7f));
    } else if ((bbState == BB_HELD && ht == b.team) || (bbState == BB_PASS && bb[bbOwner].team == b.team)) {   // off the ball: space the floor, cut
        b.planT -= DT;
        if (b.planT <= 0) {
            static const Vector2 SPOTS[] = {{0, -7.8f}, {-5.4f, -5.6f}, {5.4f, -5.6f}, {-6.9f, 0.3f}, {6.9f, 0.3f}, {-4.0f, -2.6f}, {4.0f, -2.6f}};
            if (Rand(0, 1) < 0.3f && !bbNeedClear) { b.drive = true; b.goal = {rim.x + Rand(-1.0f, 1.0f), top, rim.z - Rand(1.0f, 1.6f)}; b.planT = 1.6f; }
            else {
                float bestScore = -1;
                for (auto& sp : SPOTS) {   // the spot furthest from the ball and the others
                    Vector3 c = {rim.x + sp.x, top, rim.z + sp.y};
                    float near = 1e9f;
                    for (int t = 0; t < BbN(); t++)
                        if (t != i && bb[t].team == b.team) near = fminf(near, Vector2Distance({Feet(t).x, Feet(t).z}, {c.x, c.z}));
                    near += Rand(0, 1.5f);
                    if (near > bestScore) { bestScore = near; b.goal = c; }
                }
                b.drive = false; b.planT = Rand(1.5f, 3.0f);
            }
        }
        target = b.goal; maxSp = b.drive ? 5.6f : 4.5f;
    } else if (bbState == BB_HELD || bbState == BB_PASS) {   // defence: on the ball, in front; off it, a step toward the rim
        int man = b.guard;
        Vector3 m = Feet(man);
        m.y = top;
        Vector3 toRim = Vector3Normalize({rim.x - m.x, 0, rim.z - m.z});
        float rd = Vector2Distance({m.x, m.z}, {rim.x, rim.z});
        if (bbHolder == man) {
            target = Vector3Add(rim, Vector3Scale(toRim, -fmaxf(rd - 1.3f, 0.8f)));
            float dm = Vector2Distance({m.x, m.z}, {b.pos.x, b.pos.z});
            if (dm < 1.1f && bb[man].a.action != ACT_SHOOT) {   // reach for it now and then
                b.swipeT -= DT;
                if (b.swipeT <= 0) { b.swipeT = Rand(0.7f, 1.5f); h.swipe = 0.35f; BbTrySteal(i, 0.18f); }
            }
        } else target = Vector3Add(m, Vector3Scale(toRim, fminf(2.0f, rd * 0.35f)));
    }
    if (b.react >= 0) {   // goes up to contest
        b.react -= DT;
        int sh = b.reactTo >= 0 && b.reactTo < BbN() ? b.reactTo : 0;
        Vector3 at = bb[sh].a.dunkT >= 0 ? rim : Feet(sh);
        if (b.react < 0 && Vector2Distance({at.x, at.z}, {b.pos.x, b.pos.z}) < 2.8f && b.jumpY <= 0 && h.dunkT < 0) b.jumpV = 5.0f;
    }
    if (h.dunkT >= 0) return;
    if (moving) {
        Vector3 want = Vector3Scale(Vector3Subtract(target, b.pos), 4);
        want.y = 0;
        if (Vector3Length(want) > maxSp) want = Vector3Scale(Vector3Normalize(want), maxSp);
        Vector3 dv = Vector3Subtract(want, b.vel);
        float acc = 22 * DT;
        if (Vector3Length(dv) > acc) dv = Vector3Scale(Vector3Normalize(dv), acc);
        if (b.jumpY <= 0) b.vel = Vector3Add(b.vel, dv);
    } else b.vel = Vector3Scale(b.vel, 0.9f);
    b.pos = Vector3Add(b.pos, Vector3Scale(b.vel, DT));
    b.pos.x = Clamp(b.pos.x, hoopRim.x - 7.6f, hoopRim.x + 7.6f);
    b.pos.z = Clamp(b.pos.z, hoopRim.z - 13.6f, hoopRim.z + 1.6f);
    b.pos.y = top;
    if (b.jumpV != 0 || b.jumpY > 0) {
        b.jumpY += b.jumpV * DT; b.jumpV -= (h.action == ACT_SHOOT ? 17 : 20) * DT;
        if (b.jumpY <= 0) { b.jumpY = 0; b.jumpV = 0; }
    }
    float sp = Vector2Length({b.vel.x, b.vel.z});
    Vector3 look;
    if (h.action == ACT_SHOOT) look = rim;
    else if (bbHolder == i) look = sp > 0.5f ? Vector3Add(b.pos, b.vel) : rim;
    else if (bbState == BB_HELD && ht >= 0 && ht != b.team) look = Feet(b.guard);
    else look = sp > 0.8f ? Vector3Add(b.pos, b.vel) : bbBall;
    b.facing = atan2f(look.x - b.pos.x, look.z - b.pos.z);
    b.walk += fminf(sp, 13.0f) * DT * 1.75f;
}
static void StepBasketball() {
    bbFeedbackT -= DT; bbMeterShow -= DT; bbStealCool -= DT; bbFlexT += DT;
    for (auto& b : bb) { b.a.follow -= DT; b.a.swipe = fmaxf(0, b.a.swipe - DT); }
    if (bbWaitingHost) return;
    bbGameClock -= DT;
    if (bbWait > 0) { bbWait -= DT; if (bbWait <= 0 && BbAuthority()) { BbCheckBall(bbCheckTo); return; } }
    StepMe();
    for (int i = 1; i < BbN(); i++) if (bb[i].kind == BK_CPU) StepCpu(i);
    for (int i = 0; i < BbN(); i++) if (bb[i].kind != BK_REMOTE) StepDunk(i);
    if (BbOnline() && bbHolder == 1) bb[1].a.dribble += DT * 2.6f;
    if (bbState == BB_PASS) StepPass();
    else if (bbState != BB_HELD) BbBallPhysics(BbAuthority());
    if (BbAuthority()) {
        BbPickups();
        if (bbState == BB_HELD && bbNeedClear && bbHolder >= 0 && BbRimDist(bbHolder) > 6.9f) {
            bbNeedClear = false;
            if (bb[bbHolder].team == 0) BbFeedback("Cleared", BB_GOOD);
        }
        bool running = bbState == BB_HELD || bbState == BB_PASS || ((bbState == BB_SHOT || bbState == BB_LOOSE) && !bbTouched);
        if (running && bbWait <= 0) {
            bbShotClock -= DT;
            if (bbShotClock <= 0) BbTurnover("Shot clock violation", 1 - bb[bbHolder >= 0 ? bbHolder : bbOwner].team);
        }
    }
    for (int i = 0; i < BbN(); i++)   // bodies bump
        for (int j = i + 1; j < BbN(); j++) {
            if (bb[i].a.dunkT >= 0 || bb[j].a.dunkT >= 0) continue;
            Vector3 a = Feet(i), c = Feet(j), sep = {a.x - c.x, 0, a.z - c.z};
            float sd = Vector3Length(sep);
            if (sd >= 0.75f || sd < 0.001f) continue;
            Vector3 n = Vector3Scale(sep, 1 / sd);
            bool im = bb[i].kind != BK_REMOTE, jm = bb[j].kind != BK_REMOTE;
            float push = (0.75f - sd) * (im && jm ? 0.5f : 1.0f);
            if (im) { if (i == 0) pl.pos = Vector3Add(pl.pos, Vector3Scale(n, push)); else bb[i].pos = Vector3Add(bb[i].pos, Vector3Scale(n, push)); }
            if (jm) { if (j == 0) pl.pos = Vector3Subtract(pl.pos, Vector3Scale(n, push)); else bb[j].pos = Vector3Subtract(bb[j].pos, Vector3Scale(n, push)); }
        }
    if (bb[0].a.dunkT < 0) {   // keep to the court
        pl.pos.x = Clamp(pl.pos.x, hoopRim.x - 7.6f, hoopRim.x + 7.6f);
        pl.pos.z = Clamp(pl.pos.z, hoopRim.z - 13.6f, hoopRim.z + 1.6f);
    }
    bool dunking = false;
    for (auto& b : bb) dunking = dunking || b.a.dunkT >= 0;
    if (bbGameClock <= 0 && bbState != BB_SHOT && bbState != BB_PASS && !dunking) FinishMini();   // the final buzzer
}

// The rules of each minigame, run after the player moves.
static void StepMinigame() {
    if (!IsMini(pl.level) || pl.finished || pl.dead > 0) return;
    float t = pl.time;
    if (pl.level == LAVA_RISE) {   // the lava speeds up as it climbs
        lavaRiseY += (0.6f + t * 0.02f) * DT;
        miniScore = fmaxf(miniScore, pl.pos.y - miniStartY);
        if (pl.pos.y - pl.half.y < lavaRiseY) Die();
    } else if (pl.level == SWEEPER) {   // the bar speeds up; a second one joins after 20 seconds
        spinners[sweepSpin[0]].omega = 1.3f + t * 0.035f;
        if (t > 20) { spinners[sweepSpin[1]].c.y = 4.4f; spinners[sweepSpin[1]].omega = -(1.0f + (t - 20) * 0.03f); }
    } else if (pl.level == BASKETBALL) {
        StepBasketball();
    } else if (pl.level == BOUNCE_CLIMB) {
        miniScore = fmaxf(miniScore, pl.pos.y - miniStartY);
    } else if (pl.level == METEOR) {   // meteors fall faster and more often; the blast throws you, a direct hit ends it
        float top = plats[levels[METEOR].startPlat].pos.y + 0.5f;
        if ((meteorTimer -= DT) <= 0) {
            meteorTimer = fmaxf(0.35f, 1.6f - t * 0.03f);
            Vector3 at = GetRandomValue(0, 1) ? Vector3{pl.pos.x + Rand(-3, 3), 0, pl.pos.z + Rand(-3, 3)} : Vector3{METEOR_X + Rand(-10, 10), 0, MINI_Z2 + Rand(-10, 10)};
            at.x = Clamp(at.x, METEOR_X - 10.5f, METEOR_X + 10.5f); at.z = Clamp(at.z, MINI_Z2 - 10.5f, MINI_Z2 + 10.5f);
            meteors.push_back({{at.x, top, at.z}, top + 70, 28});
        }
        for (size_t i = 0; i < meteors.size();) {
            Meteor& m = meteors[i];
            m.speed += 15 * DT;
            m.y -= m.speed * DT;
            if (m.y > top + 0.5f) { i++; continue; }
            Burst(m.target, 40, {255, 140, 40, 255}, 7, 8, 0.1f, 0.8f, 16, true);
            sfx::Play(sfx::SPLASH, 0.6f, Rand(1.1f, 1.4f));
            Vector3 d = {pl.pos.x - m.target.x, 0, pl.pos.z - m.target.z};
            float dist = Vector3Length(d);
            if (dist < 2.0f && pl.pos.y - pl.half.y < top + 3) Die();
            else if (dist < 5.0f && pl.pos.y - pl.half.y < top + 3) Fling(Vector3Scale(d, 1.0f / fmaxf(dist, 0.01f)), {0, 0, 0}, 0);
            meteors.erase(meteors.begin() + i);
        }
    } else if (pl.level == COIN_RUSH) {   // grab coins for a minute
        for (auto& c : coins)
            if (Vector3Distance(c, pl.pos) < 1.4f) {
                miniScore += 1;
                Burst(c, 14, {255, 215, 70, 255}, 3, 4, 0.05f, 0.5f, 8, true);
                sfx::Play(sfx::CHECKPOINT, 0.4f, 1.8f);
                c = coinSpots[GetRandomValue(0, (int)coinSpots.size() - 1)];
            }
        if (t >= 60) FinishMini();
    } else if (pl.level == COLOR_FLOOR) {   // stand on the called colour when the others drop
        if ((colorTimer -= DT) <= 0) {
            if (colorPhase == 0) {
                for (size_t k = 0; k < colorTiles.size(); k++) if (tileColor[k] != colorTarget) plats[colorTiles[k]].pos.y = -200;
                colorPhase = 1; colorTimer = 2.2f;
                sfx::Play(sfx::LAND, 0.6f, 0.7f);
            } else {
                colorRound++; miniScore = colorRound;
                OwPopup(TextFormat("Round %d", colorRound + 1));
                ColorFloorRound();
            }
        }
    } else if (pl.level == SKY_DIVE) {
        pl.vel.y = fmaxf(pl.vel.y, owDive ? -70.0f : -40.0f);   // air resistance caps the fall
        static float lastY = 0;
        for (size_t i = 0; i < skyRings.size(); i++)
            if (!skyRingHit[i] && lastY > skyRings[i].y && pl.pos.y <= skyRings[i].y &&
                Vector2Distance({pl.pos.x, pl.pos.z}, {skyRings[i].x, skyRings[i].z}) < 4.5f) {
                skyRingHit[i] = true; skyRingsHit++;
                OwPopup(TextFormat("Ring!  %d", skyRingsHit));
                sfx::Play(sfx::CHECKPOINT, 0.6f, 1.2f + skyRingsHit * 0.05f);
                Burst(skyRings[i], 30, {120, 220, 255, 255}, 6, 3, 0.06f, 0.7f, 0, true);
            }
        lastY = pl.pos.y;
        miniScore = skyRingsHit * 100.0f;
        if (pl.grounded && pl.groundSrc == 0 && pl.groundIdx == skyPad) {   // landed: closer to the middle scores more
            float d = Vector2Distance({pl.pos.x, pl.pos.z}, {plats[skyPad].pos.x, plats[skyPad].pos.z});
            miniScore += fmaxf(0.0f, 400 - d * 50);
            OwPopup(d < 1.5f ? "Bullseye!" : "Landed");
            FinishMini();
        }
    }
}

// Creative: walking with a small jump, or flying (F or a double tap of Space), against the blocks.
static bool voxFly = false, voxUp = false, voxDown = false, voxAim = false;
static int voxSel = 0, voxHit[3], voxBefore[3];
static void StepCreative(Vector3 wish, bool jumpHeld) {
    Vector3 v = pl.vel;
    float speed = voxFly ? 11.0f : 5.0f, acc = (pl.grounded || voxFly) ? 60.0f : 25.0f;
    auto Approach = [](float& a, float target, float step) { a += Clamp(target - a, -step, step); };
    Approach(v.x, wish.x * speed, acc * DT);
    Approach(v.z, wish.z * speed, acc * DT);
    if (voxFly) Approach(v.y, (voxUp ? 8.0f : 0.0f) - (voxDown ? 8.0f : 0.0f), 40 * DT);
    else {
        v.y -= 32 * DT;
        if (pl.grounded && (pl.jumpBuf > 0 || jumpHeld)) { v.y = 9.4f; pl.jumpBuf = 0; }   // about a block and a quarter
    }
    Vector3 h = Vector3Subtract(pl.half, {0.002f, 0.002f, 0.002f});
    pl.grounded = false;
    for (int axis : {1, 0, 2}) {   // move one axis at a time, stopping at blocks
        float d = axis == 0 ? v.x * DT : axis == 1 ? v.y * DT : v.z * DT;
        Comp(pl.pos, axis) += d;
        if (vox::BoxHits(pl.pos, h)) {
            Comp(pl.pos, axis) -= d;
            if (axis == 1 && d < 0) { pl.grounded = true; if (voxFly && !voxDown) voxFly = false; }   // landing ends flight
            Comp(v, axis) = 0;
        }
    }
    pl.vel = v;
    pl.groundVel = {0, 0, 0};
    pl.jumpBuf -= DT;
    if (pl.pos.y < KILL_Y) { pl.pos = pl.spawn; pl.vel = {0, 0, 0}; }   // fell off the island: back on top
}

static void StepPlayer(Vector3 wish, bool jumpHeld) {
    if (pl.level == CREATIVE) { StepCreative(wish, jumpHeld); return; }
    if (pl.level == TARGET_THROW) { StepThrow(); return; }
    if (pl.level == OPEN_WORLD) { StepOpenWorld(wish, jumpHeld); return; }
    if (pl.level == SKI) { StepSki(jumpHeld); return; }
    if (pl.level == GOLF) { StepGolf(); return; }
    bool control = pl.tumble <= 0;
    Vector3 ref = pl.grounded ? pl.groundVel : Vector3{0, 0, 0};
    float rx = pl.vel.x - ref.x, rz = pl.vel.z - ref.z;
    bool input = wish.x != 0 || wish.z != 0;

    float accel = 0, tx = 0, tz = 0;
    if (control && pl.level == SKY_DIVE && !pl.grounded) { accel = 28; tx = wish.x * 16; tz = wish.z * 16; }   // gliding in a dive
    else if (control && (pl.grounded || input)) { accel = ACCEL; tx = wish.x * WALK; tz = wish.z * WALK; }
    else if (control) accel = 20.0f;
    else if (pl.grounded) accel = 30.0f;
    float dx = tx - rx, dz = tz - rz, l = sqrtf(dx * dx + dz * dz), m = accel * DT;
    if (l <= m) { rx = tx; rz = tz; } else if (l > 0) { rx += dx / l * m; rz += dz / l * m; }
    pl.vel.x = ref.x + rx;
    pl.vel.z = ref.z + rz;
    pl.vel.y -= G * DT;

    if (control && (pl.jumpBuf > 0 || jumpHeld) && pl.coyote > 0) {
        pl.vel.y = JUMP + fmaxf(ref.y, 0.0f);
        pl.jumpBuf = 0;
        pl.coyote = 0;
        Burst(Vector3Subtract(pl.pos, {0, pl.half.y, 0}), 6, {200, 196, 190, 255}, 2.5f, 1.5f, 0.05f, 0.35f, 0);
        sfx::Play(sfx::JUMP, 0.55f, Rand(0.94f, 1.06f));
    }

    std::vector<Hit> hits;
    Vector3 d = Vector3Scale(pl.vel, DT);
    bool wasGrounded = pl.grounded;
    float fallSpeed = -pl.vel.y;
    pl.grounded = false;
    MoveAxis(pl.pos, pl.half, 1, d.y, -1, -1, hits);
    MoveAxis(pl.pos, pl.half, 0, d.x, -1, -1, hits);
    MoveAxis(pl.pos, pl.half, 2, d.z, -1, -1, hits);

    for (auto& h : hits) {
        const Solid& s = solids[h.s];
        if (s.kind == KILL) { Die(); return; }
        if (h.axis == 1 && h.sign > 0) {
            if (s.kind == BOUNCE) {
                float impact = s.vel.y - pl.vel.y;
                pl.vel.y = s.vel.y + fmaxf(impact * 0.8f, BOUNCE_LAUNCH);
                Burst(Vector3Subtract(pl.pos, {0, pl.half.y, 0}), 16, {255, 120, 220, 255}, 5, 6, 0.045f, 0.6f, 20, true);
                sfx::Play(sfx::BOUNCE, 0.8f, Rand(0.95f, 1.05f));
                continue;
            }
            pl.grounded = true;
            pl.groundVel = Vector3Add(s.vel, s.belt);
            pl.groundSrc = s.src;
            pl.groundIdx = s.idx;
            pl.vel.y = s.vel.y;
            TriggerFall(s, true);
        } else if (h.axis == 1) {
            if (pl.vel.y > s.vel.y) pl.vel.y = s.vel.y;
        } else {
            float& pv = Comp(pl.vel, h.axis);
            if (s.src == 1) {
                float& cv = Comp(crates[s.idx].vel, h.axis);
                if ((pv - cv) * (-h.sign) > 0) {
                    float v = (PLAYER_MASS * pv + CRATE_MASS * cv) / (PLAYER_MASS + CRATE_MASS);
                    pv = v;
                    cv = v;
                }
            } else {
                float sv = CompC(s.vel, h.axis);
                if ((pv - sv) * (-h.sign) > 0) pv = sv;
            }
        }
    }
    if (pl.grounded && !wasGrounded) {
        if (fallSpeed > 20) {
            Burst(Vector3Subtract(pl.pos, {0, pl.half.y, 0}), 10, {200, 196, 190, 255}, 3.5f, 1.5f, 0.06f, 0.45f, 0);
            sfx::Play(sfx::LAND, Clamp((fallSpeed - 12) / 40, 0.35f, 1.0f), Rand(0.9f, 1.1f));
        } else if (fallSpeed > 6) sfx::Play(sfx::STEP, 0.7f, Rand(0.75f, 0.9f));
    }

    if (pl.grounded) pl.coyote = 0.08f; else pl.coyote -= DT;
    pl.jumpBuf -= DT;

    if (pl.grounded && pl.groundSrc == 0) {
        Platform& g = plats[pl.groundIdx];
        if (g.kind == CHECKPOINT && g.level == pl.level && g.cp > pl.checkpoint) {
            pl.checkpoint = g.cp;
            pl.spawn = SpawnOn(g);
            Toast("Checkpoint!");
            for (size_t i = 0; i < GhostBest().size(); i++)   // split: ahead of or behind the best run here
                if (GhostBest()[i].checkpoint >= g.cp) {
                    float diff = pl.time - i * GHOST_DT;
                    snprintf(splitText, sizeof splitText, "%c%.2f", diff < 0 ? '-' : '+', fabsf(diff));
                    splitAhead = diff < 0;
                    splitTimer = 2.2f;
                    break;
                }
            sfx::Play(sfx::CHECKPOINT, 0.7f);
            Burst(SpawnOn(g), 40, {90, 255, 140, 255}, 5, 10, 0.045f, 1.0f, 18, true);
        }
        if (g.kind == GOAL && g.level == pl.level && pl.level >= 0 && !pl.finished) {
            pl.finished = true;
            sfx::Play(sfx::GOAL, 0.8f);
            Color cs[] = {{255, 210, 60, 255}, {255, 90, 120, 255}, {90, 200, 255, 255}, {140, 255, 120, 255}};
            for (auto c : cs) Burst(Vector3Add(pl.pos, {0, 1, 0}), 30, c, 7, 14, 0.05f, 1.8f, 16, true);
        }
    }

    CollideSpinners();
    StepMinigame();
    CollidePendulums();
    if (pl.pos.y < KILL_Y) Die();
}

static void UpdateEffects(float dt) {
    for (auto& o : orbs) if (o.respawn > 0) o.respawn -= dt;
    owPopupTimer -= dt;
    // embers drifting up from the lava around the player
    static float emberAcc = 0;
    emberAcc += dt * (cfg.quality == 0 ? 12 : cfg.quality == 1 ? 25 : 45);
    while (emberAcc >= 1 && particles.size() < 600) {
        emberAcc -= 1;
        float a = Rand(0, 2 * PI), r = sqrtf(Rand(0, 1)) * 34;
        Vector3 at = {pl.pos.x + cosf(a) * r, Rand(-11.5f, -6.0f), pl.pos.z + sinf(a) * r + 8};
        float life = Rand(4, 8);
        Color c = GetRandomValue(0, 3) ? Color{255, 110, 30, 255} : Color{255, 170, 60, 255};
        particles.push_back({at, {Rand(-0.6f, 0.6f), Rand(1, 3), Rand(-0.6f, 0.6f)}, life, life, Rand(0.05f, 0.11f), -5.5f, c, true});
    }
    emberAcc = fminf(emberAcc, 1);
    // golden sparkles rising from the finish platform
    static float sparkAcc = 0;
    sparkAcc += dt * 14;
    while (sparkAcc >= 1) {
        sparkAcc -= 1;
        for (auto& p : plats) {
            if (p.kind != GOAL || Vector3Distance(p.pos, pl.pos) > 90 || particles.size() >= 650) continue;
            Vector3 at = {p.pos.x + Rand(-p.size.x, p.size.x) * 0.45f, p.pos.y + p.size.y * 0.5f + 0.1f, p.pos.z + Rand(-p.size.z, p.size.z) * 0.45f};
            particles.push_back({at, {Rand(-0.3f, 0.3f), Rand(1.5f, 3.0f), Rand(-0.3f, 0.3f)}, 2.5f, 2.5f, Rand(0.03f, 0.06f), -1.0f, {255, 205, 90, 255}, true});
        }
    }
    for (auto& p : particles) {
        p.vel.y -= p.gravity * dt;
        p.vel = Vector3Scale(p.vel, 1.0f - 1.5f * dt);
        p.pos = Vector3Add(p.pos, Vector3Scale(p.vel, dt));
        p.life -= dt;
    }
    for (size_t i = 0; i < particles.size();) {
        if (particles[i].life <= 0) { particles[i] = particles.back(); particles.pop_back(); } else i++;
    }
    for (auto& q : pieces) {
        q.life -= dt;
        q.vel.y -= G * 0.5f * dt;
        q.pos = Vector3Add(q.pos, Vector3Scale(q.vel, dt));
        q.ang += q.spin * dt;
        for (auto& s : solids) {
            float r = fminf(q.radii.x, q.radii.z);
            if (fabsf(q.pos.x - s.c.x) > s.h.x || fabsf(q.pos.z - s.c.z) > s.h.z) continue;
            float top = s.c.y + s.h.y;
            if (q.pos.y - r < top && q.pos.y > s.c.y && q.vel.y < 0) {
                q.pos.y = top + r;
                q.vel.y *= -0.3f;
                q.vel.x *= 0.7f;
                q.vel.z *= 0.7f;
                q.spin *= 0.6f;
            }
        }
    }
    for (size_t i = 0; i < pieces.size();) {
        if (pieces[i].life <= 0) { pieces[i] = pieces.back(); pieces.pop_back(); } else i++;
    }
}

// =====================================================================
//                              SHADERS
// =====================================================================

static const char* LIT_VS = R"(#version 330
in vec3 vertexPosition;
in vec3 vertexNormal;
in vec4 vertexColor;
uniform mat4 mvp;
uniform mat4 matModel;
uniform mat4 matNormal;
uniform float taper;
uniform int pattern;
uniform float time;
out vec4 vcol;
out vec3 fragPos;
out vec3 fragNormal;
out vec3 localPos;
out vec3 localNormal;
void main() {
    vec3 p = vertexPosition;
    vec3 n = vertexNormal;
    if (taper != 1.0) { p.xz *= mix(1.0, taper, p.y + 0.5); n = normalize(vec3(n.x, 1.0 - taper, n.z)); }
    if (pattern == 19) {   // grass blades sway in gusts of wind, more at the tip
        vec3 w = vec3(matModel * vec4(p, 1.0));
        float gust = sin(time * 1.3 + w.x * 0.35 + w.z * 0.25) * 0.5 + 0.5;
        float k = vertexColor.a * vertexColor.a;
        p.x += (sin(time * 2.7 + w.x * 1.7 + w.z * 1.3) * 0.025 + gust * 0.05) * k;
        p.z += sin(time * 2.1 + w.z * 1.9) * 0.02 * k;
    }
    fragPos = vec3(matModel * vec4(p, 1.0));
    fragNormal = normalize(vec3(matNormal * vec4(n, 0.0)));
    localPos = p;
    localNormal = n;
    vcol = vertexColor;
    gl_Position = mvp * vec4(p, 1.0);
})";

static const char* LIT_FS = R"(#version 330
in vec3 fragPos;
in vec3 fragNormal;
in vec3 localPos;
in vec3 localNormal;
in vec4 vcol;
uniform vec3 shirtCol, pantsCol, shoeCol, hairCol;
uniform int detail;
uniform vec4 golfHolesU[3];   // per hole: tee x, z and cup x, z
uniform vec4 colDiffuse;
uniform vec3 viewPos;
uniform vec3 lightDir;
uniform vec3 objSize;
uniform int pattern;
uniform int isBox;
uniform float time;
uniform mat4 lightVP;
uniform sampler2D shadowMap;
uniform int useShadow;
uniform float shadowTexel;
uniform mat4 matNormal;
out vec4 finalColor;
const float PI = 3.14159265;

float hash3(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float noise(vec3 x) {
    vec3 i = floor(x), f = fract(x);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(mix(hash3(i), hash3(i + vec3(1, 0, 0)), f.x), mix(hash3(i + vec3(0, 1, 0)), hash3(i + vec3(1, 1, 0)), f.x), f.y),
               mix(mix(hash3(i + vec3(0, 0, 1)), hash3(i + vec3(1, 0, 1)), f.x), mix(hash3(i + vec3(0, 1, 1)), hash3(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}
float fbm(vec3 p) {
    float a = 0.5, s = 0.0;
    for (int i = 0; i < 4; i++) { s += a * noise(p); p = p * 2.03 + vec3(1.7, 9.2, 3.1); a *= 0.5; }
    return s;
}

vec2 hash2(vec2 p) { p = vec2(dot(p, vec2(127.1, 311.7)), dot(p, vec2(269.5, 183.3))); return fract(sin(p) * 43758.5453); }
// Distance to the nearest cell border of a slowly shifting cellular pattern (cooled lava plates).
float cellEdge(vec2 x, float t) {
    vec2 n = floor(x), f = fract(x), mg = vec2(0.0), mr = vec2(0.0);
    float md = 8.0;
    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
        vec2 g = vec2(i, j), o = 0.5 + 0.45 * sin(t + 6.2831 * hash2(n + g)), r = g + o - f;
        float d = dot(r, r);
        if (d < md) { md = d; mr = r; mg = g; }
    }
    md = 8.0;
    for (int j = -2; j <= 2; j++) for (int i = -2; i <= 2; i++) {
        vec2 g = mg + vec2(i, j), o = 0.5 + 0.45 * sin(t + 6.2831 * hash2(n + g)), r = g + o - f;
        if (dot(mr - r, mr - r) > 1e-5) md = min(md, dot(0.5 * (mr + r), normalize(r - mr)));
    }
    return md;
}

// Sky: deep blue overhead, pale haze at the horizon, warm lava glow below it, a bright halo around the sun.
vec3 skyBase(vec3 d) {
    float y = max(d.y, 0.0);
    vec3 c = mix(vec3(0.66, 0.68, 0.72), vec3(0.09, 0.23, 0.58), pow(y, 0.5));
    c = mix(c, vec3(0.78, 0.46, 0.32), smoothstep(0.14, -0.04, d.y) * 0.55);
    c = mix(c, vec3(0.42, 0.15, 0.06), smoothstep(0.0, -0.35, d.y));
    float s = max(dot(d, -lightDir), 0.0);
    c += vec3(1.0, 0.68, 0.38) * pow(s, 8.0) * 0.5 + vec3(1.0, 0.86, 0.62) * pow(s, 80.0) * 1.1;
    return c * 1.1;
}
float cloudField(vec2 p) {
    vec2 w = vec2(fbm(vec3(p * 0.35, 1.3)), fbm(vec3(p * 0.35 + 7.1, 4.7)));
    return fbm(vec3(p + w * 1.6, time * 0.006)) * 0.75 + fbm(vec3(p * 3.1 + w, 2.0)) * 0.25;
}
vec3 sky(vec3 d) {
    float s = max(dot(d, -lightDir), 0.0);
    vec3 c = skyBase(d);
    if (d.y > 0.0) {   // a layer of clouds lit from the sun's side and from the lava below
        vec2 p = d.xz / (d.y + 0.06) * 0.9 + vec2(time * 0.006, time * 0.003);
        float n = cloudField(p);
        float cov = smoothstep(0.5, 0.78, n);
        vec2 toSun = normalize(-lightDir.xz + 1e-4) * 0.12;
        float lit = clamp(0.55 + (n - cloudField(p + toSun)) * 3.5, 0.0, 1.0);
        vec3 cc = mix(vec3(0.42, 0.45, 0.55), vec3(1.25, 1.12, 0.98), lit);
        cc += vec3(1.0, 0.75, 0.45) * pow(s, 5.0) * (1.0 - smoothstep(0.5, 0.95, n)) * 1.4;   // bright edges near the sun
        cc = mix(cc, cc * vec3(1.15, 0.8, 0.65), smoothstep(0.25, 0.0, d.y) * 0.5);
        c = mix(c, cc, cov * smoothstep(0.0, 0.2, d.y) * 0.95);
    }
    return c + vec3(1.0, 0.9, 0.75) * smoothstep(0.99955, 0.9998, s) * 80.0;
}

const vec2 DISK[12] = vec2[](vec2(-0.326, -0.406), vec2(-0.840, -0.074), vec2(-0.696, 0.457), vec2(-0.203, 0.621),
    vec2(0.962, -0.195), vec2(0.473, -0.480), vec2(0.519, 0.767), vec2(0.185, -0.893), vec2(0.507, 0.064),
    vec2(0.896, 0.412), vec2(-0.322, -0.933), vec2(-0.792, -0.598));

float shadowAt(vec3 gn, float ndl) {
    vec4 p = lightVP * vec4(fragPos + gn * 0.03, 1.0);
    vec3 q = p.xyz / p.w * 0.5 + 0.5;
    if (q.x < 0.0 || q.x > 1.0 || q.y < 0.0 || q.y > 1.0 || q.z > 1.0) return 1.0;
    float bias = 0.0002 + 0.0006 * (1.0 - ndl);
    float a = hash3(fragPos * 13.0) * 6.2831;
    mat2 rot = mat2(cos(a), -sin(a), sin(a), cos(a));
    float lit = 0.0;
    for (int i = 0; i < 12; i++) lit += (q.z - bias > texture(shadowMap, q.xy + rot * DISK[i] * (2.2 * shadowTexel)).r) ? 0.0 : 1.0;
    return lit / 12.0;
}

void main() {
    vec3 V = normalize(viewPos - fragPos);
    if (pattern == 3) { finalColor = vec4(sky(-V), 1.0); return; }
    vec3 gn = normalize(fragNormal);
    if (pattern == 22) {   // ghost: glows at its edges, with faint bands of light sliding up (drawn additively)
        float rim = pow(1.0 - abs(dot(gn, V)), 2.5);
        float scan = 0.8 + 0.2 * sin(fragPos.y * 50.0 - time * 4.0);
        finalColor = vec4(pow(colDiffuse.rgb, vec3(2.2)) * (0.04 + 1.5 * rim) * scan, 1.0);
        return;
    }
    if (pattern == 4) {
        float w = max(0.0, (dot(gn, -lightDir) + 0.6) / 1.6);
        vec3 c = mix(vec3(0.45, 0.52, 0.66), vec3(2.3, 2.1, 1.9), w);
        float dist = length(viewPos - fragPos);
        finalColor = vec4(mix(c, skyBase(-V), clamp(dist / 700.0, 0.0, 0.75)), 1.0);
        return;
    }

    vec3 base = pow(colDiffuse.rgb, vec3(2.2));
    vec3 lp = localPos * objSize;
    vec3 n = gn;
    float edgeAO = 1.0;
    if (isBox == 1) {   // rounded edges: tilt the normal near each edge
        vec3 d = objSize * 0.5 - abs(lp);
        vec3 an = abs(localNormal), sg = sign(localPos), nb = localNormal;
        float r = 0.035;
        if (an.x < 0.5 && d.x < r) nb.x += sg.x * (1.0 - d.x / r) * 0.9;
        if (an.y < 0.5 && d.y < r) nb.y += sg.y * (1.0 - d.y / r) * 0.9;
        if (an.z < 0.5 && d.z < r) nb.z += sg.z * (1.0 - d.z / r) * 0.9;
        n = normalize((matNormal * vec4(normalize(nb), 0.0)).xyz);
        float e = an.x > 0.5 ? min(d.y, d.z) : (an.y > 0.5 ? min(d.x, d.z) : min(d.x, d.y));
        edgeAO = mix(0.82, 1.0, smoothstep(0.0, 0.08, e));
    }

    vec3 albedo = base, emit = vec3(0.0);
    float rough = 0.6, metal = 0.0, sss = 0.0, bump = 0.0, h = 0.0;
    if (pattern == 0) {   // weathered stone: worn edges, cracks, rain streaks, moss on top
        float f = fbm(lp * 2.5), g = fbm(lp * 14.0), k = fbm(lp * 45.0);
        vec3 dd = objSize * 0.5 - abs(lp);
        float edge = dd.x + dd.y + dd.z - min(dd.x, min(dd.y, dd.z)) - max(dd.x, max(dd.y, dd.z));   // distance to the nearest edge
        float wear = 1.0 - smoothstep(0.0, 0.1, edge + (f - 0.5) * 0.12);
        float crack = (1.0 - smoothstep(0.0, 0.012, abs(fbm(lp * vec3(2.5, 6.0, 2.5)) - 0.5))) * smoothstep(0.45, 0.6, fbm(lp * 0.8));
        float top = smoothstep(0.6, 0.9, gn.y);
        float streak = fbm(vec3(lp.x * 7.0, lp.y * 0.7, lp.z * 7.0));
        albedo = base * (0.6 + 0.45 * f) * (0.86 + 0.22 * g) * (0.94 + 0.12 * k);
        albedo *= mix(1.0, 0.72 + 0.35 * streak, 1.0 - top);
        albedo = mix(albedo, albedo * 1.15, wear * 0.4) * (1.0 - crack * 0.3) * 0.8;
        float mossAmt = top * smoothstep(0.52, 0.68, fbm(lp * 1.4 + 2.0)) * (1.0 - wear * 0.6);
        albedo = mix(albedo, vec3(0.12, 0.19, 0.05) * (0.6 + 0.8 * k), mossAmt);
        rough = 0.86; h = g * 0.5 + f * 0.3 + k * 0.2 - crack * 0.8 - wear * 0.3; bump = 0.008;
    } else if (pattern == 13) {   // grass on a slab of soil and rock
        float f = fbm(lp * 2.5), g = fbm(lp * 14.0);
        vec3 rock = vec3(0.2, 0.19, 0.18) * (0.6 + 0.6 * f) * (0.85 + 0.3 * g);
        float top = smoothstep(0.55, 0.85, gn.y);
        float depth = objSize.y * 0.5 - lp.y;
        float soil = (1.0 - top) * smoothstep(0.4, 0.12, depth + (fbm(lp * 6.0) - 0.5) * 0.2);
        float patchy = fbm(lp * 0.35), clump = fbm(lp * 3.0), blade = noise(lp * vec3(260.0, 8.0, 260.0)), fine = noise(lp * 90.0);
        vec3 grass = base * mix(vec3(0.7, 0.9, 0.55), vec3(1.3, 1.1, 0.5), smoothstep(0.42, 0.7, patchy));
        grass *= (0.5 + 0.65 * clump) * (0.55 + 0.75 * blade) * (0.9 + 0.2 * fine);
        float dirt = smoothstep(0.64, 0.74, fbm(lp * 0.9 + 3.0)) * top;
        grass = mix(grass, vec3(0.2, 0.14, 0.09) * (0.7 + 0.6 * fine), dirt * 0.85);
        vec3 soilC = vec3(0.22, 0.15, 0.1) * (0.7 + 0.6 * g);
        albedo = mix(mix(rock, soilC, soil), grass, top);
        rough = mix(0.88, 0.72, top); h = mix(g, blade * 0.6 + clump * 0.4, top); bump = mix(0.006, 0.004, top);
    } else if (pattern == 10) {
        float b = fbm(lp * vec3(2.0, 60.0, 2.0));
        metal = 0.85; rough = 0.28 + 0.18 * b; h = b; bump = 0.0015;
    } else if (pattern == 11) {
        bool alongZ = objSize.z >= objSize.x;
        float along = alongZ ? lp.z : lp.x, across = alongZ ? lp.x : lp.z;
        float id = floor(along / 0.24), fr = fract(along / 0.24);
        float grain = fbm(vec3(across * 1.5, lp.y * 6.0, id * 7.0 + along * 12.0));
        float rings = sin(across * 3.0 + grain * 6.0 + id * 3.0) * 0.5 + 0.5;
        float groove = smoothstep(0.0, 0.05, fr) * smoothstep(1.0, 0.95, fr);
        albedo = base * (0.6 + 0.35 * rings + 0.3 * (hash3(vec3(id, 1.0, 2.0)) - 0.5)) * mix(0.35, 1.0, groove);
        rough = 0.65; h = rings * 0.3 + groove; bump = 0.004;
    } else if (pattern == 12) {
        float g = fbm(lp * 30.0);
        albedo = base * (0.85 + 0.2 * g); rough = 0.9; h = g; bump = 0.002;
    } else if (pattern == 14) {
        albedo = vec3(1.0, 0.76, 0.33); metal = 1.0; rough = 0.22 + 0.1 * fbm(lp * 8.0);
    } else if (pattern == 5) {
        rough = 0.4;
    } else if (pattern == 6) {
        float p = fbm(lp * 90.0);
        albedo = base * (0.94 + 0.1 * p); rough = 0.48; sss = 1.0; h = p; bump = 0.0006;
    } else if (pattern == 7) {
        float fine = fbm(lp * 140.0);
        albedo = base * (0.88 + 0.12 * fine) * (0.92 + 0.16 * fbm(lp * 18.0));
        rough = 0.92; h = fine; bump = 0.00025;
    } else if (pattern == 8) {
        float s = fbm(vec3(lp.x * 320.0, lp.y * 25.0, lp.z * 320.0));
        albedo = base * (0.6 + 0.8 * s); rough = 0.55; h = s; bump = 0.0006;
    } else if (pattern == 9) {
        rough = 0.05;
    } else if (pattern == 15) {
        float f = fbm(lp * 0.08), g = fbm(lp * 0.9);
        float strata = 0.5 + 0.5 * sin(lp.y * 0.6 + f * 6.0);
        albedo = base * (0.55 + 0.5 * f) * (0.8 + 0.3 * g) * (0.85 + 0.2 * strata);
        rough = 0.92; h = f * 0.7 + g * 0.3; bump = 2.5;
    } else if (pattern == 1) {   // molten lava: dark cooled plates drifting on glowing rivers
        vec2 q = fragPos.xz * 0.3;
        vec2 warp = vec2(fbm(vec3(q * 0.4, time * 0.02)), fbm(vec3(q * 0.4 + 5.2, time * 0.02)));
        q += warp * 1.4 + vec2(0.0, time * 0.02);
        float big = fbm(vec3(fragPos.xz * 0.012, time * 0.008));
        float grit = fbm(vec3(fragPos.xz * 1.1, 0.0));
        float e = (detail > 0 ? cellEdge(q, time * 0.15) : abs(fbm(vec3(q, time * 0.05)) - 0.5) * 1.6) + (grit - 0.5) * 0.06;
        float w = 0.03 + 0.1 * smoothstep(0.5, 0.72, big);
        float crack = 1.0 - smoothstep(0.0, w, e);
        float blur = smoothstep(0.04, 0.25, length(fwidth(q)));   // far away the cracks blend into an even glow
        crack = mix(crack, w * 2.2, blur);
        float pool = smoothstep(0.72, 0.82, big + grit * 0.05) * 0.62;
        float temp = clamp(max(crack, pool) * (0.85 + 0.15 * sin(time * 1.7 + big * 30.0)), 0.0, 1.0);
        vec3 hot = mix(vec3(1.4, 0.1, 0.01), vec3(6.0, 1.3, 0.12), smoothstep(0.25, 0.7, temp));
        hot = mix(hot, vec3(12.0, 6.0, 1.6), smoothstep(0.75, 1.0, temp));
        float rim = smoothstep(w * 2.0, 0.0, e) * (1.0 - crack);
        albedo = mix(vec3(0.035, 0.03, 0.028) * (0.55 + 0.9 * grit), vec3(0.08, 0.02, 0.0), temp);
        emit = hot * smoothstep(0.05, 0.4, temp) + vec3(0.9, 0.08, 0.01) * rim * 0.25;
        rough = mix(0.92, 0.4, temp);
        h = smoothstep(0.0, 0.25, e) * (1.0 - pool) + grit * 0.4; bump = 0.25;
    } else if (pattern == 17) {   // cliff rock: layered strata, cracks, moss on ledges, scorched near the lava
        vec3 wp = fragPos;
        float f = fbm(wp * 0.35), g = fbm(wp * 2.2), k = fbm(wp * 9.0);
        float strata = 0.5 + 0.5 * sin(wp.y * 3.2 + f * 5.0);
        float ridge = 1.0 - abs(fbm(wp * 0.9) * 2.0 - 1.0);
        albedo = base * (0.55 + 0.45 * f) * (0.8 + 0.3 * strata) * (0.85 + 0.3 * g);
        float scorch = smoothstep(-7.0, -11.5, wp.y);
        albedo = mix(albedo, vec3(0.05, 0.04, 0.035), scorch * 0.85);
        float moss = smoothstep(0.6, 0.9, gn.y) * smoothstep(0.35, 0.55, fbm(wp * 0.6)) * (1.0 - scorch);
        albedo = mix(albedo, vec3(0.16, 0.24, 0.07) * (0.6 + 0.8 * k), moss);
        rough = mix(0.9, 0.8, moss); h = ridge * 0.5 + g * 0.35 + k * 0.15; bump = 0.18;
        emit = vec3(1.2, 0.12, 0.01) * scorch * smoothstep(0.7, 0.85, ridge) * 0.35;
    } else if (pattern == 18) {   // player body: skin, shirt, pants, shoes and hair, split along the region fields
        vec4 m = vcol;
        float shoe = step(0.5, m.b), pants = step(0.5, m.g) * (1.0 - shoe);
        float shirt = step(0.5, m.r) * (1.0 - pants) * (1.0 - shoe), hair = step(0.5, m.a) * (1.0 - shirt);
        float skin = (1.0 - shoe) * (1.0 - pants) * (1.0 - shirt) * (1.0 - hair);
        vec3 q = localPos;
        float fine = fbm(q * 140.0), weave = fbm(q * 18.0), pore = fbm(q * 90.0);
        float denim = fbm(q * vec3(60.0, 500.0, 60.0));
        float strand = fbm(vec3(q.x * 320.0, q.y * 30.0, q.z * 320.0));
        float sole = step(0.9, m.b);
        vec3 skinC = base * (0.93 + 0.12 * pore) * mix(vec3(1.0), vec3(1.06, 0.94, 0.92), smoothstep(0.4, 0.7, weave));
        vec3 shirtC = pow(shirtCol, vec3(2.2)) * (0.88 + 0.12 * fine) * (0.9 + 0.18 * weave);
        vec3 pantsC = pow(pantsCol, vec3(2.2)) * (0.75 + 0.35 * denim) * (0.9 + 0.2 * weave);
        vec3 shoeC = mix(pow(shoeCol, vec3(2.2)), vec3(0.8, 0.8, 0.78), sole) * (0.9 + 0.1 * fine);
        vec3 hairC = pow(hairCol, vec3(2.2)) * (0.55 + 0.9 * strand);
        float hem = (1.0 - smoothstep(0.0, 0.07, abs(m.r - 0.5))) * shirt;
        float belt = smoothstep(0.5, 0.52, m.g) * (1.0 - smoothstep(0.66, 0.7, m.g)) * pants;
        albedo = skinC * skin + shirtC * shirt + pantsC * pants + shoeC * shoe + hairC * hair;
        albedo *= 1.0 - hem * 0.3;
        albedo = mix(albedo, vec3(0.035, 0.028, 0.022), belt);
        rough = skin * 0.5 + (shirt + pants) * 0.9 + shoe * mix(0.55, 0.9, sole) + hair * 0.45;
        sss = skin; h = skin * pore + (shirt + pants) * fine + hair * strand + shoe * fine;
        bump = skin * 0.0005 + (shirt + pants) * 0.0003 + hair * 0.0007 + shoe * 0.0002;
    } else if (pattern == 19) {   // grass blade: dark at the root, light and slightly dry at the tip
        float tip = vcol.a, tint = vcol.g;
        float dry = smoothstep(0.45, 0.72, fbm(vec3(fragPos.xz * 0.35, 1.0)));
        albedo = base * mix(vec3(0.35, 0.5, 0.3), vec3(1.15, 1.1, 0.75), tip) * (0.65 + 0.7 * tint);
        albedo = mix(albedo, albedo * vec3(1.35, 1.15, 0.55), dry * tip);
        rough = 0.55; sss = 0.7;
    } else if (pattern == 20) {   // magma brick: dark crust split by pulsing, glowing cracks
        vec3 wp = fragPos * 1.7;
        float f = fbm(wp + vec3(0.0, time * 0.25, 0.0)), g = fbm(wp * 3.1);
        float crack = 1.0 - smoothstep(0.0, 0.07, abs(f - 0.5));
        float pulse = 0.7 + 0.3 * sin(time * 4.0 + f * 12.0);
        albedo = vec3(0.06, 0.03, 0.02) * (0.6 + 0.8 * g);
        emit = base * (0.35 + 2.5 * crack) * pulse + vec3(5.0, 0.9, 0.08) * crack * pulse;
        rough = 0.75; h = g * 0.4 - crack; bump = 0.01;
    } else if (pattern == 21) {   // bounce pad: dark metal with rings of light rippling out from the middle
        float top = smoothstep(0.6, 0.9, gn.y);
        float r = length(lp.xz);
        float rings = smoothstep(0.55, 0.85, sin(r * 16.0 - time * 7.0) * 0.5 + 0.5);
        albedo = mix(vec3(0.07, 0.07, 0.08), base * 0.25, top);
        metal = 0.7 * (1.0 - top); rough = mix(0.35, 0.7, top);
        emit = base * (top * (0.12 + 1.4 * rings * smoothstep(1.6, 0.2, r)) + 0.08 * (1.0 - top));
    } else if (pattern == 23) {   // volcano: ash-dark ridged slopes, a glowing crater and lava channels running down
        vec3 q = localPos;
        float r = length(q.xz), ang = atan(q.z, q.x);
        float f = fbm(fragPos * 0.02), g = fbm(fragPos * 0.15);
        albedo = base * (0.45 + 0.55 * f) * (0.8 + 0.35 * g);
        float crater = smoothstep(0.22, 0.12, r);
        float wig = fbm(vec3(q.xz * 4.0, 1.0)) * 5.0;
        float channel = smoothstep(0.86, 0.97, sin(ang * 7.0 + wig) * 0.5 + 0.5) * smoothstep(0.85, 0.25, r) * smoothstep(0.12, 0.2, r);
        float flow = 0.65 + 0.35 * sin(r * 60.0 - time * 1.2);
        albedo = mix(albedo, vec3(0.03, 0.025, 0.02), max(crater, channel));
        emit = vec3(7.0, 1.4, 0.12) * (crater * 1.4 + channel * flow);
        rough = 0.92; h = g; bump = 0.4;
    } else if (pattern == 24) {   // smoke: grey, lit from below by the crater
        albedo = base * 0.9;
        rough = 1.0;
        emit = vec3(1.2, 0.3, 0.06) * exp(-max(fragPos.y - 150.0, 0.0) / 40.0) * 0.5;
    } else if (pattern == 25) {   // portal: light swirling into the middle
        vec2 q = lp.xy / vec2(objSize.x, objSize.y) * 2.0;
        float r = length(q), a = atan(q.y, q.x);
        float swirl = sin(a * 3.0 + r * 9.0 - time * 3.0) * 0.5 + 0.5;
        float n = fbm(vec3(q * 3.0, time * 0.5));
        float edge = smoothstep(0.75, 1.0, max(abs(q.x), abs(q.y)));
        albedo = base * 0.05; rough = 0.3;
        emit = base * (0.35 + 1.6 * swirl * n + 1.6 * smoothstep(0.5, 0.0, r) + 2.0 * edge);
    } else if (pattern == 28) {   // golf island: mown fairways with stripes, smooth greens, tees, rough, rocky cliffs
        vec2 p = fragPos.xz;
        float fair = 0.0, green = 0.0, tee = 0.0;
        for (int i = 0; i < 3; i++) {
            vec2 a = golfHolesU[i].xy, b = golfHolesU[i].zw, ab = b - a;
            float t = clamp(dot(p - a, ab) / dot(ab, ab), 0.0, 1.0);
            float d = length(p - (a + t * ab)) + (fbm(vec3(p * 0.06, 1.0)) - 0.5) * 6.0;
            fair = max(fair, smoothstep(15.0, 13.0, d));
            green = max(green, smoothstep(12.5, 11.5, length(p - b)));
            tee = max(tee, smoothstep(4.5, 4.0, max(abs(p.x - a.x), abs(p.y - a.y))));
        }
        float f = fbm(fragPos * 0.08), k = fbm(fragPos * 3.0);
        vec3 roughC = vec3(0.09, 0.2, 0.04) * (0.6 + 0.7 * f) * (0.8 + 0.4 * k);
        float stripe = step(0.5, fract(dot(p, vec2(0.7, 0.7)) * 0.09));
        vec3 fw = vec3(0.16, 0.36, 0.07) * (0.9 + 0.14 * stripe) * (0.93 + 0.12 * k);
        vec3 gr = vec3(0.2, 0.44, 0.1) * (0.96 + 0.06 * k);
        albedo = mix(mix(roughC, fw, fair), gr, max(green, tee));
        float slope = 1.0 - gn.y;
        albedo = mix(albedo, vec3(0.3, 0.27, 0.24) * (0.6 + 0.5 * fbm(fragPos * 0.5)), smoothstep(0.45, 0.65, slope));
        albedo = mix(albedo, vec3(0.05, 0.04, 0.035), smoothstep(2.0, -9.0, fragPos.y));
        rough = mix(0.85, 0.6, max(green, fair)); h = k * (1.0 - green); bump = 0.006;
    } else if (pattern == 29) {   // snow: groomed lines on the piste, sparkles, rock showing on the steepest parts
        vec3 wp = fragPos;
        float f = fbm(wp * 0.3), g = fbm(wp * 2.0);
        vec3 snow = vec3(0.9, 0.93, 0.98) * (0.92 + 0.08 * f);
        float piste = smoothstep(42.0, 34.0, abs(wp.x - 1150.0));
        snow *= 1.0 - piste * 0.035 * (sin(wp.x * 25.0) * 0.5 + 0.5);
        float rockW = smoothstep(0.6, 0.8, 1.0 - gn.y + (g - 0.5) * 0.2);
        albedo = mix(snow, vec3(0.28, 0.27, 0.29) * (0.6 + 0.6 * g), rockW);
        rough = mix(0.55, 0.9, rockW); sss = 0.35 * (1.0 - rockW); h = f * 0.5 + g * 0.5; bump = 0.02;
        emit = vec3(1.0) * step(0.996, hash3(floor(wp * 25.0))) * max(dot(gn, -lightDir), 0.0) * 1.5 * (1.0 - rockW);   // glints
    } else if (pattern == 30) {   // blocks: chunky 16 x 16 textures, shaded darker in corners
        int type = int(vcol.r * 255.0 / 16.0 + 0.5), face = int(vcol.g * 255.0 / 40.0 + 0.5);
        vec3 inside = fragPos - gn * 0.01;
        vec3 fp = fract(inside);
        vec2 uv = abs(gn.y) > 0.5 ? fp.xz : abs(gn.x) > 0.5 ? vec2(fp.z, fp.y) : fp.xy;
        uv = floor(uv * 16.0) / 16.0;
        vec3 tp = floor(inside * 16.0);
        float n = hash3(tp), n2 = hash3(tp + 7.3);
        vec3 dirt = vec3(0.53, 0.38, 0.24) * (0.8 + 0.3 * n);
        vec3 grassC = mix(vec3(0.35, 0.62, 0.2), vec3(0.42, 0.7, 0.25), n) * (0.85 + 0.2 * n2);
        vec3 col = dirt;
        if (type == 1) col = face == 0 ? grassC : face == 2 ? dirt : (uv.y > 0.8 - n * 0.15 ? grassC : dirt);
        else if (type == 3) col = vec3(0.5, 0.5, 0.52) * (0.75 + 0.3 * n) * (n2 > 0.88 ? 0.7 : 1.0);
        else if (type == 4) {
            float board = floor(uv.y * 4.0);
            col = vec3(0.66, 0.5, 0.3) * (0.85 + 0.15 * n);
            if (fract(uv.y * 4.0) < 0.0625 || fract(uv.x + board * 0.5) < 0.0625) col *= 0.62;
        } else if (type == 5) {
            if (face == 1) col = vec3(0.42, 0.3, 0.18) * (0.7 + 0.35 * hash3(vec3(floor(uv.x * 16.0), 1.0, tp.y)));
            else col = vec3(0.66, 0.5, 0.3) * (fract(length(uv - 0.5) * 7.0) < 0.3 ? 0.75 : 1.0) * (0.9 + 0.1 * n);
        } else if (type == 6) {
            float row = floor(uv.y * 4.0);
            bool mortar = fract(uv.y * 4.0) < 0.125 || fract(uv.x * 2.0 + mod(row, 2.0) * 0.5) < 0.0625;
            col = mortar ? vec3(0.75, 0.72, 0.68) : vec3(0.62, 0.27, 0.2) * (0.85 + 0.2 * n);
        } else if (type == 7) col = vec3(0.87, 0.82, 0.6) * (0.9 + 0.12 * n);
        else if (type == 8) col = vec3(0.25, 0.5, 0.15) * (0.45 + 0.8 * n);
        else if (type == 9) {
            bool frame = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y)) < 0.07;
            col = frame ? vec3(0.9, 0.95, 1.0) : vec3(0.68, 0.84, 0.92) * (0.9 + 0.1 * step(0.5, fract((uv.x + uv.y) * 3.0)));
            rough = 0.08;
        } else if (type == 10) {
            bool frame = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y)) < 0.125;
            col = frame ? vec3(0.45, 0.32, 0.2) : vec3(1.0, 0.85, 0.55) * (0.9 + 0.1 * n);
            if (!frame) emit = pow(col, vec3(2.2)) * 3.5;
        }
        albedo = pow(col, vec3(2.2)) * pow(vcol.a, 1.4);
        if (type != 9) rough = 0.85;
    } else if (pattern == 31) {   // hi-tech floor: brushed metal panels, glowing seams, rings of light rippling out
        vec2 p = fragPos.xz;
        vec2 cell = fract(p / 3.0), id = floor(p / 3.0);
        float seam = 1.0 - smoothstep(0.0, 0.022, min(min(cell.x, cell.y), min(1.0 - cell.x, 1.0 - cell.y)));
        float brushed = fbm(vec3(p.x * 30.0, id.y, p.y * 1.5));
        float panel = hash3(vec3(id, 3.0));
        albedo = base * (0.75 + 0.35 * panel) * (0.85 + 0.25 * brushed);
        metal = 0.7; rough = 0.3 + 0.2 * brushed;
        float r = length(p - vec2(0.0, -55.0));   // the lobby's centre
        float ring = exp(-pow((fract(r / 10.0 - time * 0.25) - 0.5) * 10.0, 2.0));
        float top = step(0.5, gn.y);
        vec3 glow = vec3(0.15, 0.7, 1.0);
        emit = glow * seam * (0.35 + 2.2 * ring) * top + glow * (1.0 - top) * 0.15 * step(0.85, fract(fragPos.y * 2.0));
        h = brushed * 0.3 - seam; bump = 0.004;
    } else if (pattern == 27) {   // pine needles: dark, clumpy, light shining through at the edges
        float f = fbm(fragPos * 1.8), g = fbm(fragPos * 7.0);
        albedo = base * (0.45 + 0.7 * f) * (0.75 + 0.4 * g);
        rough = 0.75; sss = 0.5; h = f * 0.6 + g * 0.4; bump = 0.05;
    } else if (pattern == 26) {   // open-world ground: grass on gentle slopes, dirt, rock on steep ones, ash by the lava
        vec3 wp = fragPos;
        float slope = 1.0 - gn.y;
        float f = fbm(wp * 0.04), g = fbm(wp * 0.35), k = fbm(wp * 2.5);
        vec3 grass = vec3(0.1, 0.23, 0.04) * (0.5 + 0.9 * f) * (0.75 + 0.5 * k) * (0.8 + 0.4 * g);
        grass = mix(grass, vec3(0.3, 0.28, 0.09) * (0.8 + 0.4 * k), smoothstep(0.55, 0.78, fbm(wp * 0.012)) * 0.8);   // dry meadows
        grass *= 0.75 + 0.5 * smoothstep(0.3, 0.7, fbm(wp * 0.008 + 7.0));   // large light and dark patches
        vec3 dirt = vec3(0.23, 0.16, 0.1) * (0.7 + 0.5 * g);
        vec3 rock = vec3(0.3, 0.27, 0.24) * (0.6 + 0.5 * g) * (0.8 + 0.35 * fbm(vec3(wp.x * 0.4, wp.y * 3.0, wp.z * 0.4)));
        float grassW = smoothstep(0.3, 0.16, slope + (f - 0.5) * 0.15);
        float rockW = smoothstep(0.38, 0.6, slope + (g - 0.5) * 0.1);
        float ash = smoothstep(3.0, -9.0, wp.y);
        albedo = mix(mix(dirt, grass, grassW), rock, rockW);
        albedo = mix(albedo, vec3(0.05, 0.04, 0.035) * (0.7 + 0.6 * k), ash);
        emit = vec3(1.4, 0.18, 0.02) * ash * smoothstep(0.72, 0.85, 1.0 - abs(fbm(wp * 0.25) * 2.0 - 1.0)) * 0.6;
        rough = mix(0.82, 0.92, rockW); h = g * 0.5 + k * 0.5; bump = 0.03;
    } else if (pattern == 2) {
        emit = base * 5.0 * (0.85 + 0.15 * sin(time * 5.0)); albedo = base * 0.2; rough = 0.3;
    } else if (pattern == 16) {
        emit = base * 3.0; albedo = base * 0.2;
    }

    if (bump > 0.0) {   // surface detail from the height pattern
        vec3 dpdx = dFdx(fragPos), dpdy = dFdy(fragPos);
        float hh = h * bump;
        float dhdx = dFdx(hh), dhdy = dFdy(hh);
        vec3 r1 = cross(dpdy, n), r2 = cross(n, dpdx);
        float det = dot(dpdx, r1);
        vec3 nn = normalize(abs(det) * n - sign(det) * (dhdx * r1 + dhdy * r2));
        if (!any(isnan(nn))) n = nn;
    }

    vec3 L = -lightDir;
    float NdL = max(dot(n, L), 0.0), NdV = max(dot(n, V), 1e-3);
    vec3 H = normalize(L + V);
    float NdH = max(dot(n, H), 0.0), VdH = max(dot(V, H), 0.0);
    float gndl = dot(gn, L);
    float sh = useShadow == 1 ? (gndl > 0.0 ? shadowAt(gn, gndl) : 0.0) : 1.0;

    float a = max(rough * rough, 0.002), a2 = a * a;
    float dd = NdH * NdH * (a2 - 1.0) + 1.0;
    float D = a2 / (PI * dd * dd);
    float k = (rough + 1.0) * (rough + 1.0) / 8.0;
    float Gs = (NdV / (NdV * (1.0 - k) + k)) * (NdL / (NdL * (1.0 - k) + k));
    vec3 F0 = mix(vec3(0.04), albedo, metal);
    vec3 F = F0 + (1.0 - F0) * pow(1.0 - VdH, 5.0);
    vec3 spec = D * Gs * F / (4.0 * NdV * max(NdL, 1e-3) + 1e-4);
    vec3 kd = (1.0 - F) * (1.0 - metal);
    vec3 sunCol = vec3(1.0, 0.88, 0.72) * 5.0;
    vec3 direct = (kd * albedo / PI + spec) * sunCol * NdL * sh;
    if (sss > 0.0) {
        float wrap = max(0.0, (dot(n, L) + 0.45) / 1.45);
        direct += albedo * vec3(1.0, 0.35, 0.22) * sunCol / PI * max(wrap - NdL, 0.0) * 0.6 * mix(0.4, 1.0, sh);
    }
    vec3 irr = mix(vec3(0.55, 0.22, 0.10), vec3(0.42, 0.56, 0.85), smoothstep(-1.0, 1.0, n.y));
    vec3 Fr = F0 + (max(vec3(1.0 - rough), F0) - F0) * pow(1.0 - NdV, 5.0);
    vec3 env = mix(skyBase(reflect(-V, n)), irr, clamp(rough * 1.2, 0.0, 1.0));
    vec3 ambient = (1.0 - Fr) * (1.0 - metal) * albedo * irr + Fr * env;
    if (pattern != 1) {   // glow from the lava sea below, stronger on undersides and close to it
        float above = max(fragPos.y + 11.5, 0.0);
        float flick = 0.85 + 0.3 * noise(vec3(fragPos.xz * 0.15, time * 1.2));
        vec3 lavaLight = vec3(1.0, 0.3, 0.06) * 1.3 * exp(-above * 0.1) * (0.25 + 0.75 * max(-n.y, 0.0)) * flick;
        direct += kd * albedo * lavaLight;
    }
    vec3 c = direct + ambient * edgeAO + emit;

    // Height fog: thick, glowing smoke low over the lava, a thin blue haze higher up.
    vec3 rd = -V;
    float dist = length(viewPos - fragPos);
    float hb = 0.06, ry = abs(rd.y) < 1e-3 ? 1e-3 : rd.y;
    float fogInt = 0.0022 * exp(-hb * viewPos.y) * (1.0 - exp(-hb * ry * dist)) / (hb * ry);
    float fogAmt = 1.0 - exp(-fogInt - max(dist - 60.0, 0.0) * 0.0008);
    float low = smoothstep(2.0, -11.5, fragPos.y);
    vec3 fogCol = mix(skyBase(rd), vec3(0.62, 0.2, 0.07) * (0.8 + 0.4 * noise(vec3(fragPos.xz * 0.05, time * 0.2))), low * 0.6);
    float alpha = 1.0;
    if (pattern == 24) alpha = clamp(pow(max(dot(gn, V), 0.0), 1.6) * colDiffuse.a * 0.8, 0.0, 1.0);   // soft edges
    finalColor = vec4(mix(c, fogCol, clamp(fogAmt, 0.0, 1.0)), alpha);
})";

static const char* DEPTH_VS = R"(#version 330
in vec3 vertexPosition;
uniform mat4 mvp;
uniform float taper;
void main() {
    vec3 p = vertexPosition;
    if (taper != 1.0) p.xz *= mix(1.0, taper, p.y + 0.5);
    gl_Position = mvp * vec4(p, 1.0);
})";
static const char* DEPTH_FS = R"(#version 330
out vec4 finalColor;
void main() { finalColor = vec4(1.0); })";

static const char* POST_VS = R"(#version 330
in vec3 vertexPosition;
in vec2 vertexTexCoord;
uniform mat4 mvp;
out vec2 uv;
void main() { uv = vertexTexCoord; gl_Position = mvp * vec4(vertexPosition, 1.0); })";

static const char* SSAO_FS = R"(#version 330
in vec2 uv;
out vec4 o;
uniform sampler2D texture0;
uniform vec2 proj;
uniform vec2 clip;
float linZ(float d) { float z = d * 2.0 - 1.0; return 2.0 * clip.x * clip.y / (clip.y + clip.x - z * (clip.y - clip.x)); }
vec3 viewPos(vec2 t) { float z = linZ(texture(texture0, t).r); return vec3((t * 2.0 - 1.0) * proj * z, -z); }
float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
void main() {
    float d = texture(texture0, uv).r;
    if (d >= 0.99999) { o = vec4(1.0); return; }
    vec3 P = viewPos(uv);
    vec3 N = normalize(cross(dFdx(P), dFdy(P)));
    float a = hash(gl_FragCoord.xy) * 6.2831;
    vec3 rnd = vec3(cos(a), sin(a), 0.0);
    vec3 T = normalize(rnd - N * dot(rnd, N)), B = cross(N, T);
    float radius = 0.7, occ = 0.0;
    for (int i = 0; i < 16; i++) {
        float fi = float(i) + 0.5, r = fi / 16.0, th = fi * 2.39996;
        vec3 kv = vec3(cos(th) * r, sin(th) * r, sqrt(max(0.0, 1.0 - r * r)));
        float sc = mix(0.15, 1.0, r * r);
        vec3 S = P + (T * kv.x + B * kv.y + N * kv.z) * radius * sc;
        vec2 st = (S.xy / -S.z) / proj * 0.5 + 0.5;
        if (st.x < 0.0 || st.x > 1.0 || st.y < 0.0 || st.y > 1.0) continue;
        float sz = -linZ(texture(texture0, st).r);
        float range = smoothstep(0.0, 1.0, radius / abs(P.z - sz));
        occ += (sz >= S.z + 0.03 ? 1.0 : 0.0) * range;
    }
    o = vec4(vec3(1.0 - occ / 16.0), 1.0);
})";

static const char* DOWN_FS = R"(#version 330
in vec2 uv;
out vec4 o;
uniform sampler2D texture0;
uniform vec2 texel;
uniform int prefilter;
void main() {
    vec3 c = texture(texture0, uv).rgb * 0.5;
    c += (texture(texture0, uv + texel * vec2(-1, -1)).rgb + texture(texture0, uv + texel * vec2(1, -1)).rgb +
          texture(texture0, uv + texel * vec2(-1, 1)).rgb + texture(texture0, uv + texel * vec2(1, 1)).rgb) * 0.125;
    if (prefilter == 1) {
        float br = max(c.r, max(c.g, c.b));
        float soft = clamp(br - 1.2 + 0.6, 0.0, 1.2);
        soft = soft * soft / 2.4;
        c *= max(soft, br - 1.2) / max(br, 1e-4);
        c = min(c, vec3(40.0));
    }
    o = vec4(c, 1.0);
})";

static const char* UP_FS = R"(#version 330
in vec2 uv;
out vec4 o;
uniform sampler2D texture0;
uniform vec2 texel;
void main() {
    vec3 c = texture(texture0, uv).rgb * 4.0;
    c += (texture(texture0, uv + texel * vec2(-1, 0)).rgb + texture(texture0, uv + texel * vec2(1, 0)).rgb +
          texture(texture0, uv + texel * vec2(0, -1)).rgb + texture(texture0, uv + texel * vec2(0, 1)).rgb) * 2.0;
    c += texture(texture0, uv + texel * vec2(-1, -1)).rgb + texture(texture0, uv + texel * vec2(1, -1)).rgb +
         texture(texture0, uv + texel * vec2(-1, 1)).rgb + texture(texture0, uv + texel * vec2(1, 1)).rgb;
    o = vec4(c / 16.0, 1.0);
})";

static const char* COMPOSITE_FS = R"(#version 330
in vec2 uv;
out vec4 o;
uniform sampler2D texture0;
uniform sampler2D aoTex;
uniform sampler2D bloomTex;
uniform sampler2D depthTex;
uniform vec2 aoTexel;
uniform vec2 sunPos;
uniform float sunVis;
uniform float time;
uniform vec2 res;
uniform int aoOn;
uniform int film;
uniform float bloomAmt;
uniform mat4 invVP;
uniform vec3 camPos;
uniform sampler2D shadowTex;
uniform mat4 lightVP;
uniform vec3 sunDir;
uniform int volOn;
uniform float speedFx;
float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
vec3 aces(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }
float vnoise(vec2 p) {
    vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);
}
void main() {
    // heat shimmer: the air above the lava bends what is seen through it
    vec2 suv = uv;
    float d = texture(depthTex, uv).r;
    vec4 wp = invVP * vec4(uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
    wp.xyz /= wp.w;
    float dist = length(wp.xyz - camPos);
    float heat = smoothstep(-6.0, -11.0, wp.y) * smoothstep(4.0, 15.0, dist) * (1.0 - smoothstep(150.0, 400.0, dist));
    if (d >= 0.99999) heat = 0.0;
    if (heat > 0.0) {
        vec2 q = uv * res / 9.0 + vec2(0.0, time * 2.2);
        suv += (vec2(vnoise(q), vnoise(q + 17.0)) - 0.5) * 0.0045 * heat;
    }
    vec3 c;
    if (speedFx > 0.01) {   // speed: the edges of the view streak toward the middle
        vec2 dc = uv - 0.5;
        float k = speedFx * 0.07 * smoothstep(0.12, 0.6, length(dc));
        c = vec3(0.0);
        for (int i = 0; i < 6; i++) c += texture(texture0, suv - dc * k * float(i) / 5.0).rgb;
        c /= 6.0;
    } else c = texture(texture0, suv).rgb;
    if (aoOn == 1) {
        float ao = 0.0;
        for (int x = -1; x <= 1; x++) for (int y = -1; y <= 1; y++) ao += texture(aoTex, uv + vec2(x, y) * aoTexel * 1.5).r;
        c *= mix(1.0, ao / 9.0, 0.9);
    }
    if (sunVis > 0.0) {   // light shafts through gaps around the sun
        vec2 dir = (uv - sunPos) / 40.0;
        vec2 tc = uv - dir * hash(uv * res + time);
        float decay = 1.0, illum = 0.0;
        for (int i = 0; i < 40; i++) {
            tc -= dir;
            illum += (texture(depthTex, tc).r >= 0.99999 ? 1.0 : 0.0) * decay;
            decay *= 0.965;
        }
        c += vec3(1.0, 0.8, 0.55) * illum / 40.0 * 0.45 * sunVis;
    }
    if (volOn == 1) {   // light shafts: sunlight scattered by the haze, blocked wherever the shadow map says so
        vec3 toP = wp.xyz - camPos;
        float L = d >= 0.99999 ? 70.0 : min(length(toP), 70.0);
        vec3 dir = normalize(toP);
        float stepL = L / 24.0, jit = hash(uv * res + fract(time * 7.0)), acc = 0.0;
        for (int i = 0; i < 24; i++) {
            vec3 p = camPos + dir * ((float(i) + jit) * stepL);
            vec4 q = lightVP * vec4(p, 1.0);
            q.xyz = q.xyz / q.w * 0.5 + 0.5;
            float lit = 1.0;
            if (q.x > 0.0 && q.x < 1.0 && q.y > 0.0 && q.y < 1.0 && q.z < 1.0) lit = q.z - 0.002 > texture(shadowTex, q.xy).r ? 0.0 : 1.0;
            acc += lit * (0.35 + 0.65 * exp(-max(p.y + 4.0, 0.0) * 0.06));
        }
        acc *= stepL;
        float g = 0.55, ct = dot(dir, -sunDir);
        float phase = (1.0 - g * g) / (12.566 * pow(1.0 + g * g - 2.0 * g * ct, 1.5));
        c += vec3(1.0, 0.82, 0.6) * acc * phase * 0.012;
    }
    c += texture(bloomTex, uv).rgb * bloomAmt;
    c = aces(c * 0.8);
    c = pow(c, vec3(1.0 / 2.2));
    float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c = mix(vec3(lum), c, 1.12);                                    // a little more color
    c = mix(c, c * c * (3.0 - 2.0 * c), 0.35);                      // gentle S-curve for contrast
    c = c * vec3(1.03, 1.0, 0.95) + vec3(-0.01, 0.0, 0.025) * (1.0 - c);   // warm highlights, cool shadows
    if (film == 1) {
        vec2 q = uv - 0.5;
        c *= 1.0 - dot(q, q) * 0.6;
        c += (hash(uv * res + fract(time)) - 0.5) * 0.02;
    }
    o = vec4(c, 1.0);
})";

static const char* FXAA_FS = R"(#version 330
in vec2 uv;
out vec4 o;
uniform sampler2D texture0;
uniform vec2 rcp;
void main() {
    vec3 luma = vec3(0.299, 0.587, 0.114);
    vec3 nw = texture(texture0, uv + vec2(-1, -1) * rcp).rgb, ne = texture(texture0, uv + vec2(1, -1) * rcp).rgb;
    vec3 sw = texture(texture0, uv + vec2(-1, 1) * rcp).rgb, se = texture(texture0, uv + vec2(1, 1) * rcp).rgb;
    vec3 m = texture(texture0, uv).rgb;
    float lNW = dot(nw, luma), lNE = dot(ne, luma), lSW = dot(sw, luma), lSE = dot(se, luma), lM = dot(m, luma);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE))), lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    vec2 dir = vec2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));
    float reduce = max((lNW + lNE + lSW + lSE) * 0.03125, 1.0 / 128.0);
    float rmin = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * rmin, vec2(-8.0), vec2(8.0)) * rcp;
    vec3 A = 0.5 * (texture(texture0, uv + dir * (1.0 / 3.0 - 0.5)).rgb + texture(texture0, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 B = A * 0.5 + 0.25 * (texture(texture0, uv - dir * 0.5).rgb + texture(texture0, uv + dir * 0.5).rgb);
    float lB = dot(B, luma);
    o = vec4((lB < lMin || lB > lMax) ? A : B, 1.0);
})";

// =====================================================================
//                         RENDERING HELPERS
// =====================================================================

static Shader lit, depthSh;
static Model cube, sphere, tube;
static int locSize, locPattern, locIsBox, locTaperLit, locTaperDepth;
static bool depthPass = false;

struct RT { RenderTexture2D rt{}; int w = 0, h = 0; };

static RT MakeRT(int w, int h, bool hdr, bool withDepth) {
    RT r;
    r.w = w; r.h = h;
    r.rt.id = rlLoadFramebuffer();
    rlEnableFramebuffer(r.rt.id);
    int fmt = hdr ? PIXELFORMAT_UNCOMPRESSED_R16G16B16A16 : PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
    r.rt.texture = {rlLoadTexture(nullptr, w, h, fmt, 1), w, h, 1, fmt};
    rlFramebufferAttach(r.rt.id, r.rt.texture.id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
    if (withDepth) {
        r.rt.depth = {rlLoadTextureDepth(w, h, false), w, h, 1, 19};
        rlFramebufferAttach(r.rt.id, r.rt.depth.id, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
    }
    rlFramebufferComplete(r.rt.id);
    rlDisableFramebuffer();
    rlTextureParameters(r.rt.texture.id, RL_TEXTURE_MIN_FILTER, RL_TEXTURE_FILTER_LINEAR);
    rlTextureParameters(r.rt.texture.id, RL_TEXTURE_MAG_FILTER, RL_TEXTURE_FILTER_LINEAR);
    rlTextureParameters(r.rt.texture.id, RL_TEXTURE_WRAP_S, RL_TEXTURE_WRAP_CLAMP);
    rlTextureParameters(r.rt.texture.id, RL_TEXTURE_WRAP_T, RL_TEXTURE_WRAP_CLAMP);
    return r;
}

static void FreeRT(RT& r) {
    if (!r.rt.id) return;
    rlUnloadTexture(r.rt.texture.id);
    if (r.rt.depth.id) rlUnloadTexture(r.rt.depth.id);
    rlUnloadFramebuffer(r.rt.id);
    r = RT();
}

static void Blit(Texture2D src, RT& dst) {
    DrawTexturePro(src, {0, 0, (float)src.width, -(float)src.height}, {0, 0, (float)dst.w, (float)dst.h}, {0, 0}, 0, WHITE);
}

static Mesh MakeTube(int slices) {
    Mesh m = {};
    m.vertexCount = (slices + 1) * 2;
    m.triangleCount = slices * 2;
    m.vertices = (float*)MemAlloc(m.vertexCount * 3 * sizeof(float));
    m.normals = (float*)MemAlloc(m.vertexCount * 3 * sizeof(float));
    m.indices = (unsigned short*)MemAlloc(m.triangleCount * 3 * sizeof(unsigned short));
    for (int i = 0; i <= slices; i++) {
        float a = 2 * PI * i / slices, x = cosf(a), z = sinf(a);
        for (int j = 0; j < 2; j++) {
            int v = i * 2 + j;
            m.vertices[v * 3] = x; m.vertices[v * 3 + 1] = j ? 0.5f : -0.5f; m.vertices[v * 3 + 2] = z;
            m.normals[v * 3] = x; m.normals[v * 3 + 1] = 0; m.normals[v * 3 + 2] = z;
        }
    }
    int t = 0;
    for (int i = 0; i < slices; i++) {
        unsigned short a = i * 2, b = i * 2 + 1, c = i * 2 + 2, d = i * 2 + 3;
        m.indices[t++] = a; m.indices[t++] = b; m.indices[t++] = c;
        m.indices[t++] = c; m.indices[t++] = b; m.indices[t++] = d;
    }
    UploadMesh(&m, false);
    return m;
}

// ---- procedural rock meshes: a finely divided sphere pushed in and out by layered noise ----
static float Hash3i(int x, int y, int z, int seed) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + (uint32_t)z * 2246822519u + (uint32_t)seed * 3266489917u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return (h & 0xffffff) / 16777215.0f;
}
static float VNoise(Vector3 p, int seed) {
    int ix = (int)floorf(p.x), iy = (int)floorf(p.y), iz = (int)floorf(p.z);
    float fx = p.x - ix, fy = p.y - iy, fz = p.z - iz;
    fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy); fz = fz * fz * (3 - 2 * fz);
    auto L = [](float a, float b, float t) { return a + (b - a) * t; };
    float c[2][2][2];
    for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) for (int d = 0; d < 2; d++) c[a][b][d] = Hash3i(ix + a, iy + b, iz + d, seed);
    return L(L(L(c[0][0][0], c[1][0][0], fx), L(c[0][1][0], c[1][1][0], fx), fy),
             L(L(c[0][0][1], c[1][0][1], fx), L(c[0][1][1], c[1][1][1], fx), fy), fz);
}
static float Fbm3(Vector3 p, int oct, int seed) {
    float a = 0.5f, sum = 0;
    for (int i = 0; i < oct; i++) { sum += a * VNoise(p, seed + i * 17); p = Vector3Scale(p, 2.03f); a *= 0.5f; }
    return sum;
}
static float Ridged3(Vector3 p, int oct, int seed) {
    float a = 0.5f, sum = 0;
    for (int i = 0; i < oct; i++) { float n = 1 - fabsf(VNoise(p, seed + i * 31) * 2 - 1); sum += a * n * n; p = Vector3Scale(p, 2.1f); a *= 0.5f; }
    return sum;
}

// island = true: a flat top and a rough cone hanging below it, for the rock under a platform.
static Mesh MakeRock(int seed, bool island, int levels) {
    std::vector<Vector3> v;
    std::vector<unsigned short> tri;
    const float t = (1 + sqrtf(5.0f)) / 2;
    Vector3 base[12] = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t},
                        {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    for (auto& b : base) v.push_back(Vector3Normalize(b));
    unsigned short f[60] = {0, 11, 5, 0, 5, 1, 0, 1, 7, 0, 7, 10, 0, 10, 11, 1, 5, 9, 5, 11, 4, 11, 10, 2, 10, 7, 6, 7, 1, 8,
                            3, 9, 4, 3, 4, 2, 3, 2, 6, 3, 6, 8, 3, 8, 9, 4, 9, 5, 2, 4, 11, 6, 2, 10, 8, 6, 7, 9, 8, 1};
    tri.assign(f, f + 60);
    for (int level = 0; level < levels; level++) {
        std::vector<unsigned short> next;
        std::map<std::pair<int, int>, unsigned short> mid;
        auto Mid = [&](int a, int b) {
            auto key = std::make_pair(std::min(a, b), std::max(a, b));
            auto it = mid.find(key);
            if (it != mid.end()) return it->second;
            v.push_back(Vector3Normalize(Vector3Add(v[a], v[b])));
            return mid[key] = (unsigned short)(v.size() - 1);
        };
        for (size_t i = 0; i < tri.size(); i += 3) {
            int a = tri[i], b = tri[i + 1], c = tri[i + 2];
            unsigned short ab = Mid(a, b), bc = Mid(b, c), ca = Mid(c, a);
            unsigned short add[12] = {(unsigned short)a, ab, ca, (unsigned short)b, bc, ab, (unsigned short)c, ca, bc, ab, bc, ca};
            next.insert(next.end(), add, add + 12);
        }
        tri.swap(next);
    }
    std::vector<Vector3> pos(v.size());
    for (size_t i = 0; i < v.size(); i++) {
        Vector3 d = v[i];
        float n = Fbm3(Vector3Scale(d, 1.7f), 5, seed), r = Ridged3(Vector3Add(Vector3Scale(d, 3.2f), {5.1f, 0, 2.3f}), 4, seed + 7);
        if (island) {
            Vector3 q = d;
            if (d.y > 0) q.y = d.y * 0.12f;
            else { float k = 0.35f + 0.65f * (1 + d.y); q.x *= k; q.z *= k; }
            float amp = d.y > 0 ? 0.08f : 0.22f + 0.2f * -d.y;
            pos[i] = Vector3Scale(q, 1 + amp * ((n - 0.5f) * 1.6f + (r - 0.3f) * 0.9f));
        } else {
            pos[i] = Vector3Scale(d, 0.78f + 0.42f * n + 0.32f * r);
        }
    }
    std::vector<Vector3> nrm(v.size(), {0, 0, 0});
    for (size_t i = 0; i < tri.size(); i += 3) {
        Vector3 a = pos[tri[i]], b = pos[tri[i + 1]], c = pos[tri[i + 2]];
        Vector3 fn = Vector3CrossProduct(Vector3Subtract(b, a), Vector3Subtract(c, a));
        for (int k = 0; k < 3; k++) nrm[tri[i + k]] = Vector3Add(nrm[tri[i + k]], fn);
    }
    Mesh m = {};
    m.vertexCount = (int)pos.size();
    m.triangleCount = (int)tri.size() / 3;
    m.vertices = (float*)MemAlloc(m.vertexCount * 3 * sizeof(float));
    m.normals = (float*)MemAlloc(m.vertexCount * 3 * sizeof(float));
    m.indices = (unsigned short*)MemAlloc(tri.size() * sizeof(unsigned short));
    for (int i = 0; i < m.vertexCount; i++) {
        Vector3 nn = Vector3Normalize(nrm[i]);
        m.vertices[i * 3] = pos[i].x; m.vertices[i * 3 + 1] = pos[i].y; m.vertices[i * 3 + 2] = pos[i].z;
        m.normals[i * 3] = nn.x; m.normals[i * 3 + 1] = nn.y; m.normals[i * 3 + 2] = nn.z;
    }
    // icosahedron faces wind clockwise here; flip so the outside faces out
    for (size_t i = 0; i < tri.size(); i += 3) { m.indices[i] = tri[i]; m.indices[i + 1] = tri[i + 2]; m.indices[i + 2] = tri[i + 1]; }
    UploadMesh(&m, false);
    return m;
}

// A patch of grass blades over an sx by sz top, leaving a square hole of half-size hole in the middle.
static Mesh MakeGrass(float sx, float sz, float hole, float density) {
    int blades = std::min(20000, (int)(sx * sz * density));
    std::vector<float> vtx, nrm;
    std::vector<unsigned char> col;
    std::vector<unsigned short> idx;
    for (int i = 0; i < blades; i++) {
        float x = Rand(-sx / 2 + 0.04f, sx / 2 - 0.04f), z = Rand(-sz / 2 + 0.04f, sz / 2 - 0.04f);
        if (fabsf(x) < hole && fabsf(z) < hole) continue;
        float yaw = Rand(0, 2 * PI), w = Rand(0.022f, 0.04f), h = Rand(0.06f, 0.2f), lean = Rand(0.1f, 0.45f) * h, ld = Rand(0, 2 * PI);
        float cx = cosf(yaw) * w * 0.5f, cz = sinf(yaw) * w * 0.5f;
        float px[3] = {x - cx, x + cx, x + cosf(ld) * lean}, py[3] = {0, 0, h}, pz[3] = {z - cz, z + cz, z + sinf(ld) * lean};
        unsigned char tint = (unsigned char)GetRandomValue(0, 255);
        int base = (int)vtx.size() / 3;
        for (int k = 0; k < 3; k++) {
            vtx.insert(vtx.end(), {px[k], py[k], pz[k]});
            Vector3 n = Vector3Normalize({cosf(ld) * 0.3f, 1.0f, sinf(ld) * 0.3f});
            nrm.insert(nrm.end(), {n.x, n.y, n.z});
            col.insert(col.end(), {0, tint, 0, (unsigned char)(k == 2 ? 255 : 0)});
        }
        idx.insert(idx.end(), {(unsigned short)base, (unsigned short)(base + 1), (unsigned short)(base + 2)});
    }
    Mesh m = {};
    m.vertexCount = (int)vtx.size() / 3;
    m.triangleCount = (int)idx.size() / 3;
    m.vertices = (float*)MemAlloc(vtx.size() * sizeof(float));
    m.normals = (float*)MemAlloc(nrm.size() * sizeof(float));
    m.colors = (unsigned char*)MemAlloc(col.size());
    m.indices = (unsigned short*)MemAlloc(idx.size() * sizeof(unsigned short));
    memcpy(m.vertices, vtx.data(), vtx.size() * sizeof(float));
    memcpy(m.normals, nrm.data(), nrm.size() * sizeof(float));
    memcpy(m.colors, col.data(), col.size());
    memcpy(m.indices, idx.data(), idx.size() * sizeof(unsigned short));
    UploadMesh(&m, false);
    return m;
}

// The volcano on the horizon: rings around a crater, radius 1 and height 1, with ridged slopes.
static Mesh MakeVolcano() {
    const int R = 56, S = 120;
    std::vector<Vector3> pos;
    std::vector<unsigned short> idx;
    auto H = [](float r, float a) {
        float ridge = Ridged3({cosf(a) * 2.5f, r * 4.0f, sinf(a) * 2.5f}, 4, 41) * 0.12f;
        float body = r < 0.16f ? 0.86f + (r / 0.16f) * 0.12f : powf(1.0f - (r - 0.16f) / 0.84f, 1.35f) * 0.98f;
        if (r < 0.2f) body -= (0.2f - r) * 0.6f;   // the crater bowl
        return body + ridge * (r > 0.18f ? (1.0f - r) : 0.2f) + Fbm3({cosf(a) * r * 6, 0, sinf(a) * r * 6}, 3, 7) * 0.04f;
    };
    pos.push_back({0, H(0, 0), 0});
    for (int i = 1; i <= R; i++)
        for (int j = 0; j < S; j++) {
            float r = i / (float)R, a = 2 * PI * j / S;
            pos.push_back({cosf(a) * r, H(r, a), sinf(a) * r});
        }
    for (int j = 0; j < S; j++) idx.insert(idx.end(), {0, (unsigned short)(1 + (j + 1) % S), (unsigned short)(1 + j)});
    for (int i = 1; i < R; i++)
        for (int j = 0; j < S; j++) {
            unsigned short a = (unsigned short)(1 + (i - 1) * S + j), b = (unsigned short)(1 + (i - 1) * S + (j + 1) % S);
            unsigned short c = (unsigned short)(1 + i * S + j), d = (unsigned short)(1 + i * S + (j + 1) % S);
            idx.insert(idx.end(), {a, b, c, b, d, c});
        }
    std::vector<Vector3> nrm(pos.size(), {0, 0, 0});
    for (size_t t = 0; t < idx.size(); t += 3) {
        Vector3 fn = Vector3CrossProduct(Vector3Subtract(pos[idx[t + 1]], pos[idx[t]]), Vector3Subtract(pos[idx[t + 2]], pos[idx[t]]));
        for (int k = 0; k < 3; k++) nrm[idx[t + k]] = Vector3Add(nrm[idx[t + k]], fn);
    }
    Mesh m = {};
    m.vertexCount = (int)pos.size();
    m.triangleCount = (int)idx.size() / 3;
    m.vertices = (float*)MemAlloc(pos.size() * 3 * sizeof(float));
    m.normals = (float*)MemAlloc(pos.size() * 3 * sizeof(float));
    m.indices = (unsigned short*)MemAlloc(idx.size() * sizeof(unsigned short));
    for (size_t i = 0; i < pos.size(); i++) {
        Vector3 n = Vector3Normalize(nrm[i]);
        if (n.y < 0) n = Vector3Negate(n);
        memcpy(m.vertices + i * 3, &pos[i], sizeof(Vector3));
        memcpy(m.normals + i * 3, &n, sizeof(Vector3));
    }
    memcpy(m.indices, idx.data(), idx.size() * sizeof(unsigned short));
    UploadMesh(&m, false);
    return m;
}
static Model volcano{};

// The open world's ground, in square chunks so far ones can be skipped.
struct TerrainChunk { Model model; Vector3 centre; int pattern; };
static std::vector<TerrainChunk> terrain;

// Ground mesh for a level with terrain, in CH x CH chunks of 32 x 32 quads.
static void BuildGround(int level, float cx0, float cz0, float half, int CH, int pattern) {
    const int N = 33;
    float size = half * 2 / CH;
    for (int cz = 0; cz < CH; cz++)
        for (int cx = 0; cx < CH; cx++) {
            float x0 = cx0 - half + cx * size, z0 = cz0 - half + cz * size;
            Mesh m = {};
            m.vertexCount = N * N;
            m.triangleCount = (N - 1) * (N - 1) * 2;
            m.vertices = (float*)MemAlloc(m.vertexCount * 3 * sizeof(float));
            m.normals = (float*)MemAlloc(m.vertexCount * 3 * sizeof(float));
            m.indices = (unsigned short*)MemAlloc(m.triangleCount * 3 * sizeof(unsigned short));
            float step = size / (N - 1);
            std::vector<float> hg((N + 2) * (N + 2));   // heights with a one-point border, each computed once
            for (int j = 0; j < N + 2; j++)
                for (int i = 0; i < N + 2; i++) hg[j * (N + 2) + i] = GroundHeight(level, x0 + (i - 1) * step, z0 + (j - 1) * step);
            for (int j = 0; j < N; j++)
                for (int i = 0; i < N; i++) {
                    auto Hg = [&](int a, int b) { return hg[(b + 1) * (N + 2) + (a + 1)]; };
                    Vector3 nn = Vector3Normalize({Hg(i - 1, j) - Hg(i + 1, j), 2 * step, Hg(i, j - 1) - Hg(i, j + 1)});
                    int k = (j * N + i) * 3;
                    m.vertices[k] = x0 + i * step; m.vertices[k + 1] = Hg(i, j); m.vertices[k + 2] = z0 + j * step;
                    m.normals[k] = nn.x; m.normals[k + 1] = nn.y; m.normals[k + 2] = nn.z;
                }
            int t = 0;
            for (int j = 0; j < N - 1; j++)
                for (int i = 0; i < N - 1; i++) {
                    unsigned short a = (unsigned short)(j * N + i), b = (unsigned short)(a + 1), c = (unsigned short)(a + N), d = (unsigned short)(c + 1);
                    unsigned short q[6] = {a, c, b, b, c, d};
                    for (int e = 0; e < 6; e++) m.indices[t++] = q[e];
                }
            UploadMesh(&m, false);
            terrain.push_back({LoadModelFromMesh(m), {x0 + size / 2, 0, z0 + size / 2}, pattern});
            terrain.back().model.materials[0].shader = lit;
        }
}

static void BuildOpenWorld() {
    BuildGround(OPEN_WORLD, 0, OW_CZ, OW_HALF, 12, P_TERRAIN);
    // golf: greens and tees sit at the ground height around them
    for (auto& g : golfHoles) { g.greenH = GolfBase(g.cup.x, g.cup.y); g.teeH = GolfBase(g.tee.x, g.tee.y); }
    BuildGround(GOLF, GOLF_CX, GOLF_CZ, GOLF_HALF, 8, P_GOLF);
    BuildGround(SKI, SKI_CX, SKI_CZ, SKI_HALF, 10, P_SNOW);
    for (int i = 0; i < 15; i++) {   // slalom gates down the piste, left and right
        float v = -250 + i * 33;
        bool nearKicker = false;
        for (float k : SKI_KICKERS) if (fabsf(v - k) < 12) nearKicker = true;
        if (!nearKicker) gates.push_back({(i % 2 ? 12.0f : -12.0f) + Rand(-3, 3), v, 0});
    }
    for (int i = 0; i < 900 && trees.size() < 1400; i++) {   // snowy pines up the valley walls and along the piste
        float u = (GetRandomValue(0, 1) ? 1 : -1) * Rand(30, 160), v = Rand(-300, 300);
        float x = SKI_CX + u, z = SKI_CZ + v, h = SkiHeight(x, z);
        if (fabsf(u) < 34 && Rand(0, 1) < 0.7f) continue;
        float th = Rand(6, 12);
        trees.push_back({{x, h - 0.3f, z}, th, th * 0.035f, {150, 172, 160, 255}});
    }
    // start on gentle, high ground near the south edge
    float best = -1e9f;
    for (int i = 0; i < 400; i++) {
        float x = Rand(-60, 60), z = OW_CZ - OW_HALF + Rand(90, 160);
        float h = OwHeight(x, z), score = h * 0.2f + OwNormal(x, z).y * 40;
        if (h > 8 && score > best) { best = score; owStart = {x, h + 1.0f, z}; }
    }
    for (int i = 0; i < 2600 && trees.size() < 1100; i++) {   // pines: forests where the forest noise is high, a few elsewhere
        float x = Rand(-OW_HALF + 40, OW_HALF - 40), z = OW_CZ + Rand(-OW_HALF + 40, OW_HALF - 40);
        float h = OwHeight(x, z);
        Vector3 nn = OwNormal(x, z);
        float forest = Fbm3({x * 0.008f, 0, z * 0.008f}, 3, 77);
        if (h < 5 || nn.y < 0.86f || Rand(0, 1) > (forest > 0.52f ? 0.9f : 0.06f)) continue;
        if (Vector2Distance({x, z}, {owStart.x, owStart.z}) < 25) continue;
        float th = Rand(7, 14);
        unsigned char g = (unsigned char)Rand(60, 95);
        trees.push_back({{x, h - 0.3f, z}, th, th * 0.035f, {(unsigned char)(g * 0.45f), g, (unsigned char)(g * 0.4f), 255}});
    }
    for (int i = 0; i < 400 && boulders.size() < 140; i++) {   // boulders, half buried
        float x = Rand(-OW_HALF + 40, OW_HALF - 40), z = OW_CZ + Rand(-OW_HALF + 40, OW_HALF - 40);
        float h = OwHeight(x, z);
        if (h < 4 || Vector2Distance({x, z}, {owStart.x, owStart.z}) < 25) continue;
        float r = Rand(1.2f, 4.5f);
        boulders.push_back({{x, h + r * 0.45f, z}, r, 4 + i % 2, Rand(0, 6.28f)});
    }
    for (int i = 0; i < 110; i++) {   // boost orbs over the land, not over lava
        float x = Rand(-OW_HALF + 80, OW_HALF - 80), z = OW_CZ + Rand(-OW_HALF + 80, OW_HALF - 80);
        float h = OwHeight(x, z);
        if (h < 6) { i--; continue; }
        orbs.push_back({{x, h + 2.2f, z}, 0});
    }
}
static const Vector3 VOLCANO_POS = {165, -14, 470}, VOLCANO_SCALE = {200, 175, 200};

struct GrassPatch { Model model; Vector3 pos; Color color; int level; };   // level: lowest quality that draws it
static std::vector<GrassPatch> grassPatches;

struct RockInst { Vector3 pos, scale; float yaw; int model; Color color; };
static Model rockModels[6];   // 0-2 spires (fine), 3 island underside, 4-5 boulders (coarser)
static std::vector<RockInst> scenery;

static void SetPassShader() {
    Shader s = depthPass ? depthSh : lit;
    cube.materials[0].shader = s;
    sphere.materials[0].shader = s;
    tube.materials[0].shader = s;
    for (auto& r : rockModels) if (r.meshCount) r.materials[0].shader = s;
    for (auto& g : grassPatches) g.model.materials[0].shader = lit;
    if (volcano.meshCount) volcano.materials[0].shader = s;
    for (auto& t : terrain) t.model.materials[0].shader = s;
}

static void DrawPart(Model& mdl, Matrix m, Vector3 size, Color c, int pattern, int isBox, float taper = 1.0f) {
    if (depthPass) {
        if (pattern == P_SKY || pattern == P_CLOUD) return;
        SetShaderValue(depthSh, locTaperDepth, &taper, SHADER_UNIFORM_FLOAT);
    } else {
        SetShaderValue(lit, locSize, &size, SHADER_UNIFORM_VEC3);
        SetShaderValue(lit, locPattern, &pattern, SHADER_UNIFORM_INT);
        SetShaderValue(lit, locIsBox, &isBox, SHADER_UNIFORM_INT);
        SetShaderValue(lit, locTaperLit, &taper, SHADER_UNIFORM_FLOAT);
    }
    Model t = mdl;
    t.transform = m;
    DrawModel(t, {0, 0, 0}, 1.0f, c);
}

static void Box(Vector3 pos, Vector3 size, Color c, float yaw = 0, int pattern = P_CONCRETE) {
    Matrix m = MatrixMultiply(MatrixMultiply(MatrixScale(size.x, size.y, size.z), MatrixRotateY(yaw)), MatrixTranslate(pos.x, pos.y, pos.z));
    DrawPart(cube, m, size, c, pattern, 1);
}

static void Ellipsoid(Vector3 pos, Vector3 radii, Color c, int pattern, Matrix rot = MatrixIdentity()) {
    Matrix m = MatrixMultiply(MatrixMultiply(MatrixScale(radii.x, radii.y, radii.z), rot), MatrixTranslate(pos.x, pos.y, pos.z));
    DrawPart(sphere, m, radii, c, pattern, 0);
}

// A limb segment: rounded at both ends, radius ra at a narrowing to rb at b.
static void Capsule(Vector3 a, Vector3 b, float ra, float rb, Color c, int pattern) {
    Ellipsoid(a, {ra, ra, ra}, c, pattern);
    Ellipsoid(b, {rb, rb, rb}, c, pattern);
    Vector3 d = Vector3Subtract(b, a);
    float len = Vector3Length(d);
    if (len < 1e-4f) return;
    Vector3 Y = Vector3Scale(d, 1.0f / len);
    Vector3 helper = fabsf(Y.y) < 0.99f ? Vector3{0, 1, 0} : Vector3{1, 0, 0};
    Vector3 X = Vector3Normalize(Vector3CrossProduct(helper, Y));
    Vector3 Z = Vector3CrossProduct(X, Y);
    Vector3 mid = Vector3Scale(Vector3Add(a, b), 0.5f);
    Matrix m = {};
    m.m0 = X.x * ra; m.m1 = X.y * ra; m.m2 = X.z * ra;
    m.m4 = Y.x * len; m.m5 = Y.y * len; m.m6 = Y.z * len;
    m.m8 = Z.x * ra; m.m9 = Z.y * ra; m.m10 = Z.z * ra;
    m.m12 = mid.x; m.m13 = mid.y; m.m14 = mid.z; m.m15 = 1;
    DrawPart(tube, m, {ra, len, ra}, c, pattern, 0, rb / ra);
}

static Color Mix(Color a, Color b, float t) {
    return {(unsigned char)(a.r + (b.r - a.r) * t), (unsigned char)(a.g + (b.g - a.g) * t), (unsigned char)(a.b + (b.b - a.b) * t), 255};
}

// ---- the player body: an embedded human mesh, bent at its joints every frame ----
// Bones: 0 pelvis, 1 chest, 2 head, 3/4 thigh, 5/6 shin, 7/8 foot, 9/10 upper arm, 11/12 forearm
// (the first of each pair is the -x side). Each vertex follows one or two bones.
struct BodyRig {
    bool ready = false;
    std::vector<Vector3> rest, restN;
    std::vector<unsigned char> b0, b1;
    std::vector<float> w1;
    Mesh mesh{};
    Model model{};
    Model parts[13]{};
    Vector3 partCenter[13]{};
};
static BodyRig body;
static const float BODY_S = 1.80f / 1.76f;   // the model is 1.76 m; players are 1.8 m
static Vector3 BodyLocal(Vector3 v) { return {v.x * BODY_S, v.y * BODY_S - 0.9f, v.z * BODY_S}; }
// joints, in model coordinates
static const Vector3 J_HIP = {0.092f, 0.86f, 0.0f}, J_KNEE = {0.095f, 0.48f, 0.0f}, J_ANKLE = {0.1f, 0.085f, -0.01f};
static const Vector3 J_WAIST = {0, 1.08f, 0}, J_NECK = {0, 1.5f, -0.01f};
static const Vector3 J_SHOULDER = {0.2f, 1.4f, -0.01f}, J_ELBOW = {0.3f, 1.08f, -0.02f}, J_WRIST = {0.365f, 0.86f, 0.0f};
static Vector3 Side(Vector3 j, float side) { return {j.x * side, j.y, j.z}; }
static float Smooth(float a, float b, float x) { float t = Clamp((x - a) / (b - a), 0, 1); return t * t * (3 - 2 * t); }

static void LoadBody() {
    int n = BODY_VERTS;
    body.rest.resize(n); body.restN.assign(n, {0, 0, 0});
    body.b0.resize(n); body.b1.resize(n); body.w1.resize(n);
    std::vector<Vector3> raw(n);
    for (int i = 0; i < n; i++) raw[i] = {BODY_V[i * 3], BODY_V[i * 3 + 1], BODY_V[i * 3 + 2]};
    for (int t = 0; t < BODY_TRIS; t++) {
        int a = BODY_I[t * 3], b = BODY_I[t * 3 + 1], c = BODY_I[t * 3 + 2];
        Vector3 fn = Vector3CrossProduct(Vector3Subtract(raw[b], raw[a]), Vector3Subtract(raw[c], raw[a]));
        body.restN[a] = Vector3Add(body.restN[a], fn); body.restN[b] = Vector3Add(body.restN[b], fn); body.restN[c] = Vector3Add(body.restN[c], fn);
    }
    body.mesh = {};
    body.mesh.vertexCount = n;
    body.mesh.triangleCount = BODY_TRIS;
    body.mesh.vertices = (float*)MemAlloc(n * 3 * sizeof(float));
    body.mesh.normals = (float*)MemAlloc(n * 3 * sizeof(float));
    body.mesh.colors = (unsigned char*)MemAlloc(n * 4);
    body.mesh.indices = (unsigned short*)MemAlloc(BODY_TRIS * 3 * sizeof(unsigned short));
    memcpy(body.mesh.indices, BODY_I, BODY_TRIS * 3 * sizeof(unsigned short));
    for (int i = 0; i < n; i++) {
        Vector3 v = raw[i], nn = Vector3Normalize(body.restN[i]);
        body.restN[i] = nn;
        float side = v.x < 0 ? -1.0f : 1.0f, ax = fabsf(v.x);
        int s = v.x < 0 ? 0 : 1;
        bool arm = (v.y < 1.27f && ax > 0.185f) || (v.y >= 1.27f && v.y < 1.47f && ax > 0.2f);
        bool leg = !arm && v.y < 0.98f;
        // bone weights
        int b0 = 0, b1 = 0; float w = 0;
        if (arm) {
            Vector3 sh = Side(J_SHOULDER, side), el = Side(J_ELBOW, side);
            Vector3 dir = Vector3Normalize(Vector3Subtract(el, sh));
            float d = Vector3DotProduct(Vector3Subtract(v, el), dir);
            if (d > -0.05f) { b0 = 9 + s; b1 = 11 + s; w = Smooth(-0.05f, 0.05f, d); }
            else { b0 = 1; b1 = 9 + s; w = Smooth(-0.07f, 0.06f, Vector3DotProduct(Vector3Subtract(v, sh), dir)); }
        } else if (leg) {
            if (v.y > 0.6f) { b0 = 0; b1 = 3 + s; w = Smooth(0.94f, 0.7f, v.y) * Smooth(0.0f, 0.05f, ax); }
            else if (v.y > 0.2f) { b0 = 3 + s; b1 = 5 + s; w = Smooth(0.53f, 0.43f, v.y); }
            else { b0 = 5 + s; b1 = 7 + s; w = Smooth(0.13f, 0.06f, v.y); }
        } else {
            if (v.y < 1.4f) { b0 = 0; b1 = 1; w = Smooth(0.98f, 1.2f, v.y); }
            else { b0 = 1; b1 = 2; w = Smooth(1.47f, 1.56f, v.y); }
        }
        body.b0[i] = b0; body.b1[i] = b1; body.w1[i] = w;
        // clothing regions, stored as smooth fields; the shader draws each border where its field crosses 0.5
        auto F = [](float d, float k) { return (unsigned char)(Clamp(0.5f + d * k, 0, 1) * 255); };
        float r = sqrtf(v.x * v.x + (v.z + 0.01f) * (v.z + 0.01f));
        float collarY = 1.43f + 0.04f * Smooth(0.0f, -0.05f, v.z);   // the collar sits higher at the back
        float collar = fmaxf(r - (0.075f + 0.3f * fmaxf(v.z - 0.03f, 0.0f)), collarY - v.y);   // round neckline, a little lower in front
        collar = fminf(collar, 1.49f - v.y);
        float shirt = arm ? v.y - 1.21f : fminf(v.y - 1.0f, collar);
        float pants = arm ? -1.0f : 1.0f - v.y;
        float shoe = arm ? -1.0f : 0.105f - v.y;
        float hairline = 1.585f + 0.11f * Smooth(-0.03f, 0.08f, v.z);
        float hair = v.y > 1.5f ? v.y - hairline : -1.0f;
        unsigned char* c = body.mesh.colors + i * 4;
        c[0] = F(shirt, 12); c[1] = F(pants, 12); c[2] = F(shoe, 5); c[3] = F(hair, 25);
        // clothes and hair sit slightly off the skin
        float puff = 0.006f * Smooth(-0.01f, 0.01f, shirt) + 0.005f * Smooth(-0.01f, 0.01f, pants) + 0.006f * Smooth(-0.02f, 0.0f, shoe)
                   + Smooth(-0.004f, 0.035f, hair) * (0.016f + 0.012f * (Fbm3(Vector3Scale(v, 38.0f), 3, 5) - 0.5f));   // hair volume, in clumps
        body.rest[i] = BodyLocal(Vector3Add(v, Vector3Scale(nn, puff)));
    }
    UploadMesh(&body.mesh, true);
    body.model = LoadModelFromMesh(body.mesh);
    // one separate mesh per bone, for when the body breaks apart
    for (int k = 0; k < 13; k++) {
        std::vector<int> remap(n, -1), verts;
        std::vector<unsigned short> idx;
        for (int t = 0; t < BODY_TRIS; t++) {
            int votes = 0;
            for (int j = 0; j < 3; j++) { int v = BODY_I[t * 3 + j]; votes += (body.w1[v] > 0.5f ? body.b1[v] : body.b0[v]) == k; }
            if (votes < 2) continue;
            for (int j = 0; j < 3; j++) {
                int v = BODY_I[t * 3 + j];
                if (remap[v] < 0) { remap[v] = (int)verts.size(); verts.push_back(v); }
                idx.push_back((unsigned short)remap[v]);
            }
        }
        Mesh m = {};
        m.vertexCount = (int)verts.size();
        m.triangleCount = (int)idx.size() / 3;
        if (!m.triangleCount) continue;
        m.vertices = (float*)MemAlloc(verts.size() * 3 * sizeof(float));
        m.normals = (float*)MemAlloc(verts.size() * 3 * sizeof(float));
        m.colors = (unsigned char*)MemAlloc(verts.size() * 4);
        m.indices = (unsigned short*)MemAlloc(idx.size() * sizeof(unsigned short));
        Vector3 sum = {0, 0, 0};
        for (size_t j = 0; j < verts.size(); j++) {
            int v = verts[j];
            Vector3 q = body.rest[v], nn = body.restN[v];
            m.vertices[j * 3] = q.x; m.vertices[j * 3 + 1] = q.y; m.vertices[j * 3 + 2] = q.z;
            m.normals[j * 3] = nn.x; m.normals[j * 3 + 1] = nn.y; m.normals[j * 3 + 2] = nn.z;
            memcpy(m.colors + j * 4, body.mesh.colors + v * 4, 4);
            sum = Vector3Add(sum, q);
        }
        memcpy(m.indices, idx.data(), idx.size() * sizeof(unsigned short));
        UploadMesh(&m, false);
        body.parts[k] = LoadModelFromMesh(m);
        body.partCenter[k] = Vector3Scale(sum, 1.0f / verts.size());
    }
    body.ready = true;
}

static Matrix AboutJoint(Vector3 j, Matrix r) {
    return MatrixMultiply(MatrixMultiply(MatrixTranslate(-j.x, -j.y, -j.z), r), MatrixTranslate(j.x, j.y, j.z));
}

static int locShirt, locPants, locShoe, locHair;

// ---- animation ----
// Each character keeps a little state between frames, so poses blend instead of snapping.
struct AnimState {
    unsigned frame = 0;
    float air = 0, tumble = 0, crouch = 0, bank = 0, idle = 0, lastFacing = 0, lastVy = 0, freefall = 0;
    bool grounded = true, started = false;
};
static std::map<int, AnimState> anims;   // by player id; -1 is you, -2 the ghost
static unsigned animFrame = 1;

// Joint angles for one moment; index 1 is the model's +x side (the leg that leads the cycle).
struct Rig {
    float leg[2], knee[2], foot[2], arm[2], elbow[2];
    float splay, bob, twist, lean, sway, bank, headYaw, headPitch, breathe;
    float pitch;   // the whole body tipped forward (skydiving)
};
static Rig RigLerp(const Rig& a, const Rig& b, float t) {
    Rig r;
    const float* pa = (const float*)&a; const float* pb = (const float*)&b; float* pr = (float*)&r;
    for (size_t i = 0; i < sizeof(Rig) / sizeof(float); i++) pr[i] = pa[i] + (pb[i] - pa[i]) * t;
    return r;
}

static Rig AnimateRig(const Pose& p, AnimState* st) {
    AnimState tmp;
    if (!st) { tmp.air = p.grounded ? 0.0f : 1.0f; tmp.tumble = p.tumbling ? 1.0f : 0.0f; st = &tmp; }
    else if (st->frame != animFrame) {   // advance once per frame (the body is drawn twice: shadows and screen)
        float dt = fminf(GetFrameTime(), 0.1f);
        if (!st->started) { st->started = true; st->lastFacing = p.facing; st->air = p.grounded ? 0.0f : 1.0f; }
        st->frame = animFrame;
        if (p.grounded && !st->grounded && st->lastVy < -6)   // landed: absorb it in the knees
            st->crouch = fmaxf(st->crouch, Clamp(-st->lastVy / 45.0f, 0.12f, 0.55f));
        st->air += ((p.grounded ? 0.0f : 1.0f) - st->air) * fminf(1.0f, dt * (p.grounded ? 20.0f : 10.0f));
        st->tumble += ((p.tumbling ? 1.0f : 0.0f) - st->tumble) * fminf(1.0f, dt * 14.0f);
        st->crouch *= expf(-dt * 5.0f);
        float turn = dt > 0 ? atan2f(sinf(p.facing - st->lastFacing), cosf(p.facing - st->lastFacing)) / dt : 0;
        st->bank += (Clamp(-turn * 0.05f * p.amt, -0.3f, 0.3f) - st->bank) * fminf(1.0f, dt * 8.0f);
        st->idle = (p.grounded && p.amt < 0.05f) ? st->idle + dt : 0;
        bool falling = !p.grounded && !p.tumbling && p.vy < -14;   // a long fast fall: go into a skydive
        st->freefall += ((falling ? 1.0f : 0.0f) - st->freefall) * fminf(1.0f, dt * (falling ? 2.5f : 9.0f));
        st->lastFacing = p.facing; st->lastVy = p.vy; st->grounded = p.grounded;
    }

    float s = sinf(p.walk), c = cosf(p.walk), amt = p.amt, t = worldTime, still = 1 - amt;

    // on the ground: a running cycle that fades into a relaxed idle
    Rig g{};
    float shift = sinf(t * 0.45f);   // slow weight shift from foot to foot while standing
    for (int k = 0; k < 2; k++) {
        float sg = k ? 1.0f : -1.0f, ss = s * sg, cc = c * sg;
        g.leg[k] = (ss > 0 ? ss * 0.72f : ss * 0.5f) * amt;               // a longer reach forward than back
        g.knee[k] = 0.06f + (fmaxf(0.0f, cc) * 1.25f + 0.18f) * amt;      // the knee drives up as the leg swings through
        g.foot[k] = fmaxf(0.0f, -ss) * 0.45f * amt;                        // toes push off behind
        g.arm[k] = 0.05f + (ss > 0 ? -ss * 0.6f : -ss * 0.42f) * amt + sinf(t * 0.9f + k) * 0.02f * still;   // a shorter swing forward
        g.elbow[k] = 0.15f + 1.05f * amt;                                  // arms bend toward 90 degrees when running
        if ((shift > 0) == (k == 0)) g.knee[k] += fabsf(shift) * 0.12f * still;   // the resting leg relaxes
    }
    g.bob = (fabsf(s) - 0.4f) * 0.05f * amt;      // lowest at mid-stance, highest in flight
    g.twist = s * 0.16f * amt;                    // shoulders turn against the hips
    g.sway = c * 0.014f * amt + shift * 0.012f * still;
    g.lean = 0.13f * amt;
    g.breathe = sinf(t * 1.9f) * 0.007f * still;
    float look = (st->idle > 1.5f ? fminf(1.0f, (st->idle - 1.5f) / 2.0f) : 0.0f) * still;   // glance around when idle
    g.headYaw = sinf(t * 0.31f) * 0.45f * look;
    g.headPitch = sinf(t * 0.23f) * 0.08f * look;

    // in the air: tucked going up, reaching down and balancing coming down
    Rig rise{}, apex{}, fall{};
    rise.leg[1] = 0.95f; rise.knee[1] = 1.45f; rise.leg[0] = -0.25f; rise.knee[0] = 0.55f;
    apex.leg[1] = 0.6f;  apex.knee[1] = 1.1f;  apex.leg[0] = 0.05f;  apex.knee[0] = 0.75f;
    fall.leg[1] = 0.3f;  fall.knee[1] = 0.4f;  fall.leg[0] = -0.08f; fall.knee[0] = 0.28f;
    for (int k = 0; k < 2; k++) {
        rise.arm[k] = 1.8f; rise.elbow[k] = 0.5f;
        apex.arm[k] = 1.3f; apex.elbow[k] = 0.6f;
        fall.arm[k] = 0.7f; fall.elbow[k] = 0.4f;
        rise.foot[k] = apex.foot[k] = fall.foot[k] = 0.2f;
    }
    rise.splay = 0.15f; rise.lean = -0.06f;
    apex.splay = 0.55f; apex.lean = 0.02f;
    fall.splay = 0.85f; fall.lean = 0.06f;   // arms out to the sides for balance
    float a = Clamp(p.vy / 16.0f, -1.0f, 1.0f);
    Rig air = a > 0 ? RigLerp(apex, rise, a) : RigLerp(apex, fall, -a);

    // tumbling: flailing
    Rig tum{};
    float f = t * 18;
    tum.leg[1] = sinf(f) * 0.9f; tum.leg[0] = -sinf(f) * 0.9f; tum.knee[0] = tum.knee[1] = 0.6f;
    tum.arm[1] = 2.2f + sinf(f * 1.3f); tum.arm[0] = 2.2f - sinf(f * 1.1f); tum.elbow[0] = tum.elbow[1] = 0.3f; tum.splay = 0.4f;

    Rig r = RigLerp(RigLerp(g, air, st->air), tum, st->tumble);
    if (st->freefall > 0.01f) {   // skydiving: belly down and arched with arms spread, or head down in a fast dive
        Rig sky{}, dive{};
        for (int k = 0; k < 2; k++) {
            float fl = sinf(t * 13 + k * 2.1f) * 0.05f;   // limbs fluttering in the wind
            sky.leg[k] = -0.3f + fl; sky.knee[k] = 1.0f; sky.foot[k] = 0.45f;
            sky.arm[k] = 2.3f + fl; sky.elbow[k] = 1.2f;
            dive.leg[k] = 0.02f + fl * 0.5f; dive.knee[k] = 0.08f; dive.foot[k] = 0.5f;
            dive.arm[k] = 0.25f; dive.elbow[k] = 0.1f;
        }
        sky.splay = 1.15f; sky.lean = -0.25f; sky.headPitch = -0.6f; sky.pitch = 1.35f;
        dive.splay = 0.2f; dive.pitch = 2.6f; dive.headPitch = -0.3f;
        float d = Clamp((-p.vy - 45) / 15, 0, 1);   // faster than normal freefall: a head-down dive
        Rig fall = RigLerp(sky, dive, d);
        fall.bank = r.bank;
        r = RigLerp(r, fall, st->freefall);
    }
    if (st->crouch > 0.001f) {   // landing: knees and hips fold, feet stay planted
        float cr = st->crouch;
        for (int k = 0; k < 2; k++) { r.knee[k] += cr * 1.6f; r.leg[k] += cr * 0.8f; r.arm[k] += cr * 0.5f; r.elbow[k] += cr * 0.35f; }
        r.bob -= 0.85f * (1.0f - cosf(0.8f * cr)) + cr * 0.02f;
        r.lean += cr * 0.35f;
    }
    r.bank = st->bank;
    return r;
}

// Bone transforms (rest pose to body space) and the body-to-world transform.
static void PoseBones(const Pose& p, const Rig& r, Matrix* bone, Matrix& world) {
    Matrix rot = MatrixMultiply(MatrixMultiply(MatrixRotateZ(r.bank), MatrixRotateX(r.pitch)), MatrixRotateY(p.facing));   // bank into turns, tip forward to skydive
    if (p.tumbling) rot = MatrixMultiply(rot, MatrixRotate(p.tAxis, p.tAngle));
    bone[0] = MatrixRotateY(-r.twist * 0.5f);
    bone[1] = MatrixMultiply(AboutJoint(BodyLocal(J_WAIST), MatrixMultiply(MatrixRotateY(r.twist), MatrixRotateX(r.lean + r.breathe))), bone[0]);
    bone[2] = MatrixMultiply(AboutJoint(BodyLocal(J_NECK), MatrixMultiply(MatrixRotateX(-r.lean * 0.7f - r.breathe + r.headPitch),
                                                                         MatrixRotateY(r.headYaw - r.twist * 0.5f))), bone[1]);
    for (int k = 0; k < 2; k++) {
        float side = k ? 1.0f : -1.0f, lg = r.leg[k], kn = r.knee[k];
        bone[3 + k] = MatrixMultiply(AboutJoint(BodyLocal(Side(J_HIP, side)), MatrixRotateX(-lg)), bone[0]);
        bone[5 + k] = MatrixMultiply(AboutJoint(BodyLocal(Side(J_KNEE, side)), MatrixRotateX(kn)), bone[3 + k]);
        bone[7 + k] = MatrixMultiply(AboutJoint(BodyLocal(Side(J_ANKLE, side)), MatrixRotateX((lg - kn) * 0.8f + r.foot[k])), bone[5 + k]);
        bone[9 + k] = MatrixMultiply(AboutJoint(BodyLocal(Side(J_SHOULDER, side)), MatrixMultiply(MatrixRotateZ(side * r.splay), MatrixRotateX(-r.arm[k]))), bone[1]);
        bone[11 + k] = MatrixMultiply(AboutJoint(BodyLocal(Side(J_ELBOW, side)), MatrixRotateX(-r.elbow[k])), bone[9 + k]);
    }
    Vector3 root = Vector3Add(p.pos, Vector3Transform({r.sway, r.bob, 0}, MatrixRotateY(p.facing)));
    world = MatrixMultiply(rot, MatrixTranslate(root.x, root.y, root.z));
}

static void SetBodyColors(const Look& lk) {
    if (depthPass) return;
    auto Set = [](int loc, Color col) { Vector3 v = {col.r / 255.0f, col.g / 255.0f, col.b / 255.0f}; SetShaderValue(lit, loc, &v, SHADER_UNIFORM_VEC3); };
    Set(locShirt, lk.shirt); Set(locPants, lk.pants); Set(locShoe, lk.shoe); Set(locHair, lk.hair);
}

static bool SpawnBodyPieces(Vector3 pos, float facing, Vector3 vel, const Look& lk) {
    if (!body.ready) return false;
    Pose p = {pos, facing, 0, 0, 0, true, false, {1, 0, 0}, 0};
    Matrix bone[13], world;
    PoseBones(p, AnimateRig(p, nullptr), bone, world);
    for (int k = 0; k < 13; k++) {
        if (!body.parts[k].meshCount) continue;
        Piece q = {};
        q.bone = k;
        q.base = MatrixMultiply(bone[k], world);
        q.center0 = Vector3Transform(body.partCenter[k], q.base);
        q.pos = q.center0;
        Vector3 out = Vector3Subtract(q.center0, Vector3Add(pos, {0, 0.2f, 0}));
        out = Vector3Normalize({out.x + Rand(-0.4f, 0.4f), 0.5f, out.z + Rand(-0.4f, 0.4f)});
        q.vel = Vector3Add(Vector3Scale(vel, 0.4f), Vector3Scale(out, Rand(3, 7)));
        q.vel.y += Rand(5, 10);
        q.radii = {0.08f, 0.08f, 0.08f};
        q.axis = Vector3Normalize({Rand(-1, 1), Rand(-1, 1), Rand(-1, 1)});
        q.spin = Rand(-9, 9);
        q.life = RESPAWN_TIME;
        q.look = lk;
        q.color = lk.skin;
        pieces.push_back(q);
    }
    return true;
}

static void DrawBodyPiece(const Piece& q) {
    Model& m = body.parts[q.bone];
    m.materials[0].shader = depthPass ? depthSh : lit;
    SetBodyColors(q.look);
    Matrix t = MatrixMultiply(MatrixMultiply(MatrixMultiply(q.base, MatrixTranslate(-q.center0.x, -q.center0.y, -q.center0.z)),
                                             MatrixRotate(q.axis, q.ang)), MatrixTranslate(q.pos.x, q.pos.y, q.pos.z));
    DrawPart(m, t, {1, 1, 1}, q.look.skin, P_BODY, 0);
}

static void SkinBody(const Matrix* bone);
static int HoopSideOf(int animId) {   // which basketball player a character is: 0 you, then the CPUs or your online opponent
    if (animId == -1) return bb.empty() ? -1 : 0;
    if (BbOnline()) return animId == bbOppId && BbN() > 1 ? 1 : -1;
    int i = -10 - animId;
    return i >= 1 && i < BbN() && bb[i].kind == BK_CPU ? i : -1;
}
static void DunkRig(Rig& r, float t, int type) {   // two hands, a one-hand tomahawk, or a windmill
    if (t < DUNK_GATHER) {   // the gather: sink into the legs, ball at the chest
        float k = t / DUNK_GATHER;
        for (int i = 0; i < 2; i++) { r.knee[i] += 0.8f * k; r.leg[i] += 0.5f * k; r.arm[i] = 0.9f; r.elbow[i] = 1.6f; }
        r.lean += 0.35f * k;
    } else if (t < DUNK_SLAM) {   // in the air: lead knee up, back arched, the ball wound up and thrown down
        float u = (t - DUNK_GATHER) / (DUNK_SLAM - DUNK_GATHER);
        r.leg[1] = 1.3f * sinf(PI * fminf(u * 1.4f, 1)); r.knee[1] = 1.6f * sinf(PI * fminf(u * 1.2f, 1));
        r.leg[0] = -0.35f; r.knee[0] = 0.5f + 0.6f * u;
        r.lean += -0.3f * sinf(PI * u);
        if (type == 2) { r.arm[0] = 0.9f - 4.5f * u; r.elbow[0] = 0.1f; r.arm[1] = 1.4f; r.elbow[1] = 0.4f; }   // down, back, over the top
        else {
            float wind = type == 1 ? 3.9f : 3.5f;
            float a = u < 0.8f ? 0.9f + (wind - 0.9f) * (u / 0.8f) : wind - (wind - 2.5f) * ((u - 0.8f) / 0.2f);
            float el = u < 0.8f ? 1.4f : 1.4f - 1.2f * ((u - 0.8f) / 0.2f);
            r.arm[0] = a; r.elbow[0] = el;
            if (type == 0) { r.arm[1] = a; r.elbow[1] = el; } else { r.arm[1] = 1.6f; r.elbow[1] = 0.3f; }
        }
    } else {   // hanging on the rim, legs swinging
        float k = t - DUNK_SLAM, sw = sinf(k * 10) * expf(-k * 4);
        for (int i = 0; i < 2; i++) { r.arm[i] = 3.05f; r.elbow[i] = 0.25f; r.leg[i] = 0.25f + 0.45f * sw * (i ? 1.0f : 0.7f); r.knee[i] = 0.35f + 0.3f * fabsf(sw); }
        r.lean += 0.1f * sw;
    }
}
static void HoopRig(Rig& r, int s, bool air) {
    HoopSide& h = bb[s].a;
    if (h.dunkT >= 0) { DunkRig(r, h.dunkT, h.dunkType); return; }
    if (h.action == ACT_SHOOT) { float m = fminf(h.meter, 1); for (int k = 0; k < 2; k++) { r.arm[k] = 1.9f + 0.9f * m; r.elbow[k] = 1.7f - 0.6f * m; } }
    else if (h.follow > 0) { r.arm[1] = 2.9f; r.elbow[1] = 0.05f; r.arm[0] = 2.3f; r.elbow[0] = 0.6f; }
    else if (h.swipe > 0) { float k = sinf(h.swipe / 0.35f * PI); r.arm[1] = 0.5f + 1.1f * k; r.elbow[1] = 0.2f; r.twist += 0.5f * k; r.lean += 0.2f * k; }
    else if (bbHolder == s && bbState == BB_HELD) {   // dribbling low
        float lift = fabsf(2 * fmodf(h.dribble, 1) - 1);
        r.arm[0] = 0.25f + 0.35f * lift; r.elbow[0] = 0.5f + 0.4f * lift;
        r.lean += 0.12f;
        for (int k = 0; k < 2; k++) r.knee[k] += 0.15f;
    } else if (bbState == BB_HELD && bbHolder >= 0 && bb[bbHolder].team != bb[s].team) {   // guarding: knees bent, hands up; arms high in the air
        for (int k = 0; k < 2; k++) {
            r.arm[k] = air ? 2.9f : 1.25f; r.elbow[k] = air ? 0.1f : 0.7f;
            if (!air) { r.knee[k] += 0.35f; r.leg[k] += 0.2f; }
        }
        if (!air) r.lean += 0.15f;
    } else if (air) for (int k = 0; k < 2; k++) { r.arm[k] = 2.8f; r.elbow[k] = 0.3f; }   // up for the rebound
}
static void DrawBasketball(Vector3 at, float spin) {   // orange with dark seams
    Matrix rot = MatrixRotateXYZ({spin, spin * 0.6f, 0});
    Ellipsoid(at, {BB_R, BB_R, BB_R}, {222, 104, 38, 255}, P_RUBBER, rot);
    if (depthPass) return;
    Ellipsoid(at, {BB_R * 1.012f, BB_R * 1.012f, 0.007f}, {30, 20, 16, 255}, P_RUBBER, rot);
    Ellipsoid(at, {0.007f, BB_R * 1.012f, BB_R * 1.012f}, {30, 20, 16, 255}, P_RUBBER, rot);
}
static void DrawFace(const Matrix* bone, Matrix world, const Look& lk);
static void DrawCharacter(const Pose& p, const Look& lk, int animId, int mode) {
    Matrix bone[13], world;
    Rig r = AnimateRig(p, &anims[animId]);
    if (mode == SKI) {   // skiing stance: knees and hips bent, leaning forward, arms out front
        for (int k = 0; k < 2; k++) { r.knee[k] += 0.55f; r.leg[k] += 0.3f; r.arm[k] = 0.45f; r.elbow[k] = 0.7f; r.foot[k] = 0; }
        r.lean += 0.22f; r.splay = 0.25f; r.twist = 0; r.headYaw = 0;
    } else if (IsThrowGame(mode) && animId == -1) {   // winding up over the shoulder, then the throw
        if (throwCharging) { r.arm[0] = 2.7f; r.elbow[0] = 1.3f; r.twist = -0.4f; }
        else if (throwSwing > 0) { float t = 1 - throwSwing; r.arm[0] = 2.7f - 2.4f * t; r.elbow[0] = 1.3f * (1 - t); r.twist = -0.4f + 0.9f * t; }
    } else if (mode == BASKETBALL && HoopSideOf(animId) >= 0) {
        HoopRig(r, HoopSideOf(animId), !p.grounded);
    } else if (mode == GOLF) {   // addressing the ball, and the swing: back, through, follow-through
        for (int k = 0; k < 2; k++) { r.knee[k] += 0.25f; r.leg[k] += 0.12f; r.arm[k] = 0.55f; r.elbow[k] = 0.15f; }
        r.lean += 0.35f; r.splay = 0.0f; r.headYaw = 0;
        if (animId == -1 && golfSwing > 0) {
            float t = 1 - golfSwing;
            float turn = t < 0.35f ? -1.3f * (t / 0.35f) : -1.3f + 2.6f * fminf(1.0f, (t - 0.35f) / 0.25f);
            r.twist = turn * 0.6f;
            for (int k = 0; k < 2; k++) r.arm[k] = 0.55f + fabsf(turn) * 0.8f;
        }
    }
    PoseBones(p, r, bone, world);
    if (body.ready) {
        SkinBody(bone);
        body.model.materials[0].shader = depthPass ? depthSh : lit;
        SetBodyColors(lk);
        DrawPart(body.model, world, {1, 1, 1}, lk.skin, P_BODY, 0);
    }
    DrawFace(bone, world, lk);
    if (mode == SKI) {   // skis, lying along the slope and pointing where the skier faces
        Vector3 n = GroundNormal(SKI, p.pos.x, p.pos.z);
        Vector3 hd = {sinf(p.facing), 0, cosf(p.facing)};
        Vector3 Z = Vector3Normalize(Vector3Subtract(hd, Vector3Scale(n, Vector3DotProduct(hd, n)))), X = Vector3CrossProduct(n, Z);
        Matrix rot = MatrixIdentity();
        rot.m0 = X.x; rot.m1 = X.y; rot.m2 = X.z; rot.m4 = n.x; rot.m5 = n.y; rot.m6 = n.z; rot.m8 = Z.x; rot.m9 = Z.y; rot.m10 = Z.z;
        for (int k = 0; k < 2; k++) {
            float side = k ? 1.0f : -1.0f;
            Vector3 ankle = Vector3Transform(BodyLocal(Side(J_ANKLE, side)), MatrixMultiply(bone[7 + k], world));
            Vector3 at = Vector3Add(Vector3Subtract(ankle, Vector3Scale(n, 0.1f)), Vector3Scale(Z, 0.12f));
            Ellipsoid(at, {0.05f, 0.012f, 0.85f}, k ? Color{230, 60, 40, 255} : Color{230, 60, 40, 255}, P_PLASTIC, rot);
        }
    }
    if (mode == BASKETBALL && HoopSideOf(animId) >= 0 && bbHolder == HoopSideOf(animId) && bbState == BB_HELD) {   // the ball in the hands, or bouncing
        HoopSide& h = bb[HoopSideOf(animId)].a;
        Vector3 wl = Vector3Transform(BodyLocal(Side(J_WRIST, -1)), MatrixMultiply(bone[11], world));
        Vector3 wr = Vector3Transform(BodyLocal(Side(J_WRIST, 1)), MatrixMultiply(bone[12], world));
        Vector3 el = Vector3Transform(BodyLocal(Side(J_ELBOW, -1)), MatrixMultiply(bone[11], world));
        Vector3 fwd = {sinf(p.facing), 0, cosf(p.facing)}, ball;
        bool oneHand = h.dunkT >= DUNK_GATHER && h.dunkType != 0;
        if (oneHand) ball = Vector3Add(wl, Vector3Scale(Vector3Normalize(Vector3Subtract(wl, el)), 0.16f));   // palming it
        else if (h.action == ACT_SHOOT || h.dunkT >= 0) ball = Vector3Add(Vector3Scale(Vector3Add(wl, wr), 0.5f), Vector3Add({0, BB_R * 0.6f, 0}, Vector3Scale(fwd, 0.08f)));
        else {
            float lift = fabsf(2 * fmodf(h.dribble, 1) - 1), fl = CourtTop() + BB_R;
            Vector3 hand = Vector3Add(wl, Vector3Scale(fwd, 0.06f));
            ball = {hand.x, fl + (hand.y - BB_R - fl) * lift, hand.z};
        }
        DrawBasketball(ball, h.dribble * 4);
    }
    if (mode == GOLF && animId == -1) {   // the club: from the hands down to the ball, swung around with the body
        Vector3 hands = Vector3Scale(Vector3Add(Vector3Transform(BodyLocal(Side(J_WRIST, -1)), MatrixMultiply(bone[11], world)),
                                                Vector3Transform(BodyLocal(Side(J_WRIST, 1)), MatrixMultiply(bone[12], world))), 0.5f);
        Vector3 to = Vector3Normalize(Vector3Subtract(Vector3Add(golfRest, {0, 0.05f, 0}), hands));
        if (golfSwing > 0) {
            float t = 1 - golfSwing, turn = t < 0.35f ? -1.3f * (t / 0.35f) : -1.3f + 2.6f * fminf(1.0f, (t - 0.35f) / 0.25f);
            to = Vector3RotateByAxisAngle(to, {sinf(p.facing), 0, cosf(p.facing)}, -turn * 1.2f);
        }
        Vector3 head = Vector3Add(hands, Vector3Scale(to, 1.05f));
        Capsule(hands, head, 0.014f, 0.01f, {60, 60, 66, 255}, P_METAL);
        Ellipsoid(head, {0.05f, 0.035f, 0.035f}, {180, 180, 186, 255}, P_METAL);
    }
}

// Bend the body mesh into the pose given by the bone transforms.
static void SkinBody(const Matrix* bone) {
    float* vp = body.mesh.vertices;
    float* np = body.mesh.normals;
    for (int i = 0; i < BODY_VERTS; i++) {
        const Matrix& A = bone[body.b0[i]];
        const Matrix& B = bone[body.b1[i]];
        float w = body.w1[i], u = 1 - w;
        Vector3 v = body.rest[i], nn = body.restN[i];
        Vector3 pa = Vector3Transform(v, A), pb = Vector3Transform(v, B);
        Vector3 na = {A.m0 * nn.x + A.m4 * nn.y + A.m8 * nn.z, A.m1 * nn.x + A.m5 * nn.y + A.m9 * nn.z, A.m2 * nn.x + A.m6 * nn.y + A.m10 * nn.z};
        Vector3 nb = {B.m0 * nn.x + B.m4 * nn.y + B.m8 * nn.z, B.m1 * nn.x + B.m5 * nn.y + B.m9 * nn.z, B.m2 * nn.x + B.m6 * nn.y + B.m10 * nn.z};
        vp[i * 3] = pa.x * u + pb.x * w; vp[i * 3 + 1] = pa.y * u + pb.y * w; vp[i * 3 + 2] = pa.z * u + pb.z * w;
        np[i * 3] = na.x * u + nb.x * w; np[i * 3 + 1] = na.y * u + nb.y * w; np[i * 3 + 2] = na.z * u + nb.z * w;
    }
    UpdateMeshBuffer(body.mesh, 0, vp, BODY_VERTS * 3 * sizeof(float), 0);
    UpdateMeshBuffer(body.mesh, 2, np, BODY_VERTS * 3 * sizeof(float), 0);
    body.model.meshes[0] = body.mesh;
}

// A glowing see-through copy of the body, for the best-run ghost.
static void DrawGhost(const Pose& p) {
    if (!body.ready) return;
    Matrix bone[13], world;
    PoseBones(p, AnimateRig(p, &anims[-2]), bone, world);
    SkinBody(bone);
    body.model.materials[0].shader = lit;
    DrawPart(body.model, world, {1, 1, 1}, {90, 200, 255, 255}, P_GHOST, 0);
}

// Eyes, eyelids, eyebrows and lips, following the head.
static void DrawFace(const Matrix* bone, Matrix world, const Look& lk) {
    // eyes and eyebrows follow the head
    Matrix head = MatrixMultiply(bone[2], world);
    Matrix headRot = head; headRot.m12 = headRot.m13 = headRot.m14 = 0;
    auto Hd = [&](float x, float y, float z) { return Vector3Transform(BodyLocal({x, y, z}), head); };
    Color white = {236, 234, 228, 255}, iris = {78, 56, 36, 255}, dark = {14, 12, 12, 255};
    for (int k = -1; k <= 1; k += 2) {
        float x = 0.031f * k;
        Ellipsoid(Hd(x, 1.648f, 0.087f), {0.0118f, 0.0098f, 0.009f}, white, P_EYE, headRot);
        Ellipsoid(Hd(x, 1.648f, 0.0948f), {0.0056f, 0.0056f, 0.0022f}, iris, P_EYE, headRot);
        Ellipsoid(Hd(x, 1.648f, 0.0966f), {0.0026f, 0.0026f, 0.0008f}, dark, P_EYE, headRot);
        Ellipsoid(Hd(x, 1.6575f, 0.0885f), {0.0132f, 0.0048f, 0.0088f}, lk.skin, P_SKIN, headRot);   // upper lid
        Ellipsoid(Hd(x * 1.05f, 1.671f, 0.092f), {0.019f, 0.0036f, 0.006f}, lk.hair, P_HAIR,
                  MatrixMultiply(MatrixRotateZ(-k * 0.12f), headRot));                                // brow
    }
    Ellipsoid(Hd(0, 1.578f, 0.095f), {0.018f, 0.0045f, 0.0065f}, Mix(lk.skin, {150, 70, 70, 255}, 0.45f), P_SKIN, headRot);   // lips
}

struct RemoteView { int id; Pose pose; Look look; bool dead, finished; int checkpoint, deaths; float time; std::string name; int level = -1; };
static std::vector<RemoteView> remoteViews;

// Basketball online: pair up with another player on the court, trade arms and the game, send a steal attempt.
static void BbNetFrame(float frame) {
    if (!client || pl.level != BASKETBALL) {
        if (client) client->hoops.clear();
        if (pl.level != BASKETBALL) { bbOppId = -1; bbOppName = "CPU"; }
        return;
    }
    const RemoteView* opp = nullptr;   // the opponent: the lowest id of the others on the court
    for (auto& r : remoteViews) if (r.level == BASKETBALL && !r.dead && (!opp || r.id < opp->id)) opp = &r;
    int id = opp ? opp->id : -1;
    int myId = client->myId;
    if (id != bbOppId && myId >= 0) {
        bbOppId = id;
        bbSeq = 0;
        pl.finished = false; pl.time = 0;
        if (id >= 0) {
            bbOppName = opp->name;
            if (myId < id) { bbGame = (uint8_t)(std::max(bbGame, bbLatestGame) + 1); BbNewGame(0); }
            else { BbNewGame(1); bbWaitingHost = true; }
            OwPopup(TextFormat("1 on 1 vs %s", bbOppName.c_str()));
        } else {
            bbOppName = "CPU";
            BbNewGame(0);
            OwPopup("Your opponent left: playing the CPU");
        }
    }
    if (bbOppId < 0) { client->hoops.clear(); return; }
    Baller& rb = bb[1];
    Vector3 np = {opp->pose.pos.x, opp->pose.pos.y - pl.half.y, opp->pose.pos.z};
    if (frame > 0) rb.vel = Vector3Lerp(rb.vel, Vector3Scale(Vector3Subtract(np, rb.pos), 1 / frame), 0.3f);
    rb.pos = np; rb.jumpY = 0; rb.facing = opp->pose.facing; rb.grounded = opp->pose.grounded;
    uint8_t lo = (uint8_t)std::min(myId, bbOppId), hi = (uint8_t)std::max(myId, bbOppId);
    auto sideOf = [&](uint8_t pid) { return pid == 255 ? -1 : pid == myId ? 0 : 1; };
    auto idOf = [&](int side) { return (uint8_t)(side < 0 ? 255 : side == 0 ? myId : bbOppId); };
    for (auto& m : client->hoops) {
        if (m.from != bbOppId || m.lo != lo || m.hi != hi) continue;
        if (m.kind == net::HOOP_STEAL) { if (BbAuthority() && !pl.finished && !bbWaitingHost) BbTrySteal(1, 0.3f); continue; }
        HoopSide& o = bb[1].a;
        o.action = m.action; o.meter = m.meter; o.dunkT = m.dunkT; o.dunkType = m.dunkType; o.swipe = m.swipe;
        if (m.kind != net::HOOP_GAME) continue;
        bbLatestGame = m.game;
        if (m.game != bbGame) {   // the host started a new game
            if (pl.finished) continue;
            bbGame = m.game; bbSeq = 0;
            BbNewGame(sideOf(m.holder) == 0 ? 0 : 1);
        }
        if (m.seq <= bbSeq) continue;
        bbSeq = m.seq; bbWaitingHost = false;
        int myOld = (int)miniScore, oppOld = bbOppScore;
        bbHolder = sideOf(m.holder); bbOwner = sideOf(m.owner); bbCheckTo = std::max(0, sideOf(m.checkTo));
        bbState = m.state; bbNeedClear = m.needClear != 0; bbPts = m.pts;
        bbBall = {m.bx, m.by, m.bz}; bbVel = {m.vx, m.vy, m.vz};
        bbShotClock = m.shotClock; bbGameClock = m.gameClock; bbWait = m.wait;
        miniScore = myId == lo ? m.scoreLo : m.scoreHi;
        bbOppScore = myId == lo ? m.scoreHi : m.scoreLo;
        if ((int)miniScore > myOld) OwPopup(TextFormat("Bucket!  +%d", (int)miniScore - myOld));
        if (bbOppScore > oppOld) { OwPopup(TextFormat("%s scores  +%d", bbOppName.c_str(), bbOppScore - oppOld)); bbStreak = 0; }
        if (m.checkSeq != bbCheckSeq) { bbCheckSeq = m.checkSeq; BbPlaceForCheck(bbHolder == 0 ? 0 : 1); }
        if (m.fbSeq != bbFbSeen) {
            bbFbSeen = m.fbSeq;
            snprintf(bbFeedback, sizeof bbFeedback, "%s", m.fb);
            bbFeedbackColor = {m.fbColor[0], m.fbColor[1], m.fbColor[2], m.fbColor[3]};
            bbFeedbackT = 1.6f;
        }
        if (o.dunkT >= 0 && o.dunkT > DUNK_SLAM - 0.05f && bbFlexT > 1.0f && bbState == BB_SHOT) bbFlexT = 0;
    }
    client->hoops.clear();
    net::HoopMsg m = {};
    m.lo = lo; m.hi = hi; m.game = bbGame;
    HoopSide& me = bb[0].a;
    m.action = (uint8_t)me.action; m.meter = me.meter; m.dunkT = me.dunkT; m.dunkType = (uint8_t)me.dunkType; m.swipe = me.swipe;
    if (bbStealSend) { bbStealSend = false; m.kind = net::HOOP_STEAL; client->SendHoop(m); }
    bbSendT -= frame;
    if (bbSendT > 0) return;
    bbSendT = 0.05f;
    if (BbAuthority() && !bbWaitingHost) {
        m.kind = net::HOOP_GAME; m.seq = ++bbSeq;
        m.holder = idOf(bbHolder); m.owner = idOf(bbOwner); m.checkTo = idOf(bbCheckTo);
        m.state = (uint8_t)bbState; m.needClear = bbNeedClear; m.pts = (uint8_t)bbPts;
        m.scoreLo = (uint8_t)(myId == lo ? (int)miniScore : bbOppScore); m.scoreHi = (uint8_t)(myId == lo ? bbOppScore : (int)miniScore);
        m.checkSeq = bbCheckSeq; m.fbSeq = bbFbSeq;
        m.bx = bbBall.x; m.by = bbBall.y; m.bz = bbBall.z; m.vx = bbVel.x; m.vy = bbVel.y; m.vz = bbVel.z;
        m.shotClock = bbShotClock; m.gameClock = bbGameClock; m.wait = bbWait;
        m.fbColor[0] = bbFeedbackColor.r; m.fbColor[1] = bbFeedbackColor.g; m.fbColor[2] = bbFeedbackColor.b; m.fbColor[3] = bbFeedbackColor.a;
        snprintf(m.fb, sizeof m.fb, "%s", bbFeedback);
        bbLastAuth = m; bbResendT = 0.6f;
    } else if (bbResendT > 0) {   // just handed the ball over: repeat the last word in case it was lost
        bbResendT -= 0.05f;
        net::HoopMsg again = bbLastAuth;
        again.action = m.action; again.meter = m.meter; again.dunkT = m.dunkT; again.dunkType = m.dunkType; again.swipe = m.swipe;
        m = again;
    } else m.kind = net::HOOP_ARMS;
    client->SendHoop(m);
}

// The volcano's smoke: soft puffs that rise from the crater, swell, drift with the wind and fade.
static void DrawVolcanoSmoke() {
    Vector3 top = {VOLCANO_POS.x, VOLCANO_POS.y + VOLCANO_SCALE.y * 0.93f, VOLCANO_POS.z};
    const int N = 22;
    for (int i = N - 1; i >= 0; i--) {
        float k = fmodf(worldTime * 0.018f + i / (float)N, 1.0f);
        float rad = 14 + k * 70;
        Vector3 at = {top.x - k * 140 + sinf(i * 2.3f) * 10, top.y + k * 230, top.z + k * 60 + cosf(i * 1.7f) * 10};
        float fade = Clamp(k / 0.08f, 0, 1) * (1 - k);
        Ellipsoid(at, {rad, rad * 0.8f, rad}, {80, 76, 74, (unsigned char)(255 * fade)}, P_SMOKE);
    }
}

static Pose MyPose() {
    float amt = pl.level == SKI || pl.level == GOLF || IsThrowGame(pl.level) ? 0.0f : fminf(1.0f, Vector2Length({pl.vel.x - pl.groundVel.x, pl.vel.z - pl.groundVel.z}) / WALK);
    return {pl.pos, pl.facing, pl.walk, amt,
            pl.vel.y, pl.grounded, pl.tumble > 0, pl.tumbleAxis, pl.tumbleAngle};
}

static void DrawScene(bool withCharacter) {
    Box({0, -12, 700}, {3400, 1, 2600}, WHITE, 0, P_LAVA);
    for (auto& t : terrain) {   // ground of the open world, golf island and ski mountain: near chunks only for shadows
        float d = Vector2Distance({t.centre.x, t.centre.z}, {pl.pos.x, pl.pos.z});
        if (d > (depthPass ? 110.0f : 650.0f)) continue;
        DrawPart(t.model, MatrixIdentity(), {1, 1, 1}, {255, 255, 255, 255}, t.pattern, 0);
    }
    if (Vector2Distance({pl.pos.x, pl.pos.z}, {SKI_CX, SKI_CZ}) < 700) {   // slalom gates and the finish banner
        for (auto& g : gates) {
            Color c = g.state == 1 ? Color{90, 230, 120, 255} : g.state == 2 ? Color{120, 120, 120, 255} : (g.u > 0 ? Color{220, 40, 40, 255} : Color{40, 90, 220, 255});
            for (float side : {-2.0f, 2.0f}) {
                float x = SKI_CX + g.u + side, z = SKI_CZ + g.v, h = SkiHeight(x, z);
                Box({x, h + 0.9f, z}, {0.07f, 1.8f, 0.07f}, c, 0, P_PLASTIC);
                Box({x - side * 0.3f, h + 1.45f, z}, {0.6f, 0.5f, 0.02f}, c, 0, P_FABRIC);
            }
        }
        float fz = SKI_CZ + 250, fh = SkiHeight(SKI_CX, fz);
        for (float side : {-14.0f, 14.0f}) Box({SKI_CX + side, fh + 2.5f, fz}, {0.4f, 5, 0.4f}, {235, 235, 235, 255}, 0, P_METAL);
        for (int k = 0; k < 14; k++)
            Box({SKI_CX - 13 + k * 2.0f, fh + 5, fz}, {2.0f, 0.8f, 0.2f}, k % 2 ? Color{24, 24, 26, 255} : Color{240, 240, 240, 255}, 0, P_PLASTIC);
    }
    if (Vector2Distance({pl.pos.x, pl.pos.z}, {GOLF_CX, GOLF_CZ}) < 600) {   // golf: cups and flags, the ball, the aiming line
        for (int i = 0; i < 3; i++) {
            GolfHole& g = golfHoles[i];
            Vector3 cup = {GOLF_CX + g.cup.x, g.greenH, GOLF_CZ + g.cup.y};
            if (!depthPass) Ellipsoid(Vector3Add(cup, {0, 0.005f, 0}), {0.3f, 0.01f, 0.3f}, {10, 10, 10, 255}, P_PLASTIC);
            Box(Vector3Add(cup, {0, 1.6f, 0}), {0.05f, 3.2f, 0.05f}, {240, 240, 240, 255}, 0, P_PLASTIC);
            float wave = sinf(worldTime * 3 + i) * 0.15f;
            Box(Vector3Add(cup, {0.42f, 2.9f, 0}), {0.8f, 0.5f, 0.03f}, i == golfHole ? Color{230, 40, 40, 255} : Color{240, 200, 60, 255}, wave, P_FABRIC);
        }
        if (pl.level == GOLF) {
            Ellipsoid(golfBall, {BALL_R, BALL_R, BALL_R}, {245, 245, 245, 255}, P_PLASTIC);
            if (!depthPass && !golfMoving && !golfHoled) {   // where the shot will go at this power
                float power = golfCharging ? golfCharge : 0.6f;
                float loft = golfClub == 0 ? 28 * DEG2RAD : 0, speed = (golfClub == 0 ? 42.0f : 9.0f) * power;
                Vector3 v = {sinf(golfAimYaw) * cosf(loft) * speed, sinf(loft) * speed, cosf(golfAimYaw) * cosf(loft) * speed};
                Vector3 b = golfBall;
                for (int k = 0; k < 90; k++) {
                    for (int sub = 0; sub < 4; sub++) {
                        v.y -= GOLF_G / 120.0f;
                        b = Vector3Add(b, Vector3Scale(v, 1 / 120.0f));
                    }
                    if (golfClub == 1) b.y = GolfHeight(b.x, b.z) + BALL_R;
                    if (b.y < GolfHeight(b.x, b.z)) break;
                    if (k % 2 == 0) Ellipsoid(b, {0.05f, 0.05f, 0.05f}, {255, 255, 255, 255}, P_GLOW);
                    if (golfClub == 1 && k > speed * 2) break;
                }
            }
        }
    }
    for (auto& t : trees) {   // pines: a trunk and three tapering tiers of needles
        float d = Vector2Distance({t.base.x, t.base.z}, {pl.pos.x, pl.pos.z});
        if (d > (depthPass ? 60.0f : 260.0f)) continue;
        Vector3 top = Vector3Add(t.base, {0, t.h, 0});
        Capsule(t.base, Vector3Add(t.base, {0, t.h * 0.45f, 0}), t.r, t.r * 0.7f, {92, 64, 44, 255}, P_WOOD);
        for (int k = 0; k < 3; k++) {
            float y0 = t.h * (0.22f + k * 0.24f), y1 = fminf(t.h, y0 + t.h * (0.48f - k * 0.08f));
            float rad = t.h * (0.27f - k * 0.06f);
            Vector3 a = Vector3Add(t.base, {0, y0, 0}), b = Vector3Add(t.base, {0, y1, 0});
            Matrix m = MatrixMultiply(MatrixScale(rad, y1 - y0, rad), MatrixTranslate((a.x + b.x) / 2, (a.y + b.y) / 2, (a.z + b.z) / 2));
            DrawPart(tube, m, {rad, y1 - y0, rad}, t.leaves, P_LEAVES, 0, 0.04f);
        }
        (void)top;
    }
    for (auto& b : boulders) {
        float d = Vector2Distance({b.pos.x, b.pos.z}, {pl.pos.x, pl.pos.z});
        if (d > (depthPass ? 60.0f : 320.0f)) continue;
        Matrix m = MatrixMultiply(MatrixMultiply(MatrixScale(b.r, b.r * 0.8f, b.r), MatrixRotateY(b.yaw)), MatrixTranslate(b.pos.x, b.pos.y, b.pos.z));
        DrawPart(rockModels[b.model], m, {b.r, b.r, b.r}, {104, 96, 88, 255}, P_CLIFF, 0);
    }
    if (!depthPass)
        for (auto& o : orbs) {
            if (o.respawn > 0 || Vector3Distance(o.pos, pl.pos) > 350) continue;
            float bob = sinf(worldTime * 2 + o.pos.x) * 0.25f, pulse = 0.85f + 0.15f * sinf(worldTime * 5 + o.pos.z);
            Ellipsoid(Vector3Add(o.pos, {0, bob, 0}), {0.6f, 0.6f, 0.6f}, {(unsigned char)(170 * pulse), 240, 255, 255}, P_GLOW);
            Ellipsoid(Vector3Add(o.pos, {0, bob, 0}), {1.1f, 1.1f, 1.1f}, {40, 110, 170, 255}, P_GLOW);
        }
    // ---- creative blocks ----
    if (Vector2Distance({pl.pos.x, pl.pos.z}, {vox::ORIGIN.x + vox::NX / 2, vox::ORIGIN.z + vox::NZ / 2}) < (depthPass ? 90.0f : 400.0f))
        for (auto& row : vox::chunks)
            for (auto& ch : row)
                if (ch.has) {
                    ch.model.materials[0].shader = depthPass ? depthSh : lit;
                    DrawPart(ch.model, MatrixIdentity(), {1, 1, 1}, WHITE, P_VOXEL, 0);
                }
    // ---- minigame props ----
    if (pl.level == LAVA_RISE) {   // the rising lava
        float top = lavaRiseY, h = top + 12;
        if (h > 0.1f) Box({LAVA_X, top - h / 2, MINI_Z}, {30, h, 30}, WHITE, 0, P_LAVA);
    }
    if (!depthPass && Vector2Distance({pl.pos.x, pl.pos.z}, {SKY_X, MINI_Z}) < 500) {
        for (size_t i = 0; i < skyRings.size(); i++) {   // rings of light to fall through
            Color c = skyRingHit[i] ? Color{90, 230, 120, 255} : Color{120, 220, 255, 255};
            for (int k = 0; k < 28; k++) {
                float a = k * 2 * PI / 28;
                Ellipsoid(Vector3Add(skyRings[i], {cosf(a) * 4.5f, 0, sinf(a) * 4.5f}), {0.3f, 0.3f, 0.3f}, c, P_GLOW);
            }
        }
        Vector3 pc = plats[skyPad].pos;
        float pt = pc.y + plats[skyPad].size.y * 0.5f;
        for (int k = 0; k < 4; k++) {   // landing target
            float r = 6.5f - k * 1.6f;
            Ellipsoid({pc.x, pt + 0.005f + k * 0.004f, pc.z}, {r, 0.01f, r}, k % 2 ? Color{240, 240, 240, 255} : Color{220, 40, 40, 255}, P_PLASTIC);
        }
    }
    if (Vector2Distance({pl.pos.x, pl.pos.z}, {THROW_X, MINI_Z}) < 300) {
        Vector3 tc = plats[targetPlat].pos;
        float tt = tc.y + plats[targetPlat].size.y * 0.5f;
        if (!depthPass)
            for (int k = 0; k < 4; k++) {
                float r = k == 0 ? 4.8f : k == 1 ? 3.5f : k == 2 ? 2.0f : 0.8f;
                Color c = k == 3 ? Color{255, 210, 60, 255} : k % 2 ? Color{240, 240, 240, 255} : Color{220, 40, 40, 255};
                Ellipsoid({tc.x, tt + 0.005f + k * 0.004f, tc.z}, {r, 0.01f, r}, c, P_PLASTIC);
            }
        if (pl.level == TARGET_THROW) {
            if (throwFlying) Ellipsoid(throwBall, {0.15f, 0.15f, 0.15f}, {255, 110, 160, 255}, P_PLASTIC);
            if (!depthPass && !throwFlying && throwWait <= 0 && !pl.finished) {   // where the throw will go
                float power = throwCharging ? throwCharge : 0.5f, loft = 35 * DEG2RAD, sp = 9 + power * 20;
                Vector3 v = {sinf(throwAimYaw) * cosf(loft) * sp, sinf(loft) * sp, cosf(throwAimYaw) * cosf(loft) * sp};
                Vector3 b = Vector3Add(pl.pos, {0, 0.7f, 0});
                for (int k = 0; k < 60; k++) {
                    for (int sub = 0; sub < 4; sub++) { v.y -= GOLF_G / 120.0f; b = Vector3Add(b, Vector3Scale(v, 1 / 120.0f)); }
                    if (b.y < tt - 2) break;
                    if (k % 2 == 0) Ellipsoid(b, {0.05f, 0.05f, 0.05f}, {255, 255, 255, 255}, P_GLOW);
                }
            }
        }
    }
    // ---- the second row of minigames ----
    if (pl.level == METEOR && !depthPass) {
        float top = plats[levels[METEOR].startPlat].pos.y + 0.5f;
        for (auto& m : meteors) {   // a warning circle that grows as the meteor comes down, and the meteor itself
            float k = Clamp(1 - (m.y - top) / 70, 0, 1), pulse = 0.6f + 0.4f * sinf(worldTime * 18);
            Ellipsoid({m.target.x, top + 0.02f, m.target.z}, {2.0f * k + 0.3f, 0.01f, 2.0f * k + 0.3f}, {(unsigned char)(255 * pulse), 40, 30, 255}, P_GLOW);
            Ellipsoid({m.target.x, m.y, m.target.z}, {0.9f, 0.9f, 0.9f}, {255, 60, 20, 255}, P_MAGMA);
            Ellipsoid({m.target.x, m.y + 2.2f, m.target.z}, {0.5f, 2.2f, 0.5f}, {255, 140, 40, 255}, P_GLOW);
        }
    }
    if (pl.level == COIN_RUSH)
        for (auto& c : coins) {
            Matrix spin = MatrixRotateY(worldTime * 3 + c.x);
            Ellipsoid(Vector3Add(c, {0, sinf(worldTime * 2 + c.z) * 0.15f, 0}), {0.45f, 0.45f, 0.08f}, {255, 205, 60, 255}, P_GOLD, spin);
        }
    if (Vector2Distance({pl.pos.x, pl.pos.z}, {HOOP_X, MINI_Z2}) < 300) {   // the hoop's rim and net
        float flex = bbFlexT < 1.5f ? -0.12f * expf(-bbFlexT * 5) * cosf(bbFlexT * 26) : 0;   // the rim shakes after a dunk
        for (int k = 0; k < 20; k++) {
            float a = k * 2 * PI / 20, ry = hoopRim.y + flex * (0.5f - 0.5f * sinf(a));
            Ellipsoid({hoopRim.x + cosf(a) * 0.45f, ry, hoopRim.z + sinf(a) * 0.45f}, {0.05f, 0.05f, 0.05f}, {240, 90, 30, 255}, P_METAL);
            if (!depthPass) Capsule({hoopRim.x + cosf(a) * 0.45f, ry, hoopRim.z + sinf(a) * 0.45f},
                                    {hoopRim.x + cosf(a) * 0.28f, hoopRim.y - 0.45f + flex * 1.6f, hoopRim.z + sinf(a) * 0.28f}, 0.01f, 0.01f, {245, 245, 245, 255}, P_FABRIC);
        }
        if (!depthPass) Box({hoopRim.x, hoopRim.y + 0.3f, hoopRim.z + 0.7f}, {0.6f, 0.45f, 0.02f}, {220, 60, 40, 255}, 0, P_PLASTIC);   // square on the board
        if (!depthPass) {   // the court's markings: the paint, the free-throw circle, the three-point arc, half court
            float y = CourtTop() + 0.006f, cx = hoopRim.x, rz = hoopRim.z, base = rz + 2, half = rz - 14;
            Color L = {245, 245, 240, 255};
            auto line = [&](float x0, float z0, float x1, float z1) {
                float len = Vector2Distance({x0, z0}, {x1, z1});
                Box({(x0 + x1) / 2, y, (z0 + z1) / 2}, {0.08f, 0.012f, len + 0.04f}, L, atan2f(x1 - x0, z1 - z0), P_PLASTIC);
            };
            auto arc = [&](float ox, float oz, float rad, float a0, float a1, int n) {
                for (int k = 0; k < n; k++) {
                    float b0 = a0 + (a1 - a0) * k / n, b1 = a0 + (a1 - a0) * (k + 1) / n;
                    line(ox + sinf(b0) * rad, oz - cosf(b0) * rad, ox + sinf(b1) * rad, oz - cosf(b1) * rad);
                }
            };
            Box({cx, y - 0.002f, base - 2.9f}, {4.9f, 0.01f, 5.8f}, {40, 70, 150, 255}, 0, P_WOOD);   // the paint
            line(cx - 7.95f, half, cx - 7.95f, base); line(cx + 7.95f, half, cx + 7.95f, base);
            line(cx - 7.95f, base - 0.05f, cx + 7.95f, base - 0.05f); line(cx - 7.95f, half + 0.05f, cx + 7.95f, half + 0.05f);
            line(cx - 2.45f, base, cx - 2.45f, base - 5.8f); line(cx + 2.45f, base, cx + 2.45f, base - 5.8f);
            line(cx - 2.45f, base - 5.8f, cx + 2.45f, base - 5.8f);
            arc(cx, base - 5.8f, 1.8f, -PI / 2, PI / 2, 14);
            float a3 = asinf(6.6f / 6.75f);
            arc(cx, rz, 6.75f, -a3, a3, 40);
            for (float sx : {-6.6f, 6.6f}) line(cx + sx, rz - 6.75f * cosf(a3), cx + sx, base);
            arc(cx, half, 1.8f, PI / 2, 3 * PI / 2, 14);
            arc(cx, rz, 1.25f, -PI / 2, PI / 2, 10);   // the restricted area
        }
    }
    if (pl.level == BASKETBALL) {   // the ball when nobody holds it, the CPU players, and a ring under the teammate you would pass to
        if (bbState != BB_HELD) DrawBasketball(bbBall, bbSpin);
        for (int i = 1; i < BbN(); i++) {
            Baller& b = bb[i];
            if (b.kind != BK_CPU) continue;
            Pose dp = {{b.pos.x, b.pos.y + pl.half.y + b.jumpY, b.pos.z}, b.facing, b.walk, Clamp(Vector2Length({b.vel.x, b.vel.z}) / WALK, 0, 1),
                       b.jumpV, b.jumpY <= 0, false, {0, 1, 0}, 0};
            DrawCharacter(dp, b.look, -10 - i, BASKETBALL);
        }
        if (!depthPass && bbHolder == 0 && bbState == BB_HELD && BbN() > 2) {
            int t = BbPassTarget();
            if (t > 0) {
                Vector3 f = Feet(t);
                float pulse = 0.85f + 0.15f * sinf(worldTime * 8);
                Ellipsoid({f.x, CourtTop() + 0.02f, f.z}, {0.6f * pulse, 0.01f, 0.6f * pulse}, BbCanOop(t) ? Color{255, 190, 60, 255} : Color{90, 200, 255, 255}, P_GLOW);
            }
        }
    }
    if (!depthPass && volcano.meshCount) {
        Matrix m = MatrixMultiply(MatrixScale(VOLCANO_SCALE.x, VOLCANO_SCALE.y, VOLCANO_SCALE.z), MatrixTranslate(VOLCANO_POS.x, VOLCANO_POS.y, VOLCANO_POS.z));
        DrawPart(volcano, m, {1, 1, 1}, {96, 82, 74, 255}, P_VOLCANO, 0);
    }
    for (auto& r : scenery) {
        if (depthPass && (fabsf(r.pos.x - pl.pos.x) > 90 + r.scale.x || fabsf(r.pos.z - pl.pos.z) > 90 + r.scale.z)) continue;   // too far to reach the shadow map
        Matrix m = MatrixMultiply(MatrixMultiply(MatrixScale(r.scale.x, r.scale.y, r.scale.z), MatrixRotateY(r.yaw)), MatrixTranslate(r.pos.x, r.pos.y, r.pos.z));
        DrawPart(rockModels[r.model], m, r.scale, r.color, P_CLIFF, 0);
    }

    for (auto& p : plats) {
        if (p.pos.y < KILL_Y - 5 || (depthPass && p.noShadow)) continue;
        Color c = p.color;
        if (p.kind == FALLING && p.fallState == 1 && sinf(worldTime * 40) > 0) c = {235, 70, 50, 255};
        Box(p.pos, p.size, c, 0, p.pat);
        float top = p.pos.y + p.size.y * 0.5f;
        if (p.amp > 0) {   // hover plate: glowing strips along the bottom edges and a thruster below
            float bot = p.pos.y - p.size.y * 0.5f;
            Box({p.pos.x, bot + 0.07f, p.pos.z}, {p.size.x + 0.02f, 0.05f, p.size.z + 0.02f}, {70, 160, 255, 255}, 0, P_GLOW);   // glowing band
            float flick = 0.8f + 0.2f * sinf(worldTime * 30 + p.phase * 7);
            Color jet = {(unsigned char)(90 * flick), (unsigned char)(190 * flick), 255, 255};
            Ellipsoid({p.pos.x, bot - 0.05f, p.pos.z}, {0.35f, 0.08f, 0.35f}, jet, P_GLOW);
        }
        if (p.kind == CONVEYOR) {
            float len = p.size.z, gap = 1.2f, speed = fabsf(p.belt.z);
            for (int k = 0; k < (int)(len / gap); k++) {
                float off = fmodf(k * gap - worldTime * speed, len);
                if (off < 0) off += len;
                Box({p.pos.x, top + 0.012f, p.pos.z - len / 2 + off}, {p.size.x * 0.85f, 0.02f, 0.12f}, {230, 190, 50, 255}, 0, P_PLASTIC);
            }
        }
        if (p.kind == CHECKPOINT) {   // a dark stone tile with a glowing inlay, lit once reached
            bool on = p.level == pl.level && p.cp <= pl.checkpoint;
            Color glow = on ? Color{60, 255, 130, 255} : Color{70, 90, 120, 255};
            Box({p.pos.x, top + 0.02f, p.pos.z}, {2.6f, 0.04f, 2.6f}, {62, 60, 58, 255}, 0, P_CONCRETE);
            float pulse = on ? 0.75f + 0.25f * sinf(worldTime * 3) : 0.35f;
            Color g = {(unsigned char)(glow.r * pulse), (unsigned char)(glow.g * pulse), (unsigned char)(glow.b * pulse), 255};
            for (int k = 0; k < 4; k++) {
                float o = k < 2 ? (k ? 1.05f : -1.05f) : 0;
                Vector3 c = k < 2 ? Vector3{p.pos.x + o, top + 0.045f, p.pos.z} : Vector3{p.pos.x, top + 0.045f, p.pos.z + (k == 3 ? 1.05f : -1.05f)};
                Box(c, k < 2 ? Vector3{0.06f, 0.012f, 2.16f} : Vector3{2.16f, 0.012f, 0.06f}, g, 0, P_GLOW);
            }
            Box({p.pos.x, top + 0.045f, p.pos.z}, {0.5f, 0.012f, 0.5f}, g, PI / 4, P_GLOW);
        }
        if (p.kind == GOAL) {
            Box({p.pos.x - 3.2f, top + 2, p.pos.z}, {0.4f, 4, 0.4f}, {235, 235, 235, 255}, 0, P_METAL);
            Box({p.pos.x + 3.2f, top + 2, p.pos.z}, {0.4f, 4, 0.4f}, {235, 235, 235, 255}, 0, P_METAL);
            for (int k = 0; k < 8; k++)
                Box({p.pos.x - 2.8f + k * 0.8f, top + 4, p.pos.z}, {0.8f, 0.5f, 0.3f}, k % 2 ? Color{24, 24, 26, 255} : Color{240, 240, 240, 255}, 0, P_PLASTIC);
            float glow = 0.75f + 0.25f * sinf(worldTime * 3);
            Box({p.pos.x, top + 3.7f, p.pos.z}, {6.4f, 0.07f, 0.34f}, {(unsigned char)(255 * glow), (unsigned char)(190 * glow), 60, 255}, 0, P_GLOW);
            Box({p.pos.x, top + 0.03f, p.pos.z}, {6.0f, 0.04f, 0.3f}, {(unsigned char)(255 * glow), (unsigned char)(190 * glow), 60, 255}, 0, P_GLOW);   // finish line
        }
    }

    if (!depthPass)   // the portals' swirling surfaces, framed in their colour
        for (auto& l : levels) {
            Vector3 c = Vector3Add(l.portal, {0, 0.6f + PORTAL_HALF.y, 0});
            Box(c, {3.0f, 3.8f, 0.08f}, l.color, 0, P_PORTAL);
            for (float sx : {-1.53f, 1.53f}) Box({c.x + sx, c.y + 0.4f, c.z}, {0.07f, 4.6f, 0.82f}, l.color, 0, P_GLOW);
            Box({c.x, c.y + 2.72f, c.z}, {3.2f, 0.07f, 0.82f}, l.color, 0, P_GLOW);
            Box({c.x, 0.03f, c.z}, {3.6f, 0.04f, 1.4f}, l.color, 0, P_GLOW);   // threshold
        }
    if (Vector2Distance({pl.pos.x, pl.pos.z}, {0, LOBBY_CZ}) < 400) {   // the hi-tech lobby
        Color cyan = {70, 210, 255, 255};
        float t = worldTime, HX = LOBBY_HX, HZ = LOBBY_HZ, CZ = LOBBY_CZ, R = LOBBY_ROOF;
        // glowing edges of the floor and a hull with hover thrusters underneath
        for (float z : {CZ - HZ + 0.06f, CZ + HZ - 0.06f}) Box({0, 0.02f, z}, {HX * 2, 0.05f, 0.12f}, cyan, 0, P_GLOW);
        for (float x : {-HX + 0.06f, HX - 0.06f}) Box({x, 0.02f, CZ}, {0.12f, 0.05f, HZ * 2}, cyan, 0, P_GLOW);
        Box({0, -2.0f, CZ}, {HX * 2 - 4, 1.6f, HZ * 2 - 4}, {44, 48, 56, 255}, 0, P_METAL);
        Box({0, -3.2f, CZ}, {HX * 2 - 12, 1.0f, HZ * 2 - 10}, {38, 42, 50, 255}, 0, P_METAL);
        if (!depthPass)
            for (float x = -HX + 9; x <= HX - 9; x += 12)
                for (float z : {CZ - HZ * 0.45f, CZ + HZ * 0.45f}) {
                    float f = 0.85f + 0.15f * sinf(t * 9 + x + z);
                    Ellipsoid({x, -3.9f, z}, {1.6f, 0.35f, 1.6f}, {(unsigned char)(90 * f), (unsigned char)(200 * f), 255, 255}, P_GLOW);
                }
        // columns: a light running up each
        for (float x : {-HX + 2, HX - 2})
            for (float z : {CZ - HZ + 1.5f, CZ, CZ + HZ - 1.5f}) {
                float run = fmodf(t * 0.6f + x * 0.1f + z * 0.05f, 1.0f);
                if (!depthPass) Box({x + (x < 0 ? 0.47f : -0.47f), 0.5f + run * 7.5f, z}, {0.04f, 1.2f, 0.3f}, cyan, 0, P_GLOW);
            }
        if (!depthPass) {   // light panels under the roof, and a ring of light over the hologram
            for (float z = CZ - HZ + 5; z <= CZ + HZ - 5; z += 7.5f)
                for (float x = -HX + 7; x <= HX - 7; x += 13)
                    if (fabsf(x) > 6 || fabsf(z - CZ) > 5) Box({x, R - 0.04f, z}, {8.0f, 0.06f, 1.2f}, {200, 235, 255, 255}, 0, P_GLOW);
            for (int k = 0; k < 48; k++) {
                float a = k * 2 * PI / 48;
                Box({cosf(a) * 3.2f, R - 0.05f, CZ + sinf(a) * 3.2f}, {0.45f, 0.06f, 0.45f}, cyan, -a, P_GLOW);
            }
        }
        // the hologram: a lit pad, a beam, rings turning around it and a crystal spinning above
        if (!depthPass) {
            Vector3 hc = {0, 0, CZ};
            Ellipsoid({hc.x, 0.03f, hc.z}, {2.2f, 0.03f, 2.2f}, {40, 120, 170, 255}, P_GLOW);
            Ellipsoid({hc.x, 0.05f, hc.z}, {1.2f, 0.03f, 1.2f}, cyan, P_GLOW);
            Capsule({hc.x, 0.1f, hc.z}, {hc.x, 5.5f, hc.z}, 0.06f, 0.02f, {120, 230, 255, 255}, P_GLOW);
            for (int ring = 0; ring < 3; ring++) {
                float rr = 1.6f + ring * 0.55f, h = 2.2f + ring * 0.9f, spin = t * (0.6f + ring * 0.35f) * (ring % 2 ? -1 : 1);
                for (int k = 0; k < 36; k++) {
                    float a = spin + k * 2 * PI / 36;
                    Ellipsoid({hc.x + cosf(a) * rr, h + sinf(a * 2 + t) * 0.05f, hc.z + sinf(a) * rr}, {0.06f, 0.06f, 0.06f}, cyan, P_GLOW);
                }
            }
            Matrix crystal = MatrixMultiply(MatrixMultiply(MatrixScale(0.7f, 0.7f, 0.7f), MatrixRotateXYZ({PI / 4, t * 0.8f, PI / 4})),
                                            MatrixTranslate(hc.x, 4.6f + sinf(t * 1.5f) * 0.2f, hc.z));
            DrawPart(cube, crystal, {0.7f, 0.7f, 0.7f}, {110, 220, 255, 255}, P_GLOW, 1);
        }
    }
    if (!depthPass) {
        rlDisableBackfaceCulling();
        for (auto& g : grassPatches) if (cfg.quality >= g.level) DrawPart(g.model, MatrixTranslate(g.pos.x, g.pos.y, g.pos.z), {1, 1, 1}, g.color, P_GRASS, 0);
        rlEnableBackfaceCulling();
    }
    for (auto& s : spinners) {
        Box(s.c, {s.len, s.height, s.thick}, {200, 40, 36, 255}, -s.angle, P_METAL);
        Box(Vector3Add(s.c, {0, 0.05f, 0}), {1.3f, s.height + 0.1f, 1.3f}, {200, 200, 205, 255}, -s.angle, P_METAL);
    }

    // a wooden gantry over each row of pendulums: an A-frame at each end and a beam between
    Color frameC = {96, 70, 48, 255};
    for (size_t i = 0; i < pends.size();) {
        size_t j = i;
        while (j + 1 < pends.size() && pends[j + 1].pivot.x == pends[i].pivot.x && pends[j + 1].pivot.y == pends[i].pivot.y) j++;
        float x = pends[i].pivot.x, top = pends[i].pivot.y + 0.15f, z0 = pends[i].pivot.z - 3.4f, z1 = pends[j].pivot.z + 3.4f;
        float h = top + 11.5f;
        for (float z : {z0, z1}) {
            Box({x - 1.6f, top - h / 2, z}, {0.35f, h, 0.35f}, frameC, 0, P_WOOD);
            Box({x + 1.6f, top - h / 2, z}, {0.35f, h, 0.35f}, frameC, 0, P_WOOD);
            Box({x, top, z}, {3.55f, 0.35f, 0.35f}, frameC, 0, P_WOOD);
        }
        Box({x, top, (z0 + z1) / 2}, {0.3f, 0.3f, z1 - z0}, frameC, 0, P_WOOD);
        i = j + 1;
    }
    for (auto& q : pends) {
        Vector3 b = BobPos(q);
        Capsule(q.pivot, b, 0.045f, 0.045f, {60, 60, 64, 255}, P_METAL);
        Ellipsoid(b, {q.radius, q.radius, q.radius}, {70, 70, 76, 255}, P_METAL);
    }

    for (auto& c : crates) Box(c.pos, Vector3Scale(c.half, 2), {150, 100, 58, 255}, 0, P_WOOD);

    if (withCharacter && pl.dead <= 0) {
        DrawCharacter(MyPose(), MyLook(), -1, pl.level);
    }
    for (auto& r : remoteViews) if (!r.dead) DrawCharacter(r.pose, r.look, r.id, r.level);

    for (auto& q : pieces) {
        if (q.bone >= 0) DrawBodyPiece(q);
        else Ellipsoid(q.pos, q.radii, q.color, q.pat, MatrixRotate(q.axis, q.ang));
    }
}

static void DrawEffects() {
    for (auto& p : particles) {
        float k = p.life / p.maxLife, s = p.size * (0.4f + 0.6f * k);
        Ellipsoid(p.pos, {s, s, s}, p.color, p.glow ? P_GLOW : P_PLASTIC);
    }
}

static float RayFraction(Vector3 a, Vector3 b) {
    Vector3 d = Vector3Subtract(b, a);
    float best = 1.0f;
    for (auto& s : solids) {
        float t0 = 0, t1 = 1;
        bool hit = true;
        for (int ax = 0; ax < 3 && hit; ax++) {
            float o = CompC(a, ax), dir = CompC(d, ax), mn = CompC(s.c, ax) - CompC(s.h, ax), mx = CompC(s.c, ax) + CompC(s.h, ax);
            if (fabsf(dir) < 1e-6f) { if (o < mn || o > mx) hit = false; continue; }
            float ta = (mn - o) / dir, tb = (mx - o) / dir;
            if (ta > tb) std::swap(ta, tb);
            t0 = fmaxf(t0, ta); t1 = fminf(t1, tb);
            if (t0 > t1) hit = false;
        }
        if (hit && t0 > 0 && t0 < best) best = t0;
    }
    return best;
}

static net::PlayerState MyState() {
    net::PlayerState s = {};
    s.x = pl.pos.x; s.y = pl.pos.y; s.z = pl.pos.z;
    s.facing = pl.facing; s.walk = pl.walk; s.vy = pl.vel.y;
    s.amt = MyPose().amt;
    s.tumbleAngle = pl.tumbleAngle; s.tax = pl.tumbleAxis.x; s.taz = pl.tumbleAxis.z;
    s.flags = (pl.grounded ? 1 : 0) | (pl.tumble > 0 ? 2 : 0) | (pl.dead > 0 ? 4 : 0) | (pl.finished ? 8 : 0) ;
    s.level = (uint8_t)(pl.level + 1);
    s.checkpoint = (uint8_t)pl.checkpoint;
    s.deaths = (uint16_t)pl.deaths;
    s.time = pl.time;
    return s;
}

// =====================================================================
//                              SETTINGS
// =====================================================================

static std::string ConfigPath() {
    std::string dir = SettingsDir();
    MakeDir(dir);
    return dir + "/settings.cfg";
}

static void SaveSettings() {
    FILE* f = fopen(ConfigPath().c_str(), "w");
    if (!f) return;
    fprintf(f, "quality=%d\nvolume=%g\n", cfg.quality, cfg.volume);
    fprintf(f, "renderScale=%g\nshadows=%d\nao=%d\nbloom=%d\nrays=%d\nfilm=%d\naa=%d\nvsync=%d\nfullscreen=%d\n"
               "showFps=%d\nfpsCap=%d\nfov=%g\nsens=%g\ninternet=%d\nname=%s\nlastJoin=%s\nserverName=%s\ndiscordOn=%d\ndiscordAppId=%s\n",
            cfg.renderScale, cfg.shadows, cfg.ao, cfg.bloom, cfg.rays, cfg.film, cfg.aa, cfg.vsync, cfg.fullscreen,
            cfg.showFps, cfg.fpsCap, cfg.fov, cfg.sens, cfg.internet, cfg.name.c_str(), cfg.lastJoin.c_str(),
            cfg.serverName.c_str(), cfg.discordOn, cfg.discordAppId.c_str());
    fclose(f);
}

static std::string GhostPath(int level) {
    const char* file[6] = {"bestrun_easy.bin", "bestrun.bin", "bestrun_hard.bin", "", "", "bestrun_ski.bin"};
    return SettingsDir() + "/" + file[level];
}

static void SaveGhost() {
    if (!HasGhost(pl.level)) return;
    FILE* f = fopen(GhostPath(pl.level).c_str(), "wb");
    if (!f) return;
    uint32_t n = (uint32_t)GhostBest().size();
    fwrite("SOG2", 1, 4, f);
    fwrite(&GhostBestTime(), sizeof GhostBestTime(), 1, f);
    fwrite(&n, sizeof n, 1, f);
    fwrite(GhostBest().data(), sizeof(GhostFrame), n, f);
    fclose(f);
}

static void LoadGhost() {
    for (int level : {0, 1, 2, 5}) {
    FILE* f = fopen(GhostPath(level).c_str(), "rb");
    if (!f) continue;
    char magic[4] = {};
    uint32_t n = 0;
    float t = 0;
    if (fread(magic, 1, 4, f) == 4 && !memcmp(magic, "SOG2", 4) && fread(&t, sizeof t, 1, f) == 1 && fread(&n, sizeof n, 1, f) == 1 && n < 200000) {
        std::vector<GhostFrame> frames(n);
        if (fread(frames.data(), sizeof(GhostFrame), n, f) == n && t > 0) { ghostBests[level].swap(frames); ghostTimes[level] = t; }
    }
    fclose(f);
    }
}

static void LoadSettings() {
    FILE* f = fopen(ConfigPath().c_str(), "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        std::string l(line);
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        std::string k = l.substr(0, eq), v = l.substr(eq + 1);
        int i = atoi(v.c_str());
        float x = (float)atof(v.c_str());
        if (k == "quality") cfg.quality = std::clamp(i, 0, 2);
        else if (k == "volume") cfg.volume = Clamp(x, 0.0f, 1.0f);
        else if (k == "renderScale") cfg.renderScale = Clamp(x, 0.5f, 1.0f);
        else if (k == "shadows") cfg.shadows = std::clamp(i, 0, 2);
        else if (k == "ao") cfg.ao = i;
        else if (k == "bloom") cfg.bloom = i;
        else if (k == "rays") cfg.rays = i;
        else if (k == "film") cfg.film = i;
        else if (k == "aa") cfg.aa = i;
        else if (k == "vsync") cfg.vsync = i;
        else if (k == "fullscreen") cfg.fullscreen = i;
        else if (k == "showFps") cfg.showFps = i;
        else if (k == "fpsCap") cfg.fpsCap = std::clamp(i, 0, 4);
        else if (k == "fov") cfg.fov = Clamp(x, 50, 100);
        else if (k == "sens") cfg.sens = Clamp(x, 0.2f, 3.0f);
        else if (k == "internet") cfg.internet = i;
        else if (k == "name") cfg.name = v.substr(0, 15);
        else if (k == "lastJoin") cfg.lastJoin = v.substr(0, 63);
        else if (k == "serverName") cfg.serverName = v.substr(0, 31);
        else if (k == "discordOn") cfg.discordOn = i;
        else if (k == "discordAppId") cfg.discordAppId = v.substr(0, 22);
    }
    fclose(f);
}

// =====================================================================
//                         GOING ONLINE / OFFLINE
// =====================================================================

static int onlineMode = 0;   // 0 offline, 1 hosting, 2 joined
static std::thread serverThread;
static std::atomic<bool> stopServer(false);
static std::atomic<int> serverState(0);
static portmap::Mapper mapper;
static std::string joinAddr, onlineError;
static std::vector<std::string> lanAddrs;
static int port = net::DEFAULT_PORT;

static void GoOffline() {
    if (client) { client->Stop(); delete client; client = nullptr; }
    mapper.Stop();
    if (serverThread.joinable()) { stopServer = true; serverThread.join(); }
    stopServer = false;
    serverState = 0;
    onlineMode = 0;
    remoteViews.clear();
}

static void StartHost() {
    GoOffline();
    onlineError.clear();
    net::ServerOptions opt;
    opt.name = cfg.serverName;
    opt.discordApp = cfg.discordAppId;
    serverThread = std::thread(net::RunServer, port, &stopServer, false, &serverState, opt);
    for (int i = 0; i < 50 && serverState == 0; i++) SleepMs(10);
    if (serverState < 0) {
        serverThread.join();
        serverState = 0;
        onlineError = "Couldn't host: port " + std::to_string(port) + " is in use. Is another server running?";
        return;
    }
    client = new net::Client();
    client->Start("127.0.0.1", port, cfg.name.c_str());
    onlineMode = 1;
    lanAddrs = net::LocalAddresses();
    if (cfg.internet) mapper.Start(port);
    FullReset();
}

static void StartJoin(const std::string& addr) {
    GoOffline();
    onlineError.clear();
    std::string host = addr;
    int p = port;
    size_t colon = host.rfind(':');
    if (colon != std::string::npos) { p = atoi(host.c_str() + colon + 1); host = host.substr(0, colon); }
    client = new net::Client();
    if (host.empty() || p <= 0 || !client->Start(host.c_str(), p, cfg.name.c_str())) {
        delete client;
        client = nullptr;
        onlineError = "Couldn't find \"" + addr + "\"";
        return;
    }
    onlineMode = 2;
    joinAddr = addr;
    cfg.lastJoin = addr;
    SaveSettings();
    FullReset();
}

// =====================================================================
//                         MENU WIDGETS
// =====================================================================

struct UI {
    Font font;
    Vector2 mouse{};
    bool pressed = false, down = false;
    int activeText = -1, dragSlider = -1;

    void Begin() {
        mouse = GetMousePosition();
        pressed = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
        down = IsMouseButtonDown(MOUSE_BUTTON_LEFT);
        if (!down) dragSlider = -1;
        if (pressed) activeText = -1;
    }
    bool Hover(Rectangle r) const { return CheckCollisionPointRec(mouse, r); }
    void Label(const char* s, float x, float y, float size = 20, Color c = WHITE) { DrawTextEx(font, s, {x, y}, size, 1, c); }
    float Width(const char* s, float size = 20) { return MeasureTextEx(font, s, size, 1).x; }

    bool Button(Rectangle r, const char* label, bool selected = false, bool enabled = true) {
        bool h = enabled && Hover(r);
        Color bg = selected ? Color{64, 124, 220, 255} : h ? Color{255, 255, 255, 50} : Color{255, 255, 255, 24};
        DrawRectangleRounded(r, 0.3f, 8, bg);
        Vector2 m = MeasureTextEx(font, label, 20, 1);
        DrawTextEx(font, label, {r.x + (r.width - m.x) / 2, r.y + (r.height - m.y) / 2}, 20, 1, enabled ? WHITE : Fade(WHITE, 0.35f));
        return h && pressed;
    }

    bool Toggle(Rectangle r, const char* label, bool& v) {
        Label(label, r.x, r.y + (r.height - 20) / 2);
        Rectangle sw = {r.x + r.width - 52, r.y + (r.height - 26) / 2, 52, 26};
        DrawRectangleRounded(sw, 1, 12, v ? Color{70, 190, 110, 255} : Color{255, 255, 255, 40});
        DrawCircle((int)(v ? sw.x + sw.width - 13 : sw.x + 13), (int)(sw.y + 13), 11, WHITE);
        bool hit = Hover(r) && pressed;
        if (hit) v = !v;
        return hit;
    }

    bool Slider(Rectangle r, const char* label, float& v, float mn, float mx, const char* valueText, int id) {
        Label(label, r.x, r.y + (r.height - 20) / 2);
        Rectangle track = {r.x + r.width - 250, r.y + r.height / 2 - 3, 170, 6};
        float t = (v - mn) / (mx - mn);
        DrawRectangleRounded(track, 1, 6, Fade(WHITE, 0.2f));
        DrawRectangleRounded({track.x, track.y, track.width * t, 6}, 1, 6, {64, 124, 220, 255});
        DrawCircle((int)(track.x + track.width * t), (int)(track.y + 3), 9, WHITE);
        if (pressed && Hover({track.x - 12, r.y, track.width + 24, r.height})) dragSlider = id;
        bool changed = false;
        if (dragSlider == id) {
            float nv = mn + Clamp((mouse.x - track.x) / track.width, 0, 1) * (mx - mn);
            changed = nv != v;
            v = nv;
        }
        Label(valueText, track.x + track.width + 16, r.y + (r.height - 20) / 2, 20, LIGHTGRAY);
        return changed;
    }

    bool Choice(Rectangle r, const char* label, int& idx, const char** opts, int n) {
        Label(label, r.x, r.y + (r.height - 20) / 2);
        Rectangle left = {r.x + r.width - 200, r.y + 3, 34, r.height - 6}, right = {r.x + r.width - 34, r.y + 3, 34, r.height - 6};
        bool changed = false;
        if (Button(left, "<")) { idx = (idx + n - 1) % n; changed = true; }
        if (Button(right, ">")) { idx = (idx + 1) % n; changed = true; }
        float cx = (left.x + left.width + right.x) / 2;
        Label(opts[idx], cx - Width(opts[idx]) / 2, r.y + (r.height - 20) / 2);
        return changed;
    }

    bool TextBox(Rectangle r, std::string& s, int id, int maxLen, const char* placeholder = "") {
        if (pressed && Hover(r)) activeText = id;
        bool act = activeText == id, changed = false;
        if (act) DrawRectangleRounded({r.x - 2, r.y - 2, r.width + 4, r.height + 4}, 0.25f, 8, {64, 124, 220, 255});
        DrawRectangleRounded(r, 0.25f, 8, {38, 42, 52, 255});
        if (act) {
            int c;
            while ((c = GetCharPressed()) > 0)
                if (c >= 32 && c < 127 && (int)s.size() < maxLen) { s += (char)c; changed = true; }
            if ((IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) && !s.empty()) { s.pop_back(); changed = true; }
            if (IsKeyPressed(KEY_V) && (IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER))) {
                const char* cb = GetClipboardText();
                for (; cb && *cb && (int)s.size() < maxLen; cb++)
                    if (*cb >= 32 && *cb < 127) { s += *cb; changed = true; }
            }
        }
        float ty = r.y + (r.height - 20) / 2;
        if (s.empty() && !act) Label(placeholder, r.x + 10, ty, 20, Fade(WHITE, 0.35f));
        else Label(s.c_str(), r.x + 10, ty);
        if (act && fmodf((float)GetTime(), 1.0f) < 0.5f) DrawRectangle((int)(r.x + 12 + Width(s.c_str())), (int)ty, 2, 20, WHITE);
        return changed;
    }
};

// =====================================================================
//                                MAIN
// =====================================================================

static std::atomic<bool>* gStop = nullptr;
static void OnSignal(int) { if (gStop) *gStop = true; }

static void PrintUsage() {
    printf("Usage:\n"
           "  ./obby                          play (open the menu with Esc to host or join)\n"
           "  ./obby host [name]              host a game on this Mac and play on it\n"
           "  ./obby join <address> [name]    join a game\n"
           "  ./obby server [internet] [--name \"Server name\"] [port]\n"
           "                                  run only the server, with no window; add \"internet\"\n"
           "                                  to let players outside your network join\n");
}

struct ShadowMap { RenderTexture2D rt{}; int res = 0; };

static void MakeShadowMap(ShadowMap& s, int res) {
    if (s.rt.id) { rlUnloadTexture(s.rt.depth.id); rlUnloadFramebuffer(s.rt.id); s = ShadowMap(); }
    if (res <= 0) return;
    s.res = res;
    s.rt.id = rlLoadFramebuffer();
    s.rt.texture.width = s.rt.texture.height = res;
    rlEnableFramebuffer(s.rt.id);
    s.rt.depth = {rlLoadTextureDepth(res, res, false), res, res, 1, 19};
    rlFramebufferAttach(s.rt.id, s.rt.depth.id, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
    if (!rlFramebufferComplete(s.rt.id)) { rlDisableFramebuffer(); MakeShadowMap(s, 0); return; }
    rlDisableFramebuffer();
}

// Rock spires rising from the lava, floating boulders, and a rocky underside below each solid platform.
static void BuildScenery() {
    for (int i = 0; i < 6; i++) rockModels[i] = LoadModelFromMesh(MakeRock(11 + i * 101, i == 3, i < 3 ? 5 : 4));
    volcano = LoadModelFromMesh(MakeVolcano());
    volcano.materials[0].shader = lit;
    BuildOpenWorld();
    for (int i = 0; i < 16; i++) {   // floating rocks high over the open world
        float sz = Rand(8, 22);
        scenery.push_back({{Rand(-450, 450), Rand(90, 160), OW_CZ + Rand(-450, 450)}, {sz, sz * Rand(1.4f, 2.4f), sz * Rand(0.7f, 1.0f)}, Rand(0, 6.28f), 3, Color{100, 88, 78, 255}});
    }
    SetRandomSeed(7);
    const Color cliff = {100, 88, 78, 255}, dark = {72, 66, 62, 255};
    for (int i = 0; i < 26; i++) {   // spires: far ones tall, near ones shorter
        float side = i % 2 ? 1.0f : -1.0f;
        bool near = i < 8;
        float x = 0, z = 0;
        for (int tries = 0; tries < 50; tries++) {   // keep clear of the lobby and the three courses
            x = side * (near ? Rand(28, 60) : Rand(105, 260));
            z = Rand(-60, 300);
            bool clear = true;
            for (float cx : {-80.0f, 0.0f, 80.0f}) if (fabsf(x - cx) < 22 && z > -80 && z < 235) clear = false;
            if (fabsf(x) < LOBBY_HX + 15 && z < LOBBY_CZ + LOBBY_HZ + 15) clear = false;   // and of the lobby hall
            if (clear) break;
        }
        float h = near ? Rand(16, 32) : Rand(40, 120), w = near ? Rand(4, 8) : Rand(14, 34);
        scenery.push_back({{x, -12 + h * 0.3f, z}, {w, h, w * Rand(0.7f, 1.0f)}, Rand(0, 6.28f), i % 3, i % 4 ? cliff : dark});
        for (int k = 0; k < 3; k++) {   // boulders at its foot
            float bw = w * Rand(0.35f, 0.7f);
            scenery.push_back({{x + Rand(-1.4f, 1.4f) * w, -12 + bw * 0.2f, z + Rand(-1.4f, 1.4f) * w}, {bw, bw * Rand(0.5f, 0.9f), bw}, Rand(0, 6.28f), 4 + (i + k) % 2, dark});
        }
    }
    for (int i = 0; i < 9; i++) {   // floating rocks in the distance
        float side = i % 2 ? 1.0f : -1.0f;
        float sz = Rand(3, 9);
        float fxr = side * Rand(24, 56) + (i % 3 == 0 ? side * 80 : 0);   // between and beside the courses
        scenery.push_back({{fxr, Rand(14, 34), Rand(0, 220)}, {sz, sz * Rand(1.2f, 2.2f), sz * Rand(0.7f, 1.0f)}, Rand(0, 6.28f), 3, cliff});
    }
    for (auto& p : plats)
        if ((p.kind == CHECKPOINT || p.level < 0) && p.pat == P_MOSSY) {
            for (int level = 1; level <= 2; level++) {   // medium draws one half of the blades, high both
                Mesh gm = MakeGrass(p.size.x, p.size.z, p.kind == CHECKPOINT ? 1.4f : 0.0f, 85);
                grassPatches.push_back({LoadModelFromMesh(gm), {p.base.x, p.base.y + p.size.y * 0.5f, p.base.z}, p.color, level});
                grassPatches.back().model.materials[0].shader = lit;
            }
        }
    for (auto& p : plats) {
        bool spiral = p.level == LAVA_RISE && &p != &plats[levels[LAVA_RISE].startPlat];   // the tower's steps hang free
        bool solid = !spiral && p.amp == 0 && (p.kind == NORMAL || p.kind == CHECKPOINT || p.kind == GOAL) &&
                     (p.pat == P_CONCRETE || p.pat == P_MOSSY || p.pat == P_GOLD);
        if (!solid) continue;
        float top = p.base.y + p.size.y * 0.5f;
        float d = Rand(2.2f, 3.2f) + 0.3f * fmaxf(p.size.x, p.size.z);
        scenery.push_back({{p.base.x, top - 0.32f - 0.12f * d, p.base.z}, {p.size.x * 0.6f, d, p.size.z * 0.6f}, Rand(-0.08f, 0.08f), 3, cliff});
    }
    SetRandomSeed((unsigned)time(nullptr));
}

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "solo";
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);   // a closed connection shouldn't end the game
#endif
    LoadSettings();

    // ---- headless server ----
    if (mode == "server") {
        bool internet = false;
        net::ServerOptions opt;
        opt.name = cfg.serverName.empty() ? "Sky Obby server" : cfg.serverName;
        opt.discordApp = cfg.discordAppId;
        for (int i = 2; i < argc; i++) {
            std::string a = argv[i];
            if (a == "internet") internet = true;
            else if (a == "--name" && i + 1 < argc) opt.name = std::string(argv[++i]).substr(0, 31);
            else if (atoi(a.c_str()) > 0) port = atoi(a.c_str());
        }
        std::atomic<bool> stop(false);
        std::atomic<int> state(0);
        gStop = &stop;
        signal(SIGINT, OnSignal);
        signal(SIGTERM, OnSignal);
        std::thread th(net::RunServer, port, &stop, true, &state, opt);
        for (int i = 0; i < 50 && state == 0; i++) SleepMs(10);
        portmap::Mapper m;
        if (internet && state > 0) {
            m.Start(port);
            while (!stop && m.GetState() == portmap::Mapper::WORKING) SleepMs(100);
            printf("%s\n", m.Message().c_str());
            if (m.GetState() == portmap::Mapper::OPEN && !m.PublicIp().empty())
                printf("Players anywhere join with:  " EXE_NAME " join %s\n", m.PublicIp().c_str());
            fflush(stdout);
        }
        th.join();
        m.Stop();
        printf("Server stopped.\n");
        return 0;
    }

    std::string startJoin;
    if (mode == "host") { if (argc > 2) cfg.name = std::string(argv[2]).substr(0, 15); }
    else if (mode == "join") {
        if (argc < 3) { PrintUsage(); return 1; }
        startJoin = argv[2];
        if (argc > 3) cfg.name = std::string(argv[3]).substr(0, 15);
    } else if (mode != "solo") { PrintUsage(); return 1; }
    if (cfg.name.empty()) { SetRandomSeed((unsigned)time(nullptr)); cfg.name = "Player" + std::to_string(GetRandomValue(10, 99)); }
    if (cfg.serverName.empty()) cfg.serverName = (cfg.name + "'s server").substr(0, 31);
    SaveSettings();

    SetConfigFlags((cfg.vsync ? FLAG_VSYNC_HINT : 0) | FLAG_WINDOW_RESIZABLE);
    InitWindow(1280, 720, "Sky Obby");
    sfx::Init();
    SetMasterVolume(cfg.volume);
    SetExitKey(KEY_NULL);
    SetTargetFPS(FPS_CAPS[cfg.fpsCap]);
    if (cfg.fullscreen) ToggleBorderlessWindowed();
    rlSetClipPlanes(0.1, 1500.0);

    lit = LoadShaderFromMemory(LIT_VS, LIT_FS);
    lit.locs[SHADER_LOC_MATRIX_MODEL] = GetShaderLocation(lit, "matModel");
    lit.locs[SHADER_LOC_MATRIX_NORMAL] = GetShaderLocation(lit, "matNormal");
    depthSh = LoadShaderFromMemory(DEPTH_VS, DEPTH_FS);
    locSize = GetShaderLocation(lit, "objSize");
    locPattern = GetShaderLocation(lit, "pattern");
    locIsBox = GetShaderLocation(lit, "isBox");
    locTaperLit = GetShaderLocation(lit, "taper");
    locTaperDepth = GetShaderLocation(depthSh, "taper");
    locShirt = GetShaderLocation(lit, "shirtCol"); locPants = GetShaderLocation(lit, "pantsCol");
    locShoe = GetShaderLocation(lit, "shoeCol"); locHair = GetShaderLocation(lit, "hairCol");
    int locGolfHoles = GetShaderLocation(lit, "golfHolesU");
    int locView = GetShaderLocation(lit, "viewPos"), locTime = GetShaderLocation(lit, "time");
    int locDetail = GetShaderLocation(lit, "detail");
    int locLightVP = GetShaderLocation(lit, "lightVP"), locShadow = GetShaderLocation(lit, "shadowMap");
    int locUseShadow = GetShaderLocation(lit, "useShadow"), locShadowTexel = GetShaderLocation(lit, "shadowTexel");
    Vector3 lightDir = Vector3Normalize({0.55f, -0.5f, -0.67f});
    SetShaderValue(lit, GetShaderLocation(lit, "lightDir"), &lightDir, SHADER_UNIFORM_VEC3);

    Shader ssao = LoadShaderFromMemory(POST_VS, SSAO_FS);
    Shader down = LoadShaderFromMemory(POST_VS, DOWN_FS);
    Shader up = LoadShaderFromMemory(POST_VS, UP_FS);
    Shader comp = LoadShaderFromMemory(POST_VS, COMPOSITE_FS);
    Shader fxaa = LoadShaderFromMemory(POST_VS, FXAA_FS);
    int lProj = GetShaderLocation(ssao, "proj"), lClip = GetShaderLocation(ssao, "clip");
    int lDownTexel = GetShaderLocation(down, "texel"), lPre = GetShaderLocation(down, "prefilter");
    int lUpTexel = GetShaderLocation(up, "texel");
    int lAo = GetShaderLocation(comp, "aoTex"), lBloom = GetShaderLocation(comp, "bloomTex"), lDepth = GetShaderLocation(comp, "depthTex");
    int lAoTexel = GetShaderLocation(comp, "aoTexel"), lSun = GetShaderLocation(comp, "sunPos"), lSunVis = GetShaderLocation(comp, "sunVis");
    int lCTime = GetShaderLocation(comp, "time"), lRes = GetShaderLocation(comp, "res");
    int lAoOn = GetShaderLocation(comp, "aoOn"), lFilm = GetShaderLocation(comp, "film"), lBloomAmt = GetShaderLocation(comp, "bloomAmt");
    int lRcp = GetShaderLocation(fxaa, "rcp");
    int lInvVP = GetShaderLocation(comp, "invVP"), lCamPos = GetShaderLocation(comp, "camPos");
    int lShadowTex = GetShaderLocation(comp, "shadowTex"), lLightVPc = GetShaderLocation(comp, "lightVP");
    int lSunDir = GetShaderLocation(comp, "sunDir"), lVolOn = GetShaderLocation(comp, "volOn");
    int lSpeedFx = GetShaderLocation(comp, "speedFx");

    ShadowMap shadow;
    int shadowSetting = -1;

    cube = LoadModelFromMesh(GenMeshCube(1, 1, 1));
    sphere = LoadModelFromMesh(GenMeshSphere(1, 28, 36));
    tube = LoadModelFromMesh(MakeTube(24));
    LoadBody();
    SetPassShader();

    UI ui;
    ui.font = GetFontDefault();
#if defined(_WIN32)
    const char* fonts[] = {"C:/Windows/Fonts/arialbd.ttf"};
#elif defined(__APPLE__)
    const char* fonts[] = {"/System/Library/Fonts/Supplemental/Arial Rounded Bold.ttf"};
#else
    const char* fonts[] = {"/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf",
                           "/usr/share/fonts/liberation/LiberationSans-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"};
#endif
    const char* fontPath = "";
    for (const char* fp : fonts) if (FileExists(fp)) { fontPath = fp; break; }
    if (*fontPath) { ui.font = LoadFontEx(fontPath, 72, 0, 0); SetTextureFilter(ui.font.texture, TEXTURE_FILTER_BILINEAR); }
    Font& font = ui.font;

    SetRandomSeed((unsigned)time(nullptr));

    BuildLevel();
    BuildScenery();
    LoadGhost();
    LoadMiniBests();
    vox::savePath = SettingsDir() + "/creative.bin";
    vox::Load();
    vox::RebuildDirty(lit);
    {   // the golf holes, for the golf course shading
        float hv[12];
        for (int i = 0; i < 3; i++) {
            hv[i * 4] = GOLF_CX + golfHoles[i].tee.x; hv[i * 4 + 1] = GOLF_CZ + golfHoles[i].tee.y;
            hv[i * 4 + 2] = GOLF_CX + golfHoles[i].cup.x; hv[i * 4 + 3] = GOLF_CZ + golfHoles[i].cup.y;
        }
        SetShaderValueV(lit, locGolfHoles, hv, SHADER_UNIFORM_VEC4, 3);
    }

    FullReset();
    if (mode == "host") StartHost();
    else if (mode == "join") StartJoin(startJoin);

    Camera3D cam = {};
    cam.up = {0, 1, 0};
    cam.projection = CAMERA_PERSPECTIVE;
    float camYaw = 0, camPitch = 0.3f, camDist = 9;
    float speedFx = 0;   // 0..1: how fast it feels (wider view, blur at the edges, wind)
    bool shiftLock = false, shiftBeforeMenu = false, showHelp = true, menuOpen = false, quit = false;
    int menuPage = 0;   // 0 settings, 1 online
    std::string nameEdit = cfg.name, joinEdit = cfg.lastJoin, serverEdit = cfg.serverName, discordEdit = cfg.discordAppId, announceEdit;
    std::string announceText;
    float announceTimer = 0;
    net::LanBrowser browser;
    discord::Presence presence;
    int64_t startTime = (int64_t)time(nullptr);
    double nextAddrRefresh = 0;
    auto InviteAddress = [&]() -> std::string {
        if (onlineMode == 1 && cfg.internet && mapper.GetState() == portmap::Mapper::OPEN && !mapper.PublicIp().empty())
            return mapper.PublicIp();
        if (onlineMode == 2 && joinAddr != "127.0.0.1" && joinAddr != "localhost") return joinAddr;
        if (onlineMode) return lanAddrs.empty() ? "" : lanAddrs[0];
        return "";
    };
    auto InviteText = [&]() {
        std::string name = client && client->serverName[0] ? client->serverName : cfg.serverName;
        return "Come play Sky Obby with me in \"" + name + "\"! Open Sky Obby and join: " + InviteAddress();
    };
    float acc = 0, sendTimer = 0;
    std::vector<bool> wasDead(net::MAX_PLAYERS, false);

    RT scene, aoRT, ldr, bloom[5];
    int curW = 0, curH = 0;
    float curScale = 0;

    while (!WindowShouldClose() && !quit) {
        float frame = fminf(GetFrameTime(), 0.1f);
        animFrame++;
        {   // creative online: everyone shares one fresh island; your own save comes back when you leave
            bool online = client && client->connected;
            if (online != vox::shared) {
                if (online) { vox::Save(); vox::shared = true; vox::Generate(); }
                else { vox::shared = false; vox::Load(); }
                if (pl.level == CREATIVE) FullReset();
            }
            if (client) {
                for (auto& e : client->voxIncoming) vox::Set(e.x, e.y, e.z, e.b);
                client->voxIncoming.clear();
            }
        }
        vox::RebuildDirty(lit);
        {   // entering creative: first person with the mouse captured; leaving: back to normal, and save
            static int lastLevel = -1;
            if (pl.level != lastLevel) {
                if (pl.level == CREATIVE) { shiftLock = true; DisableCursor(); camDist = 0.5f; camPitch = 0.1f; }
                else if (lastLevel == CREATIVE) { shiftLock = false; EnableCursor(); camDist = 9; camPitch = 0.3f; vox::Save(); voxFly = false; }
                lastLevel = pl.level;
            }
        }
        int sw = GetScreenWidth(), shh = GetScreenHeight();
        int rw = std::max(1, (int)(sw * cfg.renderScale)), rh = std::max(1, (int)(shh * cfg.renderScale));
        if (sw != curW || shh != curH || cfg.renderScale != curScale) {
            FreeRT(scene); FreeRT(aoRT); FreeRT(ldr);
            for (auto& b : bloom) FreeRT(b);
            scene = MakeRT(rw, rh, true, true);
            aoRT = MakeRT(std::max(1, rw / 2), std::max(1, rh / 2), false, false);
            ldr = MakeRT(rw, rh, false, false);
            for (int i = 0; i < 5; i++) bloom[i] = MakeRT(std::max(1, rw >> (i + 1)), std::max(1, rh >> (i + 1)), true, false);
            curW = sw; curH = shh; curScale = cfg.renderScale;
        }
        if (shadowSetting != cfg.shadows) {
            MakeShadowMap(shadow, cfg.shadows == 0 ? 0 : cfg.shadows == 1 ? 2048 : 4096);
            int use = shadow.rt.id ? 1 : 0;
            float texel = shadow.res ? 1.0f / shadow.res : 0;
            SetShaderValue(lit, locUseShadow, &use, SHADER_UNIFORM_INT);
            SetShaderValue(lit, locShadowTexel, &texel, SHADER_UNIFORM_FLOAT);
            shadowSetting = cfg.shadows;
        }
        cam.fovy = cfg.fov;

        // ---- menu open / close ----
        if (IsKeyPressed(KEY_ESCAPE)) {
            if (menuOpen && ui.activeText >= 0) ui.activeText = -1;
            else {
                menuOpen = !menuOpen;
                if (menuOpen) { shiftBeforeMenu = shiftLock; shiftLock = false; EnableCursor(); nameEdit = cfg.name; }
                else {
                    if (shiftBeforeMenu) { shiftLock = true; DisableCursor(); }
                    SaveSettings();
                }
            }
        }

        // ---- input ----
        if (!menuOpen && pl.level != CREATIVE && (IsKeyPressed(KEY_LEFT_SHIFT) || IsKeyPressed(KEY_RIGHT_SHIFT))) {
            shiftLock = !shiftLock;
            if (shiftLock) DisableCursor(); else EnableCursor();
        }
        Vector2 md = GetMouseDelta();
        if (!menuOpen && (shiftLock || IsMouseButtonDown(MOUSE_BUTTON_RIGHT))) {
            camYaw -= md.x * 0.004f * cfg.sens;
            camPitch = Clamp(camPitch + md.y * 0.004f * cfg.sens, pl.level == CREATIVE ? -1.5f : -0.5f, pl.level == CREATIVE ? 1.5f : 1.4f);
        }
        if (!menuOpen) {
            if (IsKeyDown(KEY_LEFT)) camYaw += 2.2f * frame;
            if (IsKeyDown(KEY_RIGHT)) camYaw -= 2.2f * frame;
            if (pl.level != CREATIVE) camDist = Clamp(camDist - GetMouseWheelMove(), 0.6f, 22.0f);
            if (IsKeyPressed(KEY_H)) showHelp = !showHelp;
            if (IsKeyPressed(KEY_G)) { showGhost = !showGhost; Toast(showGhost ? "Best-run ghost on" : "Best-run ghost off"); }
        }

        Vector3 fwd = {sinf(camYaw), 0, cosf(camYaw)}, right = {-cosf(camYaw), 0, sinf(camYaw)};
        float f = (float)(IsKeyDown(KEY_W) || IsKeyDown(KEY_UP)) - (float)(IsKeyDown(KEY_S) || IsKeyDown(KEY_DOWN));
        float r = (float)IsKeyDown(KEY_D) - (float)IsKeyDown(KEY_A);
        Vector3 wish = Vector3Add(Vector3Scale(fwd, f), Vector3Scale(right, r));
        if (Vector3Length(wish) > 0) wish = Vector3Normalize(wish);
        bool alive = pl.dead <= 0 && !pl.finished && !menuOpen;
        if (!alive) wish = {0, 0, 0};
        bool jumpHeld = alive && IsKeyDown(KEY_SPACE);
        owDive = alive && (pl.level == OPEN_WORLD || pl.level == SKY_DIVE) && !pl.grounded && (IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_E));
        if (pl.level == CREATIVE && !menuOpen) {   // creative: look with the mouse, build with its buttons
            static float lastSpace = -1;
            if (IsKeyPressed(KEY_F)) voxFly = !voxFly;
            if (IsKeyPressed(KEY_SPACE)) { if (GetTime() - lastSpace < 0.3) voxFly = !voxFly; lastSpace = (float)GetTime(); }
            voxUp = IsKeyDown(KEY_SPACE);
            voxDown = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_C);
            for (int k = 0; k < 10; k++) if (IsKeyPressed(k == 9 ? KEY_ZERO : KEY_ONE + k)) voxSel = k;
            float wheel = GetMouseWheelMove();
            if (wheel != 0) voxSel = (voxSel + (wheel < 0 ? 1 : 9)) % 10;
            if (IsKeyPressed(KEY_V)) camDist = camDist < 1 ? 5.0f : 0.5f;
            if (!shiftLock) { shiftLock = true; DisableCursor(); }
            Vector3 eye = cam.position, look = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
            voxAim = vox::Raycast(eye, look, 7 + Vector3Distance(cam.position, cam.target), voxHit, voxBefore);
            if (voxAim && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {   // break
                unsigned char b = vox::Get(voxHit[0], voxHit[1], voxHit[2]);
                vox::Set(voxHit[0], voxHit[1], voxHit[2], vox::AIR);
                if (client) client->SendBlock(voxHit[0], voxHit[1], voxHit[2], vox::AIR);
                Burst(Vector3Add(vox::Corner(voxHit[0], voxHit[1], voxHit[2]), {0.5f, 0.5f, 0.5f}), 14, vox::SWATCH[b], 2.5f, 3, 0.07f, 0.6f, 14);
                sfx::Play(sfx::LAND, 0.5f, 1.4f);
            }
            if (voxAim && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)) {   // place, unless it would be inside you
                Vector3 c = Vector3Add(vox::Corner(voxBefore[0], voxBefore[1], voxBefore[2]), {0.5f, 0.5f, 0.5f});
                bool inside = fabsf(c.x - pl.pos.x) < 0.5f + pl.half.x && fabsf(c.y - pl.pos.y) < 0.5f + pl.half.y && fabsf(c.z - pl.pos.z) < 0.5f + pl.half.z;
                if (!inside && vox::In(voxBefore[0], voxBefore[1], voxBefore[2])) {
                    vox::Set(voxBefore[0], voxBefore[1], voxBefore[2], (unsigned char)(vox::GRASS + voxSel));
                    if (client) client->SendBlock(voxBefore[0], voxBefore[1], voxBefore[2], vox::GRASS + voxSel);
                    sfx::Play(sfx::STEP, 0.8f, 0.8f);
                }
            }
            if (IsKeyPressed(KEY_R)) { pl.pos = pl.spawn; pl.vel = {0, 0, 0}; }
            static float saveTimer = 0;
            if ((saveTimer += frame) > 20) { vox::Save(); saveTimer = 0; }
            jumpHeld = jumpHeld && !voxFly;
        }
        if (IsThrowGame(pl.level) && !menuOpen) {   // A and D aim, hold Space for power, let go to throw
            throwAimYaw += ((float)IsKeyDown(KEY_A) - (float)IsKeyDown(KEY_D)) * 1.0f * frame;
            throwAimYaw = Clamp(throwAimYaw, throwBaseYaw - 0.6f, throwBaseYaw + 0.6f);
            if (!shiftLock && !IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) camYaw += atan2f(sinf(throwAimYaw - camYaw), cosf(throwAimYaw - camYaw)) * fminf(1.0f, 6 * frame);
            bool ready = !throwFlying && throwWait <= 0 && !pl.finished;
            if (ready && IsKeyPressed(KEY_SPACE)) { throwCharging = true; throwCharge = 0; }
            if (throwCharging) throwCharge = fminf(1.0f, throwCharge + frame * 0.8f);
            if (throwCharging && IsKeyReleased(KEY_SPACE) && ready) {
                throwCharging = false;
                bool hoop = pl.level == BASKETBALL;
                float loft = (hoop ? 52 : 35) * DEG2RAD, speed = hoop ? 6 + throwCharge * 9 : 9 + throwCharge * 20;
                throwBall = Vector3Add(pl.pos, {0, 0.7f, 0});
                throwVel = {sinf(throwAimYaw) * cosf(loft) * speed, sinf(loft) * speed, cosf(throwAimYaw) * cosf(loft) * speed};
                throwFlying = true;
                throwSwing = 1;
                sfx::Play(sfx::JUMP, 0.6f, 1.4f);
            }
            jumpHeld = false;
        }
        if (pl.level == BASKETBALL && !menuOpen) {   // Space or the left mouse button shoots; the camera looks toward the hoop
            bool offence = bbHolder == 0;   // with the ball Space shoots; without it Space jumps and E or a click swipes for a steal
            bbHeld = alive && offence && (IsKeyDown(KEY_SPACE) || IsMouseButtonDown(MOUSE_BUTTON_LEFT));
            bool ours = bbHolder >= 0 && bb[bbHolder].team == 0, passKey = IsKeyPressed(KEY_E) || IsKeyPressed(KEY_Q);
            if (alive && offence && passKey) bbPassReq = true;                          // pass
            else if (alive && ours && !offence && passKey) bbCallReq = true;            // call for it
            else if (alive && !ours && (passKey || IsKeyPressed(KEY_F) || IsMouseButtonPressed(MOUSE_BUTTON_LEFT))) bbStealReq = true;   // reach for it
            jumpHeld = alive && !offence && bb[0].a.dunkT < 0 && IsKeyDown(KEY_SPACE);
            if (IsKeyPressed(KEY_T) && !BbOnline()) {   // switch between 1 on 1 and 3 on 3
                bb3 = !bb3;
                BbNewGame(0);
                pl.finished = false; pl.time = 0;
                OwPopup(bb3 ? "3 on 3" : "1 on 1");
            }
            if (!shiftLock && !IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) {
                float target = atan2f(hoopRim.x - pl.pos.x, hoopRim.z - pl.pos.z) * 0.5f;
                camYaw += atan2f(sinf(target - camYaw), cosf(target - camYaw)) * fminf(1.0f, 3 * frame);
            }
        }
        // skiing: A and D steer the skis, S snowplows, W skates
        skiTurn = alive && pl.level == SKI ? (float)(IsKeyDown(KEY_A) || IsKeyDown(KEY_LEFT)) - (float)(IsKeyDown(KEY_D) || IsKeyDown(KEY_RIGHT)) : 0;
        skiBrake = alive && pl.level == SKI && (IsKeyDown(KEY_S) || IsKeyDown(KEY_DOWN));
        skiPush = alive && pl.level == SKI && (IsKeyDown(KEY_W) || IsKeyDown(KEY_UP));
        if (pl.level == GOLF && !menuOpen) {   // golf: A and D aim, hold Space for power and let go to swing, Q changes club
            golfAimYaw += ((float)IsKeyDown(KEY_A) - (float)IsKeyDown(KEY_D)) * 1.2f * frame;
            if (!shiftLock && !IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) camYaw += atan2f(sinf(golfAimYaw - camYaw), cosf(golfAimYaw - camYaw)) * fminf(1.0f, 6 * frame);
            else golfAimYaw = camYaw;
            bool green = GolfLie(golfBall.x, golfBall.z) == 0;
            static bool wasGreen = false;
            if (green != wasGreen) golfClub = green ? 1 : 0;
            wasGreen = green;
            if (IsKeyPressed(KEY_Q)) golfClub = 1 - golfClub;
            bool ready = !golfMoving && !golfHoled && !pl.finished;
            if (ready && IsKeyPressed(KEY_SPACE)) { golfCharging = true; golfCharge = 0; }
            if (golfCharging) golfCharge = fminf(1.0f, golfCharge + frame * 0.75f);
            if (golfCharging && IsKeyReleased(KEY_SPACE) && ready) {
                golfCharging = false;
                float loft = golfClub == 0 ? 28 * DEG2RAD : 0, speed = (golfClub == 0 ? 42.0f : 9.0f) * fmaxf(golfCharge, 0.03f);
                golfVel = {sinf(golfAimYaw) * cosf(loft) * speed, sinf(loft) * speed, cosf(golfAimYaw) * cosf(loft) * speed};
                golfRest = golfBall;
                golfMoving = true;
                golfFlight = 0;
                golfStrokes[golfHole]++;
                golfSwing = 1;
                sfx::Play(sfx::STEP, 0.9f, golfClub == 0 ? 2.4f : 3.0f);
            }
            jumpHeld = false;
        }
        if (alive && IsKeyPressed(KEY_SPACE) && (pl.level != BASKETBALL || (bbHolder != 0 && bb[0].a.dunkT < 0))) pl.jumpBuf = 0.12f;
        if (alive && IsKeyPressed(KEY_R)) {   // R: back to the checkpoint; restarts a ski run; nothing to reset in golf or throwing
            if (pl.level == SKI) FullReset();
            else if (pl.level != GOLF && !IsThrowGame(pl.level) && pl.level != CREATIVE && pl.level != BASKETBALL) Die();
        }
        if (!menuOpen && pl.finished && IsKeyPressed(KEY_ENTER)) FullReset();
        if (!menuOpen && pl.level >= 0 && IsKeyPressed(KEY_L)) GoToLobby();

        // ---- network ----
        if (client) {
            client->Poll();
            for (int idx : client->triggers) if (idx >= 0 && idx < (int)plats.size()) StartFall(idx);
            client->triggers.clear();
            for (auto& fm : client->forces) {
                if (fm.kind == net::FORCE_TELEPORT) { pl.pos = {fm.x, fm.y, fm.z}; pl.vel = {0, 0, 0}; Toast("The admin moved you"); }
                else if (fm.kind == net::FORCE_CHECKPOINT) {
                    for (auto& p : plats)
                        if (p.kind == CHECKPOINT && p.level == pl.level && p.cp == fm.value) { pl.checkpoint = fm.value; pl.spawn = SpawnOn(p); Respawn(); }
                } else if (fm.kind == net::FORCE_RESET) { FullReset(); Toast("The admin restarted the run"); }
            }
            client->forces.clear();
            for (auto& a : client->announcements) { announceText = a; announceTimer = 6; }
            client->announcements.clear();
            if (client->discordApp[0] && cfg.discordAppId.empty()) { cfg.discordAppId = client->discordApp; discordEdit = cfg.discordAppId; SaveSettings(); }
            if (client->kicked) {
                int k = client->kicked;
                GoOffline();
                FullReset();
                onlineError = k == 2 ? "You were banned from that server." : "You were removed from that server.";
                menuOpen = true; menuPage = 1; shiftLock = false; EnableCursor();
            }
        }
        if (GetTime() > nextAddrRefresh) { lanAddrs = net::LocalAddresses(); nextAddrRefresh = GetTime() + 10; }
        browser.Poll();

        // ---- Discord status ----
        presence.Update(cfg.discordOn, cfg.discordAppId, GetTime());
        if (!presence.joinRequest.empty()) { std::string j = presence.joinRequest; presence.joinRequest.clear(); StartJoin(j); joinEdit = j; }
        if (presence.Ready()) {
            std::string details = pl.level < 0 ? "In the lobby"
                                : pl.level == OPEN_WORLD ? "Running the open world"
                                : pl.level == GOLF ? TextFormat("Golf: hole %d of 3", golfHole + 1)
                                : pl.level == SKI && !pl.finished ? "Skiing downhill"
                                : IsMini(pl.level) ? TextFormat("Playing %s", levels[pl.level].name)
                                : pl.level == CREATIVE ? "Building in Creative"
                                : pl.finished ? TextFormat("Finished %s", levels[pl.level].name)
                                : TextFormat("%s: stage %d of %d", levels[pl.level].name, pl.checkpoint, levels[pl.level].stages);
            std::string state = "Playing solo", party, secret;
            int size = 1;
            if (client && client->connected) {
                state = std::string("In ") + client->serverName;
                secret = InviteAddress();
                party = "skyobby-" + secret;
                size = 1 + (int)remoteViews.size();
            }
            presence.SetActivity(details, state, startTime, party, size, net::MAX_PLAYERS, secret, GetTime());
        }

        // ---- simulation (follows the server's clock when online) ----
        auto step = [&]() {
            StepWorld();
            BuildSolids();
            StepCrates();
            if (pl.dead <= 0) StepPlayer(wish, jumpHeld);
        };
        if (client && client->haveClock) {
            double target = client->ServerTime();
            if (fabs(target - worldTime) > 0.5) worldTime = (float)target - DT;
            int n = 0;
            while (worldTime + DT <= target && n++ < 120) step();
        } else {
            acc += frame;
            int n = 0;
            while (acc >= DT && n++ < 120) { step(); acc -= DT; }
            if (acc > DT) acc = 0;
        }
        if (pl.dead > 0) { pl.dead -= frame; if (pl.dead <= 0) Respawn(); }
        UpdateEffects(frame);
        {   // footsteps on each footfall, ambience by height above the lava
            static float lastStep = 0;
            float speed = Vector2Length({pl.vel.x - pl.groundVel.x, pl.vel.z - pl.groundVel.z});
            float st = sinf(pl.walk);
            if (pl.grounded && pl.dead <= 0 && speed > 1.0f && ((st >= 0) != (lastStep >= 0))) {
                float vol = 0.25f + 0.35f * fminf(speed / WALK, 1.0f), pitch = Rand(0.85f, 1.15f);
                int pat = pl.groundSrc == 0 && pl.groundIdx >= 0 && pl.groundIdx < (int)plats.size() ? plats[pl.groundIdx].pat : P_WOOD;
                if (pat == P_MOSSY) { vol *= 0.7f; pitch *= 0.75f; }          // grass: soft and low
                else if (pat == P_METAL || pat == P_GOLD) pitch *= 1.7f;     // metal: bright
                else if (pat == P_WOOD) pitch *= 1.25f;                      // wood and crates
                else if (pat == P_RUBBER) { vol *= 0.8f; pitch *= 0.9f; }   // conveyor belt
                sfx::Play(sfx::STEP, vol, pitch);
            }
            lastStep = st;
            float above = pl.pos.y + 11.5f;
            sfx::UpdateAmbience(Clamp(1.0f - above / 40.0f, 0.2f, 1.0f) * 0.5f, 0.1f + Clamp(above / 25.0f, 0.0f, 1.0f) * 0.18f + speedFx * 0.5f);
        }
        if (!pl.finished && pl.level >= 0) pl.time += frame;
        if (pl.level < 0 && pl.dead <= 0 && !menuOpen)   // walk into a portal to start a level
            for (int i = 0; i < NUM_LEVELS; i++) {
                Vector3 c = Vector3Add(levels[i].portal, {0, 0.6f + PORTAL_HALF.y, 0});
                if (Overlap(pl.pos, pl.half, c, PORTAL_HALF)) { StartLevel(i); sfx::Play(sfx::CHECKPOINT, 0.6f, 0.8f); break; }
            }
        {   // record this run; keep it if it beats the best
            static bool wasFinished = false;
            if (!pl.finished && HasGhost(pl.level))
                while (ghostRec.size() <= (size_t)(pl.time / GHOST_DT) && ghostRec.size() < 200000) ghostRec.push_back({MyPose(), pl.dead > 0, pl.checkpoint});
            if (pl.finished && !wasFinished && !ghostRec.empty() && (GhostBestTime() <= 0 || pl.time < GhostBestTime())) {
                newBest = true;
                GhostBest() = ghostRec;
                GhostBestTime() = pl.time;
                SaveGhost();
            }
            wasFinished = pl.finished;
        }
        toastTimer -= frame;
        if (pl.tumble > 0) { pl.tumble -= frame; pl.tumbleAngle += 13 * frame; } else pl.tumbleAngle = 0;

        if (pl.level == SKI || pl.level == GOLF || IsThrowGame(pl.level) || (pl.level == BASKETBALL && (bb[0].a.action == ACT_SHOOT || bb[0].a.dunkT >= 0 || bb[0].a.follow > 0))) {}   // these modes set the facing themselves
        else if (shiftLock) pl.facing = camYaw;
        else if (Vector3Length(wish) > 0) {
            float target = atan2f(wish.x, wish.z);
            float diff = atan2f(sinf(target - pl.facing), cosf(target - pl.facing));
            pl.facing += diff * fminf(1.0f, 18.0f * frame);
        }
        float hs = Vector2Length({pl.vel.x - pl.groundVel.x, pl.vel.z - pl.groundVel.z});
        if (pl.level == OPEN_WORLD && !shiftLock && hs > 3) {   // at speed you face where you are going
            float target = atan2f(pl.vel.x, pl.vel.z);
            pl.facing += atan2f(sinf(target - pl.facing), cosf(target - pl.facing)) * fminf(1.0f, 10.0f * frame);
        }
        if (pl.grounded && hs > 0.3f && pl.level != SKI) pl.walk += fminf(hs, 13.0f) * frame * 1.75f;   // legs top out at a sprint
        golfSwing = fmaxf(0.0f, golfSwing - frame * 1.6f);
        throwSwing = fmaxf(0.0f, throwSwing - frame * 2.5f);

        remoteViews.clear();
        if (client) {
            sendTimer -= frame;
            if (sendTimer <= 0) { client->SendState(MyState()); sendTimer = 1.0f / 30.0f; }
            double renderT = client->ServerTime() - 0.1;
            for (int id = 0; id < net::MAX_PLAYERS; id++) {
                net::PlayerState s;
                if (!client->Sample(id, renderT, s)) { wasDead[id] = false; continue; }
                RemoteView v;
                v.id = id;
                v.pose = {{s.x, s.y, s.z}, s.facing, s.walk, s.amt, s.vy, (s.flags & 1) != 0, (s.flags & 2) != 0,
                          Vector3Normalize({s.tax, 0, s.taz + 1e-4f}), s.tumbleAngle};
                v.look = LookFor(id);
                v.dead = (s.flags & 4) != 0;
                v.finished = (s.flags & 8) != 0;
                v.checkpoint = s.checkpoint;
                v.level = (int)s.level - 1;
                v.deaths = s.deaths;
                v.time = s.time;
                v.name = client->remotes[id].name;
                if (v.dead && !wasDead[id]) {
                    SpawnDebris(v.pose.pos, v.pose.facing, {0, 0, 0}, v.look);
                    sfx::Play(sfx::DEATH, 0.7f / (1 + Vector3Distance(v.pose.pos, pl.pos) * 0.08f), Rand(0.92f, 1.08f));
                }
                wasDead[id] = v.dead;
                remoteViews.push_back(v);
            }
        }
        BbNetFrame(frame);
        if (bbShake > 0) bbShake = fmaxf(0, bbShake - frame * 1.5f);

        // ---- camera ----
        Vector3 target = Vector3Add(pl.pos, {0, 0.6f, 0});
        if (bbShake > 0) target = Vector3Add(target, {Rand(-1, 1) * bbShake * 0.15f, Rand(-1, 1) * bbShake * 0.15f, 0});   // a dunk shakes the camera
        if (shiftLock && pl.level != CREATIVE) target = Vector3Add(target, Vector3Scale(right, 0.9f));
        Vector3 back = {-fwd.x * cosf(camPitch), sinf(camPitch), -fwd.z * cosf(camPitch)};
        speedFx += (Clamp((pl.level == OPEN_WORLD || pl.level == SKI ? Vector3Length(pl.vel) - 14 : 0) / 45, 0, 1) - speedFx) * fminf(1.0f, frame * 4);
        if (pl.level == GOLF && golfMoving) { target = Vector3Add(golfBall, {0, 0.6f, 0}); back = Vector3Scale(back, 1.6f); }
        if (pl.level == SKY_DIVE) speedFx += (Clamp((-pl.vel.y - 15) / 50, 0, 1) - speedFx) * fminf(1.0f, frame * 4);
        float camD = camDist + speedFx * 3;
        float frac = RayFraction(target, Vector3Add(target, Vector3Scale(back, camD)));
        float dist = fmaxf(0.4f, frac * camD - (frac < 1 ? 0.3f : 0));
        cam.target = target;
        cam.position = Vector3Add(target, Vector3Scale(back, dist));
        cam.fovy = cfg.fov + speedFx * 26;
        if (pl.level == OPEN_WORLD || pl.level == SKI || pl.level == GOLF) {   // keep the camera above the ground
            float th = GroundHeight(pl.level, cam.position.x, cam.position.z) + 0.8f;
            if (cam.position.y < th) cam.position.y = th;
        }
        bool firstPerson = dist < 1.0f;

        BeginDrawing();

        // ---- shadow pass ----
        Vector3 lt = pl.dead > 0 ? pl.spawn : pl.pos;
        Vector3 eye = Vector3Subtract(lt, Vector3Scale(lightDir, 100));
        Matrix lightView = MatrixLookAt(eye, lt, {0, 1, 0});
        Matrix lightProj = MatrixOrtho(-SHADOW_HALF, SHADOW_HALF, -SHADOW_HALF, SHADOW_HALF, 1, 250);
        if (shadow.rt.id) {
            float texel = SHADOW_HALF * 2 / shadow.res;   // snap to whole texels so shadows don't shimmer
            Vector3 ls = Vector3Transform(lt, lightView);
            Vector3 snapped = {roundf(ls.x / texel) * texel, roundf(ls.y / texel) * texel, ls.z};
            Vector3 shift = Vector3Subtract(Vector3Transform(snapped, MatrixInvert(lightView)), lt);
            lightView = MatrixLookAt(Vector3Add(eye, shift), Vector3Add(lt, shift), {0, 1, 0});
            depthPass = true;
            SetPassShader();
            BeginTextureMode(shadow.rt);
            ClearBackground(WHITE);
            rlDrawRenderBatchActive();
            rlMatrixMode(RL_PROJECTION);
            rlPushMatrix();
            rlLoadIdentity();
            rlMultMatrixf(MatrixToFloat(lightProj));
            rlMatrixMode(RL_MODELVIEW);
            rlLoadIdentity();
            rlMultMatrixf(MatrixToFloat(lightView));
            rlEnableDepthTest();
            DrawScene(true);
            rlDrawRenderBatchActive();
            rlMatrixMode(RL_PROJECTION);
            rlPopMatrix();
            rlMatrixMode(RL_MODELVIEW);
            rlLoadIdentity();
            EndTextureMode();
            depthPass = false;
            SetPassShader();
        }
        Matrix lightVP = MatrixMultiply(lightView, lightProj);

        // ---- HDR scene pass ----
        BeginTextureMode(scene.rt);
        ClearBackground(BLACK);
        BeginMode3D(cam);
        float t = (float)GetTime();
        SetShaderValue(lit, locView, &cam.position, SHADER_UNIFORM_VEC3);
        SetShaderValue(lit, locTime, &t, SHADER_UNIFORM_FLOAT);
        SetShaderValue(lit, locDetail, &cfg.quality, SHADER_UNIFORM_INT);
        SetShaderValueMatrix(lit, locLightVP, lightVP);
        if (shadow.rt.id) {
            int slot = 10;
            rlEnableShader(lit.id);
            rlActiveTextureSlot(slot);
            rlEnableTexture(shadow.rt.depth.id);
            rlSetUniform(locShadow, &slot, SHADER_UNIFORM_INT, 1);
            rlActiveTextureSlot(0);
        }
        rlDisableBackfaceCulling();
        rlDisableDepthMask();
        DrawPart(sphere, MatrixMultiply(MatrixScale(600, 600, 600), MatrixTranslate(cam.position.x, cam.position.y, cam.position.z)), {1, 1, 1}, WHITE, P_SKY, 0);
        rlEnableDepthMask();
        rlEnableBackfaceCulling();
        DrawScene(!firstPerson);
        if (pl.level == CREATIVE && voxAim) {   // outline the block you are pointing at
            Vector3 c = Vector3Add(vox::Corner(voxHit[0], voxHit[1], voxHit[2]), {0.5f, 0.5f, 0.5f});
            const float e = 0.505f, w = 0.025f;
            Color ink = {12, 12, 12, 255};
            for (int i = -1; i <= 1; i += 2)   // the twelve edges as thin bars
                for (int j = -1; j <= 1; j += 2) {
                    Box({c.x, c.y + i * e, c.z + j * e}, {1.03f, w, w}, ink, 0, P_PLASTIC);
                    Box({c.x + i * e, c.y, c.z + j * e}, {w, 1.03f, w}, ink, 0, P_PLASTIC);
                    Box({c.x + i * e, c.y + j * e, c.z}, {w, w, 1.03f}, ink, 0, P_PLASTIC);
                }
        }
        rlDisableDepthMask();
        BeginBlendMode(BLEND_ALPHA);
        DrawVolcanoSmoke();
        EndBlendMode();
        rlEnableDepthMask();
        if (showGhost && !pl.finished && HasGhost(pl.level) && GhostBest().size() > 1) {   // the best run, replayed at the same run time
            float ft = pl.time / GHOST_DT;
            size_t i = std::min((size_t)ft, GhostBest().size() - 2);
            float k = Clamp(ft - i, 0, 1);
            const GhostFrame &a = GhostBest()[i], &b = GhostBest()[i + 1];
            bool ended = (size_t)ft >= GhostBest().size() - 1;
            if (!a.dead && !b.dead && !ended) {
                Pose g = a.pose;
                g.pos = Vector3Lerp(a.pose.pos, b.pose.pos, k);
                float df = b.pose.facing - a.pose.facing;
                while (df > PI) df -= 2 * PI;
                while (df < -PI) df += 2 * PI;
                g.facing = a.pose.facing + df * k;
                if (fabsf(b.pose.walk - a.pose.walk) < 3) g.walk = a.pose.walk + (b.pose.walk - a.pose.walk) * k;
                if (Vector3Distance(g.pos, cam.position) > 1.2f) {
                    rlDisableDepthMask();
                    BeginBlendMode(BLEND_ADDITIVE);
                    DrawGhost(g);
                    EndBlendMode();
                    rlEnableDepthMask();
                }
            }
        }
        DrawEffects();
        EndMode3D();
        EndTextureMode();
        if (shadow.rt.id) { rlActiveTextureSlot(10); rlDisableTexture(); rlActiveTextureSlot(0); }

        // ---- ambient occlusion ----
        if (cfg.ao) {
            float tanHalf = tanf(cam.fovy * DEG2RAD * 0.5f), aspect = (float)rw / rh;
            Vector2 proj = {tanHalf * aspect, tanHalf}, clip = {0.1f, 1500.0f};
            BeginTextureMode(aoRT.rt);
            BeginShaderMode(ssao);
            SetShaderValue(ssao, lProj, &proj, SHADER_UNIFORM_VEC2);
            SetShaderValue(ssao, lClip, &clip, SHADER_UNIFORM_VEC2);
            Blit(scene.rt.depth, aoRT);
            EndShaderMode();
            EndTextureMode();
        }

        // ---- bloom ----
        if (cfg.bloom) {
            for (int i = 0; i < 5; i++) {
                Texture2D src = i == 0 ? scene.rt.texture : bloom[i - 1].rt.texture;
                Vector2 tx = {1.0f / src.width, 1.0f / src.height};
                int pre = i == 0 ? 1 : 0;
                BeginTextureMode(bloom[i].rt);
                BeginShaderMode(down);
                SetShaderValue(down, lDownTexel, &tx, SHADER_UNIFORM_VEC2);
                SetShaderValue(down, lPre, &pre, SHADER_UNIFORM_INT);
                Blit(src, bloom[i]);
                EndShaderMode();
                EndTextureMode();
            }
            for (int i = 3; i >= 0; i--) {
                Texture2D src = bloom[i + 1].rt.texture;
                Vector2 tx = {1.0f / src.width, 1.0f / src.height};
                BeginTextureMode(bloom[i].rt);
                BeginBlendMode(BLEND_ADDITIVE);
                BeginShaderMode(up);
                SetShaderValue(up, lUpTexel, &tx, SHADER_UNIFORM_VEC2);
                Blit(src, bloom[i]);
                EndShaderMode();
                EndBlendMode();
                EndTextureMode();
            }
        }

        // ---- composite: AO, sun rays, bloom, tone mapping, grading ----
        Vector3 sunPoint = Vector3Subtract(cam.position, Vector3Scale(lightDir, 1000));
        Vector2 sp = GetWorldToScreenEx(sunPoint, cam, rw, rh);
        Vector2 sunUV = {sp.x / rw, 1.0f - sp.y / rh};
        Vector3 camF = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
        float sunVis = cfg.rays ? Clamp((Vector3DotProduct(camF, Vector3Negate(lightDir)) - 0.2f) / 0.5f, 0, 1) : 0;
        Vector2 aoTexel = {1.0f / aoRT.w, 1.0f / aoRT.h}, res = {(float)rw, (float)rh};
        int aoOn = cfg.ao, filmOn = cfg.film;
        float bloomAmt = cfg.bloom ? 0.045f : 0.0f;
        BeginTextureMode(ldr.rt);
        BeginShaderMode(comp);
        SetShaderValueTexture(comp, lAo, aoRT.rt.texture);
        SetShaderValueTexture(comp, lBloom, bloom[0].rt.texture);
        SetShaderValueTexture(comp, lDepth, scene.rt.depth);
        SetShaderValue(comp, lAoTexel, &aoTexel, SHADER_UNIFORM_VEC2);
        SetShaderValue(comp, lSun, &sunUV, SHADER_UNIFORM_VEC2);
        SetShaderValue(comp, lSunVis, &sunVis, SHADER_UNIFORM_FLOAT);
        SetShaderValue(comp, lCTime, &t, SHADER_UNIFORM_FLOAT);
        SetShaderValue(comp, lRes, &res, SHADER_UNIFORM_VEC2);
        SetShaderValue(comp, lAoOn, &aoOn, SHADER_UNIFORM_INT);
        SetShaderValue(comp, lFilm, &filmOn, SHADER_UNIFORM_INT);
        SetShaderValue(comp, lBloomAmt, &bloomAmt, SHADER_UNIFORM_FLOAT);
        {
            Matrix view = MatrixLookAt(cam.position, cam.target, cam.up);
            Matrix proj = MatrixPerspective(cam.fovy * DEG2RAD, (double)rw / rh, 0.1, 1500.0);
            SetShaderValueMatrix(comp, lInvVP, MatrixInvert(MatrixMultiply(view, proj)));
            SetShaderValue(comp, lCamPos, &cam.position, SHADER_UNIFORM_VEC3);
            int volOn = (cfg.rays && cfg.quality >= 1 && shadow.rt.id) ? 1 : 0;
            SetShaderValue(comp, lVolOn, &volOn, SHADER_UNIFORM_INT);
            SetShaderValue(comp, lSpeedFx, &speedFx, SHADER_UNIFORM_FLOAT);
            SetShaderValue(comp, lSunDir, &lightDir, SHADER_UNIFORM_VEC3);
            SetShaderValueMatrix(comp, lLightVPc, lightVP);
            if (shadow.rt.id) SetShaderValueTexture(comp, lShadowTex, shadow.rt.depth);
        }
        Blit(scene.rt.texture, ldr);
        EndShaderMode();
        EndTextureMode();

        // ---- to the screen, with anti-aliasing ----
        ClearBackground(BLACK);
        if (cfg.aa) {
            BeginShaderMode(fxaa);
            Vector2 rcp = {1.0f / rw, 1.0f / rh};
            SetShaderValue(fxaa, lRcp, &rcp, SHADER_UNIFORM_VEC2);
        }
        DrawTexturePro(ldr.rt.texture, {0, 0, (float)rw, -(float)rh}, {0, 0, (float)sw, (float)shh}, {0, 0}, 0, WHITE);
        if (cfg.aa) EndShaderMode();

        // ---- HUD ----
        auto Text = [&](const char* s, float x, float y, float size, Color c, bool center = false) {
            Vector2 m = MeasureTextEx(font, s, size, 1);
            float px = center ? x - m.x / 2 : x;
            DrawTextEx(font, s, {px + 2, y + 2}, size, 1, Fade(BLACK, 0.4f));
            DrawTextEx(font, s, {px, y}, size, 1, c);
        };
        int mins = (int)(pl.time / 60);
        float secs = fmodf(pl.time, 60);

        if (pl.level == BASKETBALL && BbN() > 2)   // names over the CPU players: blue your team, red theirs
            for (int i = 1; i < BbN(); i++) {
                Vector3 head = Vector3Add(Feet(i), {0, pl.half.y * 2 + 0.45f, 0});
                if (Vector3DotProduct(Vector3Subtract(head, cam.position), camF) <= 0) continue;
                Vector2 sp2 = GetWorldToScreenEx(head, cam, sw, shh);
                Text(bb[i].name.c_str(), sp2.x, sp2.y, 18, bb[i].team == 0 ? Color{140, 200, 255, 255} : Color{255, 130, 120, 255}, true);
            }
        for (auto& rv : remoteViews) {   // name tags
            if (rv.dead) continue;
            Vector3 head = Vector3Add(rv.pose.pos, {0, 1.25f, 0});
            Vector3 toHead = Vector3Subtract(head, cam.position);
            if (Vector3DotProduct(toHead, camF) <= 0 || Vector3Length(toHead) > 70) continue;
            Vector2 sp2 = GetWorldToScreenEx(head, cam, sw, shh);
            Text(rv.name.c_str(), sp2.x, sp2.y, 20, WHITE, true);
        }

        bool noTimer = pl.level < 0 || pl.level == OPEN_WORLD || pl.level == GOLF || pl.level == CREATIVE || IsMini(pl.level);
        float hudH = noTimer ? -10 : GhostBestTime() > 0 ? 118 : 92;
        if (!noTimer) {   // run timer, deaths and best time
            DrawRectangleRounded({16, 16, 210, hudH}, 0.25f, 10, Fade(BLACK, 0.4f));
            Text(TextFormat("%d:%05.2f", mins, secs), 30, 24, 40, WHITE);
            Text(TextFormat("Deaths  %d", pl.deaths), 30, 72, 22, {255, 220, 220, 255});
            if (GhostBestTime() > 0)
                Text(TextFormat("Best  %d:%05.2f", (int)GhostBestTime() / 60, fmodf(GhostBestTime(), 60)), 30, 98, 22, {150, 215, 255, 255});
        }
        if (cfg.showFps) Text(TextFormat("%d FPS", GetFPS()), 30, 26 + hudH, 20, {200, 255, 200, 255});

        int stages = pl.level >= 0 ? levels[pl.level].stages : 0;
        int stage = pl.finished ? stages : pl.checkpoint;
        float bw = 300, bx = sw / 2.0f - bw / 2;
        if (pl.level == OPEN_WORLD) {   // speed, top speed, orbs, and landing call-outs
            float sp = Vector3Length(pl.vel) * 3.6f;
            DrawRectangleRounded({bx - 16, 14, bw + 32, 70}, 0.3f, 10, Fade(BLACK, 0.4f));
            Text(TextFormat("%d km/h", (int)sp), sw / 2.0f, 16, 40, sp > 150 ? Color{120, 225, 255, 255} : WHITE, true);
            float fillW = bw * Clamp(sp / (OW_MAX * 3.6f), 0, 1);
            DrawRectangleRounded({bx, 62, bw, 10}, 1.0f, 6, Fade(WHITE, 0.2f));
            DrawRectangleRounded({bx, 62, fillW, 10}, 1.0f, 6, {90, 200, 255, 255});
            DrawRectangleRounded({16, 16, 230, 92}, 0.25f, 10, Fade(BLACK, 0.4f));
            Text(TextFormat("Top  %d km/h", (int)(owTopSpeed * 3.6f)), 30, 26, 24, WHITE);
            Text(TextFormat("Orbs  %d", owOrbs), 30, 58, 24, {150, 225, 255, 255});
            if (owPopupTimer > 0) Text(owPopup, sw / 2.0f, 110, 36, Fade({140, 230, 255, 255}, fminf(1.0f, owPopupTimer * 2)), true);
            if (showHelp) Text("Ctrl or E  dive", sw / 2.0f, shh - 30.0f, 20, Fade(WHITE, 0.7f), true);
        } else if (pl.level == SKI) {   // speed and gates
            float sp = Vector3Length(pl.vel) * 3.6f;
            DrawRectangleRounded({bx - 16, 14, bw + 32, 70}, 0.3f, 10, Fade(BLACK, 0.4f));
            Text(TextFormat("%d km/h", (int)sp), sw / 2.0f, 16, 36, WHITE, true);
            Text(TextFormat("Gates  %d / %d", gatesPassed, (int)gates.size()), sw / 2.0f, 54, 22, {200, 225, 255, 255}, true);
            if (owPopupTimer > 0) Text(owPopup, sw / 2.0f, 110, 34, Fade({255, 150, 130, 255}, fminf(1.0f, owPopupTimer * 2)), true);
            if (showHelp) Text("A/D  steer    S  brake    W  skate    Space  jump", sw / 2.0f, shh - 30.0f, 20, Fade(WHITE, 0.75f), true);
        } else if (pl.level == GOLF) {   // hole, par, strokes, club, power, scorecard
            GolfHole& g = golfHoles[golfHole];
            DrawRectangleRounded({bx - 46, 14, bw + 92, 70}, 0.3f, 10, Fade(BLACK, 0.4f));
            Text(TextFormat("Hole %d / 3     Par %d", golfHole + 1, g.par), sw / 2.0f, 18, 30, WHITE, true);
            Text(TextFormat("Strokes  %d", golfStrokes[golfHole]), sw / 2.0f, 54, 22, {200, 255, 200, 255}, true);
            DrawRectangleRounded({16, 16, 250, 118}, 0.2f, 10, Fade(BLACK, 0.4f));
            Text(golfClub == 0 ? "Driver" : "Putter", 30, 24, 30, {170, 255, 120, 255});
            Text("Q  change club", 30, 58, 18, LIGHTGRAY);
            int total = 0, par = 0;
            for (int i = 0; i <= golfHole; i++) { total += golfStrokes[i]; par += golfHoles[i].par; }
            Text(TextFormat("Total %d  (par %d)", total, par), 30, 88, 22, WHITE);
            if (golfCharging) {
                float pw = 360, px = sw / 2.0f - pw / 2, py = shh - 90.0f;
                DrawRectangleRounded({px - 6, py - 6, pw + 12, 32}, 0.4f, 8, Fade(BLACK, 0.5f));
                Color pc = golfCharge < 0.5f ? Color{120, 230, 120, 255} : golfCharge < 0.85f ? Color{250, 210, 70, 255} : Color{250, 90, 70, 255};
                DrawRectangleRounded({px, py, pw * golfCharge, 20}, 0.5f, 8, pc);
                Text("Power", sw / 2.0f, py - 30, 20, WHITE, true);
            }
            if (showHelp) Text("A/D  aim    hold Space  power, let go  swing    Q  club", sw / 2.0f, shh - 30.0f, 20, Fade(WHITE, 0.75f), true);
        } else if (pl.level == CREATIVE) {   // crosshair, hotbar and help
            float cxs = sw / 2.0f, cys = shh / 2.0f;
            DrawRectangle((int)cxs - 10, (int)cys - 1, 20, 3, Fade(WHITE, 0.85f));
            DrawRectangle((int)cxs - 1, (int)cys - 10, 3, 20, Fade(WHITE, 0.85f));
            float slot = 54, hx = sw / 2.0f - slot * 5, hy = shh - 76.0f;
            DrawRectangleRounded({hx - 8, hy - 8, slot * 10 + 16, slot + 16}, 0.2f, 8, Fade(BLACK, 0.45f));
            for (int k = 0; k < 10; k++) {
                Rectangle r = {hx + k * slot + 4, hy + 4, slot - 8, slot - 8};
                DrawRectangleRec(r, vox::SWATCH[vox::GRASS + k]);
                DrawRectangleLinesEx({r.x - 3, r.y - 3, r.width + 6, r.height + 6}, k == voxSel ? 4 : 1, k == voxSel ? WHITE : Fade(WHITE, 0.3f));
                Text(TextFormat("%d", (k + 1) % 10), r.x + 3, r.y + 1, 16, Fade(BLACK, 0.7f));
            }
            Text(vox::NAMES[vox::GRASS + voxSel], sw / 2.0f, hy - 36, 26, WHITE, true);
            DrawRectangleRounded({bx - 46, 14, bw + 92, 70}, 0.3f, 10, Fade(BLACK, 0.4f));
            Text("Creative", sw / 2.0f, 16, 30, levels[CREATIVE].color, true);
            Text(TextFormat("%s%s", voxFly ? "Flying" : "Building", vox::shared ? "  -  shared with everyone here" : ""), sw / 2.0f, 52, 22, WHITE, true);
            if (showHelp) Text("Left click break   Right click place   1-0 or wheel  block   F fly   V view   L lobby",
                               sw / 2.0f, 104, 20, Fade(WHITE, 0.8f), true);
        } else if (IsMini(pl.level)) {   // minigame: its score and best
            const char* name = levels[pl.level].name;
            float best = miniBest[MiniIndex(pl.level)];
            const char* score = pl.level == LAVA_RISE ? TextFormat("Height  %d m", (int)miniScore)
                              : pl.level == FALLING_FLOOR || pl.level == SWEEPER ? TextFormat("Survived  %.1f s", pl.time)
                              : pl.level == SKY_DIVE ? TextFormat("Rings  %d / %d", skyRingsHit, (int)skyRings.size())
                              : pl.level == BOUNCE_CLIMB ? TextFormat("Height  %d m", (int)miniScore)
                              : pl.level == METEOR ? TextFormat("Survived  %.1f s", pl.time)
                              : pl.level == COIN_RUSH ? TextFormat("Coins  %d     %d s left", (int)miniScore, std::max(0, 60 - (int)pl.time))
                              : pl.level == COLOR_FLOOR ? TextFormat("Rounds  %d", colorRound)
                              : pl.level == BASKETBALL ? TextFormat(BbN() > 2 ? "HOME %d  -  %d AWAY%s      %d:%02d" : "YOU %d  -  %d %s      %d:%02d", (int)miniScore, bbOppScore, BbN() > 2 ? "" : bbOppName.c_str(), std::max(0, (int)ceilf(bbGameClock)) / 60, std::max(0, (int)ceilf(bbGameClock)) % 60)
                              : TextFormat("Score  %d     throw %d / 10", (int)miniScore, std::min(throwIdx + 1, 10));
            DrawRectangleRounded({bx - 46, 14, bw + 92, 70}, 0.3f, 10, Fade(BLACK, 0.4f));
            Text(name, sw / 2.0f, 16, 30, levels[pl.level].color, true);
            Text(score, sw / 2.0f, 52, 22, WHITE, true);
            if (best > 0) Text(TextFormat("Best  %d", (int)best), 30, 26, 24, {150, 215, 255, 255});
            if (owPopupTimer > 0) Text(owPopup, sw / 2.0f, 110, 36, Fade({140, 230, 255, 255}, fminf(1.0f, owPopupTimer * 2)), true);
            const char* help = pl.level == LAVA_RISE ? "Climb!  The lava keeps coming"
                             : pl.level == FALLING_FLOOR ? "Tiles fall once you step on them. Stay up!"
                             : pl.level == SWEEPER ? "Jump the bars. They keep speeding up"
                             : pl.level == SKY_DIVE ? "Jump off, steer through the rings, land on the target.  Ctrl/E dive"
                             : pl.level == BOUNCE_CLIMB ? "Bounce from pad to pad. How high can you go?"
                             : pl.level == METEOR ? "Watch for the red circles. Don't get hit!"
                             : pl.level == COIN_RUSH ? "Grab as many coins as you can in a minute"
                             : pl.level == COLOR_FLOOR ? "Stand on the called colour before the others drop"
                             : pl.level == BASKETBALL ? bbHolder == 0 ? (BbN() > 2 ? "Space: shoot (let go at the top of the meter), dunk driving at the rim.  E: pass    T: 1 on 1" : "Space: shoot (let go at the top of the meter), dunk driving at the rim.  T: 3 on 3")
                                                       : bbHolder >= 0 && bb[bbHolder].team == 0 ? "E: call for the ball.  Cut to the rim for an alley-oop"
                                                       : bbHolder < 0 ? (bbState == BB_LOOSE ? "Loose ball: go get it!" : "")
                                                       : "Defence: Space to jump and contest, E or click to reach for a steal"
                             : "A/D  aim    hold Space  power, let go  throw";
            if (showHelp) Text(help, sw / 2.0f, shh - 30.0f, 20, Fade(WHITE, 0.75f), true);
            if (pl.level == BASKETBALL && !pl.finished) {   // shot clock, streak, the shot meter beside you, the release feedback
                DrawRectangleRounded({sw - 140.0f, 96, 110, 78}, 0.25f, 6, {16, 16, 20, 210});
                Text(TextFormat("%d", (int)ceilf(fmaxf(bbShotClock, 0))), sw - 85.0f, 100, 46, bbShotClock < 5 ? Color{255, 70, 60, 255} : Color{255, 190, 60, 255}, true);
                Text("SHOT CLOCK", sw - 85.0f, 150, 14, {200, 200, 200, 255}, true);
                if (bbStreak >= 3) Text(TextFormat("ON FIRE  x%d", bbStreak), sw / 2.0f, 96, 30, {255, 140, 40, 255}, true);
                Text(bbHolder >= 0 && bb[bbHolder].team == 0 ? "OFFENCE" : bbHolder >= 0 ? "DEFENCE" : "", sw - 85.0f, 180, 18, bbHolder == 0 ? Color{255, 200, 90, 255} : Color{140, 200, 255, 255}, true);
                if (bbNeedClear && bbHolder == 0) Text("Take it back past the arc", sw / 2.0f, shh * 0.3f + 48, 24, {255, 225, 80, 255}, true);
                if (bbWaitingHost) Text(TextFormat("Waiting for %s to start the game", bbOppName.c_str()), sw / 2.0f, shh * 0.4f, 30, WHITE, true);
                bool shooting = bb[0].a.action == ACT_SHOOT;
                if (shooting || bbMeterShow > 0) {
                    Vector2 sp = GetWorldToScreenEx(Vector3Add(pl.pos, {0, 0.4f, 0}), cam, sw, shh);
                    float H = 150, W = 16, x = sp.x + 70, yb = sp.y + H / 2, px = H / 1.2f;
                    float val = fminf(shooting ? bb[0].a.meter : bbMeterVal, 1.2f), win = shooting ? BbWindow() : bbMeterWin;
                    DrawRectangleRounded({x - 4, yb - H - 4, W + 8, H + 8}, 0.4f, 6, {10, 10, 12, 210});
                    DrawRectangle((int)x, (int)(yb - (0.9f + win) * px), (int)W, (int)(2 * win * px), {60, 220, 100, 230});
                    DrawRectangle((int)x, (int)(yb - val * px), (int)W, (int)(val * px), shooting ? Color{255, 255, 255, 200} : bbMeterColor);
                    DrawRectangle((int)x - 3, (int)(yb - 0.9f * px), (int)W + 6, 2, {255, 255, 255, 255});
                }
                if (bbFeedbackT > 0) Text(bbFeedback, sw / 2.0f, shh * 0.3f, 40, Fade(bbFeedbackColor, fminf(1.0f, bbFeedbackT * 2)), true);
            }
            if (pl.level == COLOR_FLOOR && !pl.finished) {   // the colour to find, and the time left
                Color c = PALETTE[colorTarget];
                float bwid = 260, bxp = sw / 2.0f - bwid / 2;
                DrawRectangleRounded({bxp, 96, bwid, 64}, 0.3f, 8, colorPhase == 0 ? c : Fade(c, 0.4f));
                Text(colorPhase == 0 ? PALETTE_NAMES[colorTarget] : "Hold on!", sw / 2.0f, 106, 40, WHITE, true);
                if (colorPhase == 0) DrawRectangleRounded({bxp, 166, bwid * Clamp(colorTimer / fmaxf(1.4f, 4.0f - colorRound * 0.25f), 0, 1), 10}, 1.0f, 6, WHITE);
            }
            if (throwCharging) {
                float pw = 360, px = sw / 2.0f - pw / 2, py = shh - 90.0f;
                DrawRectangleRounded({px - 6, py - 6, pw + 12, 32}, 0.4f, 8, Fade(BLACK, 0.5f));
                DrawRectangleRounded({px, py, pw * throwCharge, 20}, 0.5f, 8, {255, 110, 160, 255});
            }
        } else if (pl.level >= 0) {
            DrawRectangleRounded({bx - 16, 14, bw + 32, 70}, 0.3f, 10, Fade(BLACK, 0.4f));
            Text(TextFormat("%s   stage %d / %d", levels[pl.level].name, stage, stages), sw / 2.0f, 20, 28, WHITE, true);
            for (int i = 0; i < stages; i++) {
                float seg = (bw - (stages - 1) * 6) / stages;
                DrawRectangleRounded({bx + i * (seg + 6), 58, seg, 12}, 1.0f, 6, i < stage ? Color{90, 230, 130, 255} : Fade(WHITE, 0.25f));
            }
        } else {   // the lobby: names and best times over the portals
            DrawRectangleRounded({bx - 46, 14, bw + 92, 70}, 0.3f, 10, Fade(BLACK, 0.4f));
            Text("Lobby", sw / 2.0f, 18, 30, WHITE, true);
            Text("Levels ahead, minigames behind you", sw / 2.0f, 54, 20, LIGHTGRAY, true);
            Vector3 camF2 = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
            for (int i = 0; i < NUM_LEVELS; i++) {
                Vector3 at = Vector3Add(levels[i].portal, {0, 6.7f, 0});
                if (Vector3DotProduct(Vector3Subtract(at, cam.position), camF2) <= 0) continue;
                bool frontRow = levels[i].portal.z > LOBBY_CZ;   // only the row you are facing, and not from far off
                if ((frontRow ? camF2.z < 0.2f : camF2.z > -0.2f) || Vector3Distance(at, cam.position) > 30) continue;
                Vector2 sp3 = GetWorldToScreenEx(at, cam, sw, shh);
                float ls = Clamp(12.0f / Vector3Distance(at, cam.position), 0.55f, 1.0f);   // smaller further away, so they don't overlap
                if (sp3.y < 120) continue;   // would cover the banner at the top
                Text(levels[i].name, sp3.x, sp3.y - 30 * ls, 30 * ls, levels[i].color, true);
                if (i == OPEN_WORLD) Text("Run fast", sp3.x, sp3.y + 8 * ls, 20 * ls, WHITE, true);
                if (i == GOLF) Text("3 holes", sp3.x, sp3.y + 8 * ls, 20 * ls, WHITE, true);
                if (i == SKI && ghostTimes[i] <= 0) Text("Downhill", sp3.x, sp3.y + 8 * ls, 20 * ls, WHITE, true);
                if (i == CREATIVE) Text("Build anything", sp3.x, sp3.y + 8 * ls, 20 * ls, WHITE, true);
                if (IsMini(i)) Text(miniBest[MiniIndex(i)] > 0 ? TextFormat("Best %d", (int)miniBest[MiniIndex(i)]) : "Minigame", sp3.x, sp3.y + 8 * ls, 20 * ls, WHITE, true);
                if (HasGhost(i) && ghostTimes[i] > 0) Text(TextFormat("Best %d:%05.2f", (int)ghostTimes[i] / 60, fmodf(ghostTimes[i], 60)), sp3.x, sp3.y + 8 * ls, 20 * ls, WHITE, true);
            }
        }

        if (client) {   // player list
            struct Row { std::string name; int stage; bool fin; float time; bool me; int level; };
            std::vector<Row> rows = {{std::string(client->name) + " (you)", stage, pl.finished, pl.time, true, pl.level}};
            for (auto& rv : remoteViews) rows.push_back({rv.name, rv.checkpoint, rv.finished, rv.time, false, rv.level});
            std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
                if (a.fin != b.fin) return a.fin;
                if (a.fin) return a.time < b.time;
                return a.stage > b.stage;
            });
            float lw = 270, lx = sw - lw - 16, ly = 16;
            DrawRectangleRounded({lx, ly, lw, 44.0f + rows.size() * 26}, 0.12f, 10, Fade(BLACK, 0.4f));
            Text(client->connected && client->serverName[0] ? client->serverName : "Players", lx + 14, ly + 10, 22, WHITE);
            for (size_t i = 0; i < rows.size(); i++) {
                float y = ly + 40 + i * 26;
                Color c = rows[i].me ? Color{255, 230, 120, 255} : WHITE;
                Text(rows[i].name.c_str(), lx + 14, y, 19, c);
                int lv = rows[i].level;
                const char* rt = lv < 0 ? "Lobby" : lv == OPEN_WORLD ? "Open world" : lv == GOLF ? "Golf" : IsMini(lv) || lv == CREATIVE ? levels[lv].name
                               : lv == SKI && !rows[i].fin ? "Skiing"
                               : rows[i].fin ? TextFormat("%s %d:%05.2f", levels[lv].name, (int)(rows[i].time / 60), fmodf(rows[i].time, 60))
                               : TextFormat("%s %d/%d", levels[lv].name, rows[i].stage, levels[lv].stages);
                Text(rt, lx + lw - 14 - MeasureTextEx(font, rt, 19, 1).x, y, 19, c);
            }
            if (!menuOpen) {
                const char* status = client->full ? "That server is full"
                                   : !client->connected ? TextFormat("Connecting to %s...", onlineMode == 1 ? "your server" : joinAddr.c_str())
                                   : nullptr;
                if (status) Text(status, sw / 2.0f, shh - 34.0f, 20, WHITE, true);
            }
        }

        announceTimer -= frame;
        if (announceTimer > 0 && !announceText.empty()) {
            float aw = MeasureTextEx(font, announceText.c_str(), 26, 1).x + 60, a = fminf(1.0f, announceTimer);
            DrawRectangleRounded({sw / 2.0f - aw / 2, 150, aw, 70}, 0.3f, 10, Fade({20, 24, 34, 255}, 0.85f * a));
            Text("Announcement", sw / 2.0f, 158, 18, Fade({255, 210, 90, 255}, a), true);
            Text(announceText.c_str(), sw / 2.0f, 182, 26, Fade(WHITE, a), true);
        }
        if (toastTimer > 0) Text(toastText, sw / 2.0f, 100 - (1.8f - toastTimer) * 6, 44, Fade({120, 255, 160, 255}, fminf(1.0f, toastTimer * 2)), true);
        splitTimer -= frame;
        if (splitTimer > 0) Text(splitText, sw / 2.0f, 152, 34, Fade(splitAhead ? Color{110, 255, 140, 255} : Color{255, 120, 110, 255}, fminf(1.0f, splitTimer * 2)), true);
        if (pl.dead > 0) Text("Respawning...", sw / 2.0f, shh / 2.0f - 20, 36, WHITE, true);
        if (shiftLock && pl.level != CREATIVE) Text("Shift lock", 30, cfg.showFps ? 140.0f : 116.0f, 20, WHITE);

        if (showHelp && !menuOpen && pl.level != CREATIVE) {
            DrawRectangleRounded({16, (float)shh - 160, 400, 144}, 0.15f, 10, Fade(BLACK, 0.4f));
            const char* lines[] = {"WASD  move", "Space  jump (hold to keep jumping)", "Right mouse  look around",
                                   "Shift  shift lock    Scroll  zoom", "R  reset   G  ghost   L  lobby   H  hide   Esc  menu"};
            for (int i = 0; i < 5; i++) Text(lines[i], 30, shh - 150.0f + i * 26, 20, WHITE);
        }

        if (pl.finished && !menuOpen) {
            float w = 520, h = 270, x = sw / 2.0f - w / 2, y = shh / 2.0f - h / 2;
            DrawRectangleRounded({x, y, w, h}, 0.15f, 10, Fade(BLACK, 0.7f));
            if (IsMini(pl.level)) {
                bool timed = pl.level == FALLING_FLOOR || pl.level == SWEEPER || pl.level == METEOR;
                int sc = (int)(timed ? pl.time : miniScore);
                const char* what = pl.level == LAVA_RISE || pl.level == BOUNCE_CLIMB ? "m high" : timed ? "seconds"
                                 : pl.level == COIN_RUSH ? "coins" : pl.level == COLOR_FLOOR ? "rounds" : "points";
                bool top = (pl.level == LAVA_RISE && miniScore > 100) || (pl.level == BOUNCE_CLIMB && miniScore > 150);
                Text(top ? "You reached the top!" : pl.level == COIN_RUSH && pl.time >= 59.9f ? "Time's up!" : pl.level == BASKETBALL ? (miniScore > bbOppScore ? "You win!" : miniScore < bbOppScore ? "You lose" : "Tie game") : "Game over", sw / 2.0f, y + 30, 50, {255, 210, 70, 255}, true);
                Text(pl.level == BASKETBALL ? (BbN() > 2 ? TextFormat("Home %d - %d Away", (int)miniScore, bbOppScore) : TextFormat("%d - %d  vs %s", (int)miniScore, bbOppScore, bbOppName.c_str())) : TextFormat("%d %s", sc, what), sw / 2.0f, y + 110, 30, WHITE, true);
                if (miniNewBest) Text("New best!", sw / 2.0f, y + 155, 28, {120, 220, 255, 255}, true);
                else Text(TextFormat("Best %d", (int)miniBest[MiniIndex(pl.level)]), sw / 2.0f, y + 155, 26, {150, 215, 255, 255}, true);
            } else if (pl.level == GOLF) {
                int total = golfStrokes[0] + golfStrokes[1] + golfStrokes[2], par = golfHoles[0].par + golfHoles[1].par + golfHoles[2].par;
                Text("Course complete!", sw / 2.0f, y + 30, 50, {255, 210, 70, 255}, true);
                Text(TextFormat("Strokes %d   (par %d)", total, par), sw / 2.0f, y + 110, 28, WHITE, true);
                Text(TextFormat("%d  -  %d  -  %d", golfStrokes[0], golfStrokes[1], golfStrokes[2]), sw / 2.0f, y + 155, 26, {200, 255, 200, 255}, true);
            } else {
            Text(pl.level == SKI ? "Run complete!" : TextFormat("You beat %s!", levels[std::max(pl.level, 0)].name), sw / 2.0f, y + 30, 50, {255, 210, 70, 255}, true);
            Text(TextFormat("Time %d:%05.2f      Deaths %d", mins, secs, pl.deaths), sw / 2.0f, y + 110, 28, WHITE, true);
            if (newBest) Text("New personal best!", sw / 2.0f, y + 155, 28, {120, 220, 255, 255}, true);
            else Text(TextFormat("Best %d:%05.2f", (int)GhostBestTime() / 60, fmodf(GhostBestTime(), 60)), sw / 2.0f, y + 155, 26, {150, 215, 255, 255}, true);
            }
            Text("Enter  play again        L  back to lobby", sw / 2.0f, y + 205, 24, LIGHTGRAY, true);
        }

        // ---- Esc menu ----
        if (menuOpen) {
            ui.Begin();
            DrawRectangle(0, 0, sw, shh, Fade(BLACK, 0.45f));
            float W = 860, H = 660, X = sw / 2.0f - W / 2, Y = std::max(8.0f, shh / 2.0f - H / 2);
            DrawRectangleRounded({X, Y, W, H}, 0.06f, 10, {22, 25, 32, 240});
            ui.Label("Paused", X + 24, Y + 20, 32);
            bool admin = client && client->connected && client->isAdmin;
            if (menuPage == 2 && !admin) menuPage = 1;

            float bx2 = X + 20, by = Y + 80;
            if (ui.Button({bx2, by, 170, 44}, "Resume")) {
                menuOpen = false;
                if (shiftBeforeMenu) { shiftLock = true; DisableCursor(); }
                SaveSettings();
            }
            if (ui.Button({bx2, by + 56, 170, 44}, "Settings", menuPage == 0)) menuPage = 0;
            if (ui.Button({bx2, by + 112, 170, 44}, "Online", menuPage == 1)) menuPage = 1;
            if (ui.Button({bx2, by + 168, 170, 44}, "Discord", menuPage == 3)) menuPage = 3;
            float nb = by + 224;
            if (admin) { if (ui.Button({bx2, nb, 170, 44}, "Admin", menuPage == 2)) menuPage = 2; nb += 56; }
            if (ui.Button({bx2, nb, 170, 44}, pl.level >= 0 ? "Restart level" : "Respawn")) { FullReset(); menuOpen = false; }
            if (pl.level >= 0 && ui.Button({bx2, nb + 56, 170, 44}, "Back to lobby")) { GoToLobby(); menuOpen = false; }
            if (ui.Button({bx2, Y + H - 64, 170, 44}, "Quit game")) quit = true;

            float cx = X + 220, cy = Y + 76, cw = W - 244, rh2 = 29;
            DrawRectangleRounded({cx - 10, Y + 70, cw + 20, H - 90}, 0.04f, 8, Fade(WHITE, 0.04f));
            if (menuPage == 0) {
                float row = cy;
                auto R = [&]() { Rectangle rr = {cx + 6, row, cw - 12, rh2}; row += rh2 + 3; return rr; };
                if (ui.Choice(R(), "Graphics quality", cfg.quality, QUALITY_NAMES, 3)) ApplyQuality(cfg.quality);
                ui.Slider(R(), "Render resolution", cfg.renderScale, 0.5f, 1.0f, TextFormat("%d%%", (int)roundf(cfg.renderScale * 100)), 1);
                cfg.renderScale = roundf(cfg.renderScale * 20) / 20;
                ui.Choice(R(), "Shadows", cfg.shadows, SHADOW_NAMES, 3);
                ui.Toggle(R(), "Ambient occlusion", cfg.ao);
                ui.Toggle(R(), "Bloom (glow)", cfg.bloom);
                ui.Toggle(R(), "Sun rays", cfg.rays);
                ui.Toggle(R(), "Vignette and film grain", cfg.film);
                ui.Toggle(R(), "Anti-aliasing", cfg.aa);
                ui.Slider(R(), "Field of view", cfg.fov, 50, 100, TextFormat("%d", (int)roundf(cfg.fov)), 2);
                ui.Slider(R(), "Mouse sensitivity", cfg.sens, 0.2f, 3.0f, TextFormat("%.1fx", cfg.sens), 3);
                if (ui.Slider(R(), "Volume", cfg.volume, 0.0f, 1.0f, TextFormat("%d%%", (int)roundf(cfg.volume * 100)), 4)) SetMasterVolume(cfg.volume);
                if (ui.Choice(R(), "Max FPS", cfg.fpsCap, FPS_NAMES, 5)) SetTargetFPS(FPS_CAPS[cfg.fpsCap]);
                if (ui.Toggle(R(), "VSync", cfg.vsync)) { if (cfg.vsync) SetWindowState(FLAG_VSYNC_HINT); else ClearWindowState(FLAG_VSYNC_HINT); }
                if (ui.Toggle(R(), "Fullscreen", cfg.fullscreen)) ToggleBorderlessWindowed();
                ui.Toggle(R(), "Show FPS", cfg.showFps);
            } else if (menuPage == 1) {
                if (net::Now() - browser.lastScan > 6) browser.Scan(port);
                float row = cy + 4;
                Color good = {120, 230, 150, 255}, bad = {255, 170, 150, 255};
                std::string state = onlineMode == 0 ? "Offline: playing alone"
                                  : onlineMode == 1 ? "Hosting \"" + std::string(client && client->serverName[0] ? client->serverName : cfg.serverName.c_str()) + "\""
                                  : client && client->connected ? "In \"" + std::string(client->serverName) + "\""
                                  : client && client->refusedLocked ? "That server is locked right now"
                                  : "Trying to reach " + joinAddr + "...";
                ui.Label(state.c_str(), cx + 6, row, 24, onlineMode ? good : WHITE);
                row += 40;

                ui.Label("Your name", cx + 6, row + 7);
                if (ui.TextBox({cx + 160, row, 220, 34}, nameEdit, 10, 15, "Player") && !nameEdit.empty()) { cfg.name = nameEdit; SaveSettings(); }
                if (onlineMode) ui.Label("used next time you go online", cx + 392, row + 9, 16, Fade(WHITE, 0.5f));
                row += 42;
                ui.Label("Server name", cx + 6, row + 7);
                if (ui.TextBox({cx + 160, row, cw - 166, 34}, serverEdit, 12, 31, "My server") && !serverEdit.empty()) {
                    cfg.serverName = serverEdit;
                    SaveSettings();
                    if (onlineMode == 1 && client) client->SendAdmin(net::CMD_RENAME, net::EVERYONE, 0, 0, 0, 0, cfg.serverName.c_str());
                }
                row += 48;

                if (ui.Button({cx + 6, row, 150, 40}, "Play offline", onlineMode == 0)) { GoOffline(); FullReset(); }
                if (ui.Button({cx + 166, row, 150, 40}, onlineMode == 1 ? "Hosting" : "Host a game", onlineMode == 1) && onlineMode != 1) StartHost();
                if (ui.Button({cx + 326, row, 150, 40}, "Copy invite", false, onlineMode != 0 && !InviteAddress().empty())) {
                    SetClipboardText(InviteText().c_str());
                    Toast("Invite copied: paste it in Discord");
                }
                row += 52;

                if (ui.Toggle({cx + 6, row, cw - 12, 34}, "Let players join over the internet", cfg.internet)) {
                    SaveSettings();
                    if (onlineMode == 1) { if (cfg.internet) mapper.Start(port); else mapper.Stop(); }
                }
                row += 40;

                if (onlineMode == 1) {
                    std::string lan = lanAddrs.empty() ? "" : lanAddrs[0];
                    ui.Label("Same Wi-Fi:", cx + 6, row + 7, 20, LIGHTGRAY);
                    ui.Label(lan.empty() ? "no network found" : lan.c_str(), cx + 130, row + 7);
                    row += 34;
                    if (cfg.internet) {
                        auto st = mapper.GetState();
                        std::string ip = mapper.PublicIp(), msg = mapper.Message();
                        ui.Label("Internet:", cx + 6, row + 7, 20, LIGHTGRAY);
                        ui.Label(st == portmap::Mapper::OPEN && !ip.empty() ? ip.c_str() : st == portmap::Mapper::WORKING ? "setting up..." : "not reachable",
                                 cx + 130, row + 7);
                        row += 32;
                        if (!msg.empty() && st != portmap::Mapper::OPEN) {
                            std::string a = msg, b;
                            if (ui.Width(a.c_str(), 16) > cw - 20) {
                                size_t cut = a.rfind(' ', a.size() / 2 + 10);
                                if (cut != std::string::npos) { b = a.substr(cut + 1); a = a.substr(0, cut); }
                            }
                            ui.Label(a.c_str(), cx + 6, row, 16, bad);
                            if (!b.empty()) ui.Label(b.c_str(), cx + 6, row + 19, 16, bad);
                            row += 42;
                        }
                    }
                }

                row += 6;
                ui.Label("Games on your network", cx + 6, row + 6, 22);
                if (ui.Button({cx + cw - 110, row, 104, 32}, "Refresh")) browser.Scan(port);
                row += 40;
                int shown = 0;
                for (auto& g : browser.found) {
                    if (shown == 3) break;
                    bool mine = onlineMode == 1 && g.address == "127.0.0.1";
                    if (mine) continue;
                    DrawRectangleRounded({cx + 6, row, cw - 12, 36}, 0.25f, 8, Fade(WHITE, 0.06f));
                    ui.Label(g.name.c_str(), cx + 18, row + 8);
                    ui.Label(TextFormat("%d/%d%s", g.players, g.maxPlayers, g.locked ? "  locked" : ""), cx + cw - 230, row + 9, 18, LIGHTGRAY);
                    if (ui.Button({cx + cw - 100, row + 3, 88, 30}, "Join", false, !g.locked)) { joinEdit = g.address; StartJoin(g.address); }
                    row += 42;
                    shown++;
                }
                if (!shown) { ui.Label(net::Now() - browser.lastScan < 1.5 ? "Looking..." : "No other games found on your network.", cx + 18, row, 18, Fade(WHITE, 0.55f)); row += 30; }

                row += 6;
                ui.TextBox({cx + 6, row, cw - 130, 38}, joinEdit, 11, 63, "or type an address, like 203.0.113.7");
                bool enterJoin = ui.activeText == 11 && IsKeyPressed(KEY_ENTER);
                if ((ui.Button({cx + cw - 112, row, 106, 38}, "Join") || enterJoin) && !joinEdit.empty()) StartJoin(joinEdit);
                row += 46;
                if (!onlineError.empty()) ui.Label(onlineError.c_str(), cx + 6, row, 18, bad);
                else if (client && client->full) ui.Label("That server is full.", cx + 6, row, 18, bad);
            } else if (menuPage == 2) {
                float row = cy + 4;
                ui.Label(TextFormat("Admin: %s", client->serverName), cx + 6, row, 24, {255, 210, 90, 255});
                row += 40;
                bool lockv = client->serverLocked;
                if (ui.Toggle({cx + 6, row, cw - 12, 34}, "Lock the server (no new players can join)", lockv))
                    client->SendAdmin(net::CMD_LOCK, net::EVERYONE, 0, 0, 0, lockv ? 1 : 0);
                row += 44;
                if (ui.Button({cx + 6, row, 190, 36}, "Bring everyone here"))
                    client->SendAdmin(net::CMD_BRING, net::EVERYONE, pl.pos.x, pl.pos.y + 0.05f, pl.pos.z);
                if (ui.Button({cx + 206, row, 190, 36}, "Restart everyone")) client->SendAdmin(net::CMD_RESET_ALL);
                if (ui.Button({cx + 406, row, 150, 36}, "Unban all")) { client->SendAdmin(net::CMD_UNBAN_ALL); Toast("Everyone is unbanned"); }
                row += 50;
                ui.Label("Announce", cx + 6, row + 7);
                ui.TextBox({cx + 120, row, cw - 240, 34}, announceEdit, 13, 60, "A message everyone sees");
                bool enterAnn = ui.activeText == 13 && IsKeyPressed(KEY_ENTER);
                if ((ui.Button({cx + cw - 110, row, 104, 34}, "Send") || enterAnn) && !announceEdit.empty()) {
                    client->SendAdmin(net::CMD_ANNOUNCE, net::EVERYONE, 0, 0, 0, 0, announceEdit.c_str());
                    announceEdit.clear();
                }
                row += 52;
                ui.Label("Players", cx + 6, row, 22);
                row += 34;
                if (remoteViews.empty()) ui.Label("No one else is here yet.", cx + 6, row, 18, Fade(WHITE, 0.55f));
                for (auto& rv : remoteViews) {
                    if (row > Y + H - 62) break;
                    DrawRectangleRounded({cx + 6, row - 2, cw - 12, 38}, 0.25f, 8, Fade(WHITE, 0.06f));
                    ui.Label(rv.name.c_str(), cx + 18, row + 8);
                    ui.Label(rv.finished ? "Finished" : TextFormat("Stage %d", rv.checkpoint), cx + 190, row + 9, 18, LIGHTGRAY);
                    float b0 = cx + cw - 6 - 4 * 80;
                    if (ui.Button({b0, row + 1, 74, 32}, "Go to")) { pl.pos = Vector3Add(rv.pose.pos, {0, 0.05f, 0}); pl.vel = {0, 0, 0}; }
                    if (ui.Button({b0 + 80, row + 1, 74, 32}, "Bring")) client->SendAdmin(net::CMD_BRING, (uint8_t)rv.id, pl.pos.x, pl.pos.y + 0.05f, pl.pos.z);
                    if (ui.Button({b0 + 160, row + 1, 74, 32}, "Kick")) client->SendAdmin(net::CMD_KICK, (uint8_t)rv.id);
                    if (ui.Button({b0 + 240, row + 1, 74, 32}, "Ban")) client->SendAdmin(net::CMD_BAN, (uint8_t)rv.id);
                    row += 44;
                }
            } else {
                float row = cy + 4;
                ui.Label("Discord", cx + 6, row, 24);
                row += 40;
                if (ui.Toggle({cx + 6, row, cw - 12, 34}, "Show Sky Obby in my Discord status", cfg.discordOn)) SaveSettings();
                row += 42;
                ui.Label("Status:", cx + 6, row + 4, 20, LIGHTGRAY);
                ui.Label(presence.status.c_str(), cx + 90, row + 4, 20, presence.Ready() ? Color{120, 230, 150, 255} : WHITE);
                row += 38;
                ui.Label("Application ID", cx + 6, row + 7);
                if (ui.TextBox({cx + 170, row, cw - 176, 34}, discordEdit, 14, 22, "paste it here")) {
                    std::string digits;
                    for (char c : discordEdit) if (c >= '0' && c <= '9') digits += c;
                    discordEdit = digits;
                    cfg.discordAppId = digits;
                    SaveSettings();
                }
                row += 50;
                const char* help[] = {
                    "Setting up (once, free):",
                    "1. Open the Discord developer page and click New Application.",
                    "2. Name it Sky Obby. That's the name friends see in your status.",
                    "3. Copy the Application ID from General Information and paste it above.",
                    "",
                    "While you're in a game, your status shows a Join button, and you can invite",
                    "friends with the + button in a Discord chat. Their Sky Obby must be open.",
                    "Friends who join you get the ID automatically, so invites work for them too.",
                };
                for (auto h : help) { ui.Label(h, cx + 6, row, 17, h[0] == 'S' ? WHITE : Fade(WHITE, 0.7f)); row += 22; }
                row += 12;
                if (ui.Button({cx + 6, row, 250, 38}, "Open Discord developer page")) OpenURL("https://discord.com/developers/applications");
                if (ui.Button({cx + 266, row, 210, 38}, "Copy invite message", false, onlineMode != 0 && !InviteAddress().empty())) {
                    SetClipboardText(InviteText().c_str());
                    Toast("Invite copied: paste it in Discord");
                }
            }
        }
        EndDrawing();
    }

    SaveSettings();
    GoOffline();
    FreeRT(scene); FreeRT(aoRT); FreeRT(ldr);
    for (auto& b : bloom) FreeRT(b);
    MakeShadowMap(shadow, 0);
    UnloadModel(cube);
    UnloadModel(sphere);
    UnloadModel(tube);
    vox::Save();
    if (sfx::ready) CloseAudioDevice();
    CloseWindow();
    return 0;
}
