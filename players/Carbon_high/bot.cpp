// Championship C++20 Bot (V7 Nash-Equilibrium Final) for 《元素战争·锋刃》 (Elemental War: Vanguard) V3
// V4 Grandmaster Synthesis (combining verified V2 + V3 winners + synchronized combo engine):
//   1. Real-Time Friendly Sprayer -> Ice Boulder -> Fire 2.0x Shatter-Melt Synchronizer:
//      Reads own real-time `obs.sprayers` (`dir_known=true`, `fuse_ticks=1..5`) so ICE lobs boulders (5-tick flight)
//      directly onto enemies about to be drenched by our Water cones -> instant multi-unit FREEZE -> 92-dmg Shatter-Melt!
//   2. Constant-Radius Lateral Sniper Corner-Peeking: When a pillar/wall blocks FIRE or SCOUT at safe sniper range
//      (13..17.8u), sidesteps laterally (+perp / -perp) into open LOS WITHOUT walking forward into <12u ambush range!
//   3. Storm-Safe & Distance-Gated Cliff-Barrier Law: Exact `is_cliff_bridge` distinguishes CLIFF-CLIFF narrow bridges
//      (march down safe centerline!) from WALL-CLIFF canyons (hug safe WALL >=5.1u from cliff!), while disabling cliff
//      hesitation when no enemy is within 22.5u or when rotating urgently ahead of the shrinking storm!
//   4. Preserved 7-8 Scout Vision Net (passive VIP threshold <= 2) + Synchronized Dual-Role Melee Vanguard & 15u Cliff Assassin!
//   5. Lanchester Focus-Fire Funnel + Anti-Overkill & Aura-Spreading Coordinator + Anti-Melt Self-Preservation!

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

constexpr int N_CELLS = MAP_W * MAP_H;
constexpr float INF_F = 1e9f;

inline int cell_idx(int x, int y) { return y * MAP_W + x; }
inline Vec2 cell_center(int x, int y) { return {x + 0.5f, y + 0.5f}; }

inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline bool is_open_pos(const MapData& m, Vec2 p, float r = 0.42f) {
    if (p.x < 1.0f + r || p.x > MAP_W - 1.0f - r || p.y < 1.0f + r || p.y > MAP_H - 1.0f - r)
        return false;
    if (m.at_pos(p) != Tile::OPEN) return false;
    if (m.at_pos({p.x - r, p.y - r}) != Tile::OPEN) return false;
    if (m.at_pos({p.x + r, p.y - r}) != Tile::OPEN) return false;
    if (m.at_pos({p.x - r, p.y + r}) != Tile::OPEN) return false;
    if (m.at_pos({p.x + r, p.y + r}) != Tile::OPEN) return false;
    return true;
}

// Trace knockback ray: returns 2 = CLIFF KILL, 1 = WALL SLAM, 0 = OPEN
inline int trace_knockback(const MapData& m, Vec2 start, Vec2 dir, float dist_kb, Vec2* end_out = nullptr) {
    float L = dir.len();
    if (L < 1e-5f) {
        if (end_out) *end_out = start;
        return 0;
    }
    Vec2 d = dir * (1.0f / L);
    Vec2 last = start;
    const int steps = std::max(1, (int)std::ceil(dist_kb / 0.20f));
    for (int i = 1; i <= steps; ++i) {
        float t = dist_kb * ((float)i / (float)steps);
        Vec2 p = start + d * t;
        Tile tl = m.at_pos(p);
        if (tl == Tile::CLIFF) {
            if (end_out) *end_out = p;
            return 2;
        }
        if (tl == Tile::WALL) {
            if (end_out) *end_out = last;
            return 1;
        }
        last = p;
    }
    if (end_out) *end_out = last;
    return 0;
}

inline Vec2 simulate_dash(const MapData& m, Vec2 start, Vec2 dir, float max_d = DASH_DISTANCE) {
    float L = dir.len();
    if (L < 1e-5f) return start;
    Vec2 d = dir * (1.0f / L);
    Vec2 cur = start;
    const int steps = 30;
    for (int i = 1; i <= steps; ++i) {
        float t = max_d * ((float)i / (float)steps);
        Vec2 nxt = start + d * t;
        if (!is_open_pos(m, nxt, 0.43f)) break;
        cur = nxt;
    }
    return cur;
}

inline bool in_push_cone(const MapData& m, Vec2 pusher, Vec2 target, Vec2 push_dir) {
    Vec2 diff = target - pusher;
    float d2 = diff.len2();
    if (d2 > 3.8f * 3.8f) return false;
    if (!has_los(m, pusher, target)) return false;
    if (d2 <= 1.5f * 1.5f) return true;
    float d = std::sqrt(d2);
    return dot(diff * (1.0f / d), push_dir) >= 0.258819f; // cos(75 deg)
}

inline Vec2 step_slide(const MapData& m, Vec2 pos, Vec2 step) {
    Vec2 p1 = pos + step;
    if (is_open_pos(m, p1, 0.38f)) return p1;
    Vec2 px = {pos.x + step.x, pos.y};
    if (is_open_pos(m, px, 0.38f)) return px;
    Vec2 py = {pos.x, pos.y + step.y};
    if (is_open_pos(m, py, 0.38f)) return py;
    return pos;
}

// ==================== Map Topological Analyzer ====================
struct MapTopology {
    bool ready = false;
    int analyzed_map_id = -999;
    std::string analyzed_name;
    Vec2 analyzed_sb{};

    std::array<float, N_CELLS> cliff_dist{};
    std::array<Vec2,  N_CELLS> cliff_dir{};
    std::array<float, N_CELLS> wall_dist{};
    std::array<uint8_t, N_CELLS> near_wall_cover{};
    std::array<uint8_t, N_CELLS> is_cliff_bridge{}; // ONLY 1 if CLIFF exists on opposite sides!

    float cliff_exposure = 0.f;
    float wall_density = 0.f;
    float avg_los = 20.f;
    float choke_ratio = 0.f;
    float spawn_dist = 96.f;

    void analyze(const MapData& m) {
        if (ready && analyzed_map_id == m.map_id && analyzed_name == m.name &&
            dist2(analyzed_sb, m.spawn_blue) < 0.1f) {
            return;
        }
        ready = true;
        analyzed_map_id = m.map_id;
        analyzed_name = m.name;
        analyzed_sb = m.spawn_blue;

        cliff_dist.fill(99.f);
        cliff_dir.fill({0.f, 0.f});
        wall_dist.fill(99.f);
        near_wall_cover.fill(0);
        is_cliff_bridge.fill(0);

        static constexpr int DX8[8] = {1, -1, 0, 0, 1, 1, -1, -1};
        static constexpr int DY8[8] = {0, 0, 1, -1, 1, -1, 1, -1};

        std::array<int, N_CELLS> src_cliff;
        src_cliff.fill(-1);
        std::queue<int> bfs;
        for (int y = 0; y < MAP_H; ++y) {
            for (int x = 0; x < MAP_W; ++x) {
                int id = cell_idx(x, y);
                if (m.tiles[id] == Tile::CLIFF) {
                    cliff_dist[id] = 0.f;
                    src_cliff[id] = id;
                    bfs.push(id);
                }
            }
        }
        while (!bfs.empty()) {
            int cur = bfs.front(); bfs.pop();
            int cx = cur % MAP_W, cy = cur / MAP_W;
            int sc = src_cliff[cur];
            int sx = sc % MAP_W, sy = sc / MAP_W;
            for (int d = 0; d < 8; ++d) {
                int nx = cx + DX8[d], ny = cy + DY8[d];
                if (nx < 0 || nx >= MAP_W || ny < 0 || ny >= MAP_H) continue;
                int nid = cell_idx(nx, ny);
                float nd = std::hypot((float)(nx - sx), (float)(ny - sy));
                if (nd + 1e-4f < cliff_dist[nid]) {
                    cliff_dist[nid] = nd;
                    src_cliff[nid] = sc;
                    cliff_dir[nid] = Vec2{(float)(sx - nx), (float)(sy - ny)}.norm();
                    bfs.push(nid);
                }
            }
        }

        std::array<int, N_CELLS> src_wall;
        src_wall.fill(-1);
        int interior_total = 0, interior_walls = 0;
        for (int y = 0; y < MAP_H; ++y) {
            for (int x = 0; x < MAP_W; ++x) {
                int id = cell_idx(x, y);
                if (x >= 2 && x < MAP_W - 2 && y >= 2 && y < MAP_H - 2) {
                    interior_total++;
                    if (m.tiles[id] == Tile::WALL) interior_walls++;
                }
                if (m.tiles[id] == Tile::WALL) {
                    wall_dist[id] = 0.f;
                    src_wall[id] = id;
                    bfs.push(id);
                }
            }
        }
        while (!bfs.empty()) {
            int cur = bfs.front(); bfs.pop();
            int cx = cur % MAP_W, cy = cur / MAP_W;
            int sw = src_wall[cur];
            int sx = sw % MAP_W, sy = sw / MAP_W;
            for (int d = 0; d < 8; ++d) {
                int nx = cx + DX8[d], ny = cy + DY8[d];
                if (nx < 0 || nx >= MAP_W || ny < 0 || ny >= MAP_H) continue;
                int nid = cell_idx(nx, ny);
                float nd = std::hypot((float)(nx - sx), (float)(ny - sy));
                if (nd + 1e-4f < wall_dist[nid]) {
                    wall_dist[nid] = nd;
                    src_wall[nid] = sw;
                    bfs.push(nid);
                }
            }
        }

        int open_cnt = 0, cliff_exp_cnt = 0, choke_cnt = 0;
        double los_sum = 0.0;
        int los_samples = 0;
        static constexpr float ANGS[8] = {0.f, 0.7854f, 1.5708f, 2.3562f, 3.1416f, 3.9270f, 4.7124f, 5.4978f};

        for (int y = 2; y < MAP_H - 2; ++y) {
            for (int x = 2; x < MAP_W - 2; ++x) {
                int id = cell_idx(x, y);
                if (m.tiles[id] != Tile::OPEN) continue;
                Vec2 p = cell_center(x, y);

                if (cliff_dist[id] <= 3.1f) {
                    Vec2 opp = cliff_dir[id] * -1.0f;
                    if (trace_knockback(m, p, opp, 3.4f) == 2) {
                        is_cliff_bridge[id] = 1;
                    }
                }
                if (x >= 6 && x < MAP_W - 6 && y >= 6 && y < MAP_H - 6 && wall_dist[id] <= 2.6f) {
                    near_wall_cover[id] = 1;
                }
                if (x < 18 || x > MAP_W - 18 || y < 4 || y >= MAP_H - 4) continue;
                open_cnt++;
                if (cliff_dist[id] <= 4.6f && trace_knockback(m, p, cliff_dir[id], 4.6f) == 2) {
                    cliff_exp_cnt++;
                }
                if (std::min(cliff_dist[id], wall_dist[id]) <= 2.2f) choke_cnt++;

                if ((x % 4 == 0) && (y % 4 == 0)) {
                    for (int a = 0; a < 8; ++a) {
                        Vec2 dir{std::cos(ANGS[a]), std::sin(ANGS[a])};
                        float reach = 22.f;
                        for (float t = 1.0f; t <= 22.0f; t += 1.0f) {
                            if (m.at_pos(p + dir * t) == Tile::WALL) { reach = t; break; }
                        }
                        los_sum += reach;
                        los_samples++;
                    }
                }
            }
        }

        wall_density = interior_total > 0 ? (float)interior_walls / (float)interior_total : 0.f;
        cliff_exposure = open_cnt > 0 ? (float)cliff_exp_cnt / (float)open_cnt : 0.f;
        choke_ratio = open_cnt > 0 ? (float)choke_cnt / (float)open_cnt : 0.f;
        avg_los = los_samples > 0 ? (float)(los_sum / los_samples) : 18.f;
        spawn_dist = dist(m.spawn_blue, m.spawn_red);
    }

