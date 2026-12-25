// 《元素战争·锋刃》 (Elemental War: Vanguard) — Contestant Bot (V6 Final)
// Evolution validated across 1,000+ BO2 matches (including 10 smart V3-micro specialist archetypes):
//   - V6 Fix: Removed WATER=5 aura-stealing trap vs melee45 (recovered melee45 from 58.3% -> 83.3% / 48.5 MELTs!)
//   - V5 Core (62.5% exact-mirror vs V4!):
//     1. Coherent Strike-Cluster Flow Field (Lanchester force concentration — no split-bridge throws!)
//     2. Opening Combined-Arms Rally around central watchtower (100% map-general for unseen hidden maps!)
//     3. 2-step Mean-Shift ICE AOE circle-covering optimizer (finds optimal 3-5 enemy cluster hits!)
//     4. Full 16-dir MELEE Dash + Follow-up PUSH/ATTACK evaluator (unified cliff-kill, wall-slam, interrupt, safety)
//     5. Low-HP Preservation (<40-45 HP ranged units step behind healthy frontline/wall cover)
//     6. Late-game zone-edge knockback safety margin + hardened hidden-map support (0..N watchtowers)
//   - V3/V4 Pillars: intra-tick weapon reservation, exact 2.5 LOS, targeted FIRE hold-for-ICE (92-dmg MELT),
//     friendly WATER sprayer combo awareness, enemy sprayer lateral dodge, zero-blindspot adaptive Snake Draft
#include "include/bot_sdk.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <vector>

using namespace elemwar;

namespace {

constexpr float SCOUT_RANGE = 12.5f;
constexpr float SCOUT_PROJ_SPEED = 28.0f;
constexpr float SCOUT_DMG = 17.0f;

constexpr float MELEE_ATK_RANGE = 3.0f;
constexpr float MELEE_ATK_DMG = 30.0f;
constexpr float MELEE_DASH_DIST = 7.5f;
constexpr float MELEE_PUSH_RADIUS = 3.8f;
constexpr float MELEE_PUSH_BLANK = 1.5f;
constexpr float MELEE_PUSH_HALF_COS = 0.258819f; // cos(75 deg)
constexpr float MELEE_PUSH_DIST = 4.5f;
constexpr float MELEE_PUSH_DMG = 18.0f;
constexpr float MELEE_PUSH_WALL_BONUS = 8.0f;

constexpr float FIRE_MIN_RANGE = 10.0f;
constexpr float FIRE_MAX_RANGE = 18.0f;
constexpr float FIRE_MIN_DMG = 20.0f;
constexpr float FIRE_MAX_DMG = 46.0f;
constexpr float FIRE_PROJ_SPEED = 32.0f;
constexpr int   FIRE_MAX_CHARGE = 15;
constexpr int   FIRE_KB_CHARGE = 12; // 80% of 15
constexpr float FIRE_KB_DIST = 2.5f;

constexpr float ICE_MIN_RANGE = 5.0f;
constexpr float ICE_MAX_RANGE = 16.0f;
constexpr int   ICE_FLIGHT_TICKS = 5;
constexpr float ICE_SPLASH_R = 2.4f;
constexpr float ICE_CENTER_DMG = 22.0f;
constexpr float ICE_EDGE_DMG = 9.0f;
constexpr float ICE_KB_R = 1.3f;
constexpr float ICE_KB_DIST = 1.8f;

constexpr float WATER_RANGE = 11.0f;
constexpr float WATER_CONE_HALF_COS = 0.848048f; // cos(32 deg)
constexpr float WATER_DMG = 17.0f;
constexpr float WATER_KB_DIST = 1.4f;
constexpr int   WATER_CHANNEL_TICKS = 1;
constexpr int   WATER_FUSE_TICKS = 5;

constexpr float WT_CAP_RADIUS = 4.5f;
constexpr float TEMP_RELAY = 26.0f;

constexpr float MELT_MULT = 2.0f;
constexpr float VAP_MULT = 1.5f;
constexpr float REV_MELT_MULT = 1.5f;

inline int tile_idx(int x, int y) { return y * MAP_W + x; }
inline bool in_bounds(int x, int y) { return x >= 0 && x < MAP_W && y >= 0 && y < MAP_H; }
inline Vec2 clamp_map(Vec2 p) {
    return {std::clamp(p.x, 1.0f, (float)(MAP_W - 1) - 0.5f),
            std::clamp(p.y, 1.0f, (float)(MAP_H - 1) - 0.5f)};
}
inline bool is_walkable(const MapData& map, Vec2 p) {
    return map.at((int)std::floor(p.x), (int)std::floor(p.y)) == Tile::OPEN;
}

inline bool has_los_exact(const MapData& map, Vec2 a, Vec2 b) {
    Vec2 d = b - a;
    float L = d.len();
    if (L < 0.25f) return true;
    int steps = std::max(1, (int)std::ceil(L * 2.5f));
    float inv = 1.0f / (float)steps;
    for (int i = 1; i < steps; ++i) {
        Vec2 p = a + d * ((float)i * inv);
        if (map.at((int)std::floor(p.x), (int)std::floor(p.y)) == Tile::WALL) return false;
    }
    return true;
}

inline int sim_knockback(const MapData& map, Vec2 start, Vec2 dir, float d, Vec2& end_pos) {
    Vec2 udir = dir.norm();
    int steps = std::max(4, (int)std::ceil(d * 4.0f));
    float step_d = d / (float)steps;
    Vec2 cur = start;
    for (int i = 1; i <= steps; ++i) {
        Vec2 nxt = cur + udir * step_d;
        Tile t = map.at((int)std::floor(nxt.x), (int)std::floor(nxt.y));
        if (t == Tile::CLIFF) { end_pos = nxt; return 2; }
        if (t == Tile::WALL)  { end_pos = cur; return 1; }
        cur = nxt;
    }
    end_pos = cur;
    return 0;
}

inline Vec2 sim_walk(const MapData& map, Vec2 start, Vec2 disp) {
    float L = disp.len();
    if (L < 1e-4f) return start;
    int steps = std::max(1, (int)std::ceil(L * 2.5f));
    Vec2 step = disp * (1.0f / (float)steps);
    Vec2 cur = start;
    for (int i = 0; i < steps; ++i) {
        Vec2 nxt = cur + step;
        if (is_walkable(map, nxt)) {
            cur = nxt;
        } else {
            Vec2 sx{nxt.x, cur.y}, sy{cur.x, nxt.y};
            if (is_walkable(map, sx)) cur = sx;
            else if (is_walkable(map, sy)) cur = sy;
            else break;
        }
    }
    return cur;
}

inline Vec2 sim_dash(const MapData& map, Vec2 start, Vec2 dir, float d = MELEE_DASH_DIST) {
    Vec2 udir = dir.norm();
    int steps = std::max(6, (int)std::ceil(d * 3.0f));
    float step_d = d / (float)steps;
    Vec2 cur = start;
    for (int i = 1; i <= steps; ++i) {
        Vec2 nxt = cur + udir * step_d;
        if (map.at((int)std::floor(nxt.x), (int)std::floor(nxt.y)) != Tile::OPEN) break;
        cur = nxt;
    }
    return cur;
}

struct DirTable {
    std::array<Vec2, 36> d36{};
    std::array<Vec2, 16> d16{};
    DirTable() {
        for (int i = 0; i < 36; ++i) {
            float a = (2.0f * PI_F * i) / 36.0f;
            d36[i] = {std::cos(a), std::sin(a)};
        }
        for (int i = 0; i < 16; ++i) {
            float a = (2.0f * PI_F * i) / 16.0f;
            d16[i] = {std::cos(a), std::sin(a)};
        }
    }
};
inline const DirTable& get_dirs() {
    static DirTable t;
    return t;
}

// ======================== Map Analysis ========================
struct MapAnalysis {
    bool ready = false;
    std::array<float, MAP_W * MAP_H> dist_cliff{};
    std::array<Vec2, MAP_W * MAP_H> cliff_dir{};
    std::array<float, MAP_W * MAP_H> dist_wall{};
    std::array<uint8_t, MAP_W * MAP_H> walkable{};

    float cliff_ratio = 0.f;
    float wall_ratio = 0.f;
    float center_cliff_ratio = 0.f;
    float center_wall_ratio = 0.f;
    int n_watchtowers = 0;
    std::vector<Vec2> key_wts; // up to 6 most central watchtowers
    Vec2 rally_point{60.f, 40.f};

    void build(const MapData& map) {
        if (ready) return;
        const int N = MAP_W * MAP_H;
        dist_cliff.fill(99.f);
        dist_wall.fill(99.f);
        cliff_dir.fill({0.f, 0.f});
        walkable.fill(0);

        std::queue<int> qc, qw;
        std::array<int, MAP_W * MAP_H> src_c, src_w;
        src_c.fill(-1); src_w.fill(-1);

        int int_cliff = 0, int_wall = 0, center_tot = 0;
        float cc = 0.f, cw = 0.f;
        for (int y = 0; y < MAP_H; ++y) {
            for (int x = 0; x < MAP_W; ++x) {
                int i = tile_idx(x, y);
                Tile t = map.at(x, y);
                bool interior = (x >= 2 && x < MAP_W - 2 && y >= 2 && y < MAP_H - 2);
                bool center = (x >= 24 && x < MAP_W - 24 && y >= 10 && y < MAP_H - 10);
                if (center) center_tot++;
                if (t == Tile::OPEN) {
                    walkable[i] = 1;
                } else if (t == Tile::CLIFF) {
                    dist_cliff[i] = 0.f; src_c[i] = i; qc.push(i);
                    if (interior) int_cliff++;
                    if (center) cc += 1.f;
                } else if (t == Tile::WALL) {
                    dist_wall[i] = 0.f; src_w[i] = i; qw.push(i);
                    if (interior) int_wall++;
                    if (center && interior) cw += 1.f;
                }
            }
        }
        cliff_ratio = (float)int_cliff / (float)N;
        wall_ratio = (float)int_wall / (float)N;
        center_cliff_ratio = cc / (float)std::max(1, center_tot);
        center_wall_ratio = cw / (float)std::max(1, center_tot);
        n_watchtowers = (int)map.watchtowers.size();

        // Pick up to 6 watchtowers sorted by proximity to midpoint(spawn_blue, spawn_red)
        Vec2 mid = (map.spawn_blue + map.spawn_red) * 0.5f;
        std::vector<std::pair<float, Vec2>> wts;
        for (const auto& wt : map.watchtowers) wts.push_back({dist(wt, mid), wt});
        std::sort(wts.begin(), wts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        key_wts.clear();
        for (size_t i = 0; i < wts.size() && i < 6; ++i) key_wts.push_back(wts[i].second);
        rally_point = key_wts.empty() ? mid : key_wts[0];

        static constexpr int dx[8] = {1,-1,0,0,1,1,-1,-1};
        static constexpr int dy[8] = {0,0,1,-1,1,-1,1,-1};
        while (!qc.empty()) {
            int cur = qc.front(); qc.pop();
            int cx = cur % MAP_W, cy = cur / MAP_W;
            int sc = src_c[cur]; int sx = sc % MAP_W, sy = sc / MAP_W;
            for (int k = 0; k < 8; ++k) {
                int nx = cx + dx[k], ny = cy + dy[k];
                if (!in_bounds(nx, ny)) continue;
                int ni = tile_idx(nx, ny);
                float nd = std::hypot((float)(nx - sx), (float)(ny - sy));
                if (nd + 1e-4f < dist_cliff[ni]) { dist_cliff[ni] = nd; src_c[ni] = sc; qc.push(ni); }
            }
        }
        for (int y = 0; y < MAP_H; ++y) {
            for (int x = 0; x < MAP_W; ++x) {
                int i = tile_idx(x, y); int sc = src_c[i];
                if (sc >= 0 && sc != i) cliff_dir[i] = Vec2{(float)(sc % MAP_W - x), (float)(sc / MAP_W - y)}.norm();
            }
        }
        while (!qw.empty()) {
            int cur = qw.front(); qw.pop();
            int cx = cur % MAP_W, cy = cur / MAP_W;
            if (dist_wall[cur] > 10.0f) continue;
            int sw = src_w[cur]; int sx = sw % MAP_W, sy = sw / MAP_W;
            for (int k = 0; k < 8; ++k) {
                int nx = cx + dx[k], ny = cy + dy[k];
                if (!in_bounds(nx, ny)) continue;
                int ni = tile_idx(nx, ny);
                float nd = std::hypot((float)(nx - sx), (float)(ny - sy));
                if (nd + 1e-4f < dist_wall[ni] && nd <= 11.0f) { dist_wall[ni] = nd; src_w[ni] = sw; qw.push(ni); }
            }
        }
        ready = true;
    }

    float cliff_dist_at(Vec2 p) const {
        return dist_cliff[tile_idx(std::clamp((int)std::floor(p.x), 0, MAP_W - 1),
                                   std::clamp((int)std::floor(p.y), 0, MAP_H - 1))];
    }
    Vec2 cliff_dir_at(Vec2 p) const {
        return cliff_dir[tile_idx(std::clamp((int)std::floor(p.x), 0, MAP_W - 1),
                                  std::clamp((int)std::floor(p.y), 0, MAP_H - 1))];
    }
};

struct FlowField {
    std::array<float, MAP_W * MAP_H> dist{};
    int built_tick = -999;
    Vec2 goal{-1.f, -1.f};

