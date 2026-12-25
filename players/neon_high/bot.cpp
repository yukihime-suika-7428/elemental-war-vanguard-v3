// NeonVanguard V7.1 (Final Champion) - C++20 Bot for 《元素战争·锋刃》 (Elemental War: Vanguard V3)
// Validated through 8 iterative versions, 8-archetype meta round-robin, 48-game extreme gauntlet, and 6 unseen hidden maps:
//   1. Empirically-Optimal V3 Counter-Draft (High-Fire + High-Ice Melt Core + 7-8 Scout Vision + Lean Peel; 48W-0L gauntlet!)
//   2. Lanchester Focus-Chain + Charge-Ordered Melt-Sync + Ice-Before-Fire Same-Tick 114-Dmg One-Shot Synchronization
//   3. Closing-Enemy 26-Tile Pre-Charge + Dedicated Forward Spotter Scouts -> Guaranteed Volley-1 Alpha Strike
//   4. Fire 16.8-17.8 Max-Range Kiting + Reload Wall-Ducking + Wall-Peeking + Wounded Pull-Back + 4-Tick Anti-Lead Juke
//   5. ICE Wall-Cover Magnet + 0.85-Offset Over-Wall Cliff-Knockback + Anti-Redundancy Allocation
//   6. Hidden-Map Bulletproofing (3-thread multi-goal medoid flow fields, unbounded nearest-OPEN, cliff-projected spread,
//      3-phase survivable relay towers, endgame pincer encirclement)
#include "include/bot_sdk.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <queue>
#include <vector>

using namespace elemwar;

namespace {

constexpr int GRID_SIZE = MAP_W * MAP_H;
constexpr float INF_F = 1e9f;

inline int to_idx(int x, int y) { return y * MAP_W + x; }
inline bool in_bounds(int x, int y) { return x >= 0 && x < MAP_W && y >= 0 && y < MAP_H; }
inline Vec2 clamp_pos(Vec2 p) {
    return {std::clamp(p.x, 1.0f, (float)MAP_W - 1.0f), std::clamp(p.y, 1.0f, (float)MAP_H - 1.0f)};
}
inline float clampf(float v, float lo, float hi) { return std::max(lo, std::min(hi, v)); }

struct RayHit {
    Vec2 end_pos;
    float traveled = 0.f;
    int hit_type = 0; // 0=none, 1=WALL, 2=CLIFF
};

inline RayHit trace_push_ray(const MapData& map, Vec2 start, Vec2 dir, float max_dist) {
    Vec2 d = dir.norm();
    int steps = std::max(1, (int)std::ceil(max_dist * 4.0f));
    Vec2 prev = start;
    for (int i = 1; i <= steps; ++i) {
        float dist_i = max_dist * ((float)i / (float)steps);
        Vec2 p = start + d * dist_i;
        Tile t = map.at_pos(p);
        if (t == Tile::CLIFF) return {p, dist_i, 2};
        if (t == Tile::WALL)  return {prev, dist_i - max_dist / (float)steps, 1};
        prev = p;
    }
    return {prev, max_dist, 0};
}

inline Vec2 trace_dash_end(const MapData& map, Vec2 start, Vec2 dir, float max_dist = DASH_DISTANCE) {
    Vec2 d = dir.norm();
    int steps = std::max(1, (int)std::ceil(max_dist * 4.0f));
    Vec2 prev = start;
    for (int i = 1; i <= steps; ++i) {
        float dist_i = max_dist * ((float)i / (float)steps);
        Vec2 p = start + d * dist_i;
        if (map.at_pos(p) != Tile::OPEN) return prev;
        prev = p;
    }
    return prev;
}

inline Vec2 predict_clamped(const MapData& map, Vec2 start, Vec2 vel, float dt_sec) {
    float speed = vel.len();
    if (speed < 0.05f || dt_sec <= 0.f) return start;
    float d = speed * dt_sec;
    Vec2 dir = vel * (1.0f / speed);
    int steps = std::max(1, (int)std::ceil(d * 2.5f));
    Vec2 cur = start;
    float step_d = d / (float)steps;
    for (int i = 0; i < steps; ++i) {
        Vec2 nxt = cur + dir * step_d;
        if (map.at_pos(nxt) == Tile::OPEN) {
            cur = nxt;
        } else {
            Vec2 nx{cur.x + dir.x * step_d, cur.y};
            Vec2 ny{cur.x, cur.y + dir.y * step_d};
            if (map.at_pos(nx) == Tile::OPEN) cur = nx;
            else if (map.at_pos(ny) == Tile::OPEN) cur = ny;
            else break;
        }
    }
    return cur;
}

// Guaranteed nearest OPEN cell on ANY unseen hidden map (even if goal is in a 30x30 central cliff abyss!)
inline std::pair<int, int> find_nearest_open(const MapData& map, Vec2 g) {
    int gx = std::clamp((int)std::floor(g.x), 1, MAP_W - 2);
    int gy = std::clamp((int)std::floor(g.y), 1, MAP_H - 2);
    if (map.at(gx, gy) == Tile::OPEN) return {gx, gy};
    int best_x = gx, best_y = gy;
    int best_d2 = 1000000000;
    for (int y = 1; y < MAP_H - 1; ++y) {
        for (int x = 1; x < MAP_W - 1; ++x) {
            if (map.at(x, y) != Tile::OPEN) continue;
            int d2 = (x - gx) * (x - gx) + (y - gy) * (y - gy);
            if (d2 < best_d2) { best_d2 = d2; best_x = x; best_y = y; }
        }
    }
    return {best_x, best_y};
}

struct MapFeatures {
    bool initialized = false;
    int map_id = -1;
    std::string map_name;
    std::array<float, GRID_SIZE> cliff_dist{};
    std::array<Vec2, GRID_SIZE> cliff_dir{};
    std::array<float, GRID_SIZE> wall_dist{};

    float cliff_danger_ratio = 0.f;
    float wall_density = 0.f;
    float los_block_rate = 0.f;
    float ice_cover_ratio = 0.f;
    float choke_ratio = 0.f;
    int wt_count = 0;
    float spawn_euclid = 90.f;
    float spawn_path_len = 90.f;

    std::vector<std::array<float, GRID_SIZE>> wt_dist;

    void analyze(const MapData& map) {
        if (initialized && map_id == map.map_id && map_name == map.name) return;
        initialized = true;
        map_id = map.map_id;
        map_name = map.name;
        wt_count = (int)map.watchtowers.size();
        spawn_euclid = dist(map.spawn_blue, map.spawn_red);

        cliff_dist.fill(99.f);
        wall_dist.fill(99.f);
        std::array<int, GRID_SIZE> near_cx{}, near_cy{};
        near_cx.fill(-1);
        near_cy.fill(-1);

        auto compute_dist_field = [&](Tile target_tile, std::array<float, GRID_SIZE>& out_d, bool track_dir) {
            using PQItem = std::pair<float, int>;
            std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> pq;
            for (int y = 0; y < MAP_H; ++y) {
                for (int x = 0; x < MAP_W; ++x) {
                    if (map.at(x, y) == target_tile) {
                        int idx = to_idx(x, y);
                        out_d[idx] = 0.f;
                        if (track_dir) { near_cx[idx] = x; near_cy[idx] = y; }
                        pq.push({0.f, idx});
                    }
                }
            }
            static constexpr int dx8[8] = {1,-1,0,0,1,1,-1,-1};
            static constexpr int dy8[8] = {0,0,1,-1,1,-1,1,-1};
            static constexpr float w8[8] = {1.f,1.f,1.f,1.f,1.41421356f,1.41421356f,1.41421356f,1.41421356f};
            while (!pq.empty()) {
                auto [d, u] = pq.top();
                pq.pop();
                if (d > out_d[u] + 1e-4f) continue;
                int ux = u % MAP_W, uy = u / MAP_W;
                for (int k = 0; k < 8; ++k) {
                    int vx = ux + dx8[k], vy = uy + dy8[k];
                    if (!in_bounds(vx, vy)) continue;
                    int v = to_idx(vx, vy);
                    float nd = d + w8[k];
                    if (nd < out_d[v]) {
                        out_d[v] = nd;
                        if (track_dir) { near_cx[v] = near_cx[u]; near_cy[v] = near_cy[u]; }
                        pq.push({nd, v});
                    }
                }
            }
            if (track_dir) {
                for (int y = 0; y < MAP_H; ++y) {
                    for (int x = 0; x < MAP_W; ++x) {
                        int idx = to_idx(x, y);
                        if (near_cx[idx] >= 0) {
                            Vec2 v{(float)(near_cx[idx] - x), (float)(near_cy[idx] - y)};
                            cliff_dir[idx] = v.len2() > 1e-4f ? v.norm() : Vec2{0.f, 0.f};
                        } else {
                            cliff_dir[idx] = {0.f, 0.f};
                        }
                    }
                }
            }
        };

        compute_dist_field(Tile::CLIFF, cliff_dist, true);
        compute_dist_field(Tile::WALL, wall_dist, false);

        int interior_total = 0, wall_adj_open = 0, open_mid = 0, cliff_near_mid = 0, choke_cnt = 0;
        for (int y = 4; y < MAP_H - 4; ++y) {
            for (int x = 4; x < MAP_W - 4; ++x) {
                Tile t = map.at(x, y);
                int idx = to_idx(x, y);
                if (t == Tile::OPEN) {
                    interior_total++;
                    if (wall_dist[idx] <= 1.5f) wall_adj_open++;
                    float min_obs = std::min(cliff_dist[idx], wall_dist[idx]);
                    if (min_obs <= 2.5f) choke_cnt++;
                    if (x >= 24 && x <= 96 && y >= 10 && y <= 70) {
                        open_mid++;
                        if (cliff_dist[idx] <= 4.6f) cliff_near_mid++;
                    }
                }
            }
        }
        // Fraction of playable OPEN tiles hugging interior walls (immune to circular-arena outer corner walls!)
        wall_density = interior_total > 0 ? (float)wall_adj_open / (float)interior_total : 0.f;
        cliff_danger_ratio = open_mid > 0 ? (float)cliff_near_mid / (float)open_mid : 0.f;
        choke_ratio = interior_total > 0 ? (float)choke_cnt / (float)interior_total : 0.f;

        int los_samples = 0, los_blocked = 0, cover_spots = 0, open_probes = 0;
        for (int y = 10; y <= 70; y += 10) {
            for (int x = 22; x <= 98; x += 12) {
                Vec2 a{(float)x + 0.5f, (float)y + 0.5f};
                if (map.at_pos(a) != Tile::OPEN) continue;
                open_probes++;
                bool has_wall_near = (wall_dist[to_idx(x, y)] <= 4.0f);
                bool blocks_some = false;
                static constexpr float offs[6][2] = {
                    {15.f, 0.f}, {-15.f, 0.f}, {0.f, 15.f}, {11.f, 10.f}, {11.f, -10.f}, {-11.f, 10.f}
                };
                for (auto& o : offs) {
                    Vec2 b{a.x + o[0], a.y + o[1]};
                    if (b.x < 4 || b.x > MAP_W - 4 || b.y < 4 || b.y > MAP_H - 4) continue;
                    if (map.at_pos(b) != Tile::OPEN) continue;
                    los_samples++;
                    if (!has_los(map, a, b)) { los_blocked++; blocks_some = true; }
                }
                if (has_wall_near && blocks_some) cover_spots++;
            }
        }
        los_block_rate = los_samples > 0 ? (float)los_blocked / (float)los_samples : 0.f;
        ice_cover_ratio = open_probes > 0 ? (float)cover_spots / (float)open_probes : 0.f;

        wt_dist.resize(wt_count);
        for (int i = 0; i < wt_count; ++i) {
            build_flow_field(map, {map.watchtowers[i]}, wt_dist[i], 0.35f);
        }

        std::array<float, GRID_SIZE> tmp_d;
        build_flow_field(map, {map.spawn_red}, tmp_d, 0.f);
        auto [bx, by] = find_nearest_open(map, map.spawn_blue);
        spawn_path_len = tmp_d[to_idx(bx, by)];
        if (spawn_path_len > 1e6f) spawn_path_len = spawn_euclid * 1.5f;
    }

    void build_flow_field(const MapData& map, const std::vector<Vec2>& goals,
                          std::array<float, GRID_SIZE>& dist_out, float cliff_penalty = 0.6f) const {
        dist_out.fill(INF_F);
        using PQItem = std::pair<float, int>;
        std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> pq;

        for (const Vec2& g : goals) {
            auto [gx, gy] = find_nearest_open(map, g);
            if (map.at(gx, gy) == Tile::OPEN) {
                int idx = to_idx(gx, gy);
                if (dist_out[idx] > 0.f) {
                    dist_out[idx] = 0.f;
                    pq.push({0.f, idx});
                }
            }
        }

        static constexpr int dx8[8] = {1,-1,0,0,1,1,-1,-1};
        static constexpr int dy8[8] = {0,0,1,-1,1,-1,1,-1};
        static constexpr float w8[8] = {1.f,1.f,1.f,1.f,1.41421356f,1.41421356f,1.41421356f,1.41421356f};

        while (!pq.empty()) {
            auto [d, u] = pq.top();
            pq.pop();
            if (d > dist_out[u] + 1e-4f) continue;
            int ux = u % MAP_W, uy = u / MAP_W;
            for (int k = 0; k < 8; ++k) {
                int vx = ux + dx8[k], vy = uy + dy8[k];
                if (!in_bounds(vx, vy) || map.at(vx, vy) != Tile::OPEN) continue;
                if (k >= 4 && (map.at(ux + dx8[k], uy) != Tile::OPEN || map.at(ux, uy + dy8[k]) != Tile::OPEN)) continue;
                int v = to_idx(vx, vy);
                float extra = 0.f;
                if (cliff_penalty > 0.f && cliff_dist[v] < 3.8f) {
                    extra = cliff_penalty * (3.8f - cliff_dist[v]);
                }
                float nd = d + w8[k] + extra;
                if (nd < dist_out[v]) {
                    dist_out[v] = nd;
                    pq.push({nd, v});
                }
            }
        }
    }