    float cliff_d(Vec2 p) const {
        int x = std::clamp((int)p.x, 0, MAP_W - 1);
        int y = std::clamp((int)p.y, 0, MAP_H - 1);
        return cliff_dist[cell_idx(x, y)];
    }
    Vec2 cliff_v(Vec2 p) const {
        int x = std::clamp((int)p.x, 0, MAP_W - 1);
        int y = std::clamp((int)p.y, 0, MAP_H - 1);
        return cliff_dir[cell_idx(x, y)];
    }
    bool on_cliff_bridge(Vec2 p) const {
        int x = std::clamp((int)p.x, 0, MAP_W - 1);
        int y = std::clamp((int)p.y, 0, MAP_H - 1);
        return is_cliff_bridge[cell_idx(x, y)] != 0;
    }
};

// ==================== Corner-Safe Terrain-Weighted Dijkstra Flow Field ====================
struct FlowField {
    std::array<float, N_CELLS> dist_grid{};

    void compute(const MapData& m, const MapTopology& topo,
                 const std::vector<Vec2>& seeds, float cliff_penalty_weight) {
        dist_grid.fill(INF_F);
        using P = std::pair<float, int>;
        std::priority_queue<P, std::vector<P>, std::greater<P>> pq;

        auto push_seed = [&](int sx, int sy, float d0) {
            if (sx < 1 || sx >= MAP_W - 1 || sy < 1 || sy >= MAP_H - 1) return;
            int id = cell_idx(sx, sy);
            if (m.tiles[id] != Tile::OPEN) return;
            if (d0 < dist_grid[id]) {
                dist_grid[id] = d0;
                pq.push({d0, id});
            }
        };

        for (Vec2 s : seeds) {
            int gx = std::clamp((int)s.x, 1, MAP_W - 2);
            int gy = std::clamp((int)s.y, 1, MAP_H - 2);
            if (m.at(gx, gy) == Tile::OPEN) {
                push_seed(gx, gy, 0.f);
            } else {
                for (int r = 1; r <= 5; ++r) {
                    bool found = false;
                    for (int dy = -r; dy <= r; ++dy) {
                        for (int dx = -r; dx <= r; ++dx) {
                            if (m.at(gx + dx, gy + dy) == Tile::OPEN) {
                                push_seed(gx + dx, gy + dy, (float)r);
                                found = true;
                            }
                        }
                    }
                    if (found) break;
                }
            }
        }

        static constexpr int DX[8] = {1, -1, 0, 0, 1, 1, -1, -1};
        static constexpr int DY[8] = {0, 0, 1, -1, 1, -1, 1, -1};
        static constexpr float STEP_COST[8] = {1.f, 1.f, 1.f, 1.f, 1.41421356f, 1.41421356f, 1.41421356f, 1.41421356f};

        while (!pq.empty()) {
            auto [cd, cur] = pq.top();
            pq.pop();
            if (cd > dist_grid[cur] + 1e-4f) continue;
            int cx = cur % MAP_W, cy = cur / MAP_W;

            for (int dir = 0; dir < 8; ++dir) {
                int nx = cx + DX[dir], ny = cy + DY[dir];
                if (nx < 1 || nx >= MAP_W - 1 || ny < 1 || ny >= MAP_H - 1) continue;
                int nid = cell_idx(nx, ny);
                if (m.tiles[nid] != Tile::OPEN) continue;
                if (dir >= 4) {
                    if (m.tiles[cell_idx(cx + DX[dir], cy)] != Tile::OPEN) continue;
                    if (m.tiles[cell_idx(cx, cy + DY[dir])] != Tile::OPEN) continue;
                }
                float extra = 0.f;
                if (cliff_penalty_weight > 0.f) {
                    float cdist = topo.cliff_dist[nid];
                    float mult = topo.is_cliff_bridge[nid] ? 0.35f : 1.0f;
                    if (cdist < 2.2f) extra += 1.70f * cliff_penalty_weight * mult;
                    else if (cdist < 4.5f) extra += 0.75f * cliff_penalty_weight * mult;
                }
                if (topo.wall_dist[nid] < 1.2f && topo.cliff_dist[nid] > 5.5f) extra += 0.10f;
                float nd = cd + STEP_COST[dir] + extra;
                if (nd + 1e-4f < dist_grid[nid]) {
                    dist_grid[nid] = nd;
                    pq.push({nd, nid});
                }
            }
        }
    }

    float at_pos(Vec2 p) const {
        int x = std::clamp((int)p.x, 1, MAP_W - 2);
        int y = std::clamp((int)p.y, 1, MAP_H - 2);
        return dist_grid[cell_idx(x, y)];
    }

    Vec2 flow_dir(const MapData& m, Vec2 pos) const {
        int cx = std::clamp((int)pos.x, 1, MAP_W - 2);
        int cy = std::clamp((int)pos.y, 1, MAP_H - 2);
        float base_d = dist_grid[cell_idx(cx, cy)];

        Vec2 best_v{0.f, 0.f};
        float best_gain = -1e9f;

        for (int dy = -3; dy <= 3; ++dy) {
            for (int dx = -3; dx <= 3; ++dx) {
                if (dx == 0 && dy == 0) continue;
                int nx = cx + dx, ny = cy + dy;
                if (nx < 1 || nx >= MAP_W - 1 || ny < 1 || ny >= MAP_H - 1) continue;
                float nd = dist_grid[cell_idx(nx, ny)];
                if (nd >= INF_F * 0.5f) continue;

                Vec2 target = cell_center(nx, ny);
                Vec2 diff = target - pos;
                float L = diff.len();
                if (L < 0.2f) continue;

                bool clear = true;
                int steps = std::max(2, (int)std::ceil(L / 0.45f));
                for (int s = 1; s <= steps; ++s) {
                    if (!is_open_pos(m, pos + diff * ((float)s / (float)steps), 0.41f)) {
                        clear = false; break;
                    }
                }
                if (!clear) continue;

                float gain = (base_d < INF_F * 0.5f) ? ((base_d - nd) / L) : (-nd * 0.01f);
                if (gain > best_gain) {
                    best_gain = gain;
                    best_v = diff * (1.0f / L);
                }
            }
        }

        if (best_v.len2() > 0.01f) return best_v;

        float min_d = INF_F;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                int nx = cx + dx, ny = cy + dy;
                if (nx < 1 || nx >= MAP_W - 1 || ny < 1 || ny >= MAP_H - 1) continue;
                if (dx != 0 && dy != 0) {
                    if (m.at(cx + dx, cy) != Tile::OPEN || m.at(cx, cy + dy) != Tile::OPEN) continue;
                }
                float nd = dist_grid[cell_idx(nx, ny)];
                if (nd < min_d) {
                    min_d = nd;
                    best_v = (cell_center(nx, ny) - pos).norm();
                }
            }
        }
        return best_v;
    }
};

// ==================== 0.3s Delay Kinematic Enemy Tracker ====================
struct TrackedEnemy {
    bool ever_seen = false;
    bool alive_est = false;
    int id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 raw_pos{};
    Vec2 vel{};
    float hp = 100.f;
    float max_hp = 100.f;
    Element aura = Element::NONE;
    int freeze_timer = 0;
    int charge_ticks = 0;
    int last_obs_tick = -999;

    Vec2 predict(const MapData& m, int cur_tick, float extra_lead_ticks, float damping = 0.78f) const {
        if (freeze_timer > (cur_tick - last_obs_tick)) return raw_pos;
        float total_ticks = std::clamp((float)(cur_tick - last_obs_tick) + extra_lead_ticks, 0.f, 12.f);
        if (total_ticks <= 0.05f || vel.len2() < 0.04f) return raw_pos;

        Vec2 v_eff = vel * damping;
        if (charge_ticks > 0 && cls == UnitClass::FIRE) {
            float sp = v_eff.len();
            if (sp > 1.85f) v_eff = v_eff * (1.85f / sp);
        }
        Vec2 p = raw_pos;
        int steps = std::max(1, (int)std::ceil(total_ticks));
        Vec2 step_v = v_eff * (DT * (total_ticks / (float)steps));
        for (int i = 0; i < steps; ++i) {
            p = step_slide(m, p, step_v);
        }
        return p;
    }
};

struct ActiveEnemyView {
    int id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 pos_now{};
    Vec2 pos_ice{};
    Vec2 pos_water{};
    Vec2 raw_pos{};
    Vec2 vel{};
    float hp = 100.f;
    float max_hp = 100.f;
    Element aura = Element::NONE;
    int freeze_timer = 0;
    int charge_ticks = 0;
    int age = 999;
    bool is_live = false;
    bool incoming_friendly_water = false; // True if an active friendly WaterSprayer is about to hit this enemy!
};

} // namespace

// ==================== Main Contestant Bot V4 ====================
class VanguardBot : public IBot {
    ThreadPool pool{MAX_BOT_THREADS};
    MapTopology topo;
    std::array<TrackedEnemy, 100> tracker{};
    Roster my_final_roster{};
    Roster opp_final_roster{};
    int last_match_tick = 999999;

    FlowField ff_combat;
    FlowField ff_zone;
    FlowField ff_towers;

    void reset_match_state() {
        for (int i = 0; i < 100; ++i) {
            tracker[i] = TrackedEnemy{};
            tracker[i].id = i;
        }
    }

public:
    std::string name() const override { return "Carbon_Vanguard"; }

