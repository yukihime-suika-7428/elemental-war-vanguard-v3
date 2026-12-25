#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace elemwar {

constexpr int MAP_W = 120;
constexpr int MAP_H = 80;
constexpr int TICK_RATE = 10;
constexpr float DT = 0.1f;
constexpr int MAX_TICKS = 1800;
constexpr int TEAM_SIZE = 50;
constexpr int DRAFT_TURNS = TEAM_SIZE + 1; // 51 turns: 1, 2, 2, ..., 2, 1 (50 picks each)
constexpr int MAX_BOT_THREADS = 3;
constexpr size_t BOT_MEMORY_LIMIT_MB = 512;
constexpr float UNIT_RADIUS = 0.42f;
constexpr float PEER_SYNC_RANGE = 8.0f;
constexpr int INTEL_TTL_TICKS = 30;
constexpr int OBS_DELAY_TICKS = 3; // 0.3s opponent observation delay (requires lead prediction!)
constexpr float PI_F = 3.14159265358979323846f;

enum class Tile : uint8_t { OPEN = 0, WALL = 1, CLIFF = 2 };

enum class UnitClass : uint8_t {
    SCOUT = 0,
    MELEE = 1,
    FIRE  = 2,
    ICE   = 3,
    WATER = 4
};

inline const char* class_name(UnitClass c) {
    switch (c) {
        case UnitClass::SCOUT: return "SCOUT";
        case UnitClass::MELEE: return "MELEE";
        case UnitClass::FIRE:  return "FIRE";
        case UnitClass::ICE:   return "ICE";
        case UnitClass::WATER: return "WATER";
    }
    return "SCOUT";
}

enum class Element : uint8_t { NONE = 0, FIRE = 1, ICE = 2, WATER = 3 };

inline const char* elem_name(Element e) {
    switch (e) {
        case Element::NONE:  return "NONE";
        case Element::FIRE:  return "FIRE";
        case Element::ICE:   return "ICE";
        case Element::WATER: return "WATER";
    }
    return "NONE";
}

enum class CmdType : uint8_t {
    IDLE = 0,
    MOVE = 1,
    ATTACK = 2,      // SCOUT/MELEE/WATER/FIRE(tap) / ICE(lob to tx,ty)
    CHARGE = 3,      // FIRE hold charge (optional slow move dx,dy)
    RELEASE = 4,     // FIRE release charged shot toward (tx,ty)
    DASH = 5,        // MELEE 2-stage dash toward (dx,dy)
    PUSH = 6,        // MELEE directional push toward (dx,dy)
    BUILD_TOWER = 7  // SCOUT channel 3s to build temp relay tower
};

struct Vec2 {
    float x = 0.f, y = 0.f;
    Vec2 operator+(const Vec2& o) const { return {x + o.x, y + o.y}; }
    Vec2 operator-(const Vec2& o) const { return {x - o.x, y - o.y}; }
    Vec2 operator*(float s) const { return {x * s, y * s}; }
    float len2() const { return x * x + y * y; }
    float len() const { return std::sqrt(len2()); }
    Vec2 norm() const {
        float l = len();
        return l > 1e-6f ? Vec2{x / l, y / l} : Vec2{1.f, 0.f};
    }
};

inline float dist2(Vec2 a, Vec2 b) { return (a - b).len2(); }
inline float dist(Vec2 a, Vec2 b) { return (a - b).len(); }
inline float dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }

struct ClassSpec {
    float hp;
    float speed;
    float vision;
    float range;
    float damage;
    int cd_ticks;
};

inline constexpr ClassSpec VANGUARD{260.0f, 6.0f, 4.5f, 3.f, 30.0f, 7};
inline constexpr float DASH_DISTANCE = 7.5f;
inline constexpr float PUSH_DISTANCE = 4.5f;
inline constexpr int DASH_COOLDOWN = 70;
inline constexpr int PUSH_COOLDOWN = 70;
inline ClassSpec get_spec(UnitClass c) {
    switch (c) {
        case UnitClass::SCOUT: return {125.f, 6.6f, 19.0f, 12.5f, 17.0f,  9};
        case UnitClass::MELEE: return VANGUARD;
        case UnitClass::FIRE:  return {110.f, 4.4f,  8.0f, 18.0f, 20.0f, 14};
        case UnitClass::ICE:   return {115.f, 4.4f,  8.0f, 16.0f, 22.0f, 22};
        case UnitClass::WATER: return {130.f, 4.6f,  8.5f, 11.0f, 17.0f, 30};
    }
    return {110.f, 5.0f, 12.0f, 10.0f, 10.0f, 10};
}