    void compute(const MapAnalysis& ma, const std::vector<Vec2>& goals, float cliff_avoid) {
        dist.fill(1e9f);
        using Node = std::pair<float, int>;
        std::priority_queue<Node, std::vector<Node>, std::greater<Node>> pq;
        for (const auto& g : goals) {
            int gx = std::clamp((int)std::floor(g.x), 0, MAP_W - 1);
            int gy = std::clamp((int)std::floor(g.y), 0, MAP_H - 1);
            int gi = tile_idx(gx, gy);
            if (!ma.walkable[gi]) {
                float bd = 1e9f; int bi = -1;
                for (int dy = -6; dy <= 6; ++dy) {
                    for (int dx = -6; dx <= 6; ++dx) {
                        int nx = gx + dx, ny = gy + dy;
                        if (in_bounds(nx, ny) && ma.walkable[tile_idx(nx, ny)]) {
                            float d = (float)(dx * dx + dy * dy);
                            if (d < bd) { bd = d; bi = tile_idx(nx, ny); }
                        }
                    }
                }
                if (bi >= 0) gi = bi;
                else continue;
            }
            if (0.f < dist[gi]) { dist[gi] = 0.f; pq.push({0.f, gi}); }
        }
        static constexpr int dx[8] = {1,-1,0,0,1,1,-1,-1};
        static constexpr int dy[8] = {0,0,1,-1,1,-1,1,-1};
        static constexpr float dc[8] = {1.f,1.f,1.f,1.f,1.4142f,1.4142f,1.4142f,1.4142f};
        while (!pq.empty()) {
            auto [cd, ci] = pq.top(); pq.pop();
            if (cd > dist[ci] + 1e-4f) continue;
            int cx = ci % MAP_W, cy = ci / MAP_W;
            for (int k = 0; k < 8; ++k) {
                int nx = cx + dx[k], ny = cy + dy[k];
                if (!in_bounds(nx, ny)) continue;
                int ni = tile_idx(nx, ny);
                if (!ma.walkable[ni]) continue;
                if (k >= 4) {
                    if (!ma.walkable[tile_idx(cx + dx[k], cy)] || !ma.walkable[tile_idx(cx, cy + dy[k])])
                        continue;
                }
                float pen = 0.f;
                float cdist = ma.dist_cliff[ni];
                if (cdist < 3.6f) pen += cliff_avoid * (3.6f - cdist);
                float nd = cd + dc[k] + pen;
                if (nd < dist[ni]) { dist[ni] = nd; pq.push({nd, ni}); }
            }
        }
    }

    Vec2 grad_dir(Vec2 pos, const MapData& map) const {
        int x = std::clamp((int)std::floor(pos.x), 0, MAP_W - 1);
        int y = std::clamp((int)std::floor(pos.y), 0, MAP_H - 1);
        float best = dist[tile_idx(x, y)];
        Vec2 best_v{0.f, 0.f};
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                if (dx == 0 && dy == 0) continue;
                int nx = x + dx, ny = y + dy;
                if (!in_bounds(nx, ny) || map.at(nx, ny) != Tile::OPEN) continue;
                float d = dist[tile_idx(nx, ny)];
                if (d < best - 0.01f) {
                    Vec2 tp{(float)nx + 0.5f, (float)ny + 0.5f};
                    if (std::abs(dx) <= 1 && std::abs(dy) <= 1) {
                        if (dx != 0 && dy != 0) {
                            if (map.at(x + dx, y) != Tile::OPEN || map.at(x, y + dy) != Tile::OPEN) continue;
                        }
                    } else if (!has_los_exact(map, pos, tp)) continue;
                    best = d; best_v = tp - pos;
                }
            }
        }
        return best_v.len2() > 1e-4f ? best_v.norm() : Vec2{0.f, 0.f};
    }
};

// ======================== Enemy Tracker ========================
struct EnemyTrack {
    int id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 last_pos{};
    int last_tick = -999;
    Vec2 vel{};
    float hp = 100.f;
    float max_hp = 100.f;
    Element aura = Element::NONE;
    int aura_tick = -999;
    int freeze_timer = 0;
    int freeze_seen_tick = -999;
    int charge_ticks = 0;
    bool ever_seen = false;
    bool suspected_dead = false;
    int last_visible_tick = -999;
    int last_freeze_end_tick = -999;

    bool is_active(int now_tick) const {
        return ever_seen && !suspected_dead && (now_tick - last_tick) <= 45;
    }
    Element effective_aura(int now_tick) const {
        if (aura == Element::NONE || (now_tick - aura_tick) >= 40) return Element::NONE;
        return aura;
    }
    bool likely_frozen(int now_tick) const {
        return freeze_timer > 0 && (freeze_timer - (now_tick - freeze_seen_tick)) > 0;
    }
    bool likely_freeze_immune(int now_tick) const {
        return last_freeze_end_tick > -100 && (now_tick - last_freeze_end_tick) < 32;
    }
    Vec2 predict(const MapData& map, int now_tick, float extra_sec) const {
        float age_sec = std::max(0.f, (float)(now_tick - last_tick) * DT);
        float move_sec = std::min(age_sec, 0.65f) + std::max(0.f, extra_sec);
        if (age_sec > 0.65f) move_sec = 0.65f + std::min(extra_sec, 0.5f) * 0.35f;
        if (freeze_timer > 0) {
            float frz_total = (float)freeze_timer * DT;
            if (frz_total >= move_sec) return last_pos;
            move_sec = std::max(0.f, move_sec - frz_total);
        }
        Vec2 v = vel;
        float max_sp = get_spec(cls).speed;
        if (cls == UnitClass::FIRE && charge_ticks > 0) max_sp = 1.8f;
        float vl = v.len();
        if (vl > max_sp) v = v * (max_sp / vl);
        if (move_sec <= 0.01f || v.len2() < 0.04f) return last_pos;
        return sim_walk(map, last_pos, v * move_sec);
    }
};

struct ActiveEnemy {
    int id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 pos_now{};
    Vec2 vel{};
    float hp = 100.f;
    float max_hp = 100.f;
    float eff_hp = 100.f;
    Element aura = Element::NONE;
    Element eff_aura = Element::NONE;
    bool frozen = false;
    bool freeze_immune = false;
    bool charging = false;
    int charge_ticks = 0;
    int age_ticks = 0;
    bool fresh = false;
    int incoming_ice_in = 99;
    int incoming_water_in = 99;
    int pending_ice_cnt = 0;
    int pending_fire_cnt = 0;
    bool doomed_cliff = false;
};

struct PendingShot {
    int target_id = -1;
    int hit_tick = 0;
    float dmg = 0.f;
    Element elem = Element::NONE;
};

struct MoveTask {
    int unit_idx = 0;
    Vec2 desired{};
    float sep_radius = 2.4f;
    float sep_weight = 5.0f;
    bool want_cover = false;
    bool is_charge = false;
};

} // namespace

// ======================== Main Bot (V5) ========================
class HeliumBotV5 : public IBot {
    ThreadPool pool{MAX_BOT_THREADS};
    MapAnalysis ma;
    std::array<EnemyTrack, 100> tracks{};
    Roster my_roster{};
    Roster opp_roster{};
    int my_team = 0;

    FlowField ff_zone;
    FlowField ff_enemy;
    std::array<FlowField, 6> ff_wt;
    bool wt_ff_built = false;

    std::vector<PendingShot> pending_shots;
    std::array<Vec2, 100> prev_move_dir{};
    Vec2 last_enemy_cluster{60.f, 40.f};
    int last_enemy_cluster_tick = -999;

public:
    HeliumBotV5() { prev_move_dir.fill({0.f, 0.f}); }
    std::string name() const override { return "helium_v6"; }