    // ==================== 51-Turn Dynamic Counter-BP ====================
    std::vector<UnitClass> draft_pick(
        const MapData& map, int /*team*/, int turn, int pick_count,
        const Roster& my_cur, const Roster& opp_cur) override {
        topo.analyze(map);

        // 1. Proven Optimal Base Weights
        float w_scout = 6.95f;
        float w_melee = 12.55f;
        float w_fire  = 12.90f;
        float w_ice   = 9.65f;
        float w_water = 7.95f;

        if (topo.cliff_exposure > 0.14f) {
            float ce = std::min(1.0f, (topo.cliff_exposure - 0.14f) / 0.24f);
            w_melee += 3.0f * ce;
            w_water += 1.4f * ce;
            w_fire  -= 1.1f * ce;
        }

        if (topo.avg_los < 14.5f || topo.wall_density > 0.08f) {
            float wf = std::clamp((14.5f - topo.avg_los) / 6.5f + topo.wall_density * 3.0f, 0.f, 1.2f);
            w_ice   += 4.4f * wf;
            w_water += 1.2f * wf;
            w_melee += 1.0f * wf;
            w_scout += 0.7f * wf;
            w_fire  -= 3.9f * wf;
        } else if (topo.avg_los > 17.2f) {
            float of = std::clamp((topo.avg_los - 17.2f) / 4.0f, 0.f, 1.0f);
            w_fire  += 3.0f * of;
            w_scout += 0.6f * of;
        }

        if (topo.choke_ratio > 0.18f) {
            float cf = std::min(1.0f, (topo.choke_ratio - 0.18f) / 0.25f);
            w_ice   += 2.2f * cf;
            w_water += 1.4f * cf;
        }

        int n_wt = (int)map.watchtowers.size();
        if (n_wt >= 4) w_scout += 0.8f;

        // 2. Real-Time Opponent Counter-Draft
        int opp_picked = 0;
        for (int c = 0; c < 5; ++c) opp_picked += opp_cur.counts[c];

        if (opp_picked >= 4) {
            float conf = std::min(1.0f, (float)opp_picked / 24.0f);
            float s_me = opp_cur.counts[1] / (float)opp_picked;
            float s_fi = opp_cur.counts[2] / (float)opp_picked;
            float s_ic = opp_cur.counts[3] / (float)opp_picked;
            float s_wa = opp_cur.counts[4] / (float)opp_picked;

            if (s_me > 0.28f) {
                float ex = (s_me - 0.28f) * conf;
                w_water += 15.0f * ex;
                w_ice   += 11.0f * ex;
                w_melee = std::max(w_melee, 12.5f + 16.0f * ex);
                w_scout -= 2.8f * ex;
            }
            if (s_ic + s_wa > 0.45f) {
                float ex = (s_ic + s_wa - 0.45f) * conf;
                w_fire  += 22.0f * ex;
                w_melee += 18.0f * ex;
                w_scout += 4.8f * ex;
                w_water -= 12.0f * ex;
            } else if (s_ic > 0.26f) {
                float ex = (s_ic - 0.26f) * conf;
                w_melee += 16.0f * ex;
                w_fire  += 12.0f * ex;
            }
            if (s_me < 0.18f && opp_picked >= 8) {
                float ex = (0.18f - s_me) * conf;
                w_melee += 20.0f * ex;
                w_fire  += 6.0f * ex;
            }
            if (s_fi > 0.32f) {
                float ex = (s_fi - 0.32f) * conf;
                w_ice   += 12.5f * ex;
                w_melee += 10.0f * ex;
                w_scout += 4.0f * ex;
            }
        }

        w_scout = clampf(w_scout, 5.0f, 9.0f);
        w_melee = clampf(w_melee, 10.0f, 22.0f);
        w_fire  = clampf(w_fire,  8.0f, 19.0f);
        w_ice   = clampf(w_ice,   8.0f, 18.0f);
        w_water = clampf(w_water, 5.0f, 15.0f);

        float w_sum = w_scout + w_melee + w_fire + w_ice + w_water;
        std::array<float, 5> ideal = {
            w_scout * (50.f / w_sum),
            w_melee * (50.f / w_sum),
            w_fire  * (50.f / w_sum),
            w_ice   * (50.f / w_sum),
            w_water * (50.f / w_sum)
        };

        Roster target{};
        int t_sum = 0;
        for (int c = 0; c < 5; ++c) {
            target.counts[c] = (int)std::floor(ideal[c]);
            t_sum += target.counts[c];
        }
        while (t_sum < TEAM_SIZE) {
            int best_c = 1;
            float best_rem = -1.f;
            for (int c = 0; c < 5; ++c) {
                float rem = ideal[c] - (float)target.counts[c];
                if (rem > best_rem) { best_rem = rem; best_c = c; }
            }
            target.counts[best_c]++;
            t_sum++;
        }

        Roster cur = my_cur;
        std::vector<UnitClass> picks;
        picks.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int best_c = 1;
            float best_score = -1e9f;
            for (int c = 0; c < 5; ++c) {
                int deficit = target.counts[c] - cur.counts[c];
                if (deficit <= 0) continue;
                float fill_ratio = (float)cur.counts[c] / std::max(1.f, (float)target.counts[c]);
                float score = (1.0f - fill_ratio) * 10.0f + (float)deficit * 0.35f;
                if (turn < 16 && c == 0 && cur.counts[0] >= 3) score -= 1.5f;
                if (score > best_score) {
                    best_score = score;
                    best_c = c;
                }
            }
            cur.counts[best_c]++;
            picks.push_back((UnitClass)best_c);
        }
        return picks;
    }

    void on_draft_complete(const MapData& map, int team, const Roster& rb, const Roster& rr) override {
        topo.analyze(map);
        reset_match_state();
        my_final_roster  = (team == 0) ? rb : rr;
        opp_final_roster = (team == 0) ? rr : rb;
    }

    // ==================== Main Per-Tick Tactical Decision Engine ====================
    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        topo.analyze(map);
        if (obs.tick < last_match_tick) reset_match_state();
        last_match_tick = obs.tick;

        const int n = (int)obs.my_units.size();
        std::vector<UnitCmd> cmds(n);
        if (n == 0) return cmds;

        // 1. Fuse all legal enemy sightings & update Kinematic Tracker
        std::array<const Sighting*, 100> best_sight{};
        best_sight.fill(nullptr);
        for (const auto& u : obs.my_units) {
            for (const auto& s : u.visible_enemies) {
                if (s.unit_id < 0 || s.unit_id >= 100) continue;
                if (!best_sight[s.unit_id] || s.tick > best_sight[s.unit_id]->tick) {
                    best_sight[s.unit_id] = &s;
                }
            }
        }

        for (int id = 0; id < 100; ++id) {
            const Sighting* s = best_sight[id];
            auto& tr = tracker[id];
            if (s) {
                tr.ever_seen = true;
                tr.alive_est = true;
                tr.cls = s->cls;
                tr.max_hp = s->max_hp;
                if (s->tick > tr.last_obs_tick) {
                    int dt_ticks = s->tick - tr.last_obs_tick;
                    if (tr.last_obs_tick >= 0 && dt_ticks >= 1 && dt_ticks <= 16) {
                        Vec2 raw_v = (s->pos - tr.raw_pos) * (1.0f / (dt_ticks * DT));
                        float max_sp = get_spec(s->cls).speed * 1.12f;
                        float disp = dist(s->pos, tr.raw_pos);
                        if (dt_ticks <= 3 && disp > max_sp * (dt_ticks * DT) + 1.8f) {
                            tr.vel = tr.vel * 0.5f + raw_v.norm() * (max_sp * 0.5f);
                        } else {
                            float sp = raw_v.len();
                            if (sp > max_sp) raw_v = raw_v * (max_sp / sp);
                            tr.vel = raw_v * 0.68f + tr.vel * 0.32f;
                        }
                    } else if (tr.last_obs_tick < 0 || dt_ticks > 16) {
                        tr.vel = {0.f, 0.f};
                    }
                    tr.raw_pos = s->pos;
                    tr.hp = s->hp;
                    tr.aura = s->aura;
                    tr.freeze_timer = s->freeze_timer;
                    tr.charge_ticks = s->charge_ticks;
                    tr.last_obs_tick = s->tick;
                }
            } else if (tr.alive_est) {
                int age = obs.tick - tr.last_obs_tick;
                if (age > 65) {
                    tr.alive_est = false;
                } else if (age >= 6) {
                    for (const auto& u : obs.my_units) {
                        float vr = get_spec(u.cls).vision - 2.5f;
                        if (dist2(u.pos, tr.raw_pos) < vr * vr && has_los(map, u.pos, tr.raw_pos)) {
                            tr.alive_est = false;
                            break;
                        }
                    }
                }
            }
        }

        // Separate friendly real-time sprayers vs enemy delayed sprayers!
        struct EnemySprayerThreat {
            Vec2 pos;
            Vec2 inferred_dir;
        };
        std::vector<EnemySprayerThreat> enemy_sprayers;
        std::vector<const SprayerObs*> my_active_sprayers;
        for (const auto& sp : obs.sprayers) {
            if (sp.team == obs.team) {
                if (sp.dir_known && sp.fuse_ticks >= 1 && sp.fuse_ticks <= 5) {
                    my_active_sprayers.push_back(&sp);
                }
                continue;
            }
            Vec2 sum_dir{0.f, 0.f};
            for (const auto& u : obs.my_units) {
                float d = dist(sp.pos, u.pos);
                if (d > 0.2f && d <= 12.5f && has_los(map, sp.pos, u.pos)) {
                    sum_dir = sum_dir + (u.pos - sp.pos).norm() * (1.0f / (1.5f + d * 0.25f));
                }
            }
            Vec2 inf_dir = (sum_dir.len2() > 1e-4f) ? sum_dir.norm() : Vec2{1.f, 0.f};
            enemy_sprayers.push_back({sp.pos, inf_dir});
        }

        std::vector<ActiveEnemyView> enemies;
        enemies.reserve(50);
        std::vector<Vec2> combat_seeds;
        combat_seeds.reserve(56);
        int total_tracked_enemies = 0;

        for (int id = 0; id < 100; ++id) {
            const auto& tr = tracker[id];
            if (!tr.alive_est) continue;
            int age = obs.tick - tr.last_obs_tick;
            if (age > 45) continue;
            total_tracked_enemies++;

            if (age <= 11) {
                ActiveEnemyView ev;
                ev.id = id;
                ev.cls = tr.cls;
                ev.raw_pos = tr.raw_pos;
                ev.vel = tr.vel;
                ev.hp = tr.hp;
                ev.max_hp = tr.max_hp;
                ev.aura = tr.aura;
                ev.freeze_timer = std::max(0, tr.freeze_timer - age);
                ev.charge_ticks = tr.charge_ticks;
                ev.age = age;
                ev.is_live = (age <= 4);
                float damp = (age <= 4) ? 0.80f : 0.48f;
                ev.pos_now   = tr.predict(map, obs.tick, 0.f, damp);
                ev.pos_ice   = tr.predict(map, obs.tick, 5.f, damp * 0.90f);
                ev.pos_water = tr.predict(map, obs.tick, 6.f, damp * 0.88f);

                // Check if any real-time friendly sprayer will drench this enemy before our 5-tick Ice boulder lands!
                for (const auto* msp : my_active_sprayers) {
                    Vec2 p_at_spray = tr.predict(map, obs.tick, (float)msp->fuse_ticks, damp * 0.9f);
                    Vec2 diff = p_at_spray - msp->pos;
                    float d = diff.len();
                    Vec2 sdir = Vec2{msp->dx, msp->dy}.norm();
                    if (d > 0.1f && d <= 10.9f && dot(diff * (1.0f / d), sdir) >= 0.848f &&
                        has_los(map, msp->pos, p_at_spray)) {
                        ev.incoming_friendly_water = true;
                        break;
                    }
                }
                enemies.push_back(ev);
            }
            if (dist(tr.raw_pos, obs.zone_center) <= obs.zone_radius + 3.0f) {
                combat_seeds.push_back(tr.raw_pos);
            }
        }

        std::vector<const Tower*> my_towers;
        std::vector<const Tower*> enemy_temp_towers;
        std::vector<Vec2> uncap_wt_seeds;
        for (const auto& tw : obs.towers) {
            if (tw.owner == obs.team) {
                my_towers.push_back(&tw);
            } else {
                if (tw.is_watchtower) {
                    if (dist(tw.pos, obs.zone_center) <= obs.zone_radius - 1.5f) {
                        uncap_wt_seeds.push_back(tw.pos);
                    }
                } else if (tw.owner == (1 - obs.team) && tw.hp > 0.f) {
                    enemy_temp_towers.push_back(&tw);
                }
            }
        }

        if (combat_seeds.empty()) {
            for (Vec2 wp : uncap_wt_seeds) combat_seeds.push_back(wp);
            Vec2 opp_spawn = (obs.team == 0) ? map.spawn_red : map.spawn_blue;
            if (obs.tick < 420 && dist(opp_spawn, obs.zone_center) <= obs.zone_radius) {
                combat_seeds.push_back(obs.zone_center * 0.65f + opp_spawn * 0.35f);
            }
            combat_seeds.push_back(obs.zone_center);
        }
        if (uncap_wt_seeds.empty()) uncap_wt_seeds.push_back(obs.zone_center);

        // 2. Parallel 3-Thread Flow-Field Computation
        bool opp_has_melee = (opp_final_roster.counts[1] > 0 || obs.tick < 5);
        float cliff_pen = enemies.empty() ? 0.45f : 1.35f;
        std::vector<Vec2> zone_seeds = {obs.zone_center};
        pool.parallel_for(3, [&](int task) {
            if (task == 0) ff_combat.compute(map, topo, combat_seeds, cliff_pen);
            else if (task == 1) ff_zone.compute(map, topo, zone_seeds, 0.20f);
            else ff_towers.compute(map, topo, uncap_wt_seeds, 0.55f);
        });

        Vec2 army_center{0.f, 0.f};
        Vec2 ranged_sum{0.f, 0.f};
        int ranged_cnt = 0, alive_scouts = 0, alive_melee = 0;
        for (const auto& u : obs.my_units) {
            army_center = army_center + u.pos;
            if (u.cls == UnitClass::FIRE || u.cls == UnitClass::ICE || u.cls == UnitClass::WATER) {
                ranged_sum = ranged_sum + u.pos;
                ranged_cnt++;
            } else if (u.cls == UnitClass::SCOUT) {
                alive_scouts++;
            } else if (u.cls == UnitClass::MELEE) {
                alive_melee++;
            }
        }
        army_center = army_center * (1.0f / (float)n);
        Vec2 ranged_core = (ranged_cnt > 0) ? (ranged_sum * (1.0f / (float)ranged_cnt)) : army_center;
        float ranged_core_enemy_flow_d = ff_combat.at_pos(ranged_core);

        // 3. Smart SCOUT Assignment: Safe Watchtower Capture, VIP Spotter (<=2) & Rear-Anchored Relay Spine!
        std::vector<int> scout_wt_goal(n, -1);
        std::vector<uint8_t> scout_should_build(n, 0);

        if (alive_scouts >= 3) {
            for (int ti = 0; ti < (int)obs.towers.size(); ++ti) {
                const auto& tw = obs.towers[ti];
                if (!tw.is_watchtower || tw.owner == obs.team) continue;
                if (dist(tw.pos, obs.zone_center) > obs.zone_radius - 2.5f) continue;

                int ene_17 = 0, ally_12 = 0;
                for (const auto& e : enemies) if (dist(e.pos_now, tw.pos) <= 16.8f) ene_17++;
                for (const auto& u : obs.my_units) if (dist(u.pos, tw.pos) <= 12.0f) ally_12++;
                if (ene_17 > 0 && ally_12 < ene_17 * 2 + 2) continue;

                int best_s = -1;
                float best_d = 42.0f;
                for (int i = 0; i < n; ++i) {
                    const auto& u = obs.my_units[i];
                    if (u.cls != UnitClass::SCOUT || u.freeze_timer > 0 || u.build_ticks > 0 || u.hp < 82.f) continue;
                    if (scout_wt_goal[i] != -1) continue;
                    float d = dist(u.pos, tw.pos);
                    if (d < best_d) { best_d = d; best_s = i; }
                }
                if (best_s != -1) scout_wt_goal[best_s] = ti;
            }
        }

        int total_unbuilt_scouts = 0, currently_building = 0;
        std::vector<Vec2> planned_tower_sites;
        for (const auto* tw : my_towers) planned_tower_sites.push_back(tw->pos);

        for (int i = 0; i < n; ++i) {
            const auto& u = obs.my_units[i];
            if (u.cls != UnitClass::SCOUT) continue;
            if (!u.built_tower) total_unbuilt_scouts++;
            if (u.build_ticks > 0) {
                bool abort = false;
                for (const auto& e : enemies) if (dist(e.pos_now, u.pos) <= 13.0f) { abort = true; break; }
                for (const auto& sp : enemy_sprayers) if (dist(sp.pos, u.pos) <= 11.5f) { abort = true; break; }
                if (dist(u.pos, obs.zone_center) > obs.zone_radius - 1.5f) abort = true;
                if (!abort) {
                    scout_should_build[i] = 1;
                    currently_building++;
                    planned_tower_sites.push_back(u.pos);
                }
            }
        }

        int unnetworked_ranged = 0;
        for (const auto& u : obs.my_units) {
            if ((u.cls == UnitClass::FIRE || u.cls == UnitClass::ICE) && !u.in_network) unnetworked_ranged++;
        }

        int reserve_scouts = (obs.tick < 480 && total_unbuilt_scouts >= 3) ? 2 : ((obs.tick < 900 && total_unbuilt_scouts >= 2) ? 1 : 0);
        if (currently_building < 1 && total_unbuilt_scouts > reserve_scouts && obs.tick >= 26) {
            int best_s = -1;
            float best_val = 0.f;
            Vec2 my_spawn = (obs.team == 0) ? map.spawn_blue : map.spawn_red;

            for (int i = 0; i < n; ++i) {
                const auto& u = obs.my_units[i];
                if (u.cls != UnitClass::SCOUT || u.built_tower || u.build_ticks > 0 || u.freeze_timer > 0) continue;
                if (dist(u.pos, obs.zone_center) > obs.zone_radius - 4.0f) continue;
                if (dist(u.pos, my_spawn) < 13.0f && obs.tick < 120) continue;

                bool safe = true;
                for (const auto& e : enemies) if (dist(e.pos_now, u.pos) <= 17.5f) { safe = false; break; }
                if (!safe) continue;
                if (ranged_cnt >= 5 && ff_combat.at_pos(u.pos) + 3.0f < ranged_core_enemy_flow_d) continue;

                float min_tw_d = 999.f;
                int linked_towers = 0;
                for (Vec2 tp : planned_tower_sites) {
                    float d = dist(u.pos, tp);
                    min_tw_d = std::min(min_tw_d, d);
                    if (d <= 25.0f && has_los(map, u.pos, tp)) linked_towers++;
                }
                if (min_tw_d < 15.5f) continue;
                if (!planned_tower_sites.empty() && linked_towers == 0) continue;

                float val = 0.f;
                for (const auto& ally : obs.my_units) {
                    if ((ally.cls == UnitClass::FIRE || ally.cls == UnitClass::ICE) && dist(ally.pos, u.pos) <= 24.5f) {
                        val += ally.in_network ? 1.5f : 8.5f;
                    }
                }
                if (linked_towers >= 1) val += 16.0f;
                if (linked_towers >= 2) val += 20.0f;
                if ((unnetworked_ranged >= 3 || planned_tower_sites.empty() || val >= 30.0f) && val > best_val) {
                    best_val = val;
                    best_s = i;
                }
            }
            if (best_s != -1) scout_should_build[best_s] = 1;
        }

        const int ne = (int)enemies.size();
        bool has_vision_eyes = (alive_scouts > 0);
        if (!has_vision_eyes) {
            for (const auto* tw : my_towers) {
                if (dist(tw->pos, ranged_core) <= 34.0f) { has_vision_eyes = true; break; }
            }
        }

        // 4. Parallel Candidate Action & 16-Direction Cliff-Barrier Steering (3 Threads!)
        struct TargetOption {
            int enemy_idx = -1;
            Vec2 aim_pt{};
            float score = -1e9f;
            float est_dmg = 0.f;
            bool uses_melt_or_vap = false;
            bool cliff_lethal = false;
        };

        struct UnitPlan {
            bool locked = false;
            UnitCmd immediate_cmd{};
            Vec2 move_dir{0.f, 0.f};
            std::array<TargetOption, 4> top_targets{};
            int num_targets = 0;
            bool fire_wants_charge = false;
        };
        std::vector<UnitPlan> plans(n);

        pool.parallel_for(n, [&](int idx) {
            const UnitObs& u = obs.my_units[idx];
            UnitPlan& plan = plans[idx];
            plan.immediate_cmd.unit_id = u.id;

            if (u.freeze_timer > 0) {
                plan.locked = true;
                plan.immediate_cmd.type = CmdType::IDLE;
                return;
            }
            if (u.cls == UnitClass::SCOUT && scout_should_build[idx]) {
                plan.locked = true;
                plan.immediate_cmd.type = CmdType::BUILD_TOWER;
                return;
            }

            // -------------------- Situational Awareness --------------------
            int nearest_e = -1;
            float nearest_ed = INF_F;
            int local_enemies_16 = 0;
            Vec2 nearest_melee_pos{};
            float nearest_melee_d = INF_F;
            bool enemy_fire_charging_on_me = false;

            for (int ei = 0; ei < ne; ++ei) {
                const auto& e = enemies[ei];
                float d = dist(u.pos, e.pos_now);
                if (d < nearest_ed) { nearest_ed = d; nearest_e = ei; }
                if (d <= 16.0f) local_enemies_16++;
                if (e.cls == UnitClass::MELEE && d < nearest_melee_d) {
                    nearest_melee_d = d;
                    nearest_melee_pos = e.pos_now;
                }
                if (e.cls == UnitClass::FIRE && e.charge_ticks >= 6 && d <= 18.8f && has_los(map, u.pos, e.pos_now)) {
                    enemy_fire_charging_on_me = true;
                }
            }

            int local_allies_16 = 0;
            Vec2 sep_force{0.f, 0.f};
            bool in_combat_zone = (nearest_ed < 22.0f);
            float ideal_sep = (u.cls == UnitClass::MELEE) ? 1.45f : (in_combat_zone ? 2.45f : 1.85f);
            for (int j = 0; j < n; ++j) {
                if (j == idx) continue;
                const auto& ally = obs.my_units[j];
                Vec2 diff = u.pos - ally.pos;
                float d2 = diff.len2();
                if (d2 <= 16.0f * 16.0f) local_allies_16++;
                if (d2 > 1e-5f && d2 < ideal_sep * ideal_sep) {
                    float d = std::sqrt(d2);
                    sep_force = sep_force + diff * ((ideal_sep - d) / (d * ideal_sep));
                }
            }

            Vec2 desired_move{0.f, 0.f};

            // A) Safe-Zone Storm Urgency (overrides bridge hesitation!)
            float euclid_zone_d = dist(u.pos, obs.zone_center);
            float path_zone_d = ff_zone.at_pos(u.pos);
            float eff_zone_r = obs.zone_radius;
            if (obs.tick >= 440) {
                float future_t = std::min(1600.f, (float)obs.tick + 45.f);
                if (future_t >= 500.f) eff_zone_r = 74.0f - (74.0f - 12.0f) * ((future_t - 500.f) / 1100.f);
            }
            bool storm_urgent = (euclid_zone_d > eff_zone_r - 2.5f ||
                                 (obs.tick >= 460 && path_zone_d < INF_F * 0.5f && path_zone_d > eff_zone_r * 1.15f));
            if (storm_urgent) {
                float urgency = (euclid_zone_d > obs.zone_radius - 1.0f) ? 5.5f : 3.0f;
                desired_move = desired_move + ff_zone.flow_dir(map, u.pos) * urgency;
            }

            // B) Role-Specific Target & Constant-Radius Lateral Corner-Peeking Positioning
            if (u.cls == UnitClass::SCOUT && scout_wt_goal[idx] != -1) {
                const auto& tw = obs.towers[scout_wt_goal[idx]];
                float dtw = dist(u.pos, tw.pos);
                if (dtw > 3.2f) desired_move = desired_move + ff_towers.flow_dir(map, u.pos) * 2.4f;
                else {
                    Vec2 tang{-(u.pos.y - tw.pos.y), (u.pos.x - tw.pos.x)};
                    desired_move = desired_move + (tw.pos - u.pos) * 0.35f + tang.norm() * 0.65f;
                }
            } else if (u.cls == UnitClass::MELEE) {
                // Cohesive Vanguard Shield-Wall (8.4u leash; 10.6u for 2 cliff-hunters ONLY on high-cliff maps!)
                bool is_cliff_hunter = (topo.cliff_exposure > 0.20f && alive_melee >= 8 && (u.id % 5 == 0));
                float max_leash = is_cliff_hunter ? 10.6f : 8.4f;
                float my_flow_d = ff_combat.at_pos(u.pos);
                bool overwhelming_lead = (n >= total_tracked_enemies + 12 && total_tracked_enemies > 0);
                bool too_far_ahead = (ranged_cnt >= 5 && !overwhelming_lead &&
                                      (ranged_core_enemy_flow_d - my_flow_d > max_leash) &&
                                      dist(u.pos, ranged_core) > max_leash + 0.6f);

                int diver_ei = -1;
                float diver_d = 9.5f;
                for (int ei = 0; ei < ne; ++ei) {
                    if (enemies[ei].cls == UnitClass::MELEE && enemies[ei].is_live) {
                        float dr = dist(enemies[ei].pos_now, ranged_core);
                        if (dr < diver_d && dist(u.pos, enemies[ei].pos_now) < 11.0f) {
                            diver_d = dr;
                            diver_ei = ei;
                        }
                    }
                }

                // Contest/capture nearby unowned Watchtowers with 260-HP Melee ONLY when wide-open safe from cliffs!
                Vec2 wt_pull{0.f, 0.f};
                for (const auto& tw : obs.towers) {
                    if (tw.is_watchtower && tw.owner != obs.team &&
                        dist(u.pos, tw.pos) <= 7.0f && dist(tw.pos, ranged_core) <= 15.5f &&
                        topo.cliff_d(tw.pos) >= 6.2f && topo.cliff_d(u.pos) >= 5.6f) {
                        wt_pull = (tw.pos - u.pos).norm() * 0.85f;
                        break;
                    }
                }

                if (diver_ei != -1 && (u.id % 2 == 0)) {
                    desired_move = desired_move + (enemies[diver_ei].pos_now - u.pos).norm() * 2.2f;
                } else if (too_far_ahead) {
                    if (ranged_core_enemy_flow_d - my_flow_d > max_leash + 3.0f) {
                        desired_move = desired_move + (ranged_core - u.pos).norm() * 1.45f + wt_pull;
                    } else {
                        Vec2 fdir = ff_combat.flow_dir(map, u.pos);
                        int phase = ((obs.tick + u.id * 7) / 8) & 1;
                        desired_move = desired_move + Vec2{phase ? -fdir.y : fdir.y, phase ? fdir.x : -fdir.x} * 0.9f + wt_pull;
                    }
                } else if (nearest_e != -1 && local_enemies_16 >= local_allies_16 + 4 && dist(u.pos, ranged_core) > 9.5f) {
                    desired_move = desired_move + (ranged_core - u.pos).norm() * 1.9f;
                } else {
                    desired_move = desired_move + ff_combat.flow_dir(map, u.pos) * 1.92f + wt_pull;
                }
            } else if (nearest_e == -1 || nearest_ed > 22.0f) {
                // Prevent 6.6-speed combat Scouts from outrunning our 4.4-speed Ranged Core & walking into 18u enemy Fire first!
                float my_flow_d = ff_combat.at_pos(u.pos);
                if (u.cls == UnitClass::SCOUT && ranged_cnt >= 5 &&
                    (ranged_core_enemy_flow_d - my_flow_d > 5.2f) && dist(u.pos, ranged_core) > 7.5f) {
                    desired_move = desired_move + (ranged_core - u.pos).norm() * 1.1f;
                } else {
                    desired_move = desired_move + ff_combat.flow_dir(map, u.pos) * 1.70f;
                }
            } else {
                const auto& ne_obj = enemies[nearest_e];
                Vec2 to_enemy = (ne_obj.pos_now - u.pos).norm();
                Vec2 flow_to_e = ff_combat.flow_dir(map, u.pos);
                if (flow_to_e.len2() < 0.01f) flow_to_e = to_enemy;

                if (local_enemies_16 >= local_allies_16 + 4 && dist(u.pos, ranged_core) > 9.0f) {
                    desired_move = desired_move + (ranged_core - u.pos).norm() * 2.2f;
                } else {
                    float want_min = 10.5f, want_max = 13.0f;
                    if (u.cls == UnitClass::SCOUT) {
                        // Smart Hybrid Scout Positioning:
                        // - Last 3 Scouts (or wounded <82 HP): unkillable 14.0..16.5u VIP 19u-vision Spotters!
                        // - Healthy extra Scouts (>3 alive): step to 11.2..12.3u to execute wounded enemies (<45 HP)
                        //   or snipe enemy temp towers, or skirmish when not staring into a heavycharging Fire wall;
                        //   otherwise hover safely at 12.6..14.5u behind our Melee shield wall!
                        bool execution_avail = false;
                        for (int ei = 0; ei < ne; ++ei) {
                            if (enemies[ei].is_live && enemies[ei].hp <= 46.f && dist(u.pos, enemies[ei].pos_now) <= 14.5f) {
                                execution_avail = true; break;
                            }
                        }
                        for (const auto* tw : enemy_temp_towers) {
                            if (dist(u.pos, tw->pos) <= 14.5f) { execution_avail = true; break; }
                        }
                        if (alive_scouts <= 3 || u.hp < 82.f) {
                            want_min = 14.0f; want_max = 16.5f;
                        } else if (execution_avail || local_enemies_16 <= 6 || !enemy_fire_charging_on_me) {
                            want_min = 11.0f; want_max = 12.3f;
                        } else {
                            want_min = 12.8f; want_max = 14.8f;
                        }
                    } else if (u.cls == UnitClass::FIRE) {
                        if (!has_vision_eyes && !u.in_network) {
                            want_min = 6.8f; want_max = 7.9f;
                        } else {
                            bool long_mode = (u.charge_ticks >= 5 || u.atk_cd <= 2.0f);
                            want_min = long_mode ? 13.2f : 14.8f;
                            want_max = long_mode ? 17.3f : 18.0f;
                        }
                    } else if (u.cls == UnitClass::ICE) {
                        if (!has_vision_eyes && !u.in_network) {
                            want_min = 6.5f; want_max = 7.9f;
                        } else {
                            want_min = (u.atk_cd > 4.0f) ? 12.8f : 11.2f;
                            want_max = 15.5f;
                        }
                    } else if (u.cls == UnitClass::WATER) {
                        bool rdy = (u.atk_cd <= 3.0f);
                        if (!has_vision_eyes && !u.in_network && rdy) {
                            want_min = 6.8f; want_max = 8.2f;
                        } else {
                            want_min = rdy ? 7.8f : 11.6f;
                            want_max = rdy ? 10.4f : 14.0f;
                        }
                    }

                    // Anti-Melt self-preservation: pull back if tagged with ICE aura while enemy Fire charges!
                    if (u.aura == Element::ICE && enemy_fire_charging_on_me) {
                        want_min += 2.0f;
                        want_max += 1.6f;
                    }

                    if (nearest_ed < want_min) {
                        // NEVER walk into ambush range around a pillar — back up to full sniper stand-off distance!
                        float k_urg = clampf((want_min - nearest_ed) * 0.48f + 0.85f, 0.85f, 2.9f);
                        desired_move = desired_move - to_enemy * k_urg;
                        if (dist(u.pos, ranged_core) > 7.5f) {
                            desired_move = desired_move + (ranged_core - u.pos).norm() * 0.88f;
                        }
                    } else if (nearest_ed > want_max) {
                        desired_move = desired_move + flow_to_e * 1.55f;
                    } else {
                        // At ideal sniper stand-off radius [want_min .. want_max]!
                        if ((u.cls == UnitClass::FIRE || u.cls == UnitClass::SCOUT || u.cls == UnitClass::WATER) &&
                            !has_los(map, u.pos, ne_obj.pos_now)) {
                            // CONSTANT-RADIUS LATERAL SNIPER PEEK!
                            // Test +perp vs -perp at the same safe stand-off radius to peek past the pillar!
                            Vec2 p_left{-to_enemy.y, to_enemy.x};
                            Vec2 p_right{to_enemy.y, -to_enemy.x};
                            bool los_l = is_open_pos(map, u.pos + p_left * 2.2f, 0.40f) &&
                                         has_los(map, u.pos + p_left * 2.4f, ne_obj.pos_now);
                            bool los_r = is_open_pos(map, u.pos + p_right * 2.2f, 0.40f) &&
                                         has_los(map, u.pos + p_right * 2.4f, ne_obj.pos_now);
                            if (los_l && !los_r) desired_move = desired_move + p_left * 1.45f;
                            else if (los_r && !los_l) desired_move = desired_move + p_right * 1.45f;
                            else desired_move = desired_move + flow_to_e * 1.30f;
                        } else if (u.cls == UnitClass::ICE && has_los(map, u.pos, ne_obj.pos_now)) {
                            int ux = std::clamp((int)u.pos.x, 2, MAP_W - 3);
                            int uy = std::clamp((int)u.pos.y, 2, MAP_H - 3);
                            for (int dy = -2; dy <= 2; ++dy) {
                                for (int dx = -2; dx <= 2; ++dx) {
                                    int cid = cell_idx(ux + dx, uy + dy);
                                    if (map.tiles[cid] == Tile::OPEN && topo.near_wall_cover[cid]) {
                                        Vec2 cp = cell_center(ux + dx, uy + dy);
                                        if (!has_los(map, cp, ne_obj.pos_now) && dist(cp, ne_obj.pos_now) <= 15.6f) {
                                            desired_move = desired_move + (cp - u.pos).norm() * 0.98f;
                                            dy = 3; break;
                                        }
                                    }
                                }
                            }
                        }
                        if (topo.cliff_d(u.pos) > 5.2f) {
                            int phase = ((obs.tick + u.id * 5) / 6) & 1;
                            float sign = phase ? 1.0f : -1.0f;
                            desired_move = desired_move + Vec2{-to_enemy.y * sign, to_enemy.x * sign} * 0.88f;
                        }
                    }

                    if (nearest_melee_d < 9.0f) {
                        desired_move = desired_move + (u.pos - nearest_melee_pos).norm() * ((9.5f - nearest_melee_d) * 0.50f);
                    }
                }
            }

            // C) Enemy Hidden-Direction Sprayer Evasion
            for (const auto& sp : enemy_sprayers) {
                Vec2 rel = u.pos - sp.pos;
                float d = rel.len();
                if (d < 11.4f && (d < 0.5f || has_los(map, sp.pos, u.pos))) {
                    if (d < 2.8f) {
                        desired_move = desired_move - sp.inferred_dir * 4.0f;
                    } else {
                        Vec2 rdir = rel * (1.0f / d);
                        if (dot(rdir, sp.inferred_dir) > 0.65f) {
                            Vec2 p1{-sp.inferred_dir.y, sp.inferred_dir.x};
                            Vec2 p2{sp.inferred_dir.y, -sp.inferred_dir.x};
                            Vec2 lat = (dot(rdir, p1) >= 0.f) ? p1 : p2;
                            if (trace_knockback(map, u.pos, lat, 2.8f) == 2) lat = lat * -1.0f;
                            desired_move = desired_move + lat * 3.6f;
                        }
                    }
                }
            }

            desired_move = desired_move + sep_force * 1.25f;

            // D) STORM-SAFE & DISTANCE-GATED 16-DIRECTION CLIFF-BARRIER STEERING!
            {
                float want_mag = desired_move.len();
                Vec2 want_dir = (want_mag > 1e-4f) ? (desired_move * (1.0f / want_mag)) : Vec2{0.f, 0.f};
                bool on_cbridge = topo.on_cliff_bridge(u.pos);
                float cur_cd = topo.cliff_d(u.pos);

                // CRITICAL: ONLY activate cliff barrier when an enemy is actually within 22.5u AND storm isn't forcing a bridge crossing!
                bool cliff_threat_active = (!storm_urgent && (nearest_ed < 22.5f || nearest_melee_d < 19.5f));
                float safe_margin = (opp_has_melee && nearest_ed < 22.5f) ? 5.1f : 3.4f;

                if (!on_cbridge && cliff_threat_active && cur_cd < safe_margin - 0.2f && want_mag < 1.5f) {
                    want_dir = topo.cliff_v(u.pos) * -1.0f;
                    want_mag = 2.5f;
                }

                if (want_mag > 1e-4f) {
                    Vec2 best_dir{0.f, 0.f};
                    float best_u = -1e9f;

                    for (int a = 0; a < 16; ++a) {
                        float ang = (a == 0) ? std::atan2(want_dir.y, want_dir.x)
                                             : (a * (2.0f * PI_F / 16.0f));
                        Vec2 cand{std::cos(ang), std::sin(ang)};
                        Vec2 p_step = u.pos + cand * 0.75f;
                        if (!is_open_pos(map, p_step, 0.41f)) continue;

                        Vec2 p_look = is_open_pos(map, u.pos + cand * 1.85f, 0.40f)
                                      ? (u.pos + cand * 1.85f) : p_step;
                        float look_cd = topo.cliff_d(p_look);

                        float util = dot(cand, want_dir) * std::min(4.5f, want_mag);

                        if (on_cbridge || topo.on_cliff_bridge(p_look)) {
                            // True CLIFF-CLIFF narrow bridge: march smoothly down the safe centerline!
                            if (!storm_urgent && look_cd < cur_cd - 0.15f) util -= (cur_cd - look_cd) * 1.8f;
                            util += std::min(2.4f, look_cd) * 0.45f;
                        } else if (cliff_threat_active && look_cd < safe_margin) {
                            // Open ground or WALL-CLIFF canyon in combat: hug the safe WALL / open side!
                            float pen = (safe_margin - look_cd);
                            if (look_cd < cur_cd) util -= pen * pen * 3.9f + pen * 4.5f;
                            else util -= pen * 1.6f;
                        }

                        if (!storm_urgent && (p_look.x < 4.5f || p_look.x > MAP_W - 4.5f || p_look.y < 4.5f || p_look.y > MAP_H - 4.5f)) {
                            util -= 1.8f;
                        }

                        if (util > best_u) {
                            best_u = util;
                            best_dir = cand;
                        }
                    }
                    plan.move_dir = best_dir;
                }
            }

            // ==================== Per-Class Skill & Attack Evaluation ====================

            // -------------------- 1. MELEE --------------------
            if (u.cls == UnitClass::MELEE) {
                auto eval_push_at = [&](Vec2 p_from, Vec2& best_pdir) -> float {
                    float best_sc = 0.f;
                    best_pdir = {1.f, 0.f};
                    bool any_near = false;
                    for (int ei = 0; ei < ne; ++ei) {
                        if (enemies[ei].age <= 5 && dist2(p_from, enemies[ei].pos_now) <= 3.9f * 3.9f) {
                            any_near = true; break;
                        }
                    }
                    if (!any_near) return 0.f;

                    for (int a = 0; a < 24; ++a) {
                        float ang = a * (2.0f * PI_F / 24.0f);
                        Vec2 pdir{std::cos(ang), std::sin(ang)};
                        float sc = 0.f;
                        int hits = 0;
                        for (int ei = 0; ei < ne; ++ei) {
                            const auto& e = enemies[ei];
                            if (e.age > 5) continue;
                            if (!in_push_cone(map, p_from, e.pos_now, pdir)) continue;
                            hits++;
                            int kb_res = trace_knockback(map, e.pos_now, pdir, PUSH_DISTANCE);
                            if (kb_res == 2) {
                                sc += 340.0f + e.hp * 0.6f;
                            } else {
                                sc += 18.0f;
                                if (kb_res == 1) sc += 32.0f;
                                if (e.cls == UnitClass::FIRE && e.charge_ticks >= 3) sc += 48.0f;
                                Vec2 to_ranged = (ranged_core - e.pos_now).norm();
                                if (e.cls == UnitClass::MELEE && dist(e.pos_now, ranged_core) < 12.5f) {
                                    sc += dot(pdir, to_ranged * -1.0f) * 28.0f;
                                } else {
                                    sc += dot(pdir, to_ranged) * 28.0f;
                                }
                            }
                        }
                        if (hits >= 2) sc += hits * 12.0f;
                        if (sc > best_sc) { best_sc = sc; best_pdir = pdir; }
                    }
                    return best_sc;
                };

                if (u.push_cd == 0) {
                    Vec2 best_pdir{};
                    float p_sc = eval_push_at(u.pos, best_pdir);
                    if (p_sc >= 54.0f) {
                        plan.locked = true;
                        plan.immediate_cmd.type = CmdType::PUSH;
                        plan.immediate_cmd.dx = best_pdir.x;
                        plan.immediate_cmd.dy = best_pdir.y;
                        return;
                    }
                }

                bool can_dash = (u.dash_cd == 0 || u.dash_recast_timer > 0);
                if (can_dash) {
                    if (u.dash_recast_timer > 0 &&
                        (u.hp < 115.f || u.push_cd > 55 || (topo.cliff_d(u.pos) < 4.0f && nearest_melee_d < 8.5f))) {
                        Vec2 esc_dir = (ranged_core - u.pos).norm();
                        Vec2 best_d{0.f, 0.f};
                        float best_esc = -1e9f;
                        for (int a = 0; a < 16; ++a) {
                            float ang = a * (2.0f * PI_F / 16.0f);
                            Vec2 ddir{std::cos(ang), std::sin(ang)};
                            Vec2 land = simulate_dash(map, u.pos, ddir);
                            if (dist(land, u.pos) < 3.0f) continue;
                            float esc_sc = dot(ddir, esc_dir) * 26.0f + std::min(6.0f, topo.cliff_d(land)) * 6.5f;
                            if (u.push_cd == 0) {
                                Vec2 dummy{};
                                float psc = eval_push_at(land, dummy);
                                if (psc >= 300.0f) esc_sc = psc + 100.0f;
                            }
                            if (esc_sc > best_esc) { best_esc = esc_sc; best_d = ddir; }
                        }
                        if (best_esc > 15.0f && (u.hp < 115.f || u.push_cd > 64 || best_esc >= 360.f || u.dash_recast_timer <= 4)) {
                            plan.locked = true;
                            plan.immediate_cmd.type = CmdType::DASH;
                            plan.immediate_cmd.dx = best_d.x;
                            plan.immediate_cmd.dy = best_d.y;
                            return;
                        }
                    }

                    Vec2 best_ddir{0.f, 0.f};
                    float best_dsc = 0.f;

                    for (int a = 0; a < 16; ++a) {
                        float ang = a * (2.0f * PI_F / 16.0f);
                        Vec2 ddir{std::cos(ang), std::sin(ang)};
                        Vec2 land1 = simulate_dash(map, u.pos, ddir);
                        if (dist(u.pos, land1) < 3.2f) continue;
                        if (dist(land1, obs.zone_center) > obs.zone_radius - 1.5f) continue;

                        float land_cliff = topo.cliff_d(land1);
                        float sc = 0.f;

                        if (u.push_cd <= 1) {
                            Vec2 dummy{};
                            float p1_sc = eval_push_at(land1, dummy);
                            if (p1_sc >= 300.0f) {
                                sc = std::max(sc, p1_sc + (u.dash_cd == 0 ? 55.0f : 0.f));
                            } else if (p1_sc >= 78.0f && land_cliff > 4.3f && dist(land1, ranged_core) <= 15.5f) {
                                sc = std::max(sc, p1_sc);
                            }

                            if (u.dash_cd == 0 && sc < 300.0f) {
                                for (int b = -2; b <= 2; ++b) {
                                    float ang2 = ang + b * 0.32f;
                                    Vec2 ddir2{std::cos(ang2), std::sin(ang2)};
                                    Vec2 land2 = simulate_dash(map, land1, ddir2);
                                    if (dist(land1, land2) < 3.5f) continue;
                                    if (dist(land2, obs.zone_center) > obs.zone_radius - 2.0f) continue;
                                    float p2_sc = eval_push_at(land2, dummy);
                                    if (p2_sc >= 600.0f || (p2_sc >= 320.0f && dist(land2, ranged_core) <= 23.5f)) {
                                        sc = std::max(sc, p2_sc * 0.93f);
                                    }
                                }
                            }
                        }

                        if (sc < 120.0f && land_cliff >= 4.5f && dist(land1, ranged_core) <= 15.5f) {
                            int ene_at_land = 0;
                            float best_prey = 0.f;
                            for (int ei = 0; ei < ne; ++ei) {
                                const auto& e = enemies[ei];
                                if (!e.is_live) continue;
                                float dl = dist(land1, e.pos_now);
                                if (dl <= 8.0f) ene_at_land++;
                                if (dl <= 2.6f && dist(u.pos, e.pos_now) > 4.0f) {
                                    float pv = 0.f;
                                    if (e.cls == UnitClass::ICE) pv = 98.0f;
                                    else if (e.cls == UnitClass::FIRE) pv = 90.0f;
                                    else if (e.cls == UnitClass::SCOUT) pv = 78.0f;
                                    else if (e.hp < 75.f) pv = 85.0f;
                                    if (e.hp < 65.f) pv += 30.0f;
                                    best_prey = std::max(best_prey, pv);
                                }
                            }
                            if (best_prey > 0.f && ene_at_land <= local_allies_16 && u.hp >= 155.f) {
                                sc = std::max(sc, best_prey);
                            }
                        }

                        if (sc > best_dsc) { best_dsc = sc; best_ddir = ddir; }
                    }

                    if (best_dsc >= 84.0f) {
                        plan.locked = true;
                        plan.immediate_cmd.type = CmdType::DASH;
                        plan.immediate_cmd.dx = best_ddir.x;
                        plan.immediate_cmd.dy = best_ddir.y;
                        return;
                    }
                }

                if (u.atk_cd <= 0.f) {
                    auto add_cand = [&](const TargetOption& opt) {
                        if (plan.num_targets < 4) plan.top_targets[plan.num_targets++] = opt;
                        else {
                            int w = 0;
                            for (int k = 1; k < 4; ++k) if (plan.top_targets[k].score < plan.top_targets[w].score) w = k;
                            if (opt.score > plan.top_targets[w].score) plan.top_targets[w] = opt;
                        }
                    };
                    for (int ei = 0; ei < ne; ++ei) {
                        const auto& e = enemies[ei];
                        if (!e.is_live) continue;
                        if (dist(u.pos, e.raw_pos) <= 3.05f || dist(u.pos, e.pos_now) <= 2.95f) {
                            TargetOption opt;
                            opt.enemy_idx = ei;
                            opt.aim_pt = e.pos_now;
                            opt.est_dmg = 30.0f;
                            opt.score = 100.0f + (1.0f - e.hp / e.max_hp) * 60.0f;
                            if (e.hp <= 30.f) opt.score += 80.0f;
                            if (e.cls == UnitClass::FIRE || e.cls == UnitClass::ICE) opt.score += 25.0f;
                            add_cand(opt);
                        }
                    }
                }
                return;
            }

            // -------------------- 2. WATER --------------------
            if (u.cls == UnitClass::WATER) {
                if (u.atk_cd <= 0.f && u.water_channel_ticks == 0) {
                    bool any_reach = false;
                    for (int ei = 0; ei < ne; ++ei) {
                        if (enemies[ei].age <= 8 && dist2(u.pos, enemies[ei].pos_water) <= 11.5f * 11.5f) {
                            any_reach = true; break;
                        }
                    }
                    if (any_reach) {
                        std::vector<Vec2> ally_dirs;
                        for (const auto& sp : obs.sprayers) {
                            if (sp.team == obs.team && sp.dir_known && dist(sp.pos, u.pos) <= 5.5f) {
                                ally_dirs.push_back(Vec2{sp.dx, sp.dy}.norm());
                            }
                        }

                        float best_wsc = 0.f;
                        Vec2 best_wdir{1.f, 0.f};
                        for (int a = 0; a < 36; ++a) {
                            float ang = a * (2.0f * PI_F / 36.0f);
                            Vec2 wdir{std::cos(ang), std::sin(ang)};
                            float sc = 0.f;
                            int hits = 0;
                            for (int ei = 0; ei < ne; ++ei) {
                                const auto& e = enemies[ei];
                                if (e.age > 8) continue;
                                Vec2 diff = e.pos_water - u.pos;
                                float d = diff.len();
                                if (d < 0.2f || d > 10.85f) continue;
                                if (dot(diff * (1.0f / d), wdir) < 0.858f) continue;
                                if (!has_los(map, u.pos, e.pos_water)) continue;

                                hits++;
                                float hval = 22.0f;
                                if (trace_knockback(map, e.pos_water, diff * (1.0f / d), 1.4f) == 2) hval += 270.0f;
                                if (e.aura == Element::ICE && e.freeze_timer == 0) hval += 64.0f;
                                else if (e.aura == Element::NONE && e.freeze_timer == 0) hval += 17.0f;
                                if (e.cls == UnitClass::MELEE && d <= 8.0f) hval += 36.0f;
                                if (!e.is_live) hval *= 0.65f;
                                sc += hval;
                            }
                            if (hits > 0) {
                                for (Vec2 ad : ally_dirs) if (dot(wdir, ad) > 0.92f) sc *= 0.72f;
                            }
                            if (sc > best_wsc) { best_wsc = sc; best_wdir = wdir; }
                        }

                        if (best_wsc >= 22.0f) {
                            plan.locked = true;
                            plan.immediate_cmd.type = CmdType::ATTACK;
                            plan.immediate_cmd.dx = best_wdir.x;
                            plan.immediate_cmd.dy = best_wdir.y;
                            plan.immediate_cmd.tx = u.pos.x + best_wdir.x * 8.0f;
                            plan.immediate_cmd.ty = u.pos.y + best_wdir.y * 8.0f;
                            return;
                        }
                    }
                }
                return;
            }

            // -------------------- 3. ICE (WITH REAL-TIME FRIENDLY SPRAYER FREEZE SYNC!) --------------------
            if (u.cls == UnitClass::ICE) {
                if (u.atk_cd <= 0.f) {
                    std::vector<Vec2> cands;
                    cands.reserve(48);

                    auto push_clamped_cand = [&](Vec2 pt) {
                        Vec2 diff = pt - u.pos;
                        float d = diff.len();
                        if (d < 2.7f || d > 18.2f) return;
                        if (d < 5.02f) pt = u.pos + diff * (5.02f / std::max(0.1f, d));
                        else if (d > 15.98f) pt = u.pos + diff * (15.98f / d);
                        pt.x = clampf(pt.x, 1.5f, MAP_W - 1.5f);
                        pt.y = clampf(pt.y, 1.5f, MAP_H - 1.5f);
                        cands.push_back(pt);
                    };

                    std::vector<int> near_e;
                    for (int ei = 0; ei < ne; ++ei) {
                        const auto& e = enemies[ei];
                        if (e.age > 10) continue;
                        float d = dist(u.pos, e.pos_ice);
                        if (d >= 2.7f && d <= 18.2f) {
                            near_e.push_back(ei);
                            push_clamped_cand(e.pos_ice);
                            if (topo.cliff_d(e.pos_ice) <= 2.2f) {
                                Vec2 cdir = topo.cliff_v(e.pos_ice);
                                if (trace_knockback(map, e.pos_ice, cdir, 1.8f) == 2) {
                                    push_clamped_cand(e.pos_ice - cdir * 0.72f);
                                }
                            }
                        }
                    }
                    for (size_t i = 0; i < near_e.size() && i < 16; ++i) {
                        for (size_t j = i + 1; j < near_e.size() && j < 16; ++j) {
                            Vec2 p1 = enemies[near_e[i]].pos_ice;
                            Vec2 p2 = enemies[near_e[j]].pos_ice;
                            if (dist2(p1, p2) <= 4.6f * 4.6f) push_clamped_cand((p1 + p2) * 0.5f);
                        }
                    }
                    for (const auto* tw : enemy_temp_towers) {
                        float d = dist(u.pos, tw->pos);
                        if (d >= 3.0f && d <= 18.0f) push_clamped_cand(tw->pos);
                    }

                    auto add_cand = [&](const TargetOption& opt) {
                        if (plan.num_targets < 4) plan.top_targets[plan.num_targets++] = opt;
                        else {
                            int w = 0;
                            for (int k = 1; k < 4; ++k) if (plan.top_targets[k].score < plan.top_targets[w].score) w = k;
                            if (opt.score > plan.top_targets[w].score) plan.top_targets[w] = opt;
                        }
                    };

                    for (Vec2 pt : cands) {
                        float sc = 0.f;
                        int primary_ei = -1;
                        float best_sub = -1.f;
                        float primary_dmg = 0.f;
                        bool cliff_k = false;

                        for (int ei : near_e) {
                            const auto& e = enemies[ei];
                            Vec2 diff = e.pos_ice - pt;
                            float r = diff.len();
                            if (r > 2.38f) continue;
                            float dmg = 22.0f - (22.0f - 9.0f) * (r / 2.4f);
                            float mult = (e.aura == Element::FIRE) ? 1.5f : 1.0f;
                            float eff_dmg = dmg * mult;
                            float sub = eff_dmg * 1.3f;

                            if (r > 0.08f && r < 1.28f) {
                                if (trace_knockback(map, e.pos_ice, diff * (1.0f / r), 1.8f) == 2) {
                                    sub += 290.0f;
                                    cliff_k = true;
                                }
                            }
                            // Current WATER aura OR incoming real-time friendly sprayer blast -> INSTANT AOE FREEZE!!
                            if ((e.aura == Element::WATER || e.incoming_friendly_water) && e.freeze_timer == 0) {
                                sub += 72.0f;
                                if (e.cls == UnitClass::FIRE && e.charge_ticks > 0) sub += 35.0f;
                                if (e.cls == UnitClass::MELEE) sub += 24.0f;
                            } else if (e.aura == Element::FIRE) sub += 24.0f;
                            else if (e.aura == Element::NONE && e.freeze_timer == 0) sub += 25.0f;
                            else sub -= 5.0f;

                            if (e.hp <= eff_dmg) sub += 50.0f;
                            if (!e.is_live) sub *= 0.65f;

                            sc += sub;
                            if (sub > best_sub) { best_sub = sub; primary_ei = ei; primary_dmg = eff_dmg; }
                        }
                        for (int ti = 0; ti < (int)enemy_temp_towers.size(); ++ti) {
                            if (dist(enemy_temp_towers[ti]->pos, pt) <= 2.3f) {
                                sc += 34.0f;
                                if (primary_ei == -1) { primary_ei = -1 - ti; primary_dmg = 20.0f; }
                            }
                        }
                        if (sc >= 17.0f) {
                            TargetOption opt;
                            opt.enemy_idx = primary_ei;
                            opt.aim_pt = pt;
                            opt.score = sc;
                            opt.est_dmg = primary_dmg;
                            opt.cliff_lethal = cliff_k;
                            add_cand(opt);
                        }
                    }
                }
                return;
            }

            // -------------------- 4. FIRE (WITH FROZEN 2.0x SHATTER-MELT + LANCHESTER FOCUS!) --------------------
            if (u.cls == UnitClass::FIRE) {
                if (u.atk_cd > 0.f) return;

                float charge_ratio = clampf((float)u.charge_ticks / 15.0f, 0.f, 1.0f);
                float cur_range = 10.0f + 8.0f * charge_ratio;
                float cur_base_dmg = 20.0f + 26.0f * charge_ratio;
                bool has_kb = (u.charge_ticks >= 12);

                auto add_cand = [&](const TargetOption& opt) {
                    if (plan.num_targets < 4) plan.top_targets[plan.num_targets++] = opt;
                    else {
                        int w = 0;
                        for (int k = 1; k < 4; ++k) if (plan.top_targets[k].score < plan.top_targets[w].score) w = k;
                        if (opt.score > plan.top_targets[w].score) plan.top_targets[w] = opt;
                    }
                };

                bool live_enemy_in_22 = false;
                // Game-Theoretic Dominant Fire Release Schedule:
                //   - Quick-draw at 12 ticks if enemy Fire is charging at us inside 16.3u or Melee < 6.8u or we are low HP!
                //   - Hold to 14 ticks if an iced/frozen 82..92 HP target can be 1-shot by waiting 1 tick!
                //   - Hold to 14-15 ticks if nearest target is at 16.8..18.0u sniper range!
                //   - Standard optimal release at 13 ticks!
                bool quick_draw = ((enemy_fire_charging_on_me && nearest_ed <= 16.3f) ||
                                   nearest_melee_d < 6.8f || u.hp < 58.f);
                bool ready_to_release = (u.charge_ticks >= (quick_draw ? 12 : 13));

                // Check if holding 1 extra tick (from 13 -> 14) unlocks a 1-shot Melt kill on an 85..90 HP target safely!
                bool hold_one_tick_for_oneshot = false;
                if (!quick_draw && u.charge_ticks == 13) {
                    for (int ei = 0; ei < ne; ++ei) {
                        const auto& e = enemies[ei];
                        if (!e.is_live) continue;
                        if ((e.aura == Element::ICE || e.freeze_timer >= 3) && e.hp > 85.0f && e.hp <= 91.5f) {
                            float d = dist(u.pos, e.pos_now);
                            if (d <= 17.3f && has_los(map, u.pos, e.pos_now)) {
                                hold_one_tick_for_oneshot = true;
                                break;
                            }
                        }
                    }
                    if (hold_one_tick_for_oneshot) ready_to_release = false;
                }

                for (int ei = 0; ei < ne; ++ei) {
                    const auto& e = enemies[ei];
                    int max_allowed_age = (u.charge_ticks >= 12) ? 8 : 4;
                    if (e.age > max_allowed_age) continue;

                    float raw_d = dist(u.pos, e.pos_now);
                    if (e.is_live && raw_d <= 22.5f) live_enemy_in_22 = true;

                    float flight_t = raw_d / 3.2f;
                    float damp = (e.freeze_timer > 0) ? 0.0f : (e.is_live ? 0.78f : 0.50f);
                    Vec2 aim = (e.freeze_timer > 0) ? e.raw_pos : tracker[e.id].predict(map, obs.tick, flight_t, damp);
                    float d = dist(u.pos, aim);
                    if (d > cur_range - 0.15f) continue;
                    if (!has_los(map, u.pos, aim)) continue;

                    // BOTH Element::ICE AND Frozen (`freeze_timer > 0`) trigger 2.0x MELT!
                    bool is_melt = (e.aura == Element::ICE || e.freeze_timer > 0);
                    float mult = is_melt ? 2.0f : ((e.aura == Element::WATER) ? 1.5f : 1.0f);
                    float dmg = cur_base_dmg * mult;

                    bool cliff_kill = false;
                    if (has_kb && d > 0.2f) {
                        if (trace_knockback(map, aim, (aim - u.pos) * (1.0f / d), 2.5f) == 2) cliff_kill = true;
                    }

                    bool urgent_shatter = (u.charge_ticks >= 12 && (e.hp <= dmg || (e.freeze_timer > 0 && e.freeze_timer <= 3)));
                    bool instant_kill = (e.is_live && e.hp <= dmg && (u.charge_ticks >= 5 || d <= 9.8f));
                    if (!ready_to_release && !urgent_shatter && !cliff_kill && !instant_kill) continue;

                    float missing_pct = 1.0f - clampf(e.hp / e.max_hp, 0.f, 1.f);
                    TargetOption opt;
                    opt.enemy_idx = ei;
                    opt.aim_pt = aim;
                    opt.est_dmg = dmg;
                    opt.uses_melt_or_vap = (mult > 1.1f);
                    opt.cliff_lethal = cliff_kill;
                    opt.score = dmg * 1.50f + missing_pct * 48.0f;
                    if (cliff_kill) opt.score += 350.0f;
                    if (is_melt) opt.score += 72.0f;
                    if (e.freeze_timer > 0) opt.score += 38.0f;
                    if (e.aura == Element::WATER) opt.score += 35.0f;
                    if (e.hp <= dmg) opt.score += 90.0f;
                    if (e.cls == UnitClass::FIRE || e.cls == UnitClass::ICE || e.cls == UnitClass::SCOUT) opt.score += 20.0f;
                    if (!e.is_live) opt.score *= 0.72f;
                    add_cand(opt);
                }

                if (u.charge_ticks >= 12) {
                    for (int ti = 0; ti < (int)enemy_temp_towers.size(); ++ti) {
                        const auto* tw = enemy_temp_towers[ti];
                        float d = dist(u.pos, tw->pos);
                        if (d <= cur_range - 0.15f && has_los(map, u.pos, tw->pos)) {
                            TargetOption opt;
                            opt.enemy_idx = -1 - ti;
                            opt.aim_pt = tw->pos;
                            opt.est_dmg = cur_base_dmg;
                            opt.score = 52.0f + (120.f - tw->hp) * 0.3f;
                            add_cand(opt);
                        }
                    }
                }

                bool melee_panic = (nearest_melee_d < 5.5f && u.charge_ticks < 6);
                bool full_charge_no_los = (u.charge_ticks >= 15 && plan.num_targets == 0 && (!live_enemy_in_22 || nearest_ed > 18.5f));
                if (plan.num_targets == 0 && live_enemy_in_22 && !storm_urgent && !melee_panic && !full_charge_no_los) {
                    plan.fire_wants_charge = true;
                } else if (u.charge_ticks > 0 && u.charge_ticks < 15 && live_enemy_in_22 && !storm_urgent && !melee_panic) {
                    plan.fire_wants_charge = true;
                }
                return;
            }

            // -------------------- 5. SCOUT --------------------
            if (u.cls == UnitClass::SCOUT) {
                if (u.atk_cd > 0.f) return;

                auto add_cand = [&](const TargetOption& opt) {
                    if (plan.num_targets < 4) plan.top_targets[plan.num_targets++] = opt;
                    else {
                        int w = 0;
                        for (int k = 1; k < 4; ++k) if (plan.top_targets[k].score < plan.top_targets[w].score) w = k;
                        if (opt.score > plan.top_targets[w].score) plan.top_targets[w] = opt;
                    }
                };

                for (int ei = 0; ei < ne; ++ei) {
                    const auto& e = enemies[ei];
                    if (!e.is_live) continue;
                    float raw_d = dist(u.pos, e.pos_now);
                    if (raw_d > 13.8f) continue;
                    Vec2 aim = (e.freeze_timer > 0) ? e.raw_pos : tracker[e.id].predict(map, obs.tick, raw_d / 2.8f, 0.78f);
                    float d = dist(u.pos, aim);
                    if (d > 12.40f || !has_los(map, u.pos, aim)) continue;

                    float missing_pct = 1.0f - clampf(e.hp / e.max_hp, 0.f, 1.f);
                    TargetOption opt;
                    opt.enemy_idx = ei;
                    opt.aim_pt = aim;
                    opt.est_dmg = 17.0f;
                    opt.score = 42.0f + missing_pct * 52.0f;
                    if (e.hp <= 17.5f) opt.score += 105.0f; // Crisp execution without wasting elemental reactions!
                    if (e.freeze_timer > 0) opt.score += 20.0f;
                    if (e.cls == UnitClass::FIRE || e.cls == UnitClass::ICE || e.cls == UnitClass::SCOUT) opt.score += 16.0f;
                    add_cand(opt);
                }

                for (int ti = 0; ti < (int)enemy_temp_towers.size(); ++ti) {
                    const auto* tw = enemy_temp_towers[ti];
                    float d = dist(u.pos, tw->pos);
                    if (d <= 12.40f && has_los(map, u.pos, tw->pos)) {
                        TargetOption opt;
                        opt.enemy_idx = -1 - ti;
                        opt.aim_pt = tw->pos;
                        opt.est_dmg = 17.0f;
                        opt.score = 72.0f + (120.f - tw->hp) * 0.35f;
                        add_cand(opt);
                    }
                }
            }
        });

        // 5. Sequential Anti-Overkill & Elemental Reaction Aura-Spreading Coordinator
        std::vector<float> pending_dmg(ne, 0.f);
        std::vector<uint8_t> reaction_claimed(ne, 0);
        std::vector<uint8_t> ice_targeted(ne, 0);
        std::vector<float> tower_pending_dmg(enemy_temp_towers.size(), 0.f);

        static constexpr UnitClass ORDER[4] = {UnitClass::ICE, UnitClass::FIRE, UnitClass::SCOUT, UnitClass::MELEE};

        std::vector<uint8_t> assigned(n, 0);
        for (int i = 0; i < n; ++i) {
            if (plans[i].locked) {
                cmds[i] = plans[i].immediate_cmd;
                assigned[i] = 1;
            }
        }

        for (UnitClass pass_cls : ORDER) {
            for (int i = 0; i < n; ++i) {
                if (assigned[i]) continue;
                const auto& u = obs.my_units[i];
                if (u.cls != pass_cls) continue;
                const auto& plan = plans[i];

                int best_k = -1;
                float best_adj_score = -1e9f;

                for (int k = 0; k < plan.num_targets; ++k) {
                    const auto& opt = plan.top_targets[k];
                    float adj = opt.score;

                    if (opt.enemy_idx >= 0) {
                        int ei = opt.enemy_idx;
                        const auto& e = enemies[ei];
                        float rem_hp = e.hp - pending_dmg[ei];
                        if (rem_hp <= -6.0f && !opt.cliff_lethal) adj -= 175.0f;
                        else if (rem_hp > 0.f && rem_hp <= opt.est_dmg) adj += 48.0f;
                        else if (pending_dmg[ei] > 0.f && rem_hp > 0.f) adj += 18.0f; // Concentrate fire until lethal!

                        if (u.cls == UnitClass::FIRE && opt.uses_melt_or_vap && reaction_claimed[ei]) adj -= 68.0f;
                        if (u.cls == UnitClass::ICE && ice_targeted[ei] >= 2 && !opt.cliff_lethal) adj -= 30.0f * ice_targeted[ei];
                    } else {
                        int ti = -1 - opt.enemy_idx;
                        if (ti >= 0 && ti < (int)enemy_temp_towers.size()) {
                            if (tower_pending_dmg[ti] >= enemy_temp_towers[ti]->hp + 15.f) adj -= 140.0f;
                        }
                    }

                    if (adj > best_adj_score) {
                        best_adj_score = adj;
                        best_k = k;
                    }
                }

                UnitCmd cmd;
                cmd.unit_id = u.id;

                if (best_k != -1 && (best_adj_score > 10.0f || (u.cls == UnitClass::FIRE && u.charge_ticks >= 15))) {
                    const auto& chosen = plan.top_targets[best_k];
                    Vec2 aim_dir = (chosen.aim_pt - u.pos).norm();

                    if (u.cls == UnitClass::FIRE) {
                        cmd.type = (u.charge_ticks > 0) ? CmdType::RELEASE : CmdType::ATTACK;
                        cmd.dx = aim_dir.x; cmd.dy = aim_dir.y;
                        cmd.tx = chosen.aim_pt.x; cmd.ty = chosen.aim_pt.y;
                        if (chosen.enemy_idx >= 0) cmd.target_id = enemies[chosen.enemy_idx].id;
                    } else if (u.cls == UnitClass::ICE) {
                        cmd.type = CmdType::ATTACK;
                        cmd.dx = aim_dir.x; cmd.dy = aim_dir.y;
                        cmd.tx = chosen.aim_pt.x; cmd.ty = chosen.aim_pt.y;
                    } else {
                        cmd.type = CmdType::ATTACK;
                        cmd.dx = aim_dir.x; cmd.dy = aim_dir.y;
                        cmd.tx = chosen.aim_pt.x; cmd.ty = chosen.aim_pt.y;
                        if (chosen.enemy_idx >= 0) cmd.target_id = enemies[chosen.enemy_idx].id;
                    }

                    if (chosen.enemy_idx >= 0) {
                        int ei = chosen.enemy_idx;
                        float hit_prob = (enemies[ei].freeze_timer > 0) ? 0.98f : 0.82f;
                        pending_dmg[ei] += chosen.est_dmg * hit_prob;
                        if (u.cls == UnitClass::FIRE && chosen.uses_melt_or_vap) reaction_claimed[ei] = 1;
                        if (u.cls == UnitClass::ICE) ice_targeted[ei]++;
                    } else {
                        int ti = -1 - chosen.enemy_idx;
                        if (ti >= 0 && ti < (int)tower_pending_dmg.size()) tower_pending_dmg[ti] += chosen.est_dmg;
                    }
                } else if (u.cls == UnitClass::FIRE && plan.fire_wants_charge) {
                    cmd.type = CmdType::CHARGE;
                    cmd.dx = plan.move_dir.x;
                    cmd.dy = plan.move_dir.y;
                } else if (plan.move_dir.len2() > 1e-4f) {
                    cmd.type = CmdType::MOVE;
                    cmd.dx = plan.move_dir.x;
                    cmd.dy = plan.move_dir.y;
                } else {
                    cmd.type = CmdType::IDLE;
                }

                cmds[i] = cmd;
                assigned[i] = 1;
            }
        }

        for (int i = 0; i < n; ++i) {
            if (assigned[i]) continue;
            UnitCmd cmd;
            cmd.unit_id = obs.my_units[i].id;
            if (plans[i].move_dir.len2() > 1e-4f) {
                cmd.type = CmdType::MOVE;
                cmd.dx = plans[i].move_dir.x;
                cmd.dy = plans[i].move_dir.y;
            } else {
                cmd.type = CmdType::IDLE;
            }
            cmds[i] = cmd;
        }

        return cmds;
    }
};

int main() {
    VanguardBot bot;
    return elemwar::run_stdio_bot(bot);
}