struct Roster {
    std::array<int, 5> counts = {6, 12, 12, 10, 10}; // SCOUT, MELEE, FIRE, ICE, WATER
    void normalize() {
        int s = 0;
        for (int& c : counts) {
            c = std::max(0, c);
            s += c;
        }
        if (s == 0) {
            counts = {6, 12, 12, 10, 10};
            return;
        }
        while (s > TEAM_SIZE) {
            int bi = 0;
            for (int i = 1; i < 5; ++i) if (counts[i] > counts[bi]) bi = i;
            counts[bi]--;
            s--;
        }
        while (s < TEAM_SIZE) {
            counts[1]++;
            s++;
        }
    }
};

struct UnitCmd {
    int unit_id = -1;
    CmdType type = CmdType::IDLE;
    float dx = 0.f, dy = 0.f; // move/dash/push/aim direction
    float tx = 0.f, ty = 0.f; // target point (ICE lob / FIRE aim / SCOUT aim)
    int target_id = -1;       // optional target unit or enemy temp tower id
};

struct Unit {
    int id = 0;       // 0..49 blue, 50..99 red
    int team = 0;     // 0=Blue, 1=Red
    UnitClass cls = UnitClass::SCOUT;
    Vec2 pos{};
    Vec2 facing{1.f, 0.f};
    float hp = 100.f;
    float max_hp = 100.f;
    bool alive = true;

    // Cooldowns & timers (in ticks)
    float atk_cd = 0.f;
    int charge_ticks = 0;       // FIRE charge (0..15)
    int build_ticks = 0;        // SCOUT build progress (0..30)
    bool built_tower = false;   // SCOUT limit 1

    // MELEE 2-stage dash & push
    int dash_cd = 0;
    int dash_recast_timer = 0;  // >0 => free 2nd dash available!
    int push_cd = 0;

    // WATER deployable sprayer 0.1s (1-tick) channel state
    int water_channel_ticks = 0;
    Vec2 water_aim_dir{1.f, 0.f};

    // Elemental & status
    Element aura = Element::NONE;
    int aura_timer = 0;
    int freeze_timer = 0;
    int freeze_immune = 0;
    int slow_timer = 0;

    // Visual action tag for current tick
    uint8_t anim_state = 0; // 0=idle,1=move,2=atk,3=charge,4=dash,5=push,6=build,7=frozen
    int last_attacker = -1;
};

struct Tower {
    int id = 0;
    bool is_watchtower = true; // true=indestructible high-ground watchtower, false=scout temp tower
    int owner = -1;            // -1=neutral, 0=Blue, 1=Red
    Vec2 pos{};
    float hp = 9999.f;
    float max_hp = 9999.f;
    float vision = 20.f;
    float relay = 30.f;
    bool alive = true;

    // Watchtower capture state
    int cap_team = -1;
    int cap_ticks = 0;
    int net_comp = -1; // connected component ID in owner's signal network
};

struct Projectile {
    int id = 0;
    int owner_id = -1;
    int team = 0;
    UnitClass cls = UnitClass::FIRE;
    Vec2 pos{};
    Vec2 vel{};
    float remaining_dist = 0.f;
    float damage = 0.f;
    float knockback = 0.f;
    Element elem = Element::NONE;
    bool active = true;
};

struct IceBoulder {
    int id = 0;
    int owner_id = -1;
    int team = 0;
    Vec2 start{};
    Vec2 target{};
    int ticks_left = 5;
    int total_ticks = 5;
    bool active = true;
};

// Reworked WATER skill: deployed after 0.1s (1-tick) stationary channel, fires after 0.5s (5 ticks) then disappears!
// Opponent sees its position (with 0.3s delay) but NEVER knows its spray direction (dir_known = false)!
struct WaterSprayer {
    int id = 0;
    int owner_id = -1;
    int team = 0;
    Vec2 pos{};
    Vec2 dir{1.f, 0.f};
    int fuse_ticks = 5; // fires when reaching 0 (0.5s after placement), then disappears!
    bool active = true;
};

struct SprayerObs {
    int id = 0;
    int team = 0;
    Vec2 pos{};
    float dx = 0.f, dy = 0.f;
    int fuse_ticks = 0;
    bool dir_known = false; // true for own team, ALWAYS false for opponent!
};

struct Sighting {
    int unit_id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 pos{};
    float hp = 0.f;
    float max_hp = 100.f;
    Element aura = Element::NONE;
    int freeze_timer = 0;
    int charge_ticks = 0;
    int tick = -1;
};

struct MapData {
    int map_id = 0;
    std::string name;
    std::array<Tile, MAP_W * MAP_H> tiles{};
    std::vector<Vec2> watchtowers;
    Vec2 spawn_blue{12.f, 40.f};
    Vec2 spawn_red{108.f, 40.f};