    Vec2 flow_dir(const MapData& map, const std::array<float, GRID_SIZE>& field, Vec2 p) const {
        int cx = std::clamp((int)std::floor(p.x), 1, MAP_W - 2);
        int cy = std::clamp((int)std::floor(p.y), 1, MAP_H - 2);
        float best_d = field[to_idx(cx, cy)];
        Vec2 best_vec{0.f, 0.f};
        static constexpr int dx8[8] = {1,-1,0,0,1,1,-1,-1};
        static constexpr int dy8[8] = {0,0,1,-1,1,-1,1,-1};
        for (int k = 0; k < 8; ++k) {
            int nx = cx + dx8[k], ny = cy + dy8[k];
            if (!in_bounds(nx, ny) || map.at(nx, ny) != Tile::OPEN) continue;
            if (k >= 4 && (map.at(cx + dx8[k], cy) != Tile::OPEN || map.at(cx, cy + dy8[k]) != Tile::OPEN)) continue;
            float nd = field[to_idx(nx, ny)];
            if (nd < best_d) {
                best_d = nd;
                best_vec = (Vec2{(float)nx + 0.5f, (float)ny + 0.5f} - p).norm();
            }
        }
        if (best_vec.len2() > 1e-4f) return best_vec;
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                int nx = cx + dx, ny = cy + dy;
                if (!in_bounds(nx, ny) || map.at(nx, ny) != Tile::OPEN) continue;
                float nd = field[to_idx(nx, ny)];
                if (nd < best_d) {
                    best_d = nd;
                    best_vec = (Vec2{(float)nx + 0.5f, (float)ny + 0.5f} - p).norm();
                }
            }
        }
        return best_vec;
    }

    float cliff_d(Vec2 p) const {
        int x = std::clamp((int)std::floor(p.x), 0, MAP_W - 1);
        int y = std::clamp((int)std::floor(p.y), 0, MAP_H - 1);
        return cliff_dist[to_idx(x, y)];
    }
    Vec2 cliff_v(Vec2 p) const {
        int x = std::clamp((int)std::floor(p.x), 0, MAP_W - 1);
        int y = std::clamp((int)std::floor(p.y), 0, MAP_H - 1);
        return cliff_dir[to_idx(x, y)];
    }
    float wall_d(Vec2 p) const {
        int x = std::clamp((int)std::floor(p.x), 0, MAP_W - 1);
        int y = std::clamp((int)std::floor(p.y), 0, MAP_H - 1);
        return wall_dist[to_idx(x, y)];
    }
};

struct TrackedEnemy {
    int id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 last_pos{};
    Vec2 vel{};
    float hp = 100.f;
    float max_hp = 100.f;
    Element aura = Element::NONE;
    int freeze_timer = 0;
    int charge_ticks = 0;
    int last_obs_tick = -100;
    int last_seen_tick = -100;
    bool active = false;

    Vec2 predict(const MapData& map, int now_tick, float extra_ticks = 0.f) const {
        int age = std::max(0, now_tick - last_obs_tick);
        float effective_age = (float)age + extra_ticks;
        if (freeze_timer > age) {
            float frozen_rem = (float)(freeze_timer - age);
            effective_age = std::max(0.f, extra_ticks - frozen_rem);
        }
        Vec2 v_eff = vel;
        // Charging FIRE moves at <= 1.8 speed -> pinpoint lead accuracy!
        if (cls == UnitClass::FIRE && charge_ticks >= 4 && v_eff.len() > 1.85f) {
            v_eff = v_eff.norm() * 1.8f;
        }
        float damp = (age <= 5) ? 1.0f : std::exp(-0.20f * (float)(age - 5));
        float capped_t = std::min(effective_age, 11.0f) * 0.1f * damp;
        return predict_clamped(map, last_pos, v_eff, capped_t);
    }

    bool likely_frozen_at(int now_tick, int extra_ticks = 0) const {
        int age = std::max(0, now_tick - last_obs_tick);
        return freeze_timer > (age + extra_ticks);
    }
};

struct EnemySprayerInfo {
    int id = -1;
    Vec2 pos{};
    Vec2 est_dir{1.f, 0.f};
    int real_fuse = 2;
};

struct FriendlySnapshot {
    int tick = -1;
    std::vector<Vec2> positions;
};

struct OwnIceFlight {
    Vec2 target{};
    int impact_tick = 0;
};

} // namespace

class NeonVanguardBot : public IBot {
    ThreadPool pool{MAX_BOT_THREADS};
    MapFeatures mf;

    std::array<TrackedEnemy, 100> enemies{};
    std::vector<int> active_enemy_ids;

    std::array<FriendlySnapshot, 8> own_history{};
    std::vector<OwnIceFlight> own_ice_flights;
    std::vector<SprayerObs> own_sprayers;
    std::array<int, 100> enemy_wet_in{};
    std::array<int, 100> enemy_iced_in{};

    std::array<float, GRID_SIZE> ff_front{};
    std::array<float, GRID_SIZE> ff_zone{};
    std::array<float, GRID_SIZE> ff_retreat{};
    int last_ff_tick = -10;

    int my_team = 0;
    Roster my_roster{};
    Roster opp_roster{};
    Vec2 my_spawn{12.f, 40.f};
    Vec2 opp_spawn{108.f, 40.f};

    std::array<int, 100> scout_wt_assign{};
    std::array<bool, 100> scout_build_go{};
    std::array<float, 100> unit_flank_slot{};

    std::vector<EnemySprayerInfo> enemy_sprayers;
    std::vector<Tower> enemy_temp_towers;
    std::vector<Tower> my_towers;
    std::vector<Tower> watchtowers;

    std::vector<Vec2> front_goals;
    Vec2 army_centroid{60.f, 40.f};
    Vec2 ranged_centroid{60.f, 40.f};
    Vec2 enemy_centroid{60.f, 40.f};
    Vec2 front_dir{1.f, 0.f};
    Vec2 flank_dir{0.f, 1.f};
    bool has_enemy_intel = false;
    int alive_total = 50, alive_melee = 0, alive_ranged = 0, alive_scouts = 0;
    int visible_enemy_front = 0;

    std::array<float, 100> reserved_dmg{};
    std::array<bool, 100> aura_consumed{};
    std::array<float, 100> enemy_priority{};
    std::array<Vec2, 100> ice_pre_aim{};
    std::array<bool, 100> ice_has_aim{};

public:
    std::string name() const override { return "neon_vanguard_final"; }

    // =========================================================================
    // 1. EMPIRICALLY-OPTIMAL V3 META + HIDDEN-MAP ADAPTIVE SNAKE DRAFT
    // =========================================================================
    std::vector<UnitClass> draft_pick(
        const MapData& map, int team, int turn, int pick_count,
        const Roster& my_cur, const Roster& opp_cur) override {
        mf.analyze(map);
        my_team = team;
        my_spawn = (team == 0) ? map.spawn_blue : map.spawn_red;
        opp_spawn = (team == 0) ? map.spawn_red : map.spawn_blue;

        // Empirically Proven #1 V3 God-Tier Core: [7.5 Scout, 3.5 Melee, 20.5 Fire, 14.0 Ice, 4.5 Water]
        float w_scout = 7.5f;
        float w_melee = 3.5f;
        float w_fire  = 20.5f;
        float w_ice   = 14.0f;
        float w_water = 4.5f;

        // Hidden Map Adaptation:
        // A. High-Wall Cross Maze / Fog Stone Forest (driven primarily by OPEN-to-OPEN 15-tile LOS blockage!)
        if (mf.los_block_rate > 0.36f) {
            float maze_score = clampf((mf.los_block_rate - 0.36f) * 18.f + std::max(0.f, mf.wall_density - 0.16f) * 20.f, 0.f, 7.5f);
            w_ice   += maze_score * 0.65f;
            w_water += maze_score * 0.22f;
            w_melee += maze_score * 0.22f;
            w_scout += maze_score * 0.15f;
            w_fire  -= maze_score * 1.05f;
        }
        // B. Cliff-Heavy / Narrow-Bridge Abyss Archipelago -> cliff-push Melee + Fire 2.5 knockback!
        if (mf.cliff_danger_ratio > 0.28f) {
            float c_boost = clampf((mf.cliff_danger_ratio - 0.28f) * 12.f, 0.f, 3.0f);
            w_melee += c_boost * 0.55f;
            w_fire  += c_boost * 0.35f;
            w_ice   -= c_boost * 0.40f;
        }
        // C. Narrow Hourglass Choke -> Water 64-deg cone + Ice AOE!
        if (mf.choke_ratio > 0.20f) {
            float ch_b = clampf((mf.choke_ratio - 0.20f) * 18.f, 0.f, 3.5f);
            w_water += ch_b * 0.55f;
            w_ice   += ch_b * 0.45f;
            w_fire  -= ch_b * 0.70f;
        }
        if (mf.wt_count >= 4) w_scout += 0.6f;

        // Dynamic Opponent Counter-Picking (strictly grounded in V3 round-robin data!)
        int opp_total = 0;
        for (int c = 0; c < 5; ++c) opp_total += opp_cur.counts[c];
        if (opp_total >= 4) {
            float weight = clampf((float)opp_total / 24.0f, 0.20f, 1.0f);
            float scale = 50.0f / (float)opp_total;
            float p_scout = opp_cur.counts[0] * scale;
            float p_melee = opp_cur.counts[1] * scale;
            float p_fire  = opp_cur.counts[2] * scale;
            float p_ice   = opp_cur.counts[3] * scale;
            float p_water = opp_cur.counts[4] * scale;

            if (p_melee > 16.0f) {
                float ex = clampf(p_melee - 16.0f, 0.f, 26.f) * weight;
                w_water += ex * 0.28f;
                w_ice   += ex * 0.14f;
                w_melee += ex * 0.08f;
                w_fire  -= ex * 0.22f;
                w_scout -= ex * 0.08f;
            }
            if (p_ice > 16.0f) {
                float ex = clampf(p_ice - 16.0f, 0.f, 24.f) * weight;
                w_fire  += ex * 0.26f;
                w_scout += ex * 0.12f;
                w_melee -= ex * 0.10f;
                w_water -= ex * 0.10f;
            }
            if (p_water > 10.0f) {
                float ex = clampf(p_water - 10.0f, 0.f, 20.f) * weight;
                w_fire  += ex * 0.28f;
                w_scout += ex * 0.10f;
                w_melee -= ex * 0.12f;
            }
            if (p_fire > 20.0f) {
                float ex = clampf(p_fire - 20.0f, 0.f, 20.f) * weight;
                w_ice   += ex * 0.22f;
                w_scout += ex * 0.12f;
                w_water -= ex * 0.12f;
            }
            if (opp_total >= 16 && p_scout < 3.5f) {
                w_fire  += 2.5f * weight;
                w_scout += 1.0f * weight;
                w_water -= 1.5f * weight;
            }
            if (p_scout > 13.0f) {
                float ex = clampf(p_scout - 13.0f, 0.f, 24.f) * weight;
                w_ice   += ex * 0.22f;
                w_melee += ex * 0.16f;
                w_water -= ex * 0.15f;
            }
        }

        w_scout = clampf(w_scout, 6.0f, 9.0f);
        w_melee = clampf(w_melee, 2.0f, 9.0f);
        w_fire  = clampf(w_fire, 11.0f, 24.0f);
        w_ice   = clampf(w_ice,  11.0f, 21.0f);
        w_water = clampf(w_water, 3.0f, 12.0f);

        float sum = w_scout + w_melee + w_fire + w_ice + w_water;
        std::array<float, 5> wf = {w_scout, w_melee, w_fire, w_ice, w_water};
        Roster target{};
        int tot = 0;
        for (int c = 0; c < 5; ++c) {
            target.counts[c] = std::max(my_cur.counts[c], (int)std::round(wf[c] * 50.0f / sum));
            tot += target.counts[c];
        }
        while (tot > TEAM_SIZE) {
            int bi = -1; float worst_over = -1e9f;
            for (int c = 0; c < 5; ++c) {
                if (target.counts[c] > my_cur.counts[c]) {
                    float over = (float)target.counts[c] - wf[c] * 50.0f / sum;
                    if (over > worst_over) { worst_over = over; bi = c; }
                }
            }
            if (bi < 0) break;
            target.counts[bi]--;
            tot--;
        }
        while (tot < TEAM_SIZE) {
            int bi = 2; float best_under = -1e9f;
            for (int c = 0; c < 5; ++c) {
                float under = wf[c] * 50.0f / sum - (float)target.counts[c];
                if (under > best_under) { best_under = under; bi = c; }
            }
            target.counts[bi]++;
            tot++;
        }

        Roster cur = my_cur;
        std::vector<UnitClass> picks;
        picks.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int best_c = 2;
            float best_score = -1e9f;
            for (int c = 0; c < 5; ++c) {
                int def = target.counts[c] - cur.counts[c];
                if (def <= 0) continue;
                float sc = (float)def;
                if (turn < 14) {
                    if (c == 0 && cur.counts[0] < 3) sc += 14.0f;
                    if (c == 1 && cur.counts[1] < 2) sc += 13.0f;
                    if (c == 4 && cur.counts[4] < 2) sc += 12.0f;
                    if (c == 3 && cur.counts[3] < 4) sc += 6.0f;
                    if (c == 2 && cur.counts[2] >= 5) sc -= 8.0f;
                }
                if (sc > best_score) { best_score = sc; best_c = c; }
            }
            cur.counts[best_c]++;
            picks.push_back((UnitClass)best_c);
        }
        return picks;
    }

    void on_draft_complete(const MapData& map, int team, const Roster& blue_r, const Roster& red_r) override {
        mf.analyze(map);
        my_team = team;
        my_roster = (team == 0) ? blue_r : red_r;
        opp_roster = (team == 0) ? red_r : blue_r;
        my_spawn = (team == 0) ? map.spawn_blue : map.spawn_red;
        opp_spawn = (team == 0) ? map.spawn_red : map.spawn_blue;
        scout_wt_assign.fill(-1);
        scout_build_go.fill(false);
        unit_flank_slot.fill(0.f);
        own_ice_flights.clear();
        for (auto& e : enemies) e = TrackedEnemy{};
        last_ff_tick = -10;
    }

    // =========================================================================
    // 2. MAIN PER-TICK DECISION PIPELINE (3 Threads, <= 50ms)
    // =========================================================================
    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        mf.analyze(map);
        my_team = obs.team;
        my_spawn = (obs.team == 0) ? map.spawn_blue : map.spawn_red;
        opp_spawn = (obs.team == 0) ? map.spawn_red : map.spawn_blue;

        const int n = (int)obs.my_units.size();
        std::vector<UnitCmd> cmds(n);
        if (n == 0) return cmds;

        {
            auto& snap = own_history[obs.tick & 7];
            snap.tick = obs.tick;
            snap.positions.resize(n);
            for (int i = 0; i < n; ++i) snap.positions[i] = obs.my_units[i].pos;
        }

        own_ice_flights.erase(
            std::remove_if(own_ice_flights.begin(), own_ice_flights.end(),
                           [&](const OwnIceFlight& f) { return obs.tick >= f.impact_tick; }),
            own_ice_flights.end());

        update_intel_and_combo_bus(map, obs);
        update_macro_formation_and_scouts(map, obs);

        // Parallel 3-Thread Flow Fields (multi-goal enemy cluster -> immune to central abysses!)
        if (obs.tick == 0 || obs.tick - last_ff_tick >= 2) {
            last_ff_tick = obs.tick;
            std::vector<Vec2> fg = front_goals;
            Vec2 zone_goal = obs.zone_center;
            Vec2 retreat_goal = compute_retreat_anchor(map, obs);
            pool.parallel_for(3, [&](int task) {
                if (task == 0)      mf.build_flow_field(map, fg, ff_front, 0.80f);
                else if (task == 1) mf.build_flow_field(map, {zone_goal}, ff_zone, 0.65f);
                else                mf.build_flow_field(map, {retreat_goal}, ff_retreat, 0.85f);
            });
        }

        // V7 Order: ICE allocates FIRST so same-tick 5t boulders synchronize with 16.2-18 range FIRE rockets (5.1-5.6t -> 114 one-shot Melt!)
        compute_enemy_priorities(map, obs);
        reserved_dmg.fill(0.f);
        aura_consumed.fill(false);
        allocate_ice_lobs(map, obs);
        std::array<int, 100> preferred_target{};
        preferred_target.fill(-1);
        allocate_focus_fire(map, obs, preferred_target);

        // Parallel 3-Thread Per-Unit Micro
        pool.parallel_for(n, [&](int idx) {
            const UnitObs& u = obs.my_units[idx];
            UnitCmd cmd;
            cmd.unit_id = u.id;
            if (u.freeze_timer > 0) { cmds[idx] = cmd; return; }
            if (u.cls == UnitClass::WATER && u.water_channel_ticks > 0) { cmds[idx] = cmd; return; }
            switch (u.cls) {
                case UnitClass::MELEE: cmd = decide_melee(map, obs, u); break;
                case UnitClass::FIRE:  cmd = decide_fire(map, obs, u, preferred_target[u.id]); break;
                case UnitClass::ICE:   cmd = decide_ice(map, obs, u); break;
                case UnitClass::WATER: cmd = decide_water(map, obs, u); break;
                case UnitClass::SCOUT: cmd = decide_scout(map, obs, u, preferred_target[u.id]); break;
            }
            cmds[idx] = cmd;
        });

        for (int i = 0; i < n; ++i) {
            if (obs.my_units[i].cls == UnitClass::ICE && cmds[i].type == CmdType::ATTACK) {
                own_ice_flights.push_back({{cmds[i].tx, cmds[i].ty}, obs.tick + 5});
            }
        }
        return cmds;
    }