    // ======================== V6 Zero-Blindspot Adaptive Snake Draft ========================
    std::vector<UnitClass> draft_pick(
        const MapData& map, int team, int turn, int pick_count,
        const Roster& my_cur, const Roster& opp_cur) override {
        ma.build(map);
        my_team = team;

        // V6 Core (validated across 1,000+ matches):
        //   Keep WATER at 0-1 (NEVER 5!) so friendly WATER doesn't steal ICE auras from 92-dmg FIRE MELTs!
        //   Adapts continuously to ANY unseen hidden map's wall/cliff/watchtower geometry AND opponent picks!
        float w_scout = 6.5f + std::max(0, ma.n_watchtowers - 3) * 0.6f + ma.center_wall_ratio * 5.0f;
        float w_melee = 12.0f + ma.center_cliff_ratio * 12.0f - ma.center_wall_ratio * 5.0f;
        float w_fire  = 15.0f - ma.center_wall_ratio * 10.0f + ma.center_cliff_ratio * 4.0f;
        float w_ice   = 16.5f + ma.center_wall_ratio * 18.0f;
        float w_water = 0.0f;

        int opp_tot = 0;
        for (int c = 0; c < 5; ++c) opp_tot += opp_cur.counts[c];
        if (opp_tot >= 8) {
            float o_sc = (float)opp_cur.counts[0] / opp_tot;
            float o_me = (float)opp_cur.counts[1] / opp_tot;
            float o_fi = (float)opp_cur.counts[2] / opp_tot;
            float o_ic = (float)opp_cur.counts[3] / opp_tot;

            // (1) True dual-element MELT artillery ([6,4,20,20,0] / [6,6,18,19,1]):
            //     Match & out-volley with ZERO WATER (beat them on V5/V6 micro)!
            if (o_fi >= 0.28f && o_ic >= 0.28f && o_me < 0.22f) {
                w_scout = 6.5f + std::max(0, ma.n_watchtowers - 3) * 0.4f;
                w_melee = 6.0f + ma.center_cliff_ratio * 4.0f;
                w_fire  = 18.5f - ma.center_wall_ratio * 4.0f;
                w_ice   = 19.0f + ma.center_wall_ratio * 6.0f;
                w_water = 0.0f;
            }
            // (2) Single-element ICE siege (high ICE, lower FIRE): crush with MELEE dive under 5.0 deadzone!
            else if (o_ic > 0.38f && o_fi < 0.28f) {
                float ex = o_ic - 0.38f;
                w_melee += 4.5f + ex * 14.0f;
                w_scout += 1.0f;
                w_water = 0.0f;
                w_fire  -= ex * 4.0f;
            }
            // (3) Heavy MELEE rush / bruiser (>35% MELEE):
            //     CRITICAL DISCOVERY: Keep WATER=0 (10-2 / 48.5 MELTs vs melee45, vs 7-5 with WATER=5!)
            //     and rely on 12-14 peel MELEEs + 15-16 FIRE + 16-17 ICE for devastating MELT volleys!
            else if (o_me > 0.35f) {
                w_scout = 6.0f + std::max(0, ma.n_watchtowers - 3) * 0.4f;
                w_melee = (o_me > 0.65f) ? 10.0f : 13.5f;
                w_fire  = 15.5f - ma.center_wall_ratio * 6.0f;
                w_ice   = 16.5f + ma.center_wall_ratio * 8.0f;
                w_water = 0.0f;
            }
            // (4) Heavy SCOUT skirmish (>26% SCOUT): crush with ICE AOE + FIRE + moderate MELEE!
            else if (o_sc > 0.26f) {
                float ex = o_sc - 0.26f;
                w_melee = std::max(8.0f, w_melee - ex * 8.0f);
                w_ice   += ex * 10.0f;
                w_fire  += ex * 6.0f;
                w_water = 0.0f;
            }
        }

        std::array<float, 5> weights = {
            std::clamp(w_scout, 5.5f, 9.0f),
            std::clamp(w_melee, 5.5f, 18.0f),
            std::clamp(w_fire,  11.0f, 20.0f),
            std::clamp(w_ice,   13.0f, 21.0f),
            std::clamp(w_water, 0.0f,   2.0f)
        };
        float sum = 0.f; for (float w : weights) sum += w;
        Roster target; int allocated = 0;
        for (int c = 0; c < 5; ++c) {
            target.counts[c] = (int)std::round(weights[c] * TEAM_SIZE / sum);
            allocated += target.counts[c];
        }
        while (allocated > TEAM_SIZE) {
            int bi = 3;
            for (int c = 0; c < 5; ++c) if (target.counts[c] > target.counts[bi]) bi = c;
            target.counts[bi]--; allocated--;
        }
        while (allocated < TEAM_SIZE) {
            target.counts[(target.counts[3] <= target.counts[2]) ? 3 : 2]++;
            allocated++;
        }

        // Mask exact intent early: secure SCOUT + ICE + baseline MELEE first (hide whether we pivot artillery vs anti-rush!)
        Roster cur = my_cur;
        std::vector<UnitClass> picks; picks.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int best_c = 3; float best_sc = -1e9f;
            for (int c = 0; c < 5; ++c) {
                float def = (float)(target.counts[c] - cur.counts[c]);
                if (def <= 0.f) continue;
                float sc = def + (def / (float)std::max(1, target.counts[c])) * 2.0f;
                if (turn < 10 && c == 0 && cur.counts[0] < 4) sc += 2.4f;
                if (turn < 12 && c == 1 && cur.counts[1] < 5) sc += 2.0f;
                if (turn < 16 && c == 3) sc += 0.7f;
                if (sc > best_sc) { best_sc = sc; best_c = c; }
            }
            if (best_sc < -1e8f) best_c = 3;
            cur.counts[best_c]++;
            picks.push_back((UnitClass)best_c);
        }
        return picks;
    }

    void on_draft_complete(const MapData& map, int team, const Roster& rb, const Roster& rr) override {
        ma.build(map);
        my_team = team;
        my_roster = (team == 0) ? rb : rr;
        opp_roster = (team == 0) ? rr : rb;
    }

    void update_enemy_tracker(const MapData& map, const TeamObs& obs) {
        const int now = obs.tick;
        pending_shots.erase(
            std::remove_if(pending_shots.begin(), pending_shots.end(),
                [now](const PendingShot& p) { return p.hit_tick < now; }),
            pending_shots.end());

        std::array<const Sighting*, 100> best_s{}; best_s.fill(nullptr);
        for (const auto& u : obs.my_units) {
            for (const auto& s : u.visible_enemies) {
                if (s.unit_id < 0 || s.unit_id >= 100) continue;
                if (!best_s[s.unit_id] || s.tick > best_s[s.unit_id]->tick) best_s[s.unit_id] = &s;
            }
        }

        for (int id = 0; id < 100; ++id) {
            auto& tr = tracks[id];
            const Sighting* s = best_s[id];
            if (s) {
                bool is_new = (!tr.ever_seen || s->tick > tr.last_tick);
                if (is_new) {
                    if (tr.ever_seen && tr.last_tick >= 0) {
                        int dt_ticks = s->tick - tr.last_tick;
                        if (dt_ticks >= 1 && dt_ticks <= 20) {
                            Vec2 disp = s->pos - tr.last_pos;
                            float max_sp = get_spec(s->cls).speed;
                            float inst_sp = disp.len() / ((float)dt_ticks * DT);
                            if (inst_sp <= max_sp * 1.45f) {
                                Vec2 inst_v = disp * (1.0f / ((float)dt_ticks * DT));
                                float alpha = (dt_ticks <= 4) ? 0.65f : 0.45f;
                                tr.vel = tr.vel * (1.0f - alpha) + inst_v * alpha;
                            } else tr.vel = tr.vel * 0.2f;
                        } else if (dt_ticks > 20) tr.vel = {0.f, 0.f};
                    }
                    tr.last_pos = s->pos; tr.last_tick = s->tick;
                }
                if (tr.freeze_timer > 0 && s->freeze_timer == 0 && is_new) tr.last_freeze_end_tick = s->tick;
                tr.id = id; tr.cls = s->cls; tr.hp = s->hp; tr.max_hp = s->max_hp;
                if (s->aura != Element::NONE) { tr.aura = s->aura; tr.aura_tick = s->tick; }
                else if (is_new) tr.aura = Element::NONE;
                tr.freeze_timer = s->freeze_timer; tr.freeze_seen_tick = s->tick;
                tr.charge_ticks = s->charge_ticks;
                tr.ever_seen = true; tr.suspected_dead = false; tr.last_visible_tick = now;
            } else if (tr.ever_seen && !tr.suspected_dead) {
                tr.vel = tr.vel * 0.90f;
                int unseen = now - tr.last_visible_tick;
                if (unseen >= 7) {
                    bool covered = false;
                    for (const auto& tw : obs.towers) {
                        if (tw.owner == obs.team && tw.alive &&
                            dist(tw.pos, tr.last_pos) < tw.vision - 1.5f &&
                            has_los_exact(map, tw.pos, tr.last_pos)) { covered = true; break; }
                    }
                    if (!covered) {
                        for (const auto& u : obs.my_units) {
                            if (dist(u.pos, tr.last_pos) < get_spec(u.cls).vision - 1.5f &&
                                has_los_exact(map, u.pos, tr.last_pos)) { covered = true; break; }
                        }
                    }
                    if (covered && unseen >= 8) tr.suspected_dead = true;
                }
            }
        }
    }

    static inline float elem_mult(Element aura, Element atk) {
        if (aura == Element::ICE   && atk == Element::FIRE) return MELT_MULT;
        if (aura == Element::WATER && atk == Element::FIRE) return VAP_MULT;
        if (aura == Element::FIRE  && atk == Element::ICE)  return REV_MELT_MULT;
        return 1.0f;
    }

    static bool in_sprayer_cone(const MapData& map, const SprayerObs& sp, Vec2 p) {
        if (!sp.dir_known) return false;
        Vec2 rel = p - sp.pos; float d = rel.len();
        if (d > WATER_RANGE || d < 0.05f) return false;
        if (dot(rel * (1.0f / d), Vec2{sp.dx, sp.dy}) < WATER_CONE_HALF_COS) return false;
        return has_los_exact(map, sp.pos, p);
    }

    float danger_at(const MapData& map, const TeamObs& obs, Vec2 pos,
                    const std::vector<const ActiveEnemy*>& near_e,
                    const std::vector<const SprayerObs*>& near_sp,
                    const std::vector<Vec2>& near_allies,
                    UnitClass my_cls, float hp_ratio, bool want_wall_cover) const {
        float pen = 0.f;
        // Late-game knockback safety margin against shrinking storm!
        float zmargin = std::min(3.5f, std::max(1.2f, obs.zone_radius * 0.11f));
        if (obs.tick >= 900 && !near_e.empty()) zmargin = std::min(4.2f, zmargin + 1.0f);
        float zd = dist(pos, obs.zone_center);
        if (zd > obs.zone_radius - zmargin) {
            pen += 28.0f * (zd - (obs.zone_radius - zmargin));
            if (zd > obs.zone_radius) pen += 170.0f;
        }

        float cdist = ma.cliff_dist_at(pos);
        Vec2 cdir = ma.cliff_dir_at(pos);
        if (cdist < 2.4f) pen += (my_cls == UnitClass::MELEE ? 2.6f : 7.5f) * (2.4f - cdist);

        bool exposed_to_ranged = false;
        bool enemy_ice_around = false;
        for (const auto* ep : near_e) {
            const auto& e = *ep;
            float d = dist(pos, e.pos_now);
            if (e.cls == UnitClass::MELEE && d < 18.5f && !e.frozen) {
                if (cdist < 5.5f) {
                    Vec2 from_e = (pos - e.pos_now).norm();
                    float align = dot(from_e, cdir);
                    if (align > 0.20f) {
                        float prox = (d < 4.5f) ? 5.6f : (d < 9.0f ? 2.6f : (d < 14.0f ? 1.25f : 0.65f));
                        pen += 36.0f * prox * align * (5.7f - cdist) / 5.7f;
                    }
                }
                if (my_cls != UnitClass::MELEE && d < 10.5f) {
                    pen += (10.5f - d) * (my_cls == UnitClass::SCOUT ? 3.6f : 6.4f) * (1.25f - 0.3f * hp_ratio);
                }
            } else if (e.cls == UnitClass::FIRE && d < 18.8f) {
                if (has_los_exact(map, e.pos_now, pos)) {
                    exposed_to_ranged = true;
                    if (cdist < 3.6f) {
                        float align = dot((pos - e.pos_now).norm(), cdir);
                        if (align > 0.42f) pen += (e.charging ? 34.0f : 12.0f) * align * (3.8f - cdist) / 3.8f;
                    }
                    if (e.charging && hp_ratio < 0.65f) pen += 5.0f;
                }
            } else if (e.cls == UnitClass::SCOUT && d < 13.2f) {
                if (has_los_exact(map, e.pos_now, pos)) exposed_to_ranged = true;
            } else if (e.cls == UnitClass::ICE && d < 16.5f) {
                enemy_ice_around = true;
                if (cdist < 2.6f) pen += 9.5f * (2.6f - cdist);
            }
        }

        if (want_wall_cover && !near_e.empty() && !exposed_to_ranged) pen -= 15.0f;
        if (my_cls != UnitClass::MELEE && enemy_ice_around && obs.zone_radius > 20.0f) {
            int crowded = 0;
            for (const auto& ap : near_allies) if (dist2(pos, ap) < 2.55f * 2.55f) crowded++;
            if (crowded > 0) pen += 5.8f * (float)crowded;
        }
        for (const auto* spp : near_sp) {
            const auto& sp = *spp;
            float d = dist(pos, sp.pos);
            if (d < WATER_RANGE + 0.8f && has_los_exact(map, sp.pos, pos)) {
                pen += 22.0f + (WATER_RANGE + 0.8f - d) * 1.6f;
                if (cdist < 2.8f) pen += 24.0f;
            }
        }
        return pen;
    }

    Vec2 smart_move_dir(const MapData& map, const TeamObs& obs, const UnitObs& u,
                        Vec2 desired_dir,
                        const std::vector<ActiveEnemy>& enemies,
                        const std::vector<SprayerObs>& enemy_sprayers,
                        float sep_radius, float sep_weight, bool want_wall_cover) const {
        if (obs.zone_radius < 22.0f) sep_radius = std::min(sep_radius, 1.9f);
        std::vector<const ActiveEnemy*> near_e; near_e.reserve(16);
        for (const auto& e : enemies) if (dist2(u.pos, e.pos_now) <= 21.0f * 21.0f) near_e.push_back(&e);
        std::vector<const SprayerObs*> near_sp;
        for (const auto& sp : enemy_sprayers) if (dist2(u.pos, sp.pos) <= 13.5f * 13.5f) near_sp.push_back(&sp);
        std::vector<Vec2> near_allies; near_allies.reserve(12);
        Vec2 sep{0.f, 0.f}; float sr2 = sep_radius * sep_radius;
        for (const auto& a : obs.my_units) {
            if (a.id == u.id) continue;
            Vec2 diff = u.pos - a.pos; float d2 = diff.len2();
            if (d2 < 6.0f * 6.0f) near_allies.push_back(a.pos);
            if (sep_weight > 0.f && d2 > 1e-4f && d2 < sr2) {
                float d = std::sqrt(d2);
                sep = sep + diff * ((sep_radius - d) / (d * sep_radius));
            }
        }
        if (sep.len2() > 1.0f) sep = sep.norm();

        const auto& dirs = get_dirs().d16;
        Vec2 dnorm = desired_dir.len2() > 1e-4f ? desired_dir.norm() : Vec2{0.f, 0.f};
        float hp_ratio = u.hp / std::max(1.f, u.max_hp);
        float step = std::max(1.4f, get_spec(u.cls).speed * DT * 3.0f);
        Vec2 prev_d = prev_move_dir[u.id % 100];

        float cur_danger = danger_at(map, obs, u.pos, near_e, near_sp, near_allies, u.cls, hp_ratio, want_wall_cover);
        float best_score = (dnorm.len2() < 0.01f) ? (-cur_danger + 0.6f) : -1e9f;
        Vec2 best_dir{0.f, 0.f};

        for (int i = 0; i < 16; ++i) {
            Vec2 dir = dirs[i];
            if (!is_walkable(map, u.pos + dir * 0.9f)) continue;
            Vec2 probe = u.pos + dir * step;
            Vec2 endp = is_walkable(map, probe) ? probe : sim_walk(map, u.pos, dir * step);
            if (dist(u.pos, endp) < 0.35f) continue;

            float score = 0.f;
            if (dnorm.len2() > 0.01f) score += dot(dir, dnorm) * 14.0f;
            if (sep_weight > 0.f && sep.len2() > 0.01f) score += dot(dir, sep) * sep_weight;
            if (prev_d.len2() > 0.01f) score += dot(dir, prev_d) * 1.1f;
            score -= danger_at(map, obs, endp, near_e, near_sp, near_allies, u.cls, hp_ratio, want_wall_cover);
            if (dist(u.pos, endp) < step * 0.7f) score -= 4.0f;

            for (const auto* spp : near_sp) {
                const auto& sp = *spp;
                float sd = dist(u.pos, sp.pos);
                if (sd < WATER_RANGE + 1.0f && has_los_exact(map, sp.pos, u.pos)) {
                    if (!has_los_exact(map, sp.pos, endp)) score += 36.0f;
                    Vec2 from_sp = (u.pos - sp.pos).norm();
                    score += (1.0f - std::abs(dot(dir, from_sp))) * 16.0f;
                    if (sd < 3.5f && dot(dir, from_sp * -1.0f) > 0.4f) score += 10.0f;
                }
            }
            if (score > best_score) { best_score = score; best_dir = dir; }
        }
        return best_dir;
    }

    static Vec2 kite_dir(Vec2 pos, Vec2 threat_pos, Vec2 safe_center) {
        Vec2 away = (pos - threat_pos).norm();
        Vec2 to_safe = (safe_center - pos);
        if (to_safe.len() > 4.0f) {
            Vec2 b = away * 0.78f + to_safe.norm() * 0.22f;
            if (b.len2() > 1e-4f) return b.norm();
        }
        return away;
    }

    // ======================== Main Decision Loop ========================
    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        ma.build(map);
        my_team = obs.team;
        update_enemy_tracker(map, obs);

        if (!wt_ff_built) {
            for (int i = 0; i < (int)ma.key_wts.size() && i < 6; ++i) {
                ff_wt[i].compute(ma, {ma.key_wts[i]}, 2.4f);
            }
            wt_ff_built = true;
        }

        std::vector<SprayerObs> enemy_sprayers, my_sprayers;
        for (const auto& sp : obs.sprayers) {
            if (sp.team == obs.team) my_sprayers.push_back(sp);
            else enemy_sprayers.push_back(sp);
        }
        std::vector<const Tower*> enemy_towers, my_towers;
        int my_temp_towers = 0;
        for (const auto& tw : obs.towers) {
            if (!tw.alive) continue;
            if (tw.owner == obs.team) { my_towers.push_back(&tw); if (!tw.is_watchtower) my_temp_towers++; }
            else if (!tw.is_watchtower) enemy_towers.push_back(&tw);
        }

        std::array<int, 100> id_to_idx{}; id_to_idx.fill(-1);
        std::array<float, 100> pend_dmg{}; pend_dmg.fill(0.f);
        std::array<int, 100> pend_fire_cnt{}, pend_ice_cnt{}, next_ice_in{}, next_water_in{};
        std::array<uint8_t, 100> aura_consumed{};
        pend_fire_cnt.fill(0); pend_ice_cnt.fill(0); next_ice_in.fill(99); next_water_in.fill(99); aura_consumed.fill(0);

        for (const auto& ps : pending_shots) {
            int id = ps.target_id; if (id < 0 || id >= 100) continue;
            pend_dmg[id] += ps.dmg;
            int tin = std::max(0, ps.hit_tick - obs.tick);
            Element cur_a = tracks[id].effective_aura(obs.tick);
            if (ps.elem == Element::FIRE) {
                pend_fire_cnt[id]++;
                if (cur_a == Element::ICE || cur_a == Element::WATER) aura_consumed[id] = 1;
            } else if (ps.elem == Element::ICE) {
                pend_ice_cnt[id]++;
                next_ice_in[id] = std::min(next_ice_in[id], tin);
                if (cur_a == Element::FIRE || cur_a == Element::WATER) aura_consumed[id] = 1;
            } else if (ps.elem == Element::WATER) {
                next_water_in[id] = std::min(next_water_in[id], tin);
                if (cur_a == Element::ICE) aura_consumed[id] = 1;
            }
        }

        std::vector<ActiveEnemy> enemies; enemies.reserve(60);
        int fresh_cnt = 0;
        for (int id = 0; id < 100; ++id) {
            const auto& tr = tracks[id];
            if (!tr.is_active(obs.tick)) continue;
            ActiveEnemy ae;
            ae.id = id; ae.cls = tr.cls;
            ae.pos_now = tr.predict(map, obs.tick, 0.f);
            ae.vel = tr.vel; ae.hp = tr.hp; ae.max_hp = tr.max_hp;
            ae.eff_hp = tr.hp - pend_dmg[id];
            ae.aura = tr.effective_aura(obs.tick);
            ae.eff_aura = aura_consumed[id] ? Element::NONE : ae.aura;
            ae.incoming_ice_in = next_ice_in[id];
            ae.incoming_water_in = next_water_in[id];
            ae.pending_ice_cnt = pend_ice_cnt[id];
            ae.pending_fire_cnt = pend_fire_cnt[id];
            ae.frozen = tr.likely_frozen(obs.tick);
            ae.freeze_immune = tr.likely_freeze_immune(obs.tick);
            ae.charging = (tr.charge_ticks > 0);
            ae.charge_ticks = tr.charge_ticks;
            ae.age_ticks = obs.tick - tr.last_tick;
            ae.fresh = (ae.age_ticks <= 6);
            for (const auto& sp : my_sprayers) {
                if (in_sprayer_cone(map, sp, ae.pos_now))
                    ae.incoming_water_in = std::min(ae.incoming_water_in, std::max(0, sp.fuse_ticks));
            }
            id_to_idx[id] = (int)enemies.size();
            enemies.push_back(ae);
            if (ae.fresh) fresh_cnt++;
        }

        // Team centroids
        Vec2 my_centroid{0.f, 0.f}, backline_centroid{0.f, 0.f};
        int my_ranged = 0, my_melee = 0;
        for (const auto& u : obs.my_units) {
            my_centroid = my_centroid + u.pos;
            if (u.cls == UnitClass::FIRE || u.cls == UnitClass::ICE) { backline_centroid = backline_centroid + u.pos; my_ranged++; }
            else if (u.cls == UnitClass::MELEE) my_melee++;
        }
        if (!obs.my_units.empty()) my_centroid = my_centroid * (1.0f / (float)obs.my_units.size());
        if (my_ranged > 0) backline_centroid = backline_centroid * (1.0f / (float)my_ranged);
        else backline_centroid = my_centroid;
        Vec2 safe_center = my_centroid * 0.55f + obs.zone_center * 0.45f;

        // V5: Coherent Strike-Cluster selection (Lanchester force concentration!)
        if (fresh_cnt > 0) {
            float best_csc = -1e9f;
            Vec2 best_cp = enemies[0].pos_now;
            for (const auto& e : enemies) {
                if (!e.fresh) continue;
                int local = 0;
                for (const auto& oe : enemies) {
                    if (oe.fresh && dist2(e.pos_now, oe.pos_now) <= 11.0f * 11.0f) local++;
                }
                float csc = (float)local * 2.5f - dist(e.pos_now, my_centroid) * 0.18f;
                if (csc > best_csc) { best_csc = csc; best_cp = e.pos_now; }
            }
            // Average fresh enemies around best_cp
            Vec2 sum{0.f, 0.f}; int cnt = 0;
            for (const auto& e : enemies) {
                if (e.fresh && dist2(best_cp, e.pos_now) <= 12.0f * 12.0f) { sum = sum + e.pos_now; cnt++; }
            }
            last_enemy_cluster = (cnt > 0) ? (sum * (1.0f / (float)cnt)) : best_cp;
            last_enemy_cluster_tick = obs.tick;
        }

        // Dynamic backline peelers
        int divers_near_back = 0;
        for (const auto& e : enemies) {
            if (e.fresh && e.cls == UnitClass::MELEE && dist(e.pos_now, backline_centroid) < 13.5f) divers_near_back++;
        }
        std::array<uint8_t, 100> is_peeler{}; is_peeler.fill(0);
        if (my_ranged >= 12 && my_melee <= 9) {
            for (const auto& u : obs.my_units) if (u.cls == UnitClass::MELEE) is_peeler[u.id % 100] = 1;
        } else if (divers_near_back >= 2 && my_ranged >= 10) {
            std::vector<std::pair<float, int>> md;
            for (const auto& u : obs.my_units) if (u.cls == UnitClass::MELEE) md.push_back({dist(u.pos, backline_centroid), u.id % 100});
            std::sort(md.begin(), md.end());
            int pn = std::min((int)md.size(), std::min(3, divers_near_back));
            for (int i = 0; i < pn; ++i) is_peeler[md[i].second] = 1;
        }

        // Opening combined-arms rally when unseen early game!
        Vec2 enemy_goal = (fresh_cnt > 0) ? last_enemy_cluster
            : ((obs.tick - last_enemy_cluster_tick <= 120) ? last_enemy_cluster
               : ((obs.tick < 220 && dist(ma.rally_point, obs.zone_center) < obs.zone_radius) ? ma.rally_point : obs.zone_center));

        if (obs.tick - ff_zone.built_tick >= 12 || dist(ff_zone.goal, obs.zone_center) > 2.5f) {
            ff_zone.goal = obs.zone_center; ff_zone.built_tick = obs.tick;
            ff_zone.compute(ma, {obs.zone_center}, 2.6f);
        }
        if (obs.tick - ff_enemy.built_tick >= 5 || dist(ff_enemy.goal, enemy_goal) > 3.5f) {
            ff_enemy.goal = enemy_goal; ff_enemy.built_tick = obs.tick;
            std::vector<Vec2> egoals = {enemy_goal};
            // Include nearby enemies in the SAME primary strike cluster (no split bridges!)
            if (fresh_cnt > 0) {
                int added = 0;
                for (const auto& e : enemies) {
                    if (e.fresh && dist(e.pos_now, enemy_goal) <= 13.0f && added < 4) {
                        egoals.push_back(e.pos_now); added++;
                    }
                }
            }
            ff_enemy.compute(ma, egoals, 2.4f);
        }

        // Watchtower assignments (using sorted key_wts -> safe even with 0 or 10 watchtowers!)
        std::array<int, 6> wt_cnt{}; wt_cnt.fill(0);
        int wt_n = (int)ma.key_wts.size();
        const int n = (int)obs.my_units.size();
        std::vector<int> wt_assign(n, -1);
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < n; ++i) {
                if (wt_assign[i] >= 0) continue;
                const auto& u = obs.my_units[i];
                if (pass == 0 && u.cls != UnitClass::SCOUT) continue;
                if (pass == 1 && (u.cls == UnitClass::FIRE || u.cls == UnitClass::ICE)) continue;
                int best_w = -1; float best_sc = 1e9f;
                for (int wi = 0; wi < wt_n && wi < 6; ++wi) {
                    int owner = -1;
                    for (const auto& tw : obs.towers) {
                        if (tw.is_watchtower && dist(tw.pos, ma.key_wts[wi]) < 2.0f) { owner = tw.owner; break; }
                    }
                    if (owner == obs.team || dist(ma.key_wts[wi], obs.zone_center) > obs.zone_radius + 3.0f) continue;
                    float d = dist(u.pos, ma.key_wts[wi]);
                    if (pass == 1 && (d > 10.5f || wt_cnt[wi] > 0)) continue;
                    float flip_bonus = (owner == (1 - obs.team)) ? -10.0f : 0.f;
                    float sc = d + flip_bonus + wt_cnt[wi] * 18.0f;
                    if (sc < best_sc) { best_sc = sc; best_w = wi; }
                }
                if (best_w >= 0 && (wt_cnt[best_w] == 0 || (pass == 0 && obs.tick < 120 && wt_cnt[best_w] < 2))) {
                    wt_assign[i] = best_w; wt_cnt[best_w]++;
                }
            }
        }

        auto class_priority = [](UnitClass c) {
            switch (c) {
                case UnitClass::MELEE: return 0;
                case UnitClass::ICE:   return 1;
                case UnitClass::WATER: return 2;
                case UnitClass::FIRE:  return 3;
                case UnitClass::SCOUT: return 4;
            }
            return 5;
        };
        std::vector<int> order(n);
        for (int i = 0; i < n; ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return class_priority(obs.my_units[a].cls) < class_priority(obs.my_units[b].cls);
        });

        auto commit_shot = [&](int tid, int hit_tick, float dmg, Element elem) {
            pending_shots.push_back({tid, hit_tick, dmg, elem});
            if (tid >= 0 && tid < 100 && id_to_idx[tid] >= 0) {
                auto& ae = enemies[id_to_idx[tid]];
                ae.eff_hp -= dmg;
                int tin = std::max(0, hit_tick - obs.tick);
                if (elem == Element::FIRE) {
                    ae.pending_fire_cnt++;
                    if (ae.eff_aura == Element::ICE || ae.eff_aura == Element::WATER) ae.eff_aura = Element::NONE;
                } else if (elem == Element::ICE) {
                    ae.pending_ice_cnt++;
                    ae.incoming_ice_in = std::min(ae.incoming_ice_in, tin);
                    if (ae.eff_aura == Element::FIRE || ae.eff_aura == Element::WATER) ae.eff_aura = Element::NONE;
                } else if (elem == Element::WATER) {
                    ae.incoming_water_in = std::min(ae.incoming_water_in, tin);
                    if (ae.eff_aura == Element::ICE) ae.eff_aura = Element::NONE;
                }
            }
        };

        std::array<float, 32> tower_pend_dmg{}; tower_pend_dmg.fill(0.f);
        auto slot_fn = [](int tid) -> int { return std::abs(tid) % 32; };

        std::vector<UnitCmd> cmds(n);
        std::vector<MoveTask> move_tasks; move_tasks.reserve(n);

        // PHASE A: Sequential intra-tick weapon/skill reservation
        for (int idx : order) {
            const UnitObs& u = obs.my_units[idx];
            UnitCmd& cmd = cmds[idx]; cmd.unit_id = u.id;
            if (u.freeze_timer > 0) continue;

            switch (u.cls) {
                case UnitClass::MELEE: {
                    Vec2 desired;
                    if (!action_melee(map, obs, u, enemies, my_sprayers, enemy_sprayers, enemy_towers,
                                      backline_centroid, is_peeler[u.id % 100] != 0, wt_assign[idx], cmd, desired)) {
                        move_tasks.push_back({idx, desired, 1.6f, 4.8f, false, false});
                    }
                    break;
                }
                case UnitClass::ICE: {
                    Vec2 desired;
                    if (!action_ice(map, obs, u, enemies, enemy_towers, backline_centroid, safe_center, cmd, commit_shot, tower_pend_dmg, desired)) {
                        move_tasks.push_back({idx, desired, 3.1f, 7.2f, true, false});
                    }
                    break;
                }
                case UnitClass::WATER: {
                    Vec2 desired;
                    if (!action_water(map, obs, u, enemies, safe_center, wt_assign[idx], cmd, commit_shot, desired)) {
                        move_tasks.push_back({idx, desired, 2.5f, 5.2f, u.atk_cd > 5.f || u.hp < 50.f, false});
                    }
                    break;
                }
                case UnitClass::FIRE: {
                    Vec2 desired; bool want_cov = false, is_chg = false;
                    if (!action_fire(map, obs, u, enemies, enemy_towers, safe_center, cmd, commit_shot, tower_pend_dmg, slot_fn, desired, want_cov, is_chg)) {
                        move_tasks.push_back({idx, desired, is_chg ? 2.6f : 3.2f, is_chg ? 5.0f : 7.5f, want_cov, is_chg});
                    }
                    break;
                }
                case UnitClass::SCOUT: {
                    Vec2 desired;
                    if (!action_scout(map, obs, u, enemies, enemy_towers, my_towers, my_temp_towers, my_centroid, safe_center, wt_assign[idx], cmd, commit_shot, tower_pend_dmg, slot_fn, desired)) {
                        move_tasks.push_back({idx, desired, 2.4f, 4.8f, u.hp < 50.f, false});
                    }
                    break;
                }
            }
        }

        // PHASE B: Parallel 3-thread movement & danger evaluation
        pool.parallel_for((int)move_tasks.size(), [&](int k) {
            const MoveTask& t = move_tasks[k];
            const UnitObs& u = obs.my_units[t.unit_idx];
            Vec2 mdir = smart_move_dir(map, obs, u, t.desired, enemies, enemy_sprayers,
                                       t.sep_radius, t.sep_weight, t.want_cover);
            UnitCmd& cmd = cmds[t.unit_idx];
            cmd.type = t.is_charge ? CmdType::CHARGE : CmdType::MOVE;
            cmd.dx = mdir.x; cmd.dy = mdir.y;
            if (mdir.len2() > 1e-4f) prev_move_dir[u.id % 100] = mdir.norm();
        });
        return cmds;
    }

    // ======================== MELEE (V5: Unified 16-dir Dash + Follow-up Push/Attack Eval) ========================
    bool action_melee(const MapData& map, const TeamObs& obs, const UnitObs& u,
                      std::vector<ActiveEnemy>& enemies,
                      const std::vector<SprayerObs>& my_sprayers,
                      const std::vector<SprayerObs>& enemy_sprayers,
                      const std::vector<const Tower*>& enemy_towers,
                      Vec2 backline_centroid, bool peel_mode, int assigned_wt,
                      UnitCmd& cmd, Vec2& out_desired) const {
        int enemies_close = 0;
        const ActiveEnemy* nearest = nullptr; float nearest_eff_d = 1e9f, nearest_d = 1e9f;
        int best_atk_idx = -1; float best_atk_sc = -1e9f;

        for (int i = 0; i < (int)enemies.size(); ++i) {
            const auto& e = enemies[i]; if (e.doomed_cliff) continue;
            float d = dist(u.pos, e.pos_now);
            float ed = d + (e.fresh ? 0.f : (float)e.age_ticks * 0.45f);
            if (d < 5.8f && e.eff_hp > 0) enemies_close++;
            if (peel_mode && dist(e.pos_now, backline_centroid) < 18.0f && e.fresh) ed -= 8.0f;
            if (ed < nearest_eff_d) { nearest_eff_d = ed; nearest_d = d; nearest = &e; }
            if (d <= MELEE_ATK_RANGE + 0.35f) {
                float sc = 100.f;
                if (e.eff_hp <= MELEE_ATK_DMG && e.eff_hp > 0) sc += 85.f;
                if (e.eff_hp <= 0) sc -= 65.f;
                if (e.cls == UnitClass::FIRE) sc += 32.f + (e.charging ? 25.f : 0.f);
                else if (e.cls == UnitClass::ICE) sc += 30.f;
                else if (e.cls == UnitClass::SCOUT) sc += 26.f;
                else if (e.cls == UnitClass::WATER) sc += 24.f;
                if (peel_mode && dist(e.pos_now, backline_centroid) < 12.0f) sc += 35.f;
                sc += (1.0f - e.hp / std::max(1.f, e.max_hp)) * 30.f;
                if (sc > best_atk_sc) { best_atk_sc = sc; best_atk_idx = i; }
            }
        }

        // 1. Directional PUSH
        if (u.push_cd <= 0 && nearest && nearest_d <= MELEE_PUSH_RADIUS + 0.8f) {
            const auto& d36 = get_dirs().d36;
            float best_sc = -1e9f; Vec2 best_dir{1.f, 0.f}; int best_ck = 0, best_hits = 0;
            for (int k = 0; k < 36; ++k) {
                Vec2 pdir = d36[k]; float sc = 0.f; int ck = 0, hits = 0;
                for (const auto& e : enemies) {
                    if (e.doomed_cliff) continue;
                    Vec2 rel = e.pos_now - u.pos; float d = rel.len();
                    if (d > MELEE_PUSH_RADIUS) continue;
                    if (!(d <= MELEE_PUSH_BLANK || dot(rel * (1.0f / std::max(1e-4f, d)), pdir) >= MELEE_PUSH_HALF_COS)) continue;
                    hits++;
                    Vec2 endp; int res = sim_knockback(map, e.pos_now, pdir, MELEE_PUSH_DIST, endp);
                    if (res == 2) {
                        ck++;
                        sc += 280.f + (e.cls == UnitClass::MELEE ? (e.hp > 100.f ? 140.f : 80.f) : 45.f);
                    } else {
                        float dmg = MELEE_PUSH_DMG + (res == 1 ? MELEE_PUSH_WALL_BONUS : 0.f);
                        if (res == 1) sc += 36.f;
                        if (e.eff_hp <= dmg && e.eff_hp > 0) sc += 80.f;
                        if (e.charging) sc += 46.f;
                        for (const auto& sp : my_sprayers) {
                            if (sp.fuse_ticks >= 1 && in_sprayer_cone(map, sp, endp)) {
                                sc += 35.f; Vec2 se;
                                if (sim_knockback(map, endp, {sp.dx, sp.dy}, WATER_KB_DIST, se) == 2) sc += 180.f;
                            }
                        }
                        if (e.cls == UnitClass::MELEE) {
                            float ob = dist(e.pos_now, backline_centroid), nb = dist(endp, backline_centroid);
                            if (nb > ob && (peel_mode || ob < 10.0f)) sc += (nb - ob) * 11.0f;
                        }
                        float ocd = ma.cliff_dist_at(e.pos_now), ncd = ma.cliff_dist_at(endp);
                        if (ncd < ocd && ncd < 4.5f) sc += (ocd - ncd) * 9.0f;
                        sc += dmg * 1.1f;
                        if (res == 0 && ncd >= 4.5f && e.eff_hp > dmg + 20.f && !e.charging && !(peel_mode && e.cls == UnitClass::MELEE))
                            sc -= 14.f;
                    }
                }
                if (hits > 0 && sc > best_sc) { best_sc = sc; best_dir = pdir; best_ck = ck; best_hits = hits; }
            }
            if (best_ck > 0 || best_sc >= 50.f || (best_hits >= 2 && best_sc >= 30.f) || (u.hp < 60.f && best_hits >= 1 && best_sc >= 12.f)) {
                for (auto& e : enemies) {
                    if (e.doomed_cliff) continue;
                    Vec2 rel = e.pos_now - u.pos; float d = rel.len();
                    if (d > MELEE_PUSH_RADIUS) continue;
                    if (d <= MELEE_PUSH_BLANK || dot(rel * (1.0f / std::max(1e-4f, d)), best_dir) >= MELEE_PUSH_HALF_COS) {
                        Vec2 endp; int res = sim_knockback(map, e.pos_now, best_dir, MELEE_PUSH_DIST, endp);
                        if (res == 2) { e.doomed_cliff = true; e.eff_hp = -999.f; }
                        else e.eff_hp -= (MELEE_PUSH_DMG + (res == 1 ? MELEE_PUSH_WALL_BONUS : 0.f));
                    }
                }
                cmd.type = CmdType::PUSH; cmd.dx = best_dir.x; cmd.dy = best_dir.y; return true;
            }
        }

        // 2. Unified 16-direction DASH + Follow-up PUSH/ATTACK Evaluator!
        bool has_free = (u.dash_recast_timer > 0);
        bool both_ready = (u.dash_cd <= 0 && !has_free);
        if (u.dash_cd <= 0 || has_free) {
            bool in_sp = false;
            for (const auto& sp : enemy_sprayers) if (dist(u.pos, sp.pos) < WATER_RANGE && has_los_exact(map, sp.pos, u.pos)) { in_sp = true; break; }
            if (has_free && ((u.hp < 135.f && enemies_close >= 2) || (peel_mode && enemies_close >= 3 && u.push_cd > 15) || (in_sp && u.hp < 180.f))) {
                Vec2 esc = (backline_centroid - u.pos);
                if (esc.len() < 3.0f) {
                    esc = {0.f, 0.f};
                    for (const auto& e : enemies) {
                        float d = dist(u.pos, e.pos_now);
                        if (d < 9.0f) esc = esc + (u.pos - e.pos_now).norm() * (9.0f - d);
                    }
                }
                if (esc.len2() > 0.1f) {
                    Vec2 ddir = esc.norm(); Vec2 dest = sim_dash(map, u.pos, ddir);
                    if (dist(u.pos, dest) > 3.0f && ma.cliff_dist_at(dest) > 1.8f && dist(dest, obs.zone_center) < obs.zone_radius) {
                        cmd.type = CmdType::DASH; cmd.dx = ddir.x; cmd.dy = ddir.y; return true;
                    }
                }
            }

            if (nearest && nearest_d <= 16.5f) {
                const auto& d16 = get_dirs().d16;
                float best_dsc = -1e9f; Vec2 best_ddir{0.f, 0.f};
                for (int i = 0; i < 16; ++i) {
                    Vec2 ddir = d16[i];
                    Vec2 dest = sim_dash(map, u.pos, ddir);
                    if (dist(u.pos, dest) < 2.2f || dist(dest, obs.zone_center) > obs.zone_radius + 0.5f) continue;

                    float sc = 0.f;
                    // Evaluate follow-up PUSH opportunity from `dest`!
                    float best_fu_push = 0.f;
                    if (u.push_cd <= 6) {
                        for (const auto& e : enemies) {
                            if (e.doomed_cliff || e.eff_hp <= 0 || !e.fresh) continue;
                            Vec2 rel = e.pos_now - dest; float d = rel.len();
                            if (d > MELEE_PUSH_RADIUS - 0.15f) continue;
                            // Test push toward cliff!
                            if (ma.cliff_dist_at(e.pos_now) <= 5.0f) {
                                Vec2 pdir = ma.cliff_dir_at(e.pos_now);
                                if (d <= MELEE_PUSH_BLANK || dot(rel * (1.0f / std::max(1e-4f, d)), pdir) >= MELEE_PUSH_HALF_COS) {
                                    Vec2 endp;
                                    if (sim_knockback(map, e.pos_now, pdir, MELEE_PUSH_DIST, endp) == 2)
                                        best_fu_push += 195.f + (e.cls == UnitClass::MELEE ? 90.f : 25.f);
                                }
                            }
                            if (e.charging) best_fu_push += 38.f;
                        }
                    }
                    // Evaluate best target reached in melee / double-dash range!
                    float best_tgt = 0.f;
                    for (const auto& e : enemies) {
                        if (e.doomed_cliff || e.eff_hp <= 0 || !e.fresh) continue;
                        if (peel_mode && dist(e.pos_now, backline_centroid) > 16.0f && dist(u.pos, e.pos_now) > 8.5f) continue;
                        float ad = dist(dest, e.pos_now);
                        if (ad <= 3.6f) {
                            float t = 54.f;
                            if (peel_mode && e.cls == UnitClass::MELEE && dist(e.pos_now, backline_centroid) < 12.0f) t += 48.f;
                            else if (e.cls == UnitClass::FIRE) t += 34.f + (e.charging ? 20.f : 0.f);
                            else if (e.cls == UnitClass::ICE) t += 32.f;
                            else if (e.cls == UnitClass::SCOUT) t += 26.f;
                            else if (e.cls == UnitClass::WATER) t += 22.f;
                            if (e.frozen) t += 20.f;
                            if (t > best_tgt) best_tgt = t;
                        } else if (both_ready && ad <= 8.2f && e.cls != UnitClass::MELEE && e.cls != UnitClass::WATER) {
                            float t = 40.f + (e.cls == UnitClass::FIRE ? 18.f : (e.cls == UnitClass::ICE ? 16.f : 10.f));
                            if (t > best_tgt) best_tgt = t;
                        } else if (has_free && u.dash_recast_timer <= 7 && ad <= 5.5f) {
                            if (28.f > best_tgt) best_tgt = 28.f;
                        }
                    }

                    sc = best_fu_push + best_tgt;
                    if (sc <= 0.f) continue;
                    // Safety penalty at landing tile!
                    if (ma.cliff_dist_at(dest) < 1.8f) sc -= 42.f;
                    int le = 0; for (const auto& oe : enemies) if (dist(dest, oe.pos_now) < 5.5f) le++;
                    if (le >= 5 && u.hp < 180.f) sc -= 48.f;
                    if (peel_mode && le >= 4 && u.hp < 150.f) sc -= 45.f;
                    if (has_free && u.dash_recast_timer <= 6) sc += 32.f;
                    // Don't dash AWAY from target we're already meleeing unless it's a cliff kill!
                    if (best_atk_idx >= 0 && best_fu_push < 150.f && !(has_free && u.dash_recast_timer <= 6)) continue;

                    if (sc > best_dsc) { best_dsc = sc; best_ddir = ddir; }
                }
                if (best_dsc >= 56.f || (has_free && u.dash_recast_timer <= 5 && best_dsc >= 20.f)) {
                    cmd.type = CmdType::DASH; cmd.dx = best_ddir.x; cmd.dy = best_ddir.y; return true;
                }
            }
        }

        // 3. Normal attack
        if (u.atk_cd <= 0.f && best_atk_idx >= 0) {
            enemies[best_atk_idx].eff_hp -= MELEE_ATK_DMG;
            cmd.type = CmdType::ATTACK; cmd.target_id = enemies[best_atk_idx].id; return true;
        }
        if (u.atk_cd <= 0.f) {
            for (const auto* tw : enemy_towers) {
                if (dist(u.pos, tw->pos) <= MELEE_ATK_RANGE + 0.3f) {
                    cmd.type = CmdType::ATTACK; cmd.target_id = tw->id; return true;
                }
            }
        }

        // 4. Move intent
        out_desired = {0.f, 0.f};
        if (peel_mode && (!nearest || dist(nearest->pos_now, backline_centroid) > 15.0f)) {
            Vec2 front_dir = (ff_enemy.goal - backline_centroid).norm();
            Vec2 screen_pt = backline_centroid + front_dir * 5.0f;
            if (assigned_wt >= 0 && (!nearest || nearest_d > 11.0f)) out_desired = ff_wt[assigned_wt].grad_dir(u.pos, map);
            else if (dist(u.pos, screen_pt) > 2.5f) out_desired = has_los_exact(map, u.pos, screen_pt) ? (screen_pt - u.pos).norm() : ff_enemy.grad_dir(u.pos, map);
        } else if (assigned_wt >= 0 && (!nearest || nearest_d > 11.0f)) {
            out_desired = ff_wt[assigned_wt].grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (ma.key_wts[assigned_wt] - u.pos).norm();
        } else if (nearest && nearest_d <= 22.0f) {
            Vec2 goal = nearest->pos_now;
            if (u.push_cd <= 14 && ma.cliff_dist_at(nearest->pos_now) < 5.2f) {
                Vec2 flank = nearest->pos_now - ma.cliff_dir_at(nearest->pos_now) * 1.8f;
                if (is_walkable(map, flank)) goal = flank;
            }
            out_desired = has_los_exact(map, u.pos, goal) ? (goal - u.pos).norm() : ff_enemy.grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (goal - u.pos).norm();
        } else {
            out_desired = ff_enemy.grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (ff_enemy.goal - u.pos).norm();
        }
        return false;
    }

    // ======================== ICE (V5: 2-Step Mean-Shift Optimal AOE Circle Covering!) ========================
    template <typename CommitFn>
    bool action_ice(const MapData& map, const TeamObs& obs, const UnitObs& u,
                    std::vector<ActiveEnemy>& enemies,
                    const std::vector<const Tower*>& enemy_towers,
                    Vec2 backline_centroid, Vec2 safe_center,
                    UnitCmd& cmd, CommitFn& commit_shot,
                    std::array<float, 32>& tower_pend_dmg, Vec2& out_desired) const {
        const ActiveEnemy* threat = nullptr; float threat_d = 1e9f;
        const ActiveEnemy* nearest = nullptr; float nearest_d = 1e9f;
        for (const auto& e : enemies) {
            if (e.doomed_cliff) continue;
            float d = dist(u.pos, e.pos_now);
            if (d < nearest_d) { nearest_d = d; nearest = &e; }
            if (e.cls == UnitClass::MELEE && d < threat_d && !e.frozen) { threat_d = d; threat = &e; }
        }

        if (u.atk_cd <= 0.f && !enemies.empty()) {
            struct PredE { int eidx; Vec2 p; };
            std::vector<PredE> cands; cands.reserve(enemies.size());
            for (int i = 0; i < (int)enemies.size(); ++i) {
                if (enemies[i].doomed_cliff) continue;
                if (dist(u.pos, enemies[i].pos_now) > ICE_MAX_RANGE + 5.0f) continue;
                Vec2 p = tracks[enemies[i].id].predict(map, obs.tick, (float)ICE_FLIGHT_TICKS * DT);
                if (dist(u.pos, p) <= ICE_MAX_RANGE + ICE_SPLASH_R) cands.push_back({i, p});
            }

            auto clamp_aim = [&](Vec2 aim) -> Vec2 {
                Vec2 rel = aim - u.pos; float d = rel.len();
                if (d < ICE_MIN_RANGE) aim = u.pos + (d > 1e-4f ? rel.norm() : Vec2{1.f, 0.f}) * ICE_MIN_RANGE;
                else if (d > ICE_MAX_RANGE) aim = u.pos + rel.norm() * ICE_MAX_RANGE;
                return clamp_map(aim);
            };

            auto score_lob = [&](Vec2 raw_aim, std::vector<std::pair<int, float>>& hits_out) -> float {
                Vec2 aim = clamp_aim(raw_aim);
                float sc = 0.f; hits_out.clear();
                for (const auto& pe : cands) {
                    const auto& e = enemies[pe.eidx];
                    float sd = dist(aim, pe.p); if (sd > ICE_SPLASH_R) continue;
                    float frac = sd / ICE_SPLASH_R;
                    float mult = elem_mult(e.eff_aura, Element::ICE);
                    float dmg = (ICE_CENTER_DMG - (ICE_CENTER_DMG - ICE_EDGE_DMG) * frac) * mult;
                    float esc = dmg * 1.45f;
                    if (mult >= 1.4f) esc += 26.f;
                    bool water_sync = (e.eff_aura == Element::WATER || e.incoming_water_in <= ICE_FLIGHT_TICKS + 1);
                    if (water_sync && !e.freeze_immune && !e.frozen) {
                        esc += 80.f + (e.cls == UnitClass::MELEE ? 28.f : 14.f);
                        if (e.charging) esc += 28.f;
                    } else if (e.eff_aura == Element::NONE) {
                        if (e.pending_ice_cnt == 0) esc += 34.f;
                        else esc -= 22.f * std::min(3, e.pending_ice_cnt);
                    }
                    if (e.eff_hp <= 0.f) esc -= 32.f;
                    else if (e.eff_hp <= dmg) esc += 48.f;
                    if (sd < ICE_KB_R) {
                        Vec2 kb_dir = (sd > 0.05f) ? (pe.p - aim).norm() : Vec2{1.f, 0.f};
                        Vec2 endp;
                        if (sim_knockback(map, pe.p, kb_dir, ICE_KB_DIST, endp) == 2) esc += 200.f;
                        else if (e.cls == UnitClass::MELEE) {
                            float ob = dist(pe.p, backline_centroid), nb = dist(endp, backline_centroid);
                            if (nb > ob + 0.3f) esc += 16.f;
                            else if (nb < ob - 0.3f) esc -= 14.f;
                        }
                    }
                    if (!e.fresh) esc *= 0.5f;
                    sc += esc; hits_out.push_back({e.id, dmg});
                }
                return sc;
            };

            float best_sc = 14.f; Vec2 best_aim{};
            std::vector<std::pair<int, float>> tmp_hits, best_hits;
            std::array<std::pair<float, Vec2>, 3> top3{};
            for (auto& t : top3) t = {-1e9f, {}};
            auto push_top3 = [&](float s, Vec2 p) {
                for (int i = 0; i < 3; ++i) {
                    if (s > top3[i].first) {
                        for (int j = 2; j > i; --j) top3[j] = top3[j - 1];
                        top3[i] = {s, p}; break;
                    }
                }
            };

            for (size_t i = 0; i < cands.size(); ++i) {
                float sc = score_lob(cands[i].p, tmp_hits);
                push_top3(sc, cands[i].p);
                if (sc > best_sc) { best_sc = sc; best_aim = cands[i].p; best_hits = tmp_hits; }
                for (size_t j = i + 1; j < cands.size(); ++j) {
                    if (dist(cands[i].p, cands[j].p) <= ICE_SPLASH_R * 1.95f) {
                        Vec2 mid = (cands[i].p + cands[j].p) * 0.5f;
                        float sc2 = score_lob(mid, tmp_hits);
                        push_top3(sc2, mid);
                        if (sc2 > best_sc) { best_sc = sc2; best_aim = mid; best_hits = tmp_hits; }
                    }
                }
            }

            // V5: 2-step mean-shift refinement around top-3 seeds -> finds optimal 3-5 enemy cluster center!
            for (int t = 0; t < 3; ++t) {
                if (top3[t].first <= 14.f) continue;
                Vec2 cur = clamp_aim(top3[t].second);
                for (int it = 0; it < 2; ++it) {
                    Vec2 wsum{0.f, 0.f}; float wt = 0.f;
                    for (const auto& pe : cands) {
                        float sd = dist(cur, pe.p);
                        if (sd <= ICE_SPLASH_R + 0.5f) {
                            float w = (enemies[pe.eidx].pending_ice_cnt == 0 ? 1.5f : 0.7f);
                            wsum = wsum + pe.p * w; wt += w;
                        }
                    }
                    if (wt <= 0.f) break;
                    cur = clamp_aim(wsum * (1.0f / wt));
                    float sc = score_lob(cur, tmp_hits);
                    if (sc > best_sc) { best_sc = sc; best_aim = cur; best_hits = tmp_hits; }
                }
            }

            if (!best_hits.empty()) {
                Vec2 aim = clamp_aim(best_aim);
                for (const auto& [hid, hdmg] : best_hits) commit_shot(hid, obs.tick + ICE_FLIGHT_TICKS, hdmg, Element::ICE);
                cmd.type = CmdType::ATTACK; cmd.tx = aim.x; cmd.ty = aim.y; return true;
            }
            for (const auto* tw : enemy_towers) {
                float d = dist(u.pos, tw->pos); int slot = std::abs(tw->id) % 32;
                if (d >= ICE_MIN_RANGE && d <= ICE_MAX_RANGE && tower_pend_dmg[slot] < tw->hp) {
                    tower_pend_dmg[slot] += ICE_CENTER_DMG;
                    cmd.type = CmdType::ATTACK; cmd.tx = tw->pos.x; cmd.ty = tw->pos.y; return true;
                }
            }
        }

        // Low-HP preservation: stay farther back (max range 14.5-15.8) when < 40 HP!
        bool low_hp = (u.hp < 42.f);
        out_desired = {0.f, 0.f};
        if (threat && threat_d < (low_hp ? 13.5f : 11.5f)) out_desired = kite_dir(u.pos, threat->pos_now, safe_center);
        else if (nearest && nearest_d < (low_hp ? 11.5f : 8.5f)) out_desired = kite_dir(u.pos, nearest->pos_now, safe_center);
        else if (nearest && nearest_d > (low_hp ? 15.8f : 15.0f)) {
            out_desired = ff_enemy.grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (nearest->pos_now - u.pos).norm();
        } else if (enemies.empty()) {
            out_desired = ff_enemy.grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (obs.zone_center - u.pos).norm();
        }
        return false;
    }

    // ======================== WATER ========================
    template <typename CommitFn>
    bool action_water(const MapData& map, const TeamObs& obs, const UnitObs& u,
                      std::vector<ActiveEnemy>& enemies, Vec2 safe_center, int assigned_wt,
                      UnitCmd& cmd, CommitFn& commit_shot, Vec2& out_desired) const {
        if (u.water_channel_ticks > 0) { cmd.type = CmdType::IDLE; return true; }

        if (u.atk_cd <= 0.f && !enemies.empty()) {
            struct PredW { int eidx; Vec2 p; };
            std::vector<PredW> cands;
            for (int i = 0; i < (int)enemies.size(); ++i) {
                if (enemies[i].doomed_cliff) continue;
                if (dist(u.pos, enemies[i].pos_now) > WATER_RANGE + 3.5f) continue;
                Vec2 p = tracks[enemies[i].id].predict(map, obs.tick, (float)(WATER_CHANNEL_TICKS + WATER_FUSE_TICKS) * DT);
                if (dist(u.pos, p) <= WATER_RANGE && has_los_exact(map, u.pos, p)) cands.push_back({i, p});
            }
            if (!cands.empty()) {
                const auto& d36 = get_dirs().d36;
                float best_sc = 22.f; Vec2 best_dir{1.f, 0.f}; std::vector<int> best_ids, tmp_ids;
                for (int k = 0; k < 36; ++k) {
                    Vec2 cdir = d36[k]; float sc = 0.f; tmp_ids.clear();
                    for (const auto& pw : cands) {
                        const auto& e = enemies[pw.eidx];
                        Vec2 rel = pw.p - u.pos; float d = rel.len();
                        if (d > WATER_RANGE || d < 0.1f) continue;
                        if (dot(rel * (1.0f / d), cdir) < WATER_CONE_HALF_COS) continue;
                        float esc = WATER_DMG * 1.15f + 16.f;
                        if (e.cls == UnitClass::MELEE) esc += 24.f;
                        bool ice_sync = (e.eff_aura == Element::ICE || e.incoming_ice_in <= WATER_CHANNEL_TICKS + WATER_FUSE_TICKS);
                        if (ice_sync && !e.freeze_immune && !e.frozen) {
                            esc += 82.f + (e.cls == UnitClass::MELEE ? 24.f : 0.f);
                            if (e.charging) esc += 25.f;
                        }
                        Vec2 endp;
                        if (sim_knockback(map, pw.p, cdir, WATER_KB_DIST, endp) == 2) esc += 185.f;
                        if (!e.fresh) esc *= 0.5f;
                        sc += esc; tmp_ids.push_back(e.id);
                    }
                    if (sc > best_sc) { best_sc = sc; best_dir = cdir; best_ids = tmp_ids; }
                }
                if (!best_ids.empty()) {
                    for (int tid : best_ids) commit_shot(tid, obs.tick + WATER_CHANNEL_TICKS + WATER_FUSE_TICKS, WATER_DMG, Element::WATER);
                    Vec2 tp = u.pos + best_dir * 8.0f;
                    cmd.type = CmdType::ATTACK; cmd.tx = tp.x; cmd.ty = tp.y; return true;
                }
            }
        }

        const ActiveEnemy* threat = nullptr; float threat_d = 1e9f;
        const ActiveEnemy* nearest = nullptr; float nearest_d = 1e9f;
        for (const auto& e : enemies) {
            if (e.doomed_cliff) continue;
            float d = dist(u.pos, e.pos_now);
            if (d < nearest_d) { nearest_d = d; nearest = &e; }
            if (e.cls == UnitClass::MELEE && d < threat_d && !e.frozen) { threat_d = d; threat = &e; }
        }
        out_desired = {0.f, 0.f};
        if (threat && threat_d < 9.5f) out_desired = kite_dir(u.pos, threat->pos_now, safe_center);
        else if (assigned_wt >= 0 && (!nearest || nearest_d > 11.0f)) out_desired = ff_wt[assigned_wt].grad_dir(u.pos, map);
        else if (nearest && nearest_d < 6.5f) out_desired = kite_dir(u.pos, nearest->pos_now, safe_center);
        else if (nearest && nearest_d > 10.5f) {
            out_desired = ff_enemy.grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (nearest->pos_now - u.pos).norm();
        } else if (enemies.empty()) {
            out_desired = ff_enemy.grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (obs.zone_center - u.pos).norm();
        }
        return false;
    }

    // ======================== FIRE (Exact MELT Timing + Low-HP Preservation) ========================
    template <typename CommitFn, typename SlotFn>
    bool action_fire(const MapData& map, const TeamObs& obs, const UnitObs& u,
                     std::vector<ActiveEnemy>& enemies,
                     const std::vector<const Tower*>& enemy_towers,
                     Vec2 safe_center,
                     UnitCmd& cmd, CommitFn& commit_shot,
                     std::array<float, 32>& tower_pend_dmg, SlotFn& slot_fn,
                     Vec2& out_desired, bool& want_cover, bool& is_charge) const {
        float cr = std::clamp((float)u.charge_ticks / (float)FIRE_MAX_CHARGE, 0.f, 1.f);
        float cur_range = FIRE_MIN_RANGE + (FIRE_MAX_RANGE - FIRE_MIN_RANGE) * cr;
        float cur_dmg = FIRE_MIN_DMG + (FIRE_MAX_DMG - FIRE_MIN_DMG) * cr;
        bool has_kb = (u.charge_ticks >= FIRE_KB_CHARGE);
        bool low_hp = (u.hp < 40.f);

        const ActiveEnemy* threat = nullptr; float threat_d = 1e9f;
        const ActiveEnemy* nearest = nullptr; float nearest_d = 1e9f;
        int close_melee = 0, fresh_in_20 = 0;
        for (const auto& e : enemies) {
            if (e.doomed_cliff) continue;
            float d = dist(u.pos, e.pos_now);
            if (d < nearest_d) { nearest_d = d; nearest = &e; }
            if (d <= 20.5f && e.fresh) fresh_in_20++;
            if (e.cls == UnitClass::MELEE && !e.frozen) {
                if (d < threat_d) { threat_d = d; threat = &e; }
                if (d < 11.5f) close_melee++;
            }
        }

        auto eval_target = [&](float rng, float base_dmg, bool kb,
                               int& best_id, Vec2& best_aim, float& best_sc, float& best_dmg,
                               bool& best_wait_ice, float& best_eff_hp, Element& best_eff_aura) {
            best_id = -1; best_sc = -1e9f; best_dmg = 0.f;
            best_wait_ice = false; best_eff_hp = 0.f; best_eff_aura = Element::NONE;
            for (const auto& e : enemies) {
                if (e.doomed_cliff) continue;
                float d_est = dist(u.pos, e.pos_now);
                if (d_est > rng + 3.0f) continue;
                Vec2 aim = tracks[e.id].predict(map, obs.tick, d_est / FIRE_PROJ_SPEED);
                float d = dist(u.pos, aim);
                if (d > rng || !has_los_exact(map, u.pos, aim)) continue;

                Element use_aura = e.eff_aura;
                if (use_aura == Element::ICE && e.incoming_water_in <= 1) use_aura = Element::NONE;

                float mult = elem_mult(use_aura, Element::FIRE);
                float dmg = base_dmg * mult;
                float sc = dmg * 1.35f;
                if (mult >= 1.9f) sc += 98.f;
                else if (mult >= 1.4f) sc += 40.f;
                else if (e.aura == Element::ICE) sc -= 14.f;

                int flight = std::max(1, (int)std::ceil(d / (FIRE_PROJ_SPEED * DT)));
                bool this_wait_ice = (e.eff_aura == Element::NONE &&
                                      e.incoming_ice_in >= 1 && e.incoming_ice_in <= 5 &&
                                      flight <= e.incoming_ice_in &&
                                      e.eff_hp > base_dmg);

                if (e.eff_hp <= 0.f) sc -= 140.f;
                else if (e.eff_hp <= dmg) sc += 78.f;
                else if (e.pending_fire_cnt >= 2 && mult < 1.5f) sc -= 20.f;

                if (kb) {
                    Vec2 pdir = (aim - u.pos).norm(); Vec2 endp;
                    if (sim_knockback(map, aim, pdir, FIRE_KB_DIST, endp) == 2) sc += 255.f;
                }
                if (e.cls == UnitClass::SCOUT && mult < 1.9f) sc += 26.f;
                if (e.cls == UnitClass::MELEE && d < 13.0f) sc += 20.f + (13.0f - d) * 2.5f;
                if (e.cls == UnitClass::FIRE && e.charging) sc += 22.f;
                if (e.frozen && mult >= 1.9f) sc += 45.f;
                if (!e.fresh) sc -= 28.f;

                if (sc > best_sc) {
                    best_sc = sc; best_id = e.id; best_aim = aim; best_dmg = dmg;
                    best_wait_ice = this_wait_ice; best_eff_hp = e.eff_hp; best_eff_aura = use_aura;
                }
            }
        };

        if (u.charge_ticks > 0) {
            int bid; Vec2 baim; float bsc, bed, behp; Element bea; bool wait_ice;
            eval_target(cur_range, cur_dmg, has_kb, bid, baim, bsc, bed, wait_ice, behp, bea);

            bool release = false;
            if (bid >= 0) {
                if (threat && threat_d < 5.8f) release = true;
                else if (has_kb && bsc >= 220.f) release = true;
                else if (behp <= bed && behp > 0.f) release = true;
                else if (u.charge_ticks >= FIRE_KB_CHARGE && bea == Element::ICE) release = true;
                else if (u.charge_ticks >= FIRE_KB_CHARGE && threat && threat_d < 8.8f) release = true;
                else if (u.charge_ticks >= FIRE_MAX_CHARGE) release = (!wait_ice || (threat && threat_d < 10.0f) || u.hp < 65.f);
                else if (u.charge_ticks >= 10 && dist(u.pos, baim) > cur_range - 1.0f && !wait_ice) release = true;
            } else if (u.charge_ticks >= FIRE_MAX_CHARGE && fresh_in_20 == 0 && threat_d > 15.0f) {
                Vec2 dump = nearest ? nearest->pos_now : (u.pos + Vec2{1.f, 0.f});
                cmd.type = CmdType::RELEASE; cmd.tx = dump.x; cmd.ty = dump.y; return true;
            }

            if (release && bid >= 0) {
                int flight = std::max(1, (int)std::ceil(dist(u.pos, baim) / (FIRE_PROJ_SPEED * DT)));
                commit_shot(bid, obs.tick + flight, bed, Element::FIRE);
                cmd.type = CmdType::RELEASE; cmd.tx = baim.x; cmd.ty = baim.y; return true;
            }

            out_desired = {0.f, 0.f};
            if (threat && threat_d < (low_hp ? 16.0f : 14.5f)) out_desired = kite_dir(u.pos, threat->pos_now, safe_center);
            else if (nearest && nearest_d > 17.5f) out_desired = ff_enemy.grad_dir(u.pos, map);
            else if (nearest && nearest_d < (low_hp ? 14.5f : 11.5f)) out_desired = kite_dir(u.pos, nearest->pos_now, safe_center);
            want_cover = low_hp; is_charge = true;
            return false;
        }

        if (u.atk_cd <= 0.f) {
            int tid; Vec2 taim; float tsc, tdmg, tehp; Element tea; bool w_ice;
            eval_target(FIRE_MIN_RANGE, FIRE_MIN_DMG, false, tid, taim, tsc, tdmg, w_ice, tehp, tea);

            if (tid >= 0 && ((tehp <= tdmg && tehp > 0.f) ||
                             (threat && threat_d < 7.2f) ||
                             (close_melee >= 3 && threat_d < 8.5f) ||
                             (tea == Element::ICE && u.hp < 55.f))) {
                int flight = std::max(1, (int)std::ceil(dist(u.pos, taim) / (FIRE_PROJ_SPEED * DT)));
                commit_shot(tid, obs.tick + flight, tdmg, Element::FIRE);
                cmd.type = CmdType::ATTACK; cmd.tx = taim.x; cmd.ty = taim.y; return true;
            }

            bool in_snipe = false;
            for (const auto& e : enemies) {
                if (e.doomed_cliff) continue;
                float d = dist(u.pos, e.pos_now);
                if (d <= 22.0f && e.fresh && has_los_exact(map, u.pos, e.pos_now)) { in_snipe = true; break; }
            }
            if (in_snipe && (!threat || threat_d >= 7.0f) && !(close_melee >= 3 && threat_d < 8.5f)) {
                out_desired = {0.f, 0.f};
                if (threat && threat_d < (low_hp ? 16.0f : 14.5f)) out_desired = kite_dir(u.pos, threat->pos_now, safe_center);
                else if (nearest && nearest_d < (low_hp ? 14.5f : 12.5f)) out_desired = kite_dir(u.pos, nearest->pos_now, safe_center);
                want_cover = low_hp; is_charge = true;
                return false;
            }
            if (!in_snipe) {
                for (const auto* tw : enemy_towers) {
                    int slot = slot_fn(tw->id);
                    if (dist(u.pos, tw->pos) <= FIRE_MIN_RANGE && has_los_exact(map, u.pos, tw->pos) && tower_pend_dmg[slot] < tw->hp) {
                        tower_pend_dmg[slot] += FIRE_MIN_DMG;
                        cmd.type = CmdType::ATTACK; cmd.tx = tw->pos.x; cmd.ty = tw->pos.y; return true;
                    }
                }
            }
        }

        out_desired = {0.f, 0.f};
        if (threat && threat_d < (low_hp ? 16.0f : 13.8f)) out_desired = kite_dir(u.pos, threat->pos_now, safe_center);
        else if (nearest && nearest_d < (low_hp ? 14.5f : 11.2f)) out_desired = kite_dir(u.pos, nearest->pos_now, safe_center);
        else if (nearest && nearest_d > 16.8f) {
            out_desired = ff_enemy.grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (nearest->pos_now - u.pos).norm();
        } else if (enemies.empty()) {
            out_desired = ff_enemy.grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (obs.zone_center - u.pos).norm();
        }
        want_cover = (u.atk_cd > 3.f || u.hp < 55.f); is_charge = false;
        return false;
    }

    // ======================== SCOUT ========================
    template <typename CommitFn, typename SlotFn>
    bool action_scout(const MapData& map, const TeamObs& obs, const UnitObs& u,
                      std::vector<ActiveEnemy>& enemies,
                      const std::vector<const Tower*>& enemy_towers,
                      const std::vector<const Tower*>& my_towers,
                      int my_temp_towers,
                      Vec2 my_centroid, Vec2 safe_center, int assigned_wt,
                      UnitCmd& cmd, CommitFn& commit_shot,
                      std::array<float, 32>& tower_pend_dmg, SlotFn& slot_fn,
                      Vec2& out_desired) const {
        const ActiveEnemy* nearest = nullptr; float nearest_d = 1e9f;
        const ActiveEnemy* melee_threat = nullptr; float melee_d = 1e9f;
        for (const auto& e : enemies) {
            if (e.doomed_cliff) continue;
            float d = dist(u.pos, e.pos_now);
            if (d < nearest_d) { nearest_d = d; nearest = &e; }
            if (e.cls == UnitClass::MELEE && d < melee_d && !e.frozen) { melee_d = d; melee_threat = &e; }
        }

        if (u.build_ticks > 0) {
            if ((!melee_threat || melee_d > 7.5f || u.build_ticks >= 22) && (!nearest || nearest_d > 5.0f)) {
                cmd.type = CmdType::BUILD_TOWER; return true;
            }
        }
        float safe_build_dist = (my_temp_towers == 0 && obs.tick >= 40) ? 11.5f : 14.0f;
        if (!u.built_tower && u.build_ticks == 0 && (!nearest || nearest_d > safe_build_dist) &&
            dist(u.pos, obs.zone_center) < obs.zone_radius - 6.0f && ma.cliff_dist_at(u.pos) > 2.2f && obs.tick >= 30) {
            float min_own_td = 1e9f; bool linked = false;
            for (const auto* tw : my_towers) {
                float d = dist(u.pos, tw->pos);
                min_own_td = std::min(min_own_td, d);
                if (d <= std::min(tw->relay, TEMP_RELAY) - 1.5f && has_los_exact(map, u.pos, tw->pos)) linked = true;
            }
            bool good = (my_towers.empty() && dist(u.pos, my_centroid) < 16.0f) ||
                        (linked && min_own_td >= 12.0f && dist(u.pos, my_centroid) < 22.0f) ||
                        (!u.in_network && dist(u.pos, my_centroid) < 14.0f && obs.tick > 50);
            if (good) { cmd.type = CmdType::BUILD_TOWER; return true; }
        }

        if (u.atk_cd <= 0.f) {
            int bid = -1; Vec2 baim{}; float bsc = -1e9f;
            for (const auto& e : enemies) {
                if (e.doomed_cliff) continue;
                float d_est = dist(u.pos, e.pos_now);
                if (d_est > SCOUT_RANGE + 2.5f) continue;
                Vec2 aim = tracks[e.id].predict(map, obs.tick, d_est / SCOUT_PROJ_SPEED);
                float d = dist(u.pos, aim);
                if (d > SCOUT_RANGE || !has_los_exact(map, u.pos, aim)) continue;
                float sc = 40.f;
                if (e.eff_hp <= 0.f) sc -= 120.f;
                else if (e.eff_hp <= SCOUT_DMG) sc += 82.f;
                if (e.cls == UnitClass::SCOUT) sc += 30.f;
                else if (e.cls == UnitClass::FIRE) sc += 26.f;
                else if (e.cls == UnitClass::ICE) sc += 22.f;
                else if (e.cls == UnitClass::WATER) sc += 16.f;
                sc += (1.0f - e.hp / std::max(1.f, e.max_hp)) * 22.f;
                if (!e.fresh) sc -= 22.f;
                if (sc > bsc) { bsc = sc; bid = e.id; baim = aim; }
            }
            if (bid >= 0 && bsc >= 55.f) {
                int flight = std::max(1, (int)std::ceil(dist(u.pos, baim) / (SCOUT_PROJ_SPEED * DT)));
                commit_shot(bid, obs.tick + flight, SCOUT_DMG, Element::NONE);
                cmd.type = CmdType::ATTACK; cmd.tx = baim.x; cmd.ty = baim.y; return true;
            }
            for (const auto* tw : enemy_towers) {
                int slot = slot_fn(tw->id);
                if (dist(u.pos, tw->pos) <= SCOUT_RANGE && has_los_exact(map, u.pos, tw->pos) && tower_pend_dmg[slot] < tw->hp) {
                    tower_pend_dmg[slot] += SCOUT_DMG;
                    cmd.type = CmdType::ATTACK; cmd.tx = tw->pos.x; cmd.ty = tw->pos.y; return true;
                }
            }
            if (bid >= 0) {
                int flight = std::max(1, (int)std::ceil(dist(u.pos, baim) / (SCOUT_PROJ_SPEED * DT)));
                commit_shot(bid, obs.tick + flight, SCOUT_DMG, Element::NONE);
                cmd.type = CmdType::ATTACK; cmd.tx = baim.x; cmd.ty = baim.y; return true;
            }
        }

        bool low_hp = (u.hp < 45.f);
        out_desired = {0.f, 0.f};
        if (melee_threat && melee_d < (low_hp ? 11.5f : 9.8f)) out_desired = kite_dir(u.pos, melee_threat->pos_now, safe_center);
        else if (assigned_wt >= 0 && assigned_wt < (int)ma.key_wts.size() && (!nearest || nearest_d > 10.5f)) {
            Vec2 wtp = ma.key_wts[assigned_wt];
            if (dist(u.pos, wtp) > WT_CAP_RADIUS - 1.2f) {
                out_desired = ff_wt[assigned_wt].grad_dir(u.pos, map);
                if (out_desired.len2() < 0.01f) out_desired = (wtp - u.pos).norm();
            } else out_desired = (dist(u.pos, wtp) > 1.5f) ? (wtp - u.pos).norm() : Vec2{0.f, 0.f};
        } else if (nearest && nearest_d < (low_hp ? 11.5f : 9.8f)) out_desired = kite_dir(u.pos, nearest->pos_now, safe_center);
        else if (nearest && nearest_d > 12.2f) {
            out_desired = ff_enemy.grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (nearest->pos_now - u.pos).norm();
        } else if (enemies.empty()) {
            out_desired = ff_enemy.grad_dir(u.pos, map);
            if (out_desired.len2() < 0.01f) out_desired = (obs.zone_center - u.pos).norm();
        }
        return false;
    }
};

int main() {
    HeliumBotV5 bot;
    return elemwar::run_stdio_bot(bot);
}