    Tile at(int x, int y) const {
        if (x < 0 || x >= MAP_W || y < 0 || y >= MAP_H) return Tile::WALL;
        return tiles[y * MAP_W + x];
    }
    Tile at_pos(Vec2 p) const {
        return at((int)std::floor(p.x), (int)std::floor(p.y));
    }
    void set_rect(int x0, int y0, int x1, int y1, Tile t) {
        for (int y = std::max(0, y0); y <= std::min(MAP_H - 1, y1); ++y)
            for (int x = std::max(0, x0); x <= std::min(MAP_W - 1, x1); ++x)
                tiles[y * MAP_W + x] = t;
    }
    void set_sym_rect(int x0, int y0, int x1, int y1, Tile t) {
        set_rect(x0, y0, x1, y1, t);
        set_rect(MAP_W - 1 - x1, MAP_H - 1 - y1, MAP_W - 1 - x0, MAP_H - 1 - y0, t);
    }
};

inline bool has_los(const MapData& m, Vec2 a, Vec2 b) {
    Vec2 d = b - a;
    float L = d.len();
    if (L < 0.25f) return true;
    int steps = std::max(1, (int)std::ceil(L * 2.5f));
    for (int i = 1; i < steps; ++i) {
        float t = (float)i / (float)steps;
        Vec2 p = a + d * t;
        if (m.at_pos(p) == Tile::WALL) return false;
    }
    return true;
}

inline MapData build_map(int map_id) {
    MapData m;
    m.map_id = map_id % 3;
    m.tiles.fill(Tile::OPEN);
    // Border walls
    for (int x = 0; x < MAP_W; ++x) {
        m.tiles[x] = Tile::WALL;
        m.tiles[(MAP_H - 1) * MAP_W + x] = Tile::WALL;
    }
    for (int y = 0; y < MAP_H; ++y) {
        m.tiles[y * MAP_W] = Tile::WALL;
        m.tiles[y * MAP_W + (MAP_W - 1)] = Tile::WALL;
    }

    if (m.map_id == 0) {
        // Map 0: 01_rift_ridge (裂隙高脊 - cliffs flanking central high-ground bridges + cover walls)
        m.name = "01_rift_ridge";
        m.spawn_blue = {12.f, 40.f};
        m.spawn_red  = {108.f, 40.f};
        // Central chasm cliffs leaving 3 wide bridges (top y=4..16, mid y=31..48, bot y=63..75)
        m.set_rect(54, 17, 65, 30, Tile::CLIFF);
        m.set_rect(54, 49, 65, 62, Tile::CLIFF);
        // Side cliff pockets near outer lanes (exciting push-kill zones!)
        m.set_sym_rect(32, 3, 41, 10, Tile::CLIFF);
        m.set_sym_rect(32, 69, 41, 76, Tile::CLIFF);
        // Tactical cover rock walls (Ice can lob over, Fire/Water blocked!)
        m.set_sym_rect(26, 26, 29, 36, Tile::WALL);
        m.set_sym_rect(26, 44, 29, 54, Tile::WALL);
        m.set_sym_rect(42, 34, 44, 45, Tile::WALL);
        m.set_sym_rect(46, 12, 48, 22, Tile::WALL);
        m.set_sym_rect(46, 57, 48, 67, Tile::WALL);
        // 3 High-ground watchtowers (center ridge + north/south ridges)
        m.watchtowers = {{60.f, 40.f}, {60.f, 10.f}, {60.f, 70.f}};
    } else if (m.map_id == 1) {
        // Map 1: 02_twin_canyon (双峡要塞 - heavy cover walls + diagonal cliff ravines)
        m.name = "02_twin_canyon";
        m.spawn_blue = {13.f, 20.f};
        m.spawn_red  = {107.f, 60.f};
        // Twin cliff ravines near center-flanks
        m.set_sym_rect(44, 20, 52, 33, Tile::CLIFF);
        m.set_sym_rect(34, 52, 46, 60, Tile::CLIFF);
        // Fortress walls creating choke lanes + ice-lob pockets
        m.set_sym_rect(25, 10, 27, 24, Tile::WALL);
        m.set_sym_rect(25, 35, 27, 48, Tile::WALL);
        m.set_sym_rect(57, 36, 62, 43, Tile::WALL); // central rock pillar
        m.set_sym_rect(58, 12, 61, 22, Tile::WALL);
        m.set_sym_rect(58, 57, 61, 67, Tile::WALL);
        m.watchtowers = {{38.f, 40.f}, {82.f, 40.f}, {60.f, 28.f}, {60.f, 52.f}};
    } else {
        // Map 2: 03_crossroads_abyss (深渊十字 - 5 watchtowers + 4 abyssal quadrants)
        m.name = "03_crossroads_abyss";
        m.spawn_blue = {12.f, 40.f};
        m.spawn_red  = {108.f, 40.f};
        // 4 symmetric abyss pits around the central arena
        m.set_rect(42, 16, 51, 27, Tile::CLIFF);
        m.set_rect(68, 16, 77, 27, Tile::CLIFF);
        m.set_rect(42, 52, 51, 63, Tile::CLIFF);
        m.set_rect(68, 52, 77, 63, Tile::CLIFF);
        // Rock cover pillars around center & approaches
        m.set_sym_rect(28, 32, 30, 47, Tile::WALL);
        m.set_sym_rect(54, 30, 56, 35, Tile::WALL);
        m.set_sym_rect(54, 44, 56, 49, Tile::WALL);
        m.set_sym_rect(34, 6,  38, 10, Tile::WALL);
        m.set_sym_rect(34, 69, 38, 73, Tile::WALL);
        m.watchtowers = {{60.f, 40.f}, {36.f, 22.f}, {84.f, 22.f}, {36.f, 58.f}, {84.f, 58.f}};
    }
    return m;
}