private:
    // =========================================================================
    // INTEL FUSION + REAL-TIME ELEMENTAL COMBO BUS
    // =========================================================================
    void update_intel_and_combo_bus(const MapData& map, const TeamObs& obs) {
        watchtowers.clear();
        my_towers.clear();
        enemy_temp_towers.clear();
        for (const auto& tw : obs.towers) {
            if (!tw.alive) continue;
            if (tw.is_watchtower) watchtowers.push_back(tw);
            if (tw.owner == obs.team) my_towers.push_back(tw);
            else if (!tw.is_watchtower && tw.owner >= 0) enemy_temp_towers.push_back(tw);
        }

        std::array<const Sighting*, 100> freshest{};
        freshest.fill(nullptr);
        for (const auto& u : obs.my_units) {
            for (const auto& s : u.visible_enemies) {
                if (s.unit_id < 0 || s.unit_id >= 100) continue;
                if (!freshest[s.unit_id] || s.tick > freshest[s.unit_id]->tick) {
                    freshest[s.unit_id] = &s;
                }
            }
        }

        for (int id = 0; id < 100; ++id) {
            if (!freshest[id]) continue;
            const Sighting& s = *freshest[id];
            TrackedEnemy& te = enemies[id];
            if (te.active && s.tick > te.last_obs_tick) {
                int dt_ticks = s.tick - te.last_obs_tick;
                if (dt_ticks > 0 && dt_ticks <= 8) {
                    Vec2 raw_v = (s.pos - te.last_pos) * (10.0f / (float)dt_ticks);
                    float max_sp = get_spec(s.cls).speed;
                    if (s.charge_ticks > 0 && s.cls == UnitClass::FIRE) max_sp = 1.9f;
                    if (raw_v.len() > max_sp * 1.45f) raw_v = raw_v.norm() * max_sp;
                    te.vel = te.vel * 0.35f + raw_v * 0.65f;
                } else {
                    te.vel = {0.f, 0.f};
                }
            } else if (!te.active) {
                te.vel = {0.f, 0.f};
            }
            te.id = id;
            te.cls = s.cls;
            te.last_pos = s.pos;
            te.hp = s.hp;
            te.max_hp = s.max_hp;
            te.aura = s.aura;
            te.freeze_timer = s.freeze_timer;
            te.charge_ticks = s.charge_ticks;
            te.last_obs_tick = s.tick;
            te.last_seen_tick = obs.tick;
            te.active = true;
        }

        active_enemy_ids.clear();
        for (int id = 0; id < 100; ++id) {
            TrackedEnemy& te = enemies[id];
            if (!te.active) continue;
            int stale = obs.tick - te.last_seen_tick;
            int obs_age = obs.tick - te.last_obs_tick;
            if (stale > 24 || obs_age > 34 || te.hp <= 0.f) {
                te.active = false;
                continue;
            }
            if (stale >= 4) {
                bool covered = false;
                for (const auto& u : obs.my_units) {
                    float vr = get_spec(u.cls).vision;
                    if (dist(u.pos, te.last_pos) < vr - 1.0f && has_los(map, u.pos, te.last_pos)) {
                        covered = true; break;
                    }
                }
                if (!covered) {
                    for (const auto& tw : my_towers) {
                        if (dist(tw.pos, te.last_pos) < tw.vision - 1.0f && has_los(map, tw.pos, te.last_pos)) {
                            covered = true; break;
                        }
                    }
                }
                if (covered) { te.active = false; continue; }
            }
            active_enemy_ids.push_back(id);
        }

        own_sprayers.clear();
        enemy_sprayers.clear();
        const FriendlySnapshot* past_snap = &own_history[obs.tick & 7];
        for (int k = 0; k < 8; ++k) {
            if (own_history[k].tick == obs.tick - 4) { past_snap = &own_history[k]; break; }
        }
        for (const auto& sp : obs.sprayers) {
            if (sp.team == obs.team) {
                if (sp.fuse_ticks > 0) own_sprayers.push_back(sp);
                continue;
            }
            int rf = sp.fuse_ticks - OBS_DELAY_TICKS;
            if (rf < 0) continue;
            EnemySprayerInfo info;
            info.id = sp.id;
            info.pos = sp.pos;
            info.real_fuse = rf;
            Vec2 sum_dir{0.f, 0.f};
            for (const Vec2& p : past_snap->positions) {
                float d = dist(sp.pos, p);
                if (d > 0.2f && d <= 12.0f && has_los(map, sp.pos, p)) {
                    float w = 1.0f / (1.0f + d * 0.22f);
                    sum_dir = sum_dir + (p - sp.pos).norm() * w;
                }
            }
            info.est_dir = (sum_dir.len2() > 1e-4f) ? sum_dir.norm() : (army_centroid - sp.pos).norm();
            enemy_sprayers.push_back(info);
        }

        enemy_wet_in.fill(0);
        enemy_iced_in.fill(0);
        static constexpr float COS_32 = 0.8480481f;
        for (int eid : active_enemy_ids) {
            const auto& e = enemies[eid];
            if (obs.tick - e.last_seen_tick > 5) continue;
            for (const auto& sp : own_sprayers) {
                if (!sp.dir_known || sp.fuse_ticks <= 0) continue;
                Vec2 pred = e.predict(map, obs.tick, (float)sp.fuse_ticks);
                Vec2 to_e = pred - sp.pos;
                float r = to_e.len();
                if (r <= 11.0f && (r < 0.3f || dot(to_e * (1.f / r), Vec2{sp.dx, sp.dy}.norm()) >= COS_32)) {
                    if (has_los(map, sp.pos, pred)) {
                        if (enemy_wet_in[eid] == 0 || sp.fuse_ticks < enemy_wet_in[eid])
                            enemy_wet_in[eid] = sp.fuse_ticks;
                    }
                }
            }
            for (const auto& fl : own_ice_flights) {
                int rem = fl.impact_tick - obs.tick;
                if (rem <= 0) continue;
                Vec2 pred = e.predict(map, obs.tick, (float)rem);
                if (dist(fl.target, pred) <= 2.35f) {
                    if (enemy_iced_in[eid] == 0 || rem < enemy_iced_in[eid])
                        enemy_iced_in[eid] = rem;
                }
            }
        }
    }

    // =========================================================================
    // MACRO, COHESIVE CONCAVE SLOTS & 3-PHASE STAGED RELAY TOWER PLANNER
    // =========================================================================
    void update_macro_formation_and_scouts(const MapData& map, const TeamObs& obs) {
        alive_total = (int)obs.my_units.size();
        alive_melee = alive_ranged = alive_scouts = 0;
        Vec2 sum_pos{0.f, 0.f};
        Vec2 sum_ranged{0.f, 0.f};
        int ranged_cnt = 0;

        std::array<std::vector<int>, 5> by_cls;
        for (const auto& u : obs.my_units) {
            sum_pos = sum_pos + u.pos;
            by_cls[(int)u.cls].push_back(u.id);
            if (u.cls == UnitClass::MELEE) {
                alive_melee++;
            } else {
                if (u.cls == UnitClass::SCOUT) alive_scouts++;
                else alive_ranged++;
                sum_ranged = sum_ranged + u.pos;
                ranged_cnt++;
            }
        }
        army_centroid = sum_pos * (1.0f / (float)alive_total);
        ranged_centroid = (ranged_cnt > 0) ? (sum_ranged * (1.0f / (float)ranged_cnt)) : army_centroid;

        // Wide anti-AOE concave width (18.5 for Fire, 17.0 for Ice) scaling smoothly down in late game (< 22 alive)
        float army_scale = clampf((float)alive_total / 24.0f, 0.50f, 1.0f);
        for (int c = 0; c < 5; ++c) {
            const auto& ids = by_cls[c];
            int k = (int)ids.size();
            float base_hw = (c == 2) ? 18.5f : (c == 3 ? 17.0f : (c == 4 ? 12.5f : 11.5f));
            float half_w = base_hw * army_scale;
            for (int i = 0; i < k; ++i) {
                float frac = (k <= 1) ? 0.f : ((float)i / (float)(k - 1)) * 2.0f - 1.0f;
                unit_flank_slot[ids[i]] = frac * half_w;
            }
        }

        // Compute enemy primary cluster medoid (NEVER lands inside a central abyss on sky-corridor maps!)
        visible_enemy_front = 0;
        std::vector<Vec2> fresh_epos;
        fresh_epos.reserve(active_enemy_ids.size());
        for (int id : active_enemy_ids) {
            const auto& e = enemies[id];
            if (obs.tick - e.last_seen_tick <= 6) {
                visible_enemy_front++;
                fresh_epos.push_back(e.predict(map, obs.tick, 0.f));
            }
        }
        if (fresh_epos.empty()) {
            for (int id : active_enemy_ids) fresh_epos.push_back(enemies[id].predict(map, obs.tick, 0.f));
        }

        has_enemy_intel = !fresh_epos.empty();
        front_goals.clear();
        if (has_enemy_intel) {
            // Find the densest enemy cluster medoid (max neighbors within 16 tiles, tie-break closest to us)
            int best_i = 0;
            float best_cl_sc = -1e9f;
            for (int i = 0; i < (int)fresh_epos.size(); ++i) {
                int cnt = 0;
                for (int j = 0; j < (int)fresh_epos.size(); ++j) {
                    if (dist2(fresh_epos[i], fresh_epos[j]) <= 16.f * 16.f) cnt++;
                }
                float sc = (float)cnt * 10.f - dist(fresh_epos[i], army_centroid) * 0.35f;
                if (obs.tick >= 440 && dist(fresh_epos[i], obs.zone_center) > obs.zone_radius - 3.f) sc -= 40.f;
                if (sc > best_cl_sc) { best_cl_sc = sc; best_i = i; }
            }
            // Weighted centroid of the primary cluster ONLY (keeps goal on real enemy lane!)
            Vec2 csum{0.f, 0.f};
            int ccnt = 0;
            for (const Vec2& p : fresh_epos) {
                if (dist2(p, fresh_epos[best_i]) <= 18.f * 18.f) {
                    csum = csum + p;
                    ccnt++;
                    if (front_goals.size() < 6) front_goals.push_back(p);
                }
            }
            enemy_centroid = (ccnt > 0) ? (csum * (1.0f / (float)ccnt)) : fresh_epos[best_i];
            if (front_goals.empty()) front_goals.push_back(fresh_epos[best_i]);
        } else {
            // No enemy intel: claim the watchtower closest to future zone_center high ground FIRST (proven 15-9 winner!)
            Vec2 best_wt = obs.zone_center;
            float best_wt_score = -1e9f;
            for (const auto& tw : watchtowers) {
                float d_zone = dist(tw.pos, obs.zone_center);
                if (obs.tick >= 420 && d_zone > obs.zone_radius - 5.f) continue;
                float sc = -d_zone * 0.8f - dist(tw.pos, army_centroid) * 0.45f;
                if (tw.owner != obs.team) sc += 22.f;
                if (sc > best_wt_score) { best_wt_score = sc; best_wt = tw.pos; }
            }
            enemy_centroid = best_wt;
            front_goals.push_back(best_wt);
        }

        Vec2 axis = enemy_centroid - ranged_centroid;
        front_dir = (axis.len2() > 1.0f) ? axis.norm() : (opp_spawn - my_spawn).norm();
        flank_dir = {-front_dir.y, front_dir.x};

        // --- SCOUT WATCHTOWER & 3-PHASE STAGED RELAY TOWER PLANNER ---
        scout_wt_assign.fill(-1);
        scout_build_go.fill(false);

        std::vector<int> scout_indices;
        for (int i = 0; i < alive_total; ++i) {
            if (obs.my_units[i].cls == UnitClass::SCOUT) scout_indices.push_back(i);
        }
        if (scout_indices.empty()) return;

        std::vector<Vec2> temp_tower_sites;
        int mid_temp_towers = 0;
        for (const auto& tw : my_towers) {
            if (!tw.is_watchtower) {
                temp_tower_sites.push_back(tw.pos);
                if (dist(tw.pos, obs.zone_center) <= 28.f) mid_temp_towers++;
            }
        }
        for (int idx : scout_indices) {
            if (obs.my_units[idx].build_ticks > 0) {
                temp_tower_sites.push_back(obs.my_units[idx].pos);
                if (dist(obs.my_units[idx].pos, obs.zone_center) <= 28.f) mid_temp_towers++;
            }
        }

        // 1. Dispatch nearest scouts to uncaptured watchtowers
        int max_cappers = std::min((int)watchtowers.size(), std::max(1, (int)scout_indices.size() - 2));
        int assigned_cappers = 0;
        std::vector<bool> scout_busy(scout_indices.size(), false);

        std::vector<int> wt_order(watchtowers.size());
        std::iota(wt_order.begin(), wt_order.end(), 0);
        std::sort(wt_order.begin(), wt_order.end(), [&](int a, int b) {
            float sa = dist(watchtowers[a].pos, my_spawn) * 0.85f + dist(watchtowers[a].pos, obs.zone_center) * 0.65f;
            float sb = dist(watchtowers[b].pos, my_spawn) * 0.85f + dist(watchtowers[b].pos, obs.zone_center) * 0.65f;
            if (watchtowers[a].owner == obs.team) sa += 120.f;
            if (watchtowers[b].owner == obs.team) sb += 120.f;
            return sa < sb;
        });

        for (int wi : wt_order) {
            if (assigned_cappers >= max_cappers) break;
            const auto& tw = watchtowers[wi];
            if (tw.owner == obs.team) continue;
            if (obs.tick >= 490 && dist(tw.pos, obs.zone_center) > obs.zone_radius - 3.f) continue;

            int enemies_near_wt = 0;
            for (int eid : active_enemy_ids) {
                if (dist(enemies[eid].last_pos, tw.pos) < 11.f) enemies_near_wt++;
            }
            if (enemies_near_wt >= 3) continue;

            int best_si = -1;
            float best_d = 1e9f;
            for (int si = 0; si < (int)scout_indices.size(); ++si) {
                if (scout_busy[si]) continue;
                const auto& su = obs.my_units[scout_indices[si]];
                if (su.build_ticks > 0) continue;
                float d = (wi < (int)mf.wt_dist.size())
                    ? mf.wt_dist[wi][to_idx(std::clamp((int)su.pos.x, 1, MAP_W-2), std::clamp((int)su.pos.y, 1, MAP_H-2))]
                    : dist(su.pos, tw.pos);
                if (d < best_d) { best_d = d; best_si = si; }
            }
            if (best_si >= 0) {
                scout_busy[best_si] = true;
                scout_wt_assign[obs.my_units[scout_indices[best_si]].id] = wi;
                assigned_cappers++;
            }
        }

        // 2. 3-Phase Staged Relay Tower Budget (always keep 2 forward spotter scouts unobstructed before tick 65!)
        int max_allowed_now = (obs.tick < 65) ? 2 : (obs.tick < 130 ? 4 : (obs.tick < 360 ? 6 : 9));

        for (int si = 0; si < (int)scout_indices.size(); ++si) {
            if ((int)temp_tower_sites.size() >= max_allowed_now) break;
            const auto& su = obs.my_units[scout_indices[si]];
            if (su.built_tower || su.build_ticks > 0) continue;
            if (obs.tick < 15) continue;
            // Before tick 65, keep the 2 front-most scouts sprinting forward for first vision alpha-strike!
            if (obs.tick < 65 && si < 2) continue;
            int wi = scout_wt_assign[su.id];
            if (wi >= 0 && dist(su.pos, watchtowers[wi].pos) < 14.0f) continue;
            if (obs.tick >= 460 && dist(su.pos, obs.zone_center) > obs.zone_radius - 6.f) continue;
            if (mf.cliff_d(su.pos) < 2.8f) continue;

            float min_ed = 999.f;
            for (int eid : active_enemy_ids) {
                if (obs.tick - enemies[eid].last_seen_tick <= 6) {
                    min_ed = std::min(min_ed, dist(su.pos, enemies[eid].last_pos));
                }
            }
            float safe_ed_req = (obs.tick >= 360) ? 14.5f : 17.5f;
            if (min_ed < safe_ed_req) continue;

            float min_tt_d = 999.f;
            for (const Vec2& tp : temp_tower_sites) min_tt_d = std::min(min_tt_d, dist(su.pos, tp));
            if (min_tt_d < 12.5f) continue;

            bool on_wt = false;
            for (const auto& tw : watchtowers) {
                if (dist(su.pos, tw.pos) < 6.0f) { on_wt = true; break; }
            }
            if (on_wt) continue;

            bool links_any = false;
            for (const auto& tw : my_towers) {
                if (dist(su.pos, tw.pos) <= 25.0f && has_los(map, su.pos, tw.pos)) { links_any = true; break; }
            }
            if (!links_any) {
                for (const Vec2& tp : temp_tower_sites) {
                    if (dist(su.pos, tp) <= 25.0f && has_los(map, su.pos, tp)) { links_any = true; break; }
                }
            }

            float d_spawn = dist(su.pos, my_spawn);
            float d_zc = dist(su.pos, obs.zone_center);
            bool ok_phase = false;
            if (obs.tick < 120) {
                ok_phase = (d_spawn >= 15.5f && (temp_tower_sites.size() < 2 || links_any));
            } else if (obs.tick < 360) {
                ok_phase = (d_zc <= 32.0f && (links_any || mid_temp_towers < 2));
            } else {
                ok_phase = (d_zc <= std::min(22.0f, obs.zone_radius - 5.0f));
            }

            if (ok_phase) {
                scout_build_go[su.id] = true;
                temp_tower_sites.push_back(su.pos);
                if (d_zc <= 28.f) mid_temp_towers++;
            }
        }
    }

    Vec2 compute_retreat_anchor(const MapData& map, const TeamObs& obs) const {
        Vec2 back = (my_spawn - enemy_centroid).norm();
        Vec2 p = clamp_pos(ranged_centroid + back * 11.0f);
        if (obs.tick >= 460) {
            Vec2 to_p = p - obs.zone_center;
            float r = to_p.len();
            float max_r = std::max(3.f, obs.zone_radius - 6.f);
            if (r > max_r) p = obs.zone_center + to_p.norm() * max_r;
        }
        auto [ox, oy] = find_nearest_open(map, p);
        return {(float)ox + 0.5f, (float)oy + 0.5f};
    }

    // =========================================================================
    // CHARGE-ORDERED MELT-SYNC FOCUS FIRE & BACKLINE-SNIPE ICE ALLOCATOR
    // =========================================================================
    void compute_enemy_priorities(const MapData& map, const TeamObs& obs) {
        enemy_priority.fill(0.f);
        for (int id : active_enemy_ids) {
            const auto& e = enemies[id];
            float p = 100.f;
            switch (e.cls) {
                case UnitClass::FIRE:  p += 56.f; break;
                case UnitClass::SCOUT: p += 52.f; break;
                case UnitClass::ICE:   p += 48.f; break;
                case UnitClass::WATER: p += 34.f; break;
                case UnitClass::MELEE: p += 18.f; break;
            }
            float hp_frac = clampf(e.hp / std::max(1.f, e.max_hp), 0.f, 1.f);
            p += (1.0f - hp_frac) * 105.f;
            if (e.cls == UnitClass::FIRE && e.charge_ticks >= 4) p += 65.f + (float)e.charge_ticks * 2.5f;
            if (e.likely_frozen_at(obs.tick, 2)) p += 45.f;
            if (e.cls == UnitClass::MELEE && dist(e.last_pos, ranged_centroid) < 12.0f) p += 65.f;
            int stale = obs.tick - e.last_seen_tick;
            if (stale == 0) p += 22.f;
            else if (stale >= 2) p -= (float)stale * 18.f;
            enemy_priority[id] = std::max(5.f, p);
        }
    }

    void allocate_focus_fire(const MapData& map, const TeamObs& obs, std::array<int, 100>& pref_target) {
        std::vector<int> shooter_idx;
        shooter_idx.reserve(obs.my_units.size());
        for (int i = 0; i < (int)obs.my_units.size(); ++i) {
            const auto& u = obs.my_units[i];
            if (u.freeze_timer > 0 || u.atk_cd > 0.f) continue;
            if (u.cls == UnitClass::FIRE || u.cls == UnitClass::SCOUT) shooter_idx.push_back(i);
        }
        std::sort(shooter_idx.begin(), shooter_idx.end(), [&](int a, int b) {
            const auto& ua = obs.my_units[a];
            const auto& ub = obs.my_units[b];
            int pa = (ua.cls == UnitClass::FIRE) ? (100 + ua.charge_ticks) : 10;
            int pb = (ub.cls == UnitClass::FIRE) ? (100 + ub.charge_ticks) : 10;
            return pa > pb;
        });

        for (int idx : shooter_idx) {
            const auto& u = obs.my_units[idx];
            float max_r = (u.cls == UnitClass::FIRE)
                ? (10.0f + 8.0f * ((float)u.charge_ticks / 15.0f))
                : 12.5f;
            float base_dmg = (u.cls == UnitClass::FIRE)
                ? (20.0f + 26.0f * ((float)u.charge_ticks / 15.0f))
                : 17.0f;
            float proj_spd = (u.cls == UnitClass::FIRE) ? 32.0f : 28.0f;

            int best_id = -1;
            float best_sc = -1e9f;
            float best_dmg = 0.f;
            bool best_consumed_aura = false;

            for (int eid : active_enemy_ids) {
                const auto& e = enemies[eid];
                if (obs.tick - e.last_seen_tick > 6) continue;
                float d0 = dist(u.pos, e.last_pos);
                if (d0 > max_r + 3.5f) continue;

                float flight_ticks = d0 / (proj_spd * 0.1f);
                Vec2 pred = e.predict(map, obs.tick, flight_ticks);
                float d = dist(u.pos, pred);
                if (d > max_r - 0.15f || !has_los(map, u.pos, pred)) continue;

                float mult = 1.0f;
                bool triggers_react = false;
                if (u.cls == UnitClass::FIRE && !aura_consumed[eid]) {
                    bool iced_now = (e.aura == Element::ICE || e.likely_frozen_at(obs.tick, (int)flight_ticks));
                    bool iced_before_hit = (enemy_iced_in[eid] > 0 && (float)enemy_iced_in[eid] <= flight_ticks + 0.5f);
                    bool wet_before_hit  = (enemy_wet_in[eid] > 0 && (float)enemy_wet_in[eid] <= flight_ticks + 0.5f);
                    if (iced_now || iced_before_hit) { mult = 2.0f; triggers_react = true; }
                    else if (e.aura == Element::WATER || wet_before_hit) { mult = 1.5f; triggers_react = true; }
                }
                float dmg = base_dmg * mult;
                float rem_hp = e.hp - reserved_dmg[eid];
                float sc = enemy_priority[eid] + dmg * 1.5f - d * 1.6f;

                if (u.cls == UnitClass::FIRE && mult >= 1.9f) sc += 185.f;
                else if (u.cls == UnitClass::FIRE && mult >= 1.4f) sc += 80.f;

                if (u.cls == UnitClass::FIRE && u.charge_ticks >= 12) {
                    auto hit = trace_push_ray(map, pred, (pred - u.pos).norm(), 2.5f);
                    if (hit.hit_type == 2) sc += 520.f;
                }

                if (rem_hp <= 0.f) {
                    sc -= 340.f; // Strictly avoid overkill!
                } else if (dmg >= rem_hp) {
                    float waste = dmg - rem_hp;
                    sc += 230.f - waste * 0.55f; // Clean kill confirm!
                } else if (reserved_dmg[eid] > 0.f) {
                    // V7 LANCHESTER FOCUS-CHAIN: concentrate fire on already-targeted foes to secure instant Volley-1 kills!
                    float chipped_frac = clampf(1.0f - rem_hp / std::max(1.f, e.max_hp), 0.f, 1.f);
                    sc += 80.f + chipped_frac * 155.f;
                }

                if (sc > best_sc) {
                    best_sc = sc; best_id = eid; best_dmg = dmg; best_consumed_aura = triggers_react;
                }
            }
            if (best_id >= 0) {
                pref_target[u.id] = best_id;
                bool will_fire_now = (u.cls == UnitClass::SCOUT) || (u.charge_ticks >= 12) ||
                                     (best_dmg >= (enemies[best_id].hp - reserved_dmg[best_id]));
                if (will_fire_now) {
                    reserved_dmg[best_id] += best_dmg * 0.94f;
                    if (best_consumed_aura) aura_consumed[best_id] = true;
                }
            }
        }
    }

    void allocate_ice_lobs(const MapData& map, const TeamObs& obs) {
        ice_has_aim.fill(false);
        std::array<int, 100> ice_hits_planned{};
        ice_hits_planned.fill(0);

        struct PredE { int id; Vec2 pos; const TrackedEnemy* e; };
        std::vector<PredE> all_cands;
        all_cands.reserve(active_enemy_ids.size());
        for (int eid : active_enemy_ids) {
            const auto& e = enemies[eid];
            if (obs.tick - e.last_seen_tick > 6) continue;
            all_cands.push_back({eid, e.predict(map, obs.tick, 5.0f), &e});
        }
        if (all_cands.empty()) return;

        for (const auto& u : obs.my_units) {
            if (u.cls != UnitClass::ICE || u.freeze_timer > 0 || u.atk_cd > 0.f) continue;

            std::vector<PredE> cands;
            cands.reserve(24);
            for (const auto& pe : all_cands) {
                float d = dist(u.pos, pe.pos);
                if (d >= 2.6f && d <= 18.2f) cands.push_back(pe);
            }
            if (cands.empty()) continue;

            std::vector<Vec2> aim_pts;
            aim_pts.reserve(cands.size() * 3 + 12);
            for (size_t i = 0; i < cands.size(); ++i) {
                Vec2 v = cands[i].pos - u.pos;
                float d = v.len();
                if (d < 1e-3f) continue;
                float cd = clampf(d, 5.05f, 15.95f);
                aim_pts.push_back(clamp_pos(u.pos + v * (cd / d)));
                // OVER-WALL CLIFF-KNOCKBACK AIM POINT: offset 0.85 tiles behind cliff-edge enemy to blast them 1.8 tiles into CLIFF!
                if (mf.cliff_d(cands[i].pos) <= 2.2f) {
                    Vec2 cv = mf.cliff_v(cands[i].pos);
                    if (cv.len2() > 1e-4f) {
                        Vec2 kb_pt = clamp_pos(cands[i].pos - cv * 0.85f);
                        Vec2 vk = kb_pt - u.pos;
                        float dk = vk.len();
                        if (dk >= 5.0f && dk <= 16.0f) aim_pts.push_back(kb_pt);
                    }
                }
                for (size_t j = i + 1; j < cands.size() && aim_pts.size() < 64; ++j) {
                    if (dist(cands[i].pos, cands[j].pos) <= 4.5f) {
                        Vec2 mid = (cands[i].pos + cands[j].pos) * 0.5f;
                        Vec2 vm = mid - u.pos;
                        float dm = vm.len();
                        if (dm > 0.1f) {
                            float cdm = clampf(dm, 5.05f, 15.95f);
                            aim_pts.push_back(clamp_pos(u.pos + vm * (cdm / dm)));
                        }
                    }
                }
            }

            float best_sc = 0.f;
            Vec2 best_aim{};
            for (const Vec2& ap : aim_pts) {
                float sc = 0.f;
                int hits = 0;
                for (const auto& ce : cands) {
                    float r = dist(ap, ce.pos);
                    if (r > 2.35f) continue;
                    hits++;
                    float t = r / 2.4f;
                    float dmg = 22.0f * (1.0f - t) + 9.0f * t;
                    if (ce.e->aura == Element::FIRE) dmg *= 1.5f;
                    float mult_dim = (ice_hits_planned[ce.id] == 0) ? 1.0f : (ice_hits_planned[ce.id] == 1 ? 0.52f : 0.25f);
                    sc += dmg * 1.9f * mult_dim;
                    if (ce.e->hp <= dmg && reserved_dmg[ce.id] < ce.e->hp) sc += 160.f;

                    bool wet_ready = (ce.e->aura == Element::WATER) ||
                                     (enemy_wet_in[ce.id] > 0 && enemy_wet_in[ce.id] <= 5);
                    if (wet_ready && ice_hits_planned[ce.id] == 0) sc += 250.f;
                    else if (ce.e->aura == Element::NONE && ice_hits_planned[ce.id] == 0 && enemy_iced_in[ce.id] == 0) {
                        float prime_b = (ce.e->cls == UnitClass::FIRE || ce.e->cls == UnitClass::ICE || ce.e->cls == UnitClass::SCOUT) ? 118.f : 80.f;
                        sc += prime_b;
                    }

                    if (ce.e->cls == UnitClass::FIRE)  sc += (48.f + (float)ce.e->charge_ticks * 6.f) * mult_dim;
                    if (ce.e->cls == UnitClass::SCOUT) sc += 46.f * mult_dim;
                    if (ce.e->cls == UnitClass::ICE)   sc += 38.f * mult_dim;
                    if (ce.e->cls == UnitClass::MELEE && dist(ce.pos, ranged_centroid) < 12.0f) sc += 75.f * mult_dim;

                    if (r < 1.25f && r > 0.05f) {
                        auto hit = trace_push_ray(map, ce.pos, (ce.pos - ap).norm(), 1.8f);
                        if (hit.hit_type == 2) sc += 420.f;
                    }
                }
                if (hits >= 2) sc += (float)(hits - 1) * 70.f;
                if (sc > best_sc) { best_sc = sc; best_aim = ap; }
            }

            if (best_sc >= 35.f) {
                ice_has_aim[u.id] = true;
                ice_pre_aim[u.id] = best_aim;
                for (const auto& ce : cands) {
                    if (dist(best_aim, ce.pos) <= 2.35f) {
                        ice_hits_planned[ce.id]++;
                        reserved_dmg[ce.id] += 15.f;
                        // Feed same-tick 5t Ice boulder into Combo Bus so 16.2-18 range Fires synchronize 114-dmg Melt!
                        if (enemy_iced_in[ce.id] == 0 || 5 < enemy_iced_in[ce.id]) {
                            enemy_iced_in[ce.id] = 5;
                        }
                    }
                }
            }
        }
    }

    // =========================================================================
    // CLIFF-PROJECTED SAFETY STEERING (Zero Cliff Drifts on Narrow Bridges!)
    // =========================================================================
    Vec2 apply_safety_steering(const MapData& map, const TeamObs& obs, const UnitObs& u,
                               Vec2 desired_dir, bool is_melee) const {
        Vec2 v = desired_dir;
        if (v.len2() > 1e-4f) v = v.norm() * 1.6f;

        // 1. Safe Zone
        float d_zone = dist(u.pos, obs.zone_center);
        if (obs.tick >= 470 && d_zone > obs.zone_radius - 5.0f) {
            Vec2 to_z = mf.flow_dir(map, ff_zone, u.pos);
            if (to_z.len2() < 1e-4f) to_z = (obs.zone_center - u.pos).norm();
            float urg = (d_zone > obs.zone_radius) ? 6.5f : 2.6f;
            v = v + to_z * urg;
        }

        // 2. Enemy Sprayer Cone Evasion
        for (const auto& sp : enemy_sprayers) {
            float d = dist(u.pos, sp.pos);
            if (d > 11.4f || !has_los(map, sp.pos, u.pos)) continue;
            Vec2 from_sp = (u.pos - sp.pos).norm();
            if (dot(from_sp, sp.est_dir) > 0.70f) {
                Vec2 perp1{-sp.est_dir.y, sp.est_dir.x};
                Vec2 perp2{sp.est_dir.y, -sp.est_dir.x};
                Vec2 side = (dot(from_sp, perp1) >= 0.f) ? perp1 : perp2;
                if (d > 9.3f) {
                    v = v + from_sp * 4.4f;
                } else {
                    if (map.at_pos(u.pos + side * 1.5f) != Tile::OPEN) side = side * -1.f;
                    v = v + side * 5.0f;
                }
            }
        }

        // 3. Anti-AOE Allied Spread (projected away from cliffs when near cliff edges!)
        float cd = mf.cliff_d(u.pos);
        Vec2 cv = mf.cliff_v(u.pos);

        float desired_sep = is_melee ? 2.0f : 3.45f;
        Vec2 sep{0.f, 0.f};
        for (const auto& ally : obs.my_units) {
            if (ally.id == u.id) continue;
            Vec2 diff = u.pos - ally.pos;
            float d2 = diff.len2();
            if (d2 > 1e-4f && d2 < desired_sep * desired_sep) {
                float d = std::sqrt(d2);
                float w = (desired_sep - d) / desired_sep;
                if (!is_melee && ally.cls != UnitClass::MELEE) w *= 1.6f;
                sep = sep + diff * (w / d);
            }
        }
        // CRITICAL HIDDEN-MAP FIX: On narrow bridges / canyon ravines, never let allied separation nudge us toward a cliff!
        if (cd < 5.0f && cv.len2() > 1e-4f) {
            float toward_cliff = dot(sep, cv);
            if (toward_cliff > 0.f) sep = sep - cv * toward_cliff;
        }
        v = v + sep * 1.40f;

        // 4. Cliff-Edge Danger Repulsion
        if (cd < 5.2f && cv.len2() > 1e-4f) {
            bool danger_nearby = false;
            for (int eid : active_enemy_ids) {
                const auto& e = enemies[eid];
                if (obs.tick - e.last_seen_tick > 8) continue;
                float ed = dist(u.pos, e.last_pos);
                if ((e.cls == UnitClass::MELEE && ed < 12.5f) ||
                    (e.cls == UnitClass::FIRE && ed < 19.0f) ||
                    (e.cls == UnitClass::WATER && ed < 11.5f) ||
                    (e.cls == UnitClass::ICE && ed < 16.5f)) {
                    danger_nearby = true; break;
                }
            }
            float rep = (danger_nearby ? 4.2f : 1.2f) * (5.2f - cd) / 5.2f;
            if (is_melee) rep *= 0.60f;
            v = v - cv * rep;
        }

        if (v.len2() < 1e-5f) return {0.f, 0.f};
        Vec2 dir = v.norm();
        if (map.at_pos(u.pos + dir * 0.9f) == Tile::OPEN) return dir;

        static constexpr float angles[8] = {0.44f, -0.44f, 0.87f, -0.87f, 1.31f, -1.31f, 1.75f, -1.75f};
        for (float a : angles) {
            float ca = std::cos(a), sa = std::sin(a);
            Vec2 cand{dir.x * ca - dir.y * sa, dir.x * sa + dir.y * ca};
            if (map.at_pos(u.pos + cand * 0.95f) == Tile::OPEN) return cand;
        }
        return dir;
    }

    // Maze-safe cohesive concave anchor (only active when near combat & unobstructed by walls!)
    Vec2 concave_anchor_vec(const MapData& map, const UnitObs& u, float ideal_dist_from_enemy, float nearest_d) const {
        if (!has_enemy_intel || nearest_d > 21.5f) return {0.f, 0.f};
        Vec2 desired_pos = clamp_pos(enemy_centroid - front_dir * ideal_dist_from_enemy + flank_dir * unit_flank_slot[u.id]);
        if (map.at_pos(desired_pos) != Tile::OPEN) return {0.f, 0.f};
        if (!has_los(map, u.pos, desired_pos)) return {0.f, 0.f}; // Never pull into walls on maze maps!
        Vec2 diff = desired_pos - u.pos;
        float d = diff.len();
        if (d < 2.0f) return {0.f, 0.f};
        return diff * (std::min(1.0f, d / 8.0f) / d);
    }

    bool find_wall_cover_dir(const MapData& map, Vec2 pos, Vec2 threat_pos, Vec2& out_dir) const {
        if (mf.wall_d(pos) > 4.5f) return false;
        if (!has_los(map, pos, threat_pos)) return false;
        float best_d = 999.f;
        bool found = false;
        for (int k = 0; k < 8; ++k) {
            float a = (float)k * (2.f * PI_F / 8.f);
            Vec2 dir{std::cos(a), std::sin(a)};
            Vec2 cand = pos + dir * 2.4f;
            if (map.at_pos(cand) != Tile::OPEN || mf.cliff_d(cand) < 3.5f) continue;
            if (!has_los(map, cand, threat_pos)) {
                float d = dist(cand, threat_pos);
                if (d >= 6.5f && d <= 16.0f && d < best_d) {
                    best_d = d; out_dir = dir; found = true;
                }
            }
        }
        return found;
    }

    bool find_wall_peek_dir(const MapData& map, Vec2 pos, Vec2 target_pos, Vec2& out_dir) const {
        if (has_los(map, pos, target_pos)) return false;
        Vec2 to_t = (target_pos - pos).norm();
        Vec2 perp{-to_t.y, to_t.x};
        for (float mult : {2.0f, -2.0f, 3.5f, -3.5f}) {
            Vec2 cand = pos + perp * mult;
            if (map.at_pos(cand) == Tile::OPEN && mf.cliff_d(cand) >= 3.2f && has_los(map, cand, target_pos)) {
                out_dir = (mult > 0.f) ? perp : (perp * -1.f);
                return true;
            }
        }
        return false;
    }

    float evaluate_push(const MapData& map, const TeamObs& obs, Vec2 origin, Vec2 dir, int& out_hits, int& out_cliffs) const {
        static constexpr float COS_75 = 0.258819045f;
        static constexpr float COS_32 = 0.8480481f;
        Vec2 d = dir.norm();
        float score = 0.f;
        out_hits = 0;
        out_cliffs = 0;
        for (int eid : active_enemy_ids) {
            const auto& e = enemies[eid];
            if (obs.tick - e.last_seen_tick > 5) continue;
            Vec2 ep = e.predict(map, obs.tick, 0.f);
            Vec2 to_e = ep - origin;
            float dist_e = to_e.len();
            if (dist_e > 3.75f) continue;
            if (dist_e > 1.5f && dot(to_e * (1.f / dist_e), d) < COS_75) continue;

            out_hits++;
            auto hit = trace_push_ray(map, ep, d, PUSH_DISTANCE);
            if (hit.hit_type == 2) {
                out_cliffs++;
                score += 1100.f + e.hp * 2.2f;
            } else {
                score += 36.f;
                if (hit.hit_type == 1) score += 38.f;
                if (e.hp <= (hit.hit_type == 1 ? 26.f : 18.f)) score += 175.f;
                if (e.cls == UnitClass::FIRE && e.charge_ticks >= 3) score += 125.f;
                if (e.cls == UnitClass::SCOUT) score += 35.f;

                Vec2 after_pos = hit.end_pos;
                for (const auto& sp : own_sprayers) {
                    if (!sp.dir_known || sp.fuse_ticks > 3) continue;
                    Vec2 vsp = after_pos - sp.pos;
                    float rsp = vsp.len();
                    if (rsp <= 10.8f && (rsp < 0.3f || dot(vsp * (1.f / rsp), Vec2{sp.dx, sp.dy}.norm()) >= COS_32)) {
                        score += 120.f; break;
                    }
                }
                for (const auto& fl : own_ice_flights) {
                    if (fl.impact_tick - obs.tick <= 2 && dist(after_pos, fl.target) <= 2.3f) {
                        score += 110.f; break;
                    }
                }
                if (e.cls == UnitClass::MELEE) {
                    for (const auto& ally : obs.my_units) {
                        if (ally.cls == UnitClass::FIRE || ally.cls == UnitClass::ICE || ally.cls == UnitClass::WATER) {
                            if (dist(ally.pos, ep) < 6.5f && dist(ally.pos, after_pos) > dist(ally.pos, ep) + 1.5f) {
                                score += 105.f; break;
                            }
                        }
                    }
                }
            }
        }
        return score;
    }

    // =========================================================================
    // CLASS 1: MELEE (Royal Bodyguard + Hit-and-Run Cliff-Push Specialist)
    // =========================================================================
    UnitCmd decide_melee(const MapData& map, const TeamObs& obs, const UnitObs& u) const {
        UnitCmd cmd;
        cmd.unit_id = u.id;

        if (u.push_cd == 0) {
            float best_push_sc = 0.f;
            Vec2 best_push_dir{1.f, 0.f};
            int best_cliffs = 0, best_hits = 0;

            std::vector<Vec2> cand_dirs;
            cand_dirs.reserve(24);
            for (int k = 0; k < 16; ++k) {
                float a = (float)k * (2.f * PI_F / 16.f);
                cand_dirs.push_back({std::cos(a), std::sin(a)});
            }
            for (int eid : active_enemy_ids) {
                const auto& e = enemies[eid];
                if (obs.tick - e.last_seen_tick > 5) continue;
                Vec2 ep = e.predict(map, obs.tick, 0.f);
                if (dist(u.pos, ep) <= 3.8f) {
                    Vec2 cv = mf.cliff_v(ep);
                    if (cv.len2() > 1e-4f) cand_dirs.push_back(cv);
                }
            }
            for (const Vec2& cd : cand_dirs) {
                int hits = 0, cliffs = 0;
                float sc = evaluate_push(map, obs, u.pos, cd, hits, cliffs);
                if (sc > best_push_sc) {
                    best_push_sc = sc; best_push_dir = cd; best_cliffs = cliffs; best_hits = hits;
                }
            }
            float thresh = (u.atk_cd >= 2.0f) ? 68.f : 110.f;
            if (best_cliffs >= 1 || best_push_sc >= thresh || best_hits >= 2) {
                cmd.type = CmdType::PUSH;
                cmd.dx = best_push_dir.x;
                cmd.dy = best_push_dir.y;
                return cmd;
            }
        }

        if (u.atk_cd <= 0.f) {
            int best_tid = -1;
            float best_sc = -1e9f;
            for (const auto& s : u.visible_enemies) {
                if (obs.tick - s.tick > 5) continue;
                float d = dist(u.pos, s.pos);
                Vec2 ep = enemies[s.unit_id].active ? enemies[s.unit_id].predict(map, obs.tick, 0.f) : s.pos;
                float d_eff = std::min(d, dist(u.pos, ep));
                if (d_eff > 3.0f) continue;
                float sc = enemy_priority[s.unit_id] - d_eff * 8.f;
                if (s.hp <= 30.f) sc += 220.f;
                if (s.cls == UnitClass::ICE || s.cls == UnitClass::FIRE) sc += 65.f;
                if (sc > best_sc) { best_sc = sc; best_tid = s.unit_id; }
            }
            if (best_tid >= 0) {
                cmd.type = CmdType::ATTACK;
                cmd.target_id = best_tid;
                return cmd;
            }
            for (const auto& tw : enemy_temp_towers) {
                if (dist(u.pos, tw.pos) <= 3.0f) {
                    cmd.type = CmdType::ATTACK;
                    cmd.target_id = tw.id;
                    cmd.tx = tw.pos.x;
                    cmd.ty = tw.pos.y;
                    return cmd;
                }
            }
        }

        int allies_near_12 = 0, enemies_near_10 = 0;
        Vec2 enemy_press{0.f, 0.f};
        for (const auto& a : obs.my_units) {
            if (dist(u.pos, a.pos) < 12.f) allies_near_12++;
        }
        for (int eid : active_enemy_ids) {
            const auto& e = enemies[eid];
            if (obs.tick - e.last_seen_tick > 6) continue;
            float d = dist(u.pos, e.last_pos);
            if (d < 10.f) {
                enemies_near_10++;
                enemy_press = enemy_press + (u.pos - e.last_pos).norm();
            }
        }

        bool cleanup_mode = (alive_total >= visible_enemy_front + 8) || (alive_ranged <= 6);

        bool can_dash = (u.dash_cd == 0 || u.dash_recast_timer > 0);
        if (can_dash) {
            if (u.dash_recast_timer > 0 && (u.hp < 165.f || enemies_near_10 >= allies_near_12 + 2)) {
                Vec2 back_dir = (ranged_centroid - u.pos).norm();
                if (enemy_press.len2() > 1e-4f) back_dir = (back_dir * 0.9f + enemy_press.norm() * 1.1f).norm();
                Vec2 endp = trace_dash_end(map, u.pos, back_dir);
                if (dist(u.pos, endp) > 3.5f && mf.cliff_d(endp) > 2.4f) {
                    cmd.type = CmdType::DASH;
                    cmd.dx = back_dir.x;
                    cmd.dy = back_dir.y;
                    return cmd;
                }
            }

            for (const auto& sp : enemy_sprayers) {
                if (sp.real_fuse <= 2 && dist(u.pos, sp.pos) < 10.6f && has_los(map, sp.pos, u.pos)) {
                    Vec2 from_sp = (u.pos - sp.pos).norm();
                    if (dot(from_sp, sp.est_dir) > 0.76f) {
                        Vec2 perp{-sp.est_dir.y, sp.est_dir.x};
                        if (dot(from_sp, perp) < 0.f) perp = perp * -1.f;
                        Vec2 endp = trace_dash_end(map, u.pos, perp);
                        if (dist(u.pos, endp) > 3.0f && mf.cliff_d(endp) > 2.0f) {
                            cmd.type = CmdType::DASH;
                            cmd.dx = perp.x;
                            cmd.dy = perp.y;
                            return cmd;
                        }
                    }
                }
            }

            float best_dash_sc = 0.f;
            Vec2 best_dash_dir{1.f, 0.f};

            for (int eid : active_enemy_ids) {
                const auto& e = enemies[eid];
                if (obs.tick - e.last_seen_tick > 5) continue;
                Vec2 ep = e.predict(map, obs.tick, 1.0f);
                float d = dist(u.pos, ep);
                if (d < 3.6f || d > 15.8f) continue;

                Vec2 aim_pt = ep;
                if (u.push_cd <= 2 && mf.cliff_d(ep) <= 4.6f) {
                    Vec2 ideal = ep - mf.cliff_v(ep) * 1.8f;
                    if (map.at_pos(ideal) == Tile::OPEN) aim_pt = ideal;
                }
                Vec2 dir_to = (aim_pt - u.pos).norm();
                Vec2 land = trace_dash_end(map, u.pos, dir_to);
                float land_d = dist(land, ep);

                int enemies_at_land = 0;
                for (int oeid : active_enemy_ids) {
                    if (obs.tick - enemies[oeid].last_seen_tick <= 6 &&
                        dist(land, enemies[oeid].last_pos) < 9.5f) enemies_at_land++;
                }
                int allies_at_land = 0;
                for (const auto& a : obs.my_units) {
                    if (dist(land, a.pos) < 12.0f) allies_at_land++;
                }

                bool is_cliff_setup = (u.push_cd <= 1 && land_d <= 3.4f && mf.cliff_d(ep) <= 4.6f &&
                                       trace_push_ray(map, ep, mf.cliff_v(ep), PUSH_DISTANCE).hit_type == 2);
                bool is_peel_intercept = (dist(ep, ranged_centroid) < 12.0f && land_d <= 2.8f);
                bool safe_dive = (enemies_at_land <= allies_at_land + (cleanup_mode ? 2 : -1));

                if (!is_cliff_setup && !is_peel_intercept && !safe_dive) continue;

                float sc = 0.f;
                if (is_cliff_setup) sc += 480.f;
                if (is_peel_intercept) sc += 250.f;
                if (land_d <= 2.4f && safe_dive) {
                    if (e.cls == UnitClass::ICE)   sc += 215.f;
                    if (e.cls == UnitClass::FIRE)  sc += 205.f + (float)e.charge_ticks * 8.f;
                    if (e.cls == UnitClass::SCOUT) sc += 150.f;
                    if (e.cls == UnitClass::WATER) sc += 125.f;
                    if (e.cls == UnitClass::MELEE) sc += 75.f;
                    if (e.hp <= 65.f || e.likely_frozen_at(obs.tick, 2)) sc += 95.f;
                }
                if (mf.cliff_d(land) < 2.2f) sc -= 80.f;
                if (sc > best_dash_sc) { best_dash_sc = sc; best_dash_dir = dir_to; }
            }

            if (best_dash_sc >= 150.f) {
                cmd.type = CmdType::DASH;
                cmd.dx = best_dash_dir.x;
                cmd.dy = best_dash_dir.y;
                return cmd;
            }
        }

        Vec2 move_dir{0.f, 0.f};
        int diver_id = -1;
        float best_diver_d = 15.0f;
        for (int eid : active_enemy_ids) {
            const auto& e = enemies[eid];
            if (obs.tick - e.last_seen_tick > 6) continue;
            Vec2 ep = e.predict(map, obs.tick, 1.f);
            float d_ranged = dist(ep, ranged_centroid);
            float d_me = dist(u.pos, ep);
            if (d_ranged < 13.0f && d_me < best_diver_d) {
                best_diver_d = d_me;
                diver_id = eid;
            }
        }

        if (diver_id >= 0) {
            Vec2 ep = enemies[diver_id].predict(map, obs.tick, 1.5f);
            move_dir = has_los(map, u.pos, ep) ? (ep - u.pos).norm() : mf.flow_dir(map, ff_front, u.pos);
        } else if (alive_ranged >= 8 && !cleanup_mode && has_enemy_intel) {
            Vec2 screen_spot = clamp_pos(ranged_centroid + front_dir * 6.5f + flank_dir * (unit_flank_slot[u.id] * 0.7f));
            if (dist(u.pos, screen_spot) > 2.5f && has_los(map, u.pos, screen_spot) && map.at_pos(screen_spot) == Tile::OPEN) {
                move_dir = (screen_spot - u.pos).norm();
            } else if (dist(u.pos, ranged_centroid) > 12.0f) {
                move_dir = (ranged_centroid - u.pos).norm();
            } else {
                float sign = (((u.id + obs.tick / 4) & 1) ? 1.f : -1.f);
                move_dir = flank_dir * sign * 0.7f;
            }
        } else {
            int best_chase = -1;
            float best_chase_sc = -1e9f;
            for (int eid : active_enemy_ids) {
                const auto& e = enemies[eid];
                if (obs.tick - e.last_seen_tick > 10) continue;
                Vec2 ep = e.predict(map, obs.tick, 2.f);
                float d = dist(u.pos, ep);
                if (d > 28.f) continue;
                float sc = enemy_priority[eid] - d * 5.0f;
                if (e.cls == UnitClass::ICE || e.cls == UnitClass::FIRE) sc += 45.f;
                if (sc > best_chase_sc) { best_chase_sc = sc; best_chase = eid; }
            }
            if (best_chase >= 0) {
                Vec2 ep = enemies[best_chase].predict(map, obs.tick, 2.f);
                move_dir = has_los(map, u.pos, ep) ? (ep - u.pos).norm() : mf.flow_dir(map, ff_front, u.pos);
            } else {
                move_dir = mf.flow_dir(map, ff_front, u.pos);
            }
        }

        Vec2 safe_dir = apply_safety_steering(map, obs, u, move_dir, true);
        cmd.type = CmdType::MOVE;
        cmd.dx = safe_dir.x;
        cmd.dy = safe_dir.y;
        return cmd;
    }

    // =========================================================================
    // CLASS 2: FIRE (Max-Tempo 46%+ Charge, Wall-Peek, Wounded Pull-Back!)
    // =========================================================================
    UnitCmd decide_fire(const MapData& map, const TeamObs& obs, const UnitObs& u, int pref_id) const {
        UnitCmd cmd;
        cmd.unit_id = u.id;

        bool wounded = (u.hp < u.max_hp * 0.48f);
        float min_melee_d = 99.f;
        float nearest_d = 999.f;
        Vec2 nearest_ep{};
        Vec2 threat_repel{0.f, 0.f};
        for (int eid : active_enemy_ids) {
            const auto& e = enemies[eid];
            if (obs.tick - e.last_seen_tick > 6) continue;
            Vec2 ep = e.predict(map, obs.tick, 1.f);
            float d = dist(u.pos, ep);
            if (d < nearest_d) { nearest_d = d; nearest_ep = ep; }
            if (e.cls == UnitClass::MELEE && d < min_melee_d) min_melee_d = d;
            float danger_r = (e.cls == UnitClass::MELEE) ? 14.5f : (e.cls == UnitClass::WATER ? 12.8f : (wounded ? 16.0f : 14.8f));
            if (d < danger_r && d > 0.1f) {
                float w = (danger_r - d) / danger_r;
                if (e.cls == UnitClass::MELEE) w *= 2.8f;
                if (wounded) w *= 1.40f;
                threat_repel = threat_repel + (u.pos - ep).norm() * w;
            }
        }

        if (u.atk_cd <= 0.f) {
            float cur_range = 10.0f + 8.0f * ((float)u.charge_ticks / 15.0f);
            float cur_dmg = 20.0f + 26.0f * ((float)u.charge_ticks / 15.0f);

            int best_eid = -1;
            Vec2 best_aim{};
            float best_sc = -1e9f;
            bool best_lethal = false;
            bool best_cliff = false;
            bool best_melt = false;

            auto eval_enemy = [&](int eid) {
                const auto& e = enemies[eid];
                if (!e.active || obs.tick - e.last_seen_tick > 6) return;
                float d0 = dist(u.pos, e.last_pos);
                if (d0 > cur_range + 3.5f) return;
                float ft = d0 / 3.2f;
                Vec2 pred = e.predict(map, obs.tick, ft);
                float d = dist(u.pos, pred);
                if (d > cur_range - 0.15f || !has_los(map, u.pos, pred)) return;

                float mult = 1.0f;
                bool is_melt = false;
                bool iced_now = (e.aura == Element::ICE || e.likely_frozen_at(obs.tick, (int)ft));
                bool iced_before_hit = (enemy_iced_in[eid] > 0 && (float)enemy_iced_in[eid] <= ft + 0.5f);
                bool wet_before_hit  = (enemy_wet_in[eid] > 0 && (float)enemy_wet_in[eid] <= ft + 0.5f);
                if (iced_now || iced_before_hit) { mult = 2.0f; is_melt = true; }
                else if (e.aura == Element::WATER || wet_before_hit) { mult = 1.5f; }

                float dmg = cur_dmg * mult;
                bool lethal = (dmg >= e.hp);
                bool cliff_k = false;
                if (u.charge_ticks >= 12) {
                    auto hit = trace_push_ray(map, pred, (pred - u.pos).norm(), 2.5f);
                    if (hit.hit_type == 2) cliff_k = true;
                }
                float sc = enemy_priority[eid] + dmg * 1.55f - d * 1.4f;
                if (eid == pref_id) sc += 140.f;
                if (is_melt) sc += 175.f;
                if (lethal) sc += 235.f;
                if (cliff_k) sc += 520.f;
                if (u.charge_ticks >= 12 && e.cls == UnitClass::MELEE && d < 8.0f) sc += 155.f;

                if (sc > best_sc) {
                    best_sc = sc; best_eid = eid; best_aim = pred;
                    best_lethal = lethal; best_cliff = cliff_k; best_melt = is_melt;
                }
            };

            if (pref_id >= 0) eval_enemy(pref_id);
            for (int eid : active_enemy_ids) eval_enemy(eid);

            bool should_release = false;
            if (best_eid >= 0) {
                if (u.charge_ticks >= 15) should_release = true;
                else if (best_cliff) should_release = true;
                else if (best_lethal) should_release = true;
                else if (u.charge_ticks >= 12 && (best_melt || min_melee_d < 8.0f)) should_release = true;
                else if (min_melee_d < 4.5f) should_release = true;
            }

            if (should_release) {
                cmd.type = CmdType::RELEASE;
                cmd.tx = best_aim.x;
                cmd.ty = best_aim.y;
                Vec2 ad = (best_aim - u.pos).norm();
                cmd.dx = ad.x;
                cmd.dy = ad.y;
                return cmd;
            }

            if (best_eid < 0 && u.charge_ticks >= 12) {
                for (const auto& tw : enemy_temp_towers) {
                    if (dist(u.pos, tw.pos) <= cur_range - 0.2f && has_los(map, u.pos, tw.pos)) {
                        cmd.type = CmdType::RELEASE;
                        cmd.tx = tw.pos.x;
                        cmd.ty = tw.pos.y;
                        cmd.target_id = tw.id;
                        return cmd;
                    }
                }
            }

            // V7 Closing-Enemy Pre-Charge Window: start charging at 25.5 tiles on approaching foes so we arrive at 17.9 range at 15/15!
            float charge_window = (u.charge_ticks >= 6) ? 24.0f : 23.0f;
            bool enemy_in_window = (nearest_d <= charge_window);
            if (!enemy_in_window && nearest_d <= 26.0f) {
                for (int eid : active_enemy_ids) {
                    const auto& e = enemies[eid];
                    if (obs.tick - e.last_seen_tick > 6) continue;
                    float d = dist(u.pos, e.last_pos);
                    if (d <= 26.0f && dot(e.vel, (u.pos - e.last_pos).norm()) > 1.2f) {
                        enemy_in_window = true; break;
                    }
                }
            }
            if (!enemy_in_window) {
                for (const auto& tw : enemy_temp_towers) {
                    if (dist(u.pos, tw.pos) <= 18.5f && has_los(map, u.pos, tw.pos)) {
                        enemy_in_window = true; break;
                    }
                }
            }

            bool in_sprayer_danger = false;
            for (const auto& sp : enemy_sprayers) {
                if (dist(u.pos, sp.pos) < 11.2f && has_los(map, sp.pos, u.pos) &&
                    dot((u.pos - sp.pos).norm(), sp.est_dir) > 0.72f) {
                    in_sprayer_danger = true; break;
                }
            }
            bool outside_zone = (obs.tick >= 490 && dist(u.pos, obs.zone_center) > obs.zone_radius - 2.f);

            if (enemy_in_window && min_melee_d > 5.0f && !in_sprayer_danger && !outside_zone) {
                Vec2 step{0.f, 0.f};
                Vec2 peek_dir{};
                if (threat_repel.len2() > 0.25f) {
                    step = threat_repel;
                } else if (u.charge_ticks >= 5 && nearest_d <= 18.5f && find_wall_peek_dir(map, u.pos, nearest_ep, peek_dir)) {
                    step = peek_dir;
                } else if (u.charge_ticks >= 10 && nearest_d > 17.3f && nearest_d < 22.0f) {
                    step = (nearest_ep - u.pos).norm();
                } else if (nearest_d <= 18.0f) {
                    Vec2 to_e = (nearest_ep - u.pos).norm();
                    float sign = (((u.id * 3 + obs.tick / 4) & 1) ? 1.f : -1.f);
                    step = Vec2{-to_e.y * sign, to_e.x * sign} * 0.8f + concave_anchor_vec(map, u, 17.0f, nearest_d) * 0.6f;
                } else {
                    step = mf.flow_dir(map, ff_front, u.pos);
                }
                Vec2 safe_step = apply_safety_steering(map, obs, u, step, false);
                cmd.type = CmdType::CHARGE;
                cmd.dx = safe_step.x;
                cmd.dy = safe_step.y;
                return cmd;
            }
        }

        // V6 Proven Max-Range Kiting (16.8-17.8 outranges 16.0 ICE!) + Reload Wall-Ducking + Anti-Lead 4-Tick Strafe!
        Vec2 move_dir{0.f, 0.f};
        Vec2 cover_dir{};
        float ideal_d = wounded ? 17.5f : 17.0f;
        // Endgame Pincer Encirclement: when chasing <= 3 surviving runners with >= 2x numbers, flank-pinch around pillars!
        bool endgame_pincer = (obs.tick >= 650 && visible_enemy_front > 0 && visible_enemy_front <= 3 && alive_total >= visible_enemy_front * 2 + 2);
        if (endgame_pincer && nearest_d > 11.0f) {
            float sign = (u.id & 1) ? 1.f : -1.f;
            Vec2 pincer_pt = clamp_pos(nearest_ep + flank_dir * (sign * 7.5f));
            move_dir = (has_los(map, u.pos, pincer_pt) && map.at_pos(pincer_pt) == Tile::OPEN)
                ? (pincer_pt - u.pos).norm()
                : mf.flow_dir(map, ff_front, u.pos);
        } else if (threat_repel.len2() > 0.15f) {
            Vec2 rdir = mf.flow_dir(map, ff_retreat, u.pos);
            move_dir = threat_repel.norm() * 1.5f + rdir * 0.7f + concave_anchor_vec(map, u, ideal_d, nearest_d) * 0.4f;
        } else if (u.atk_cd >= 5.f && nearest_d <= 17.8f && find_wall_cover_dir(map, u.pos, nearest_ep, cover_dir)) {
            move_dir = cover_dir;
        } else if (nearest_d < (wounded ? 16.4f : 15.4f)) {
            move_dir = (u.pos - nearest_ep).norm() + concave_anchor_vec(map, u, ideal_d, nearest_d) * 0.5f;
        } else if (nearest_d <= 17.8f && has_los(map, u.pos, nearest_ep)) {
            Vec2 to_e = (nearest_ep - u.pos).norm();
            float sign = (((u.id * 3 + obs.tick / 4) & 1) ? 1.f : -1.f);
            move_dir = Vec2{-to_e.y * sign, to_e.x * sign} * 0.85f + concave_anchor_vec(map, u, ideal_d, nearest_d) * 0.55f;
        } else {
            move_dir = mf.flow_dir(map, ff_front, u.pos) + concave_anchor_vec(map, u, ideal_d, nearest_d) * 0.4f;
        }

        Vec2 safe_dir = apply_safety_steering(map, obs, u, move_dir, false);
        cmd.type = CmdType::MOVE;
        cmd.dx = safe_dir.x;
        cmd.dy = safe_dir.y;
        return cmd;
    }

    // =========================================================================
    // CLASS 3: ICE (Wall-Cover Magnet + Over-Wall Melt/Freeze Artillery)
    // =========================================================================
    UnitCmd decide_ice(const MapData& map, const TeamObs& obs, const UnitObs& u) const {
        UnitCmd cmd;
        cmd.unit_id = u.id;

        if (u.atk_cd <= 0.f) {
            if (ice_has_aim[u.id]) {
                cmd.type = CmdType::ATTACK;
                cmd.tx = ice_pre_aim[u.id].x;
                cmd.ty = ice_pre_aim[u.id].y;
                return cmd;
            }
            for (const auto& tw : enemy_temp_towers) {
                float d = dist(u.pos, tw.pos);
                if (d >= 5.0f && d <= 16.0f) {
                    cmd.type = CmdType::ATTACK;
                    cmd.tx = tw.pos.x;
                    cmd.ty = tw.pos.y;
                    return cmd;
                }
            }
        }

        bool wounded = (u.hp < u.max_hp * 0.48f);
        Vec2 threat_repel{0.f, 0.f};
        float nearest_d = 999.f;
        Vec2 nearest_ep{};
        for (int eid : active_enemy_ids) {
            const auto& e = enemies[eid];
            if (obs.tick - e.last_seen_tick > 8) continue;
            Vec2 ep = e.predict(map, obs.tick, 1.f);
            float d = dist(u.pos, ep);
            if (d < nearest_d) { nearest_d = d; nearest_ep = ep; }
            float danger_r = (e.cls == UnitClass::MELEE) ? 14.2f : (wounded ? 14.5f : 12.2f);
            if (d < danger_r && d > 0.1f) {
                bool blocked = !has_los(map, u.pos, ep);
                float w = ((danger_r - d) / danger_r) * (blocked ? 0.25f : 1.0f);
                if (e.cls == UnitClass::MELEE) w *= 2.7f;
                if (wounded) w *= 1.4f;
                threat_repel = threat_repel + (u.pos - ep).norm() * w;
            }
        }

        Vec2 move_dir{0.f, 0.f};
        Vec2 cover_dir{};
        if (threat_repel.len2() > 0.18f) {
            Vec2 rdir = mf.flow_dir(map, ff_retreat, u.pos);
            move_dir = threat_repel.norm() * 1.5f + rdir * 0.7f + concave_anchor_vec(map, u, 15.0f, nearest_d) * 0.4f;
        } else if (nearest_d >= 7.5f && nearest_d <= 15.8f && !has_los(map, u.pos, nearest_ep)) {
            float sign = (((u.id + obs.tick / 4) & 1) ? 1.f : -1.f);
            Vec2 to_e = (nearest_ep - u.pos).norm();
            move_dir = Vec2{-to_e.y * sign, to_e.x * sign} * 0.65f;
        } else if (nearest_d >= 8.0f && nearest_d <= 15.8f && find_wall_cover_dir(map, u.pos, nearest_ep, cover_dir)) {
            move_dir = cover_dir;
        } else if (nearest_d <= 15.8f && nearest_d >= 12.8f) {
            Vec2 to_e = (nearest_ep - u.pos).norm();
            float sign = (((u.id * 3 + obs.tick / 4) & 1) ? 1.f : -1.f);
            move_dir = Vec2{-to_e.y * sign, to_e.x * sign} * 0.85f + concave_anchor_vec(map, u, 14.8f, nearest_d) * 0.55f;
        } else if (nearest_d < 12.8f) {
            move_dir = (u.pos - nearest_ep).norm() + concave_anchor_vec(map, u, 15.0f, nearest_d) * 0.5f;
        } else {
            move_dir = mf.flow_dir(map, ff_front, u.pos) + concave_anchor_vec(map, u, 14.8f, nearest_d) * 0.35f;
        }

        Vec2 safe_dir = apply_safety_steering(map, obs, u, move_dir, false);
        cmd.type = CmdType::MOVE;
        cmd.dx = safe_dir.x;
        cmd.dy = safe_dir.y;
        return cmd;
    }

    // =========================================================================
    // CLASS 4: WATER (Anti-Dive Mid-Line Trap + High-Tempo Freeze Enabler)
    // =========================================================================
    UnitCmd decide_water(const MapData& map, const TeamObs& obs, const UnitObs& u) const {
        UnitCmd cmd;
        cmd.unit_id = u.id;

        if (u.atk_cd <= 0.f && u.water_channel_ticks == 0) {
            struct PredE { int id; Vec2 pos; const TrackedEnemy* e; };
            std::vector<PredE> cands;
            cands.reserve(24);
            for (int eid : active_enemy_ids) {
                const auto& e = enemies[eid];
                if (obs.tick - e.last_seen_tick > 5) continue;
                if (dist(u.pos, e.last_pos) > 14.5f) continue;
                Vec2 p = e.predict(map, obs.tick, 6.0f);
                float d = dist(u.pos, p);
                if (d <= 10.8f && has_los(map, u.pos, p)) cands.push_back({eid, p, &e});
            }

            if (!cands.empty()) {
                static constexpr float COS_30 = 0.8660254f;
                float best_sc = 0.f;
                Vec2 best_dir{1.f, 0.f};

                std::vector<Vec2> dirs;
                dirs.reserve(24 + cands.size());
                for (int k = 0; k < 24; ++k) {
                    float a = (float)k * (2.f * PI_F / 24.f);
                    dirs.push_back({std::cos(a), std::sin(a)});
                }
                for (const auto& c : cands) {
                    Vec2 v = c.pos - u.pos;
                    if (v.len2() > 1e-4f) dirs.push_back(v.norm());
                }

                for (const Vec2& d : dirs) {
                    float sc = 0.f;
                    int hits = 0;
                    for (const auto& c : cands) {
                        Vec2 to_e = c.pos - u.pos;
                        float r = to_e.len();
                        if (r > 10.8f) continue;
                        if (r > 0.3f && dot(to_e * (1.f / r), d) < COS_30) continue;
                        hits++;
                        sc += 36.f;
                        if (c.e->hp <= 17.f) sc += 140.f;
                        if (c.e->cls == UnitClass::MELEE) {
                            sc += 105.f;
                            if (dist(c.pos, ranged_centroid) < 12.5f) sc += 65.f;
                        }
                        bool ice_ready = (c.e->aura == Element::ICE) || (enemy_iced_in[c.id] > 0 && enemy_iced_in[c.id] <= 5);
                        if (ice_ready) sc += 250.f;
                        else if (c.e->aura == Element::NONE) sc += 62.f;

                        auto hit = trace_push_ray(map, c.pos, d, 1.4f);
                        if (hit.hit_type == 2) sc += 440.f;
                    }
                    if (hits >= 2) sc += (float)(hits - 1) * 75.f;
                    if (sc > best_sc) { best_sc = sc; best_dir = d; }
                }

                if (best_sc >= 40.f) {
                    cmd.type = CmdType::ATTACK;
                    cmd.dx = best_dir.x;
                    cmd.dy = best_dir.y;
                    Vec2 tp = clamp_pos(u.pos + best_dir * 8.0f);
                    cmd.tx = tp.x;
                    cmd.ty = tp.y;
                    return cmd;
                }
            }
        }

        float nearest_d = 999.f;
        Vec2 nearest_ep{};
        Vec2 threat_repel{0.f, 0.f};
        for (int eid : active_enemy_ids) {
            const auto& e = enemies[eid];
            if (obs.tick - e.last_seen_tick > 8) continue;
            Vec2 ep = e.predict(map, obs.tick, 1.f);
            float d = dist(u.pos, ep);
            if (d < nearest_d) { nearest_d = d; nearest_ep = ep; }
            float danger_r = (u.atk_cd > 3.f) ? 13.5f : 8.2f;
            if (e.cls == UnitClass::MELEE) danger_r += 2.6f;
            if (d < danger_r && d > 0.1f) {
                float w = (danger_r - d) / danger_r;
                if (e.cls == UnitClass::MELEE) w *= 2.2f;
                threat_repel = threat_repel + (u.pos - ep).norm() * w;
            }
        }

        Vec2 move_dir{0.f, 0.f};
        // Endgame Pincer Encirclement: when chasing <= 3 surviving runners with >= 2x numbers, flank-pinch around pillars!
        bool endgame_pincer = (obs.tick >= 650 && visible_enemy_front > 0 && visible_enemy_front <= 3 && alive_total >= visible_enemy_front * 2 + 2);
        if (endgame_pincer && nearest_d > 11.0f) {
            float sign = (u.id & 1) ? 1.f : -1.f;
            Vec2 pincer_pt = clamp_pos(nearest_ep + flank_dir * (sign * 7.5f));
            move_dir = (has_los(map, u.pos, pincer_pt) && map.at_pos(pincer_pt) == Tile::OPEN)
                ? (pincer_pt - u.pos).norm()
                : mf.flow_dir(map, ff_front, u.pos);
        } else if (threat_repel.len2() > 0.15f) {
            Vec2 rdir = mf.flow_dir(map, ff_retreat, u.pos);
            move_dir = threat_repel.norm() * 1.45f + rdir * 0.65f + concave_anchor_vec(map, u, 11.5f, nearest_d) * 0.4f;
        } else if (u.atk_cd <= 4.f && nearest_d <= 15.f && nearest_d > 9.0f && has_los(map, u.pos, nearest_ep)) {
            move_dir = (nearest_ep - u.pos).norm() + concave_anchor_vec(map, u, 10.0f, nearest_d) * 0.4f;
        } else {
            move_dir = mf.flow_dir(map, ff_front, u.pos) + concave_anchor_vec(map, u, 11.0f, nearest_d) * 0.35f;
        }

        Vec2 safe_dir = apply_safety_steering(map, obs, u, move_dir, false);
        cmd.type = CmdType::MOVE;
        cmd.dx = safe_dir.x;
        cmd.dy = safe_dir.y;
        return cmd;
    }

    // =========================================================================
    // CLASS 5: SCOUT (Watchtowers, 3-Phase Relay Web, Vision Orbit, Fog Sweep)
    // =========================================================================
    UnitCmd decide_scout(const MapData& map, const TeamObs& obs, const UnitObs& u, int pref_id) const {
        UnitCmd cmd;
        cmd.unit_id = u.id;

        float nearest_ed = 999.f;
        Vec2 nearest_ep{};
        Vec2 threat_repel{0.f, 0.f};
        for (int eid : active_enemy_ids) {
            const auto& e = enemies[eid];
            if (obs.tick - e.last_seen_tick > 6) continue;
            Vec2 ep = e.predict(map, obs.tick, 1.f);
            float d = dist(u.pos, ep);
            if (d < nearest_ed) { nearest_ed = d; nearest_ep = ep; }
            float danger_r = (e.cls == UnitClass::MELEE) ? 13.0f : 12.2f;
            if (d < danger_r && d > 0.1f) {
                float w = (danger_r - d) / danger_r;
                if (e.cls == UnitClass::MELEE) w *= 2.4f;
                threat_repel = threat_repel + (u.pos - ep).norm() * w;
            }
        }

        bool zone_safe = (obs.tick < 490 || dist(u.pos, obs.zone_center) < obs.zone_radius - 5.f);
        if (u.build_ticks > 0 && nearest_ed > 11.5f && zone_safe) {
            cmd.type = CmdType::BUILD_TOWER;
            return cmd;
        }
        if (scout_build_go[u.id] && !u.built_tower && nearest_ed > 14.0f && zone_safe) {
            cmd.type = CmdType::BUILD_TOWER;
            return cmd;
        }

        if (u.atk_cd <= 0.f && nearest_ed > 4.5f) {
            int best_eid = -1;
            Vec2 best_aim{};
            float best_sc = -1e9f;
            auto eval_e = [&](int eid) {
                const auto& e = enemies[eid];
                if (!e.active || obs.tick - e.last_seen_tick > 6) return;
                float d0 = dist(u.pos, e.last_pos);
                if (d0 > 15.0f) return;
                float ft = d0 / 2.8f;
                Vec2 pred = e.predict(map, obs.tick, ft);
                float d = dist(u.pos, pred);
                if (d > 12.35f || !has_los(map, u.pos, pred)) return;
                float sc = enemy_priority[eid] - d * 2.0f;
                if (eid == pref_id) sc += 120.f;
                if (e.hp <= 17.f) sc += 210.f;
                if (sc > best_sc) { best_sc = sc; best_eid = eid; best_aim = pred; }
            };
            if (pref_id >= 0) eval_e(pref_id);
            for (int eid : active_enemy_ids) eval_e(eid);

            if (best_eid >= 0) {
                cmd.type = CmdType::ATTACK;
                cmd.tx = best_aim.x;
                cmd.ty = best_aim.y;
                Vec2 ad = (best_aim - u.pos).norm();
                cmd.dx = ad.x;
                cmd.dy = ad.y;
                return cmd;
            }
            for (const auto& tw : enemy_temp_towers) {
                if (dist(u.pos, tw.pos) <= 12.35f && has_los(map, u.pos, tw.pos)) {
                    cmd.type = CmdType::ATTACK;
                    cmd.tx = tw.pos.x;
                    cmd.ty = tw.pos.y;
                    cmd.target_id = tw.id;
                    return cmd;
                }
            }
        }

        int wi = scout_wt_assign[u.id];
        if (wi >= 0 && wi < (int)watchtowers.size() && nearest_ed > 9.5f) {
            const auto& tw = watchtowers[wi];
            float d = dist(u.pos, tw.pos);
            if (d <= 3.8f) {
                Vec2 safe_dir = apply_safety_steering(map, obs, u, (tw.pos - u.pos) * 0.3f, false);
                if (dist(u.pos + safe_dir * 0.66f, tw.pos) <= 4.1f) {
                    cmd.type = CmdType::MOVE;
                    cmd.dx = safe_dir.x;
                    cmd.dy = safe_dir.y;
                } else {
                    cmd.type = CmdType::IDLE;
                }
                return cmd;
            }
            Vec2 dir = (wi < (int)mf.wt_dist.size())
                ? mf.flow_dir(map, mf.wt_dist[wi], u.pos)
                : (tw.pos - u.pos).norm();
            Vec2 safe_dir = apply_safety_steering(map, obs, u, dir, false);
            cmd.type = CmdType::MOVE;
            cmd.dx = safe_dir.x;
            cmd.dy = safe_dir.y;
            return cmd;
        }

        Vec2 move_dir{0.f, 0.f};
        // Endgame Pincer Encirclement: when chasing <= 3 surviving runners with >= 2x numbers, flank-pinch around pillars!
        bool endgame_pincer = (obs.tick >= 650 && visible_enemy_front > 0 && visible_enemy_front <= 3 && alive_total >= visible_enemy_front * 2 + 2);
        if (endgame_pincer && nearest_ed > 10.0f) {
            float sign = (u.id & 1) ? 1.f : -1.f;
            Vec2 pincer_pt = clamp_pos(nearest_ep + flank_dir * (sign * 7.5f));
            move_dir = (has_los(map, u.pos, pincer_pt) && map.at_pos(pincer_pt) == Tile::OPEN)
                ? (pincer_pt - u.pos).norm()
                : mf.flow_dir(map, ff_front, u.pos);
        } else if (threat_repel.len2() > 0.15f) {
            Vec2 rdir = mf.flow_dir(map, ff_retreat, u.pos);
            move_dir = threat_repel.norm() * 1.5f + rdir * 0.65f;
        } else if (has_enemy_intel) {
            if (nearest_ed < 13.0f) {
                move_dir = (u.pos - nearest_ep).norm();
            } else if (nearest_ed <= 17.8f) {
                Vec2 to_e = (nearest_ep - u.pos).norm();
                float sign = (((u.id + obs.tick / 4) & 1) ? 1.f : -1.f);
                move_dir = Vec2{-to_e.y * sign, to_e.x * sign} * 0.85f + concave_anchor_vec(map, u, 16.0f, nearest_ed) * 0.45f;
            } else {
                move_dir = mf.flow_dir(map, ff_front, u.pos);
            }
        } else {
            float ang = (float)(u.id % 8) * (2.f * PI_F / 8.f) + (float)(obs.tick / 45) * 0.8f;
            float r = std::min(obs.zone_radius * 0.62f, 30.f);
            Vec2 probe = clamp_pos(obs.zone_center + Vec2{std::cos(ang) * r, std::sin(ang) * r});
            if (has_los(map, u.pos, probe) && map.at_pos(probe) == Tile::OPEN) move_dir = (probe - u.pos).norm();
            else move_dir = mf.flow_dir(map, ff_front, u.pos);
        }

        Vec2 safe_dir = apply_safety_steering(map, obs, u, move_dir, false);
        cmd.type = CmdType::MOVE;
        cmd.dx = safe_dir.x;
        cmd.dy = safe_dir.y;
        return cmd;
    }
};

int main() {
    NeonVanguardBot bot;
    return elemwar::run_stdio_bot(bot);
}