struct TeamStats {
    float total_damage = 0.f;
    int kills = 0;
    int cliff_kills = 0;
    int melt_procs = 0;
    int vap_procs = 0;
    int freeze_procs = 0;
    int dashes_used = 0;
    int free_second_dashes = 0;
    int pushes_used = 0;
    int push_hits = 0;
    int towers_built = 0;
    int towers_destroyed = 0;
    int net_breaks_caused = 0;
    int sprayers_placed = 0;
    int sprayer_hits = 0;
    std::array<float, 5> dmg_by_class{};
    std::array<int, 5> kills_by_class{};
};

struct MatchResult {
    int winner = -1; // 0=Blue, 1=Red, -1=Draw
    int ticks = 0;
    int alive_blue = 0, alive_red = 0;
    float hp_pct_blue = 0.f, hp_pct_red = 0.f;
    TeamStats stats[2];
    std::string reason;
};

// Observation strictly filtered per team (with per-unit local visibility!)
struct UnitObs {
    int id = 0;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 pos{};
    float hp = 0.f, max_hp = 100.f;
    float atk_cd = 0.f;
    int charge_ticks = 0, build_ticks = 0;
    bool built_tower = false;
    int dash_cd = 0, dash_recast_timer = 0, push_cd = 0;
    int water_channel_ticks = 0;
    Element aura = Element::NONE;
    int freeze_timer = 0, slow_timer = 0;
    bool in_network = false;
    std::vector<Sighting> visible_enemies;
    std::vector<int> visible_enemy_towers;
};

struct TeamObs {
    int team = 0;
    int tick = 0;
    Vec2 zone_center{60.f, 40.f};
    float zone_radius = 74.f;
    std::vector<UnitObs> my_units;
    std::vector<Tower> towers; // all watchtowers + own temp towers + 0.3s-delayed sighted enemy temp towers
    std::vector<SprayerObs> sprayers; // own sprayers (with dir_known=true) + 0.3s-delayed sighted enemy sprayers (dir_known=false!)
};

struct DraftTurnLog {
    int turn = 0;
    int team = 0;
    std::vector<UnitClass> picks;
};

class IBot {
public:
    virtual ~IBot() = default;
    virtual std::string name() const = 0;
    virtual Roster choose_roster(const MapData&, int) { return Roster{}; }

    // Snake Draft hook (1-2-2-...-2-1): called on this bot's turn with current known picks.
    // Default implementation greedily fills choose_roster() so simple fixed-roster bots work out of the box.
    virtual std::vector<UnitClass> draft_pick(
        const MapData& map, int team, int /*turn*/, int pick_count,
        const Roster& my_cur, const Roster& /*opp_cur*/) {
        Roster target = choose_roster(map, team);
        target.normalize();
        Roster cur = my_cur;
        std::vector<UnitClass> out;
        out.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int best_c = 1;
            int best_def = -999;
            for (int c = 0; c < 5; ++c) {
                int def = target.counts[c] - cur.counts[c];
                if (def > best_def) { best_def = def; best_c = c; }
            }
            cur.counts[best_c]++;
            out.push_back((UnitClass)best_c);
        }
        return out;
    }

    virtual void on_draft_complete(const MapData&, int, const Roster&, const Roster&) {}
    virtual std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) = 0;
};

} // namespace elemwar
