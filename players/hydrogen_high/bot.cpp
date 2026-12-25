// Hydrogen High — 《元素战争·锋刃》 (Elemental War: Vanguard) V8 Bot
// Upgrades over V7:
//   1. Anti-AOE Melee Spacing (2.05u in combat) so enemy Ice boulders can't multi-splash 4 Melees for Melts
//   2. Melee Push-Cooldown Cliff Awareness: steps clear of 4.5u cliff edge whenever push_cd > 3 & enemy Melee near
//   3. Faster Dual-Scout Staggered Relay Network (allows 2 non-adjacent towers & builds earlier at tick >= 15)
//   4. Balanced Draft floor: keeps ICE >= 9 on cliff maps so our Melt/Freeze engine matches heavy-Ice opponents
//   5. Over-extension guard: low-HP Melees deep ahead of Casters retreat to screen rather than feeding Melts

#include "include/bot_sdk.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <vector>

using namespace elemwar;

namespace {

constexpr float INF_DIST = 1e6f;
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

inline Vec2 rot_vec(Vec2 v, float ang) {
    float c = std::cos(ang), s = std::sin(ang);
    return {v.x * c - v.y * s, v.x * s + v.y * c};
}

inline bool in_bounds(int x, int y) {
    return x >= 0 && x < MAP_W && y >= 0 && y < MAP_H;
}

inline bool is_open_tile(const MapData& map, int x, int y) {
    return in_bounds(x, y) && map.at(x, y) == Tile::OPEN;
}

inline bool is_clear_point(const MapData& map, Vec2 p, float margin = 0.38f) {
    static constexpr float ox[5] = {0.f, 1.f, -1.f, 0.f, 0.f};
    static constexpr float oy[5] = {0.f, 0.f, 0.f, 1.f, -1.f};
    for (int i = 0; i < 5; ++i) {
        Vec2 q{p.x + ox[i] * margin, p.y + oy[i] * margin};
        if (map.at_pos(q) != Tile::OPEN) return false;
    }
    return true;
}

inline bool has_clear_corridor(const MapData& map, Vec2 a, Vec2 b, float margin = 0.38f) {
    Vec2 d = b - a;
    float L = d.len();
    if (L < 0.25f) return is_clear_point(map, b, margin);
    Vec2 dir = d * (1.0f / L);
    Vec2 perp{-dir.y, dir.x};
    int steps = std::max(2, (int)std::ceil(L * 2.2f));
    for (int i = 1; i <= steps; ++i) {
        Vec2 p = a + d * ((float)i / (float)steps);
        if (map.at_pos(p) != Tile::OPEN) return false;
        if (margin > 0.05f) {
            if (map.at_pos(p + perp * margin) != Tile::OPEN) return false;
            if (map.at_pos(p - perp * margin) != Tile::OPEN) return false;
        }
    }
    return true;
}

struct FlowField {
    std::array<float, MAP_W * MAP_H> dist{};
    Vec2 goal{60.f, 40.f};
    bool valid = false;
};

struct MapIntel {
    bool initialized = false;
    std::array<float, MAP_W * MAP_H> cliff_dist{};
    std::array<float, MAP_W * MAP_H> wall_dist{};
    std::array<float, MAP_W * MAP_H> tile_penalty{};
    float cliff_factor = 0.f;
    float wall_factor = 0.f;
    std::vector<FlowField> watchtower_fields;
    FlowField center_field;
    FlowField opp_spawn_field;

    static void multi_source_bfs(const MapData& map, Tile target_tile, std::array<float, MAP_W * MAP_H>& out) {
        out.fill(INF_DIST);
        std::deque<int> q;
        for (int y = 0; y < MAP_H; ++y) {
            for (int x = 0; x < MAP_W; ++x) {
                if (map.at(x, y) == target_tile) {
                    int idx = y * MAP_W + x;
                    out[idx] = 0.f;
                    q.push_back(idx);
                }
            }
        }
        static constexpr int dx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
        static constexpr int dy[8] = {0, 0, 1, -1, 1, -1, 1, -1};
        static constexpr float cost[8] = {1.f, 1.f, 1.f, 1.f, 1.4142f, 1.4142f, 1.4142f, 1.4142f};
        while (!q.empty()) {
            int cur = q.front();
            q.pop_front();
            int cx = cur % MAP_W;
            int cy = cur / MAP_W;
            float cd = out[cur];
            for (int k = 0; k < 8; ++k) {
                int nx = cx + dx[k], ny = cy + dy[k];
                if (!in_bounds(nx, ny)) continue;
                int nidx = ny * MAP_W + nx;
                float nd = cd + cost[k];
                if (nd + 1e-4f < out[nidx]) {
                    out[nidx] = nd;
                    q.push_back(nidx);
                }
            }
        }
    }

    FlowField build_flow(const MapData& map, Vec2 goal, bool use_cliff_penalty = true) const {
        FlowField ff;
        ff.goal = goal;
        ff.dist.fill(INF_DIST);
        int gx = std::clamp((int)std::floor(goal.x), 0, MAP_W - 1);
        int gy = std::clamp((int)std::floor(goal.y), 0, MAP_H - 1);
        if (map.at(gx, gy) != Tile::OPEN) {
            int best_x = gx, best_y = gy;
            int best_r2 = 1000000;
            for (int r = 1; r <= 14; ++r) {
                for (int yy = std::max(1, gy - r); yy <= std::min(MAP_H - 2, gy + r); ++yy) {
                    for (int xx = std::max(1, gx - r); xx <= std::min(MAP_W - 2, gx + r); ++xx) {
                        if (map.at(xx, yy) == Tile::OPEN) {
                            int r2 = (xx - gx) * (xx - gx) + (yy - gy) * (yy - gy);
                            if (r2 < best_r2) { best_r2 = r2; best_x = xx; best_y = yy; }
                        }
                    }
                }
                if (best_r2 < 1000000) break;
            }
            gx = best_x; gy = best_y;
        }

        struct Node { float d; int idx; bool operator>(const Node& o) const { return d > o.d; } };
        std::vector<Node> heap;
        heap.reserve(2048);
        int start = gy * MAP_W + gx;
        ff.dist[start] = 0.f;
        heap.push_back({0.f, start});

        static constexpr int dx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
        static constexpr int dy[8] = {0, 0, 1, -1, 1, -1, 1, -1};
        static constexpr float step_c[8] = {1.f, 1.f, 1.f, 1.f, 1.41421f, 1.41421f, 1.41421f, 1.41421f};

        while (!heap.empty()) {
            std::pop_heap(heap.begin(), heap.end(), std::greater<Node>{});
            Node top = heap.back();
            heap.pop_back();
            if (top.d > ff.dist[top.idx] + 1e-4f) continue;
            int cx = top.idx % MAP_W;
            int cy = top.idx / MAP_W;
            for (int k = 0; k < 8; ++k) {
                int nx = cx + dx[k], ny = cy + dy[k];
                if (!is_open_tile(map, nx, ny)) continue;
                if (k >= 4) {
                    if (!is_open_tile(map, cx + dx[k], cy) || !is_open_tile(map, cx, cy + dy[k])) continue;
                }
                int nidx = ny * MAP_W + nx;
                float extra = use_cliff_penalty ? tile_penalty[nidx] : 0.f;
                float nd = top.d + step_c[k] + extra;
                if (nd + 1e-4f < ff.dist[nidx]) {
                    ff.dist[nidx] = nd;
                    heap.push_back({nd, nidx});
                    std::push_heap(heap.begin(), heap.end(), std::greater<Node>{});
                }
            }
        }
        ff.valid = true;
        return ff;
    }

    void init(const MapData& map, int my_team) {
        if (initialized) return;
        multi_source_bfs(map, Tile::CLIFF, cliff_dist);
        multi_source_bfs(map, Tile::WALL, wall_dist);

        int central_open = 0, central_cliff_adj = 0, central_wall = 0, central_total = 0;
        for (int y = 0; y < MAP_H; ++y) {
            for (int x = 0; x < MAP_W; ++x) {
                int idx = y * MAP_W + x;
                float pen = 0.f;
                if (cliff_dist[idx] <= 1.8f) pen += 2.3f;
                else if (cliff_dist[idx] <= 3.1f) pen += 1.05f;
                else if (cliff_dist[idx] <= 4.3f) pen += 0.35f;
                if (wall_dist[idx] <= 1.05f) pen += 0.22f;
                tile_penalty[idx] = pen;

                if (x >= 22 && x <= 97 && y >= 4 && y <= 75) {
                    central_total++;
                    Tile t = map.at(x, y);
                    if (t == Tile::OPEN) {
                        central_open++;
                        if (cliff_dist[idx] <= 4.6f) central_cliff_adj++;
                    } else if (t == Tile::WALL) {
                        central_wall++;
                    }
                }
            }
        }
        cliff_factor = central_open > 0 ? (float)central_cliff_adj / (float)central_open : 0.f;
        wall_factor = central_total > 0 ? (float)central_wall / (float)central_total : 0.f;

        watchtower_fields.clear();
        for (const Vec2& wt : map.watchtowers) {
            watchtower_fields.push_back(build_flow(map, wt, true));
        }
        center_field = build_flow(map, {60.f, 40.f}, true);
        Vec2 opp_sp = (my_team == 0) ? map.spawn_red : map.spawn_blue;
        opp_spawn_field = build_flow(map, opp_sp, true);
        initialized = true;
    }

    float cliff_d(Vec2 p) const {
        int x = std::clamp((int)std::floor(p.x), 0, MAP_W - 1);
        int y = std::clamp((int)std::floor(p.y), 0, MAP_H - 1);
        return cliff_dist[y * MAP_W + x];
    }

    bool has_safe_corridor(const MapData& map, Vec2 a, Vec2 b, float min_cliff_clear) const {
        Vec2 d = b - a;
        float L = d.len();
        if (L < 0.25f) return is_clear_point(map, b, 0.38f);
        Vec2 dir = d * (1.0f / L);
        Vec2 perp{-dir.y, dir.x};
        int steps = std::max(2, (int)std::ceil(L * 2.0f));
        for (int i = 1; i <= steps; ++i) {
            Vec2 p = a + d * ((float)i / (float)steps);
            if (map.at_pos(p) != Tile::OPEN) return false;
            if (map.at_pos(p + perp * 0.40f) != Tile::OPEN) return false;
            if (map.at_pos(p - perp * 0.40f) != Tile::OPEN) return false;
            if (min_cliff_clear > 0.f && cliff_d(p) < min_cliff_clear) return false;
        }
        return true;
    }

    int trace_push(const MapData& map, Vec2 pos, Vec2 dir, float push_dist) const {
        Vec2 d = dir.norm();
        int steps = std::max(4, (int)std::ceil(push_dist * 3.0f));
        for (int i = 1; i <= steps; ++i) {
            Vec2 p = pos + d * (push_dist * (float)i / (float)steps);
            Tile t = map.at_pos(p);
            if (t == Tile::CLIFF) return 2;
            if (t == Tile::WALL) return 1;
        }
        return 0;
    }

    Vec2 dash_landing(const MapData& map, Vec2 pos, Vec2 dir, float dist_max = DASH_DISTANCE) const {
        Vec2 d = dir.norm();
        Vec2 cur = pos;
        int steps = 22;
        Vec2 step = d * (dist_max / (float)steps);
        for (int i = 0; i < steps; ++i) {
            Vec2 nxt = cur + step;
            if (map.at_pos(nxt) != Tile::OPEN) break;
            cur = nxt;
        }
        return cur;
    }

    Vec2 cliff_repel_vec(const MapData& map, Vec2 pos, float radius = 4.8f) const {
        Vec2 away{0.f, 0.f};
        int ux = (int)std::floor(pos.x), uy = (int)std::floor(pos.y);
        int r = (int)std::ceil(radius);
        for (int dy = -r; dy <= r; ++dy) {
            for (int dx = -r; dx <= r; ++dx) {
                if (map.at(ux + dx, uy + dy) == Tile::CLIFF) {
                    Vec2 cp{(float)(ux + dx) + 0.5f, (float)(uy + dy) + 0.5f};
                    float d2 = dist2(pos, cp);
                    if (d2 > 0.05f && d2 < radius * radius) {
                        away = away + (pos - cp) * (1.0f / d2);
                    }
                }
            }
        }
        return away;
    }

    Vec2 steer_dir(const MapData& map, Vec2 pos, Vec2 goal, const FlowField* ff) const {
        float gd = dist(pos, goal);
        if (gd < 0.35f) return {0.f, 0.f};
        float req_clear = (cliff_d(pos) > 3.2f && (cliff_d(goal) > 3.2f || gd > 5.0f)) ? 3.0f : 0.f;
        if (has_safe_corridor(map, pos, goal, req_clear)) {
            return (goal - pos).norm();
        }
        if (ff && ff->valid) {
            int cx = std::clamp((int)std::floor(pos.x), 0, MAP_W - 1);
            int cy = std::clamp((int)std::floor(pos.y), 0, MAP_H - 1);
            float best_score = INF_DIST;
            Vec2 best_target = goal;
            bool found = false;
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    int nx = cx + dx, ny = cy + dy;
                    if (!is_open_tile(map, nx, ny)) continue;
                    float fd = ff->dist[ny * MAP_W + nx];
                    if (fd >= INF_DIST * 0.5f) continue;
                    Vec2 cand{(float)nx + 0.5f, (float)ny + 0.5f};
                    if (!has_clear_corridor(map, pos, cand, 0.38f)) continue;
                    float sc = fd + dist(pos, cand) * 0.92f;
                    if (sc < best_score) {
                        best_score = sc;
                        best_target = cand;
                        found = true;
                    }
                }
            }
            if (found) return (best_target - pos).norm();
        }
        Vec2 base = (goal - pos).norm();
        if (req_clear > 0.f) {
            for (float ang : {0.35f, -0.35f, 0.65f, -0.65f, 1.0f, -1.0f, 1.35f, -1.35f}) {
                Vec2 d = rot_vec(base, ang);
                Vec2 probe = pos + d * std::min(4.5f, gd);
                if (is_clear_point(map, probe, 0.38f) && cliff_d(probe) >= 2.8f && has_safe_corridor(map, pos, probe, 2.5f)) {
                    return d;
                }
            }
        }
        if (has_clear_corridor(map, pos, goal, 0.38f)) return base;
        for (float ang : {0.35f, -0.35f, 0.7f, -0.7f, 1.1f, -1.1f, 1.55f, -1.55f, 2.1f, -2.1f}) {
            Vec2 d = rot_vec(base, ang);
            if (is_clear_point(map, pos + d * 1.1f, 0.38f)) return d;
        }
        return base;
    }
};

struct TrackedEnemy {
    int id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 pos{};
    Vec2 vel{};
    int obs_tick = -1;
    int last_seen_global = -1;
    float hp = 0.f;
    float max_hp = 100.f;
    Element aura = Element::NONE;
    int freeze_until_tick = -1;
    int charge_ticks = 0;
    bool seen = false;
    bool alive = false;
    bool is_fresh = false;
};

struct EnemyTracker {
    std::array<TrackedEnemy, 100> enemies{};

    void update(const MapData& map, const TeamObs& obs) {
        for (auto& e : enemies) e.is_fresh = false;

        std::array<const Sighting*, 100> best_s{};
        best_s.fill(nullptr);
        for (const auto& u : obs.my_units) {
            for (const auto& s : u.visible_enemies) {
                if (s.unit_id < 0 || s.unit_id >= 100) continue;
                if (!best_s[s.unit_id] || s.tick > best_s[s.unit_id]->tick) {
                    best_s[s.unit_id] = &s;
                }
            }
        }

        for (int id = 0; id < 100; ++id) {
            const Sighting* s = best_s[id];
            if (!s) continue;
            TrackedEnemy& te = enemies[id];
            if (s->tick > te.obs_tick) {
                float dt = (float)(s->tick - te.obs_tick) * DT;
                if (te.seen && te.alive && dt > 0.05f && dt <= 1.5f) {
                    Vec2 raw_v = (s->pos - te.pos) * (1.0f / dt);
                    float max_spd = get_spec(s->cls).speed + 0.5f;
                    if (raw_v.len() > max_spd * 1.8f) {
                        te.vel = {0.f, 0.f};
                    } else if (dt <= 0.65f) {
                        te.vel = te.vel * 0.30f + raw_v * 0.70f;
                    } else {
                        te.vel = raw_v * 0.65f;
                    }
                } else if (!te.seen) {
                    te.vel = {0.f, 0.f};
                }
                te.id = id;
                te.cls = s->cls;
                te.pos = s->pos;
                te.obs_tick = s->tick;
                te.hp = s->hp;
                te.max_hp = s->max_hp;
                te.aura = s->aura;
                te.charge_ticks = s->charge_ticks;
                te.freeze_until_tick = (s->freeze_timer > 0) ? (s->tick + s->freeze_timer) : -1;
                te.seen = true;
                te.alive = (s->hp > 0.f);
            }
            te.last_seen_global = obs.tick;
            if (obs.tick - te.obs_tick <= 5) te.is_fresh = true;
        }

        for (auto& te : enemies) {
            if (!te.seen || !te.alive) continue;
            int age = obs.tick - te.obs_tick;
            if (age > 40) {
                te.alive = false;
                continue;
            }
            if (age >= 6) {
                bool covered = false;
                for (const auto& u : obs.my_units) {
                    float vis = get_spec(u.cls).vision - 1.2f;
                    if (dist(u.pos, te.pos) <= vis && has_los(map, u.pos, te.pos)) {
                        covered = true; break;
                    }
                }
                if (!covered) {
                    for (const auto& tw : obs.towers) {
                        if (tw.owner == obs.team && tw.alive) {
                            if (dist(tw.pos, te.pos) <= tw.vision - 1.2f && has_los(map, tw.pos, te.pos)) {
                                covered = true; break;
                            }
                        }
                    }
                }
                if (covered) te.alive = false;
            }
        }
    }

    Vec2 predict_pos(const MapData& map, const TrackedEnemy& te, float target_tick) const {
        if (target_tick <= (float)te.freeze_until_tick) return te.pos;
        float dt = clampf((target_tick - (float)te.obs_tick) * DT, 0.f, 1.0f);
        if (dt <= 0.01f || te.vel.len2() < 0.01f) return te.pos;
        Vec2 v = te.vel;
        float cap = get_spec(te.cls).speed;
        if (te.cls == UnitClass::FIRE && te.charge_ticks > 0) cap = 1.8f;
        if (v.len() > cap) v = v.norm() * cap;

        Vec2 p = te.pos;
        int steps = std::max(1, (int)std::ceil(dt / 0.15f));
        Vec2 step = v * (dt / (float)steps);
        for (int i = 0; i < steps; ++i) {
            Vec2 np = p + step;
            if (map.at_pos(np) == Tile::OPEN) {
                p = np;
            } else {
                Vec2 px{p.x + step.x, p.y};
                Vec2 py{p.x, p.y + step.y};
                if (map.at_pos(px) == Tile::OPEN) p = px;
                else if (map.at_pos(py) == Tile::OPEN) p = py;
                else break;
            }
        }
        return p;
    }

    bool aura_likely_active(const TrackedEnemy& te, int cur_tick) const {
        return te.aura != Element::NONE && (cur_tick - te.obs_tick) <= 15;
    }
};

} // namespace

class MyContestantBot : public IBot {
    ThreadPool pool{MAX_BOT_THREADS};
    MapIntel intel;
    EnemyTracker tracker;
    Roster opp_final_roster{};
    bool draft_done = false;
    int primary_wt_idx = -1;
    std::array<std::atomic<int>, 100> claimed_dmg{};

public:
    std::string name() const override { return "hydrogen_v8"; }

    std::vector<UnitClass> draft_pick(
        const MapData& map, int team, int /*turn*/, int pick_count,
        const Roster& my_cur, const Roster& opp_cur) override {

        if (!intel.initialized) intel.init(map, team);

        std::array<float, 5> target = {6.f, 14.f, 13.f, 10.f, 7.f};

        if (intel.cliff_factor > 0.13f) {
            target[(int)UnitClass::MELEE] += 1.5f;
            target[(int)UnitClass::WATER] += 1.0f;
            target[(int)UnitClass::FIRE]  -= 1.5f;
            target[(int)UnitClass::ICE]   -= 1.0f; // keeps ICE >= 9
        }
        if (intel.wall_factor > 0.11f) {
            target[(int)UnitClass::ICE]   += 2.0f;
            target[(int)UnitClass::FIRE]  -= 1.5f;
            target[(int)UnitClass::SCOUT] -= 0.5f;
        }
        if ((int)map.watchtowers.size() >= 4) {
            target[(int)UnitClass::SCOUT] += 1.0f;
            target[(int)UnitClass::FIRE]  += 0.5f;
            target[(int)UnitClass::MELEE] -= 0.5f;
            target[(int)UnitClass::WATER] -= 1.0f;
        }

        int opp_total = 0;
        for (int c = 0; c < 5; ++c) opp_total += opp_cur.counts[c];
        if (opp_total >= 8) {
            float scale = 50.0f / (float)opp_total;
            float proj_melee = opp_cur.counts[(int)UnitClass::MELEE] * scale;
            float proj_fire  = opp_cur.counts[(int)UnitClass::FIRE] * scale;
            float proj_scout = opp_cur.counts[(int)UnitClass::SCOUT] * scale;

            if (proj_melee > 18.0f) {
                float excess = std::min(26.0f, proj_melee - 16.0f);
                target[(int)UnitClass::WATER] += excess * 0.34f;
                target[(int)UnitClass::ICE]   += excess * 0.24f;
                target[(int)UnitClass::FIRE]  -= excess * 0.14f;
                target[(int)UnitClass::MELEE] -= excess * 0.30f;
                target[(int)UnitClass::SCOUT] -= excess * 0.14f;
            } else if (proj_melee < 8.0f) {
                float deficit = 10.0f - proj_melee;
                target[(int)UnitClass::MELEE] += deficit * 0.70f;
                target[(int)UnitClass::SCOUT] += deficit * 0.15f;
                target[(int)UnitClass::WATER] -= deficit * 0.40f;
                target[(int)UnitClass::ICE]   -= deficit * 0.45f;
            }
            if (proj_fire > 17.0f) {
                float excess = std::min(15.0f, proj_fire - 15.0f);
                target[(int)UnitClass::MELEE] += excess * 0.30f;
                target[(int)UnitClass::ICE]   += excess * 0.20f;
                target[(int)UnitClass::WATER] -= excess * 0.25f;
                target[(int)UnitClass::FIRE]  -= excess * 0.25f;
            }
            if (proj_scout > 12.0f) {
                target[(int)UnitClass::MELEE] += 2.5f;
                target[(int)UnitClass::WATER] -= 1.5f;
                target[(int)UnitClass::SCOUT] -= 1.0f;
            }
        }

        Roster want;
        for (int c = 0; c < 5; ++c) want.counts[c] = std::max(0, (int)std::lround(target[c]));
        want.counts[(int)UnitClass::SCOUT] = std::max(want.counts[(int)UnitClass::SCOUT], 5);
        want.normalize();

        static constexpr float early_bias[5] = {0.8f, 0.7f, 0.4f, 0.0f, -0.3f};
        int my_total = 0;
        for (int c = 0; c < 5; ++c) my_total += my_cur.counts[c];
        float early_weight = clampf(1.0f - (float)my_total / 35.0f, 0.f, 1.f);

        Roster cur = my_cur;
        std::vector<UnitClass> picks;
        picks.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int best_c = 1;
            float best_score = -1e9f;
            for (int c = 0; c < 5; ++c) {
                int def = want.counts[c] - cur.counts[c];
                float sc = (float)def + (def > 0 ? early_weight * early_bias[c] : -100.f);
                if (sc > best_score) {
                    best_score = sc;
                    best_c = c;
                }
            }
            cur.counts[best_c]++;
            picks.push_back((UnitClass)best_c);
        }
        return picks;
    }

    void on_draft_complete(const MapData& map, int team, const Roster& rb, const Roster& rr) override {
        if (!intel.initialized) intel.init(map, team);
        opp_final_roster = (team == 0) ? rr : rb;
        draft_done = true;

        float best_d = 1e9f;
        primary_wt_idx = -1;
        for (int i = 0; i < (int)map.watchtowers.size(); ++i) {
            float d = dist(map.watchtowers[i], {60.f, 40.f});
            if (d < best_d) { best_d = d; primary_wt_idx = i; }
        }
    }

    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        if (!intel.initialized) intel.init(map, obs.team);
        tracker.update(map, obs);
        for (auto& c : claimed_dmg) c.store(0, std::memory_order_relaxed);

        const int n = (int)obs.my_units.size();
        std::vector<UnitCmd> cmds(n);
        if (n == 0) return cmds;

        std::vector<int> active_enemies;
        active_enemies.reserve(50);
        Vec2 enemy_centroid{0.f, 0.f};
        int fresh_cnt = 0;
        int most_recent_id = -1;
        int most_recent_tick = -1;
        for (int id = 0; id < 100; ++id) {
            if (tracker.enemies[id].seen && tracker.enemies[id].alive) {
                active_enemies.push_back(id);
                if (tracker.enemies[id].obs_tick > most_recent_tick) {
                    most_recent_tick = tracker.enemies[id].obs_tick;
                    most_recent_id = id;
                }
                if (tracker.enemies[id].is_fresh) {
                    enemy_centroid = enemy_centroid + tracker.enemies[id].pos;
                    fresh_cnt++;
                }
            }
        }
        if (fresh_cnt > 0) enemy_centroid = enemy_centroid * (1.0f / (float)fresh_cnt);

        std::vector<const Tower*> enemy_temp_towers;
        std::vector<const Tower*> friendly_towers;
        for (const auto& tw : obs.towers) {
            if (!tw.alive) continue;
            if (tw.owner == obs.team) friendly_towers.push_back(&tw);
            else if (!tw.is_watchtower && tw.owner != -1) enemy_temp_towers.push_back(&tw);
        }

        std::vector<const SprayerObs*> enemy_sprayers;
        std::vector<const SprayerObs*> own_imminent_sprayers;
        for (const auto& sp : obs.sprayers) {
            if (sp.team != obs.team) enemy_sprayers.push_back(&sp);
            else if (sp.dir_known && sp.fuse_ticks <= 2) own_imminent_sprayers.push_back(&sp);
        }

        std::array<bool, 100> about_to_wet{};
        about_to_wet.fill(false);
        if (!own_imminent_sprayers.empty()) {
            static const float cos32 = std::cos(32.0f * PI_F / 180.0f);
            for (int eid : active_enemies) {
                const auto& te = tracker.enemies[eid];
                if (!te.is_fresh) continue;
                Vec2 p_hit = tracker.predict_pos(map, te, (float)(obs.tick + 2));
                for (const SprayerObs* sp : own_imminent_sprayers) {
                    Vec2 to_e = p_hit - sp->pos;
                    float d = to_e.len();
                    if (d <= 11.0f && (d < 0.3f || dot(to_e * (1.0f / d), {sp->dx, sp->dy}) >= cos32)) {
                        if (has_los(map, sp->pos, p_hit)) { about_to_wet[eid] = true; break; }
                    }
                }
            }
        }

        Vec2 my_centroid{0.f, 0.f};
        Vec2 my_melee_centroid{0.f, 0.f};
        Vec2 my_caster_centroid{0.f, 0.f};
        int melee_cnt = 0, caster_cnt = 0, scout_cnt = 0;
        std::vector<Vec2> building_positions;
        for (const auto& u : obs.my_units) {
            my_centroid = my_centroid + u.pos;
            if (u.cls == UnitClass::MELEE) {
                my_melee_centroid = my_melee_centroid + u.pos;
                melee_cnt++;
            } else if (u.cls == UnitClass::FIRE || u.cls == UnitClass::ICE || u.cls == UnitClass::WATER) {
                my_caster_centroid = my_caster_centroid + u.pos;
                caster_cnt++;
            } else if (u.cls == UnitClass::SCOUT) {
                scout_cnt++;
                if (u.build_ticks > 0) building_positions.push_back(u.pos);
            }
        }
        my_centroid = my_centroid * (1.0f / (float)n);
        if (melee_cnt > 0) my_melee_centroid = my_melee_centroid * (1.0f / (float)melee_cnt);
        else my_melee_centroid = my_centroid;
        if (caster_cnt > 0) my_caster_centroid = my_caster_centroid * (1.0f / (float)caster_cnt);
        else my_caster_centroid = my_centroid;

        Vec2 my_spawn = (obs.team == 0) ? map.spawn_blue : map.spawn_red;
        Vec2 opp_spawn = (obs.team == 0) ? map.spawn_red : map.spawn_blue;

        std::array<int, 16> wt_scout_assign{};
        wt_scout_assign.fill(-1);
        int assigned_scouts = 0;
        int max_wt_scouts = std::max(0, scout_cnt - 4);
        for (int wi = 0; wi < (int)map.watchtowers.size() && wi < 16 && assigned_scouts < max_wt_scouts; ++wi) {
            bool already_ours = false;
            for (const auto& tw : obs.towers) {
                if (tw.is_watchtower && dist(tw.pos, map.watchtowers[wi]) < 1.0f && tw.owner == obs.team) {
                    already_ours = true; break;
                }
            }
            if (already_ours) continue;
            float dm = dist(my_spawn, map.watchtowers[wi]);
            float dopp = dist(opp_spawn, map.watchtowers[wi]);
            if (dm + 9.0f < dopp) {
                int enemies_near_wt = 0;
                for (int eid : active_enemies) {
                    if (tracker.enemies[eid].is_fresh && dist(tracker.enemies[eid].pos, map.watchtowers[wi]) < 15.0f) {
                        enemies_near_wt++;
                    }
                }
                if (enemies_near_wt >= 2) continue;
                int best_u = -1;
                float best_sd = 1e9f;
                for (int i = 0; i < n; ++i) {
                    if (obs.my_units[i].cls == UnitClass::SCOUT && obs.my_units[i].build_ticks == 0) {
                        bool used = false;
                        for (int k = 0; k < wi; ++k) if (wt_scout_assign[k] == obs.my_units[i].id) used = true;
                        if (used) continue;
                        float d = dist(obs.my_units[i].pos, map.watchtowers[wi]);
                        if (d < best_sd) { best_sd = d; best_u = obs.my_units[i].id; }
                    }
                }
                if (best_u >= 0) {
                    wt_scout_assign[wi] = best_u;
                    assigned_scouts++;
                }
            }
        }

        // Allow up to 2 well-spaced Scouts building towers simultaneously (faster relay setup!)
        int tower_builder_id = -1;
        if ((int)building_positions.size() < 2) {
            float best_tb_sc = -1e9f;
            for (int i = 0; i < n; ++i) {
                const UnitObs& su = obs.my_units[i];
                if (su.cls != UnitClass::SCOUT || su.built_tower || su.build_ticks > 0) continue;
                bool too_close_builder = false;
                for (const Vec2& bp : building_positions) {
                    if (dist(su.pos, bp) < 14.0f) { too_close_builder = true; break; }
                }
                if (too_close_builder) continue;

                float min_ed = 1e9f;
                for (int eid : active_enemies) {
                    if (obs.tick - tracker.enemies[eid].obs_tick <= 10) {
                        float d = dist(su.pos, tracker.enemies[eid].pos);
                        if (d < min_ed) min_ed = d;
                    }
                }
                if (min_ed <= 11.8f) continue;

                float min_tw_d = 1e9f;
                bool has_relay_link = false;
                for (const Tower* tw : friendly_towers) {
                    float d = dist(su.pos, tw->pos);
                    if (d < min_tw_d) min_tw_d = d;
                    float link_r = std::min(26.0f, tw->relay) - 0.5f;
                    if (d <= link_r && has_los(map, su.pos, tw->pos)) has_relay_link = true;
                }

                bool eligible = false;
                float sc = 0.f;
                if (friendly_towers.empty() && building_positions.empty() && obs.tick >= 15 && dist(su.pos, my_spawn) >= 14.0f) {
                    eligible = true;
                    sc = 100.f - (float)su.id * 0.01f;
                } else if (has_relay_link && min_tw_d >= 14.0f && min_tw_d <= 24.5f && (min_ed <= 23.0f || !su.in_network)) {
                    eligible = true;
                    sc = 80.f + (min_ed <= 22.0f ? 40.f : 0.f) - std::abs(min_tw_d - 19.5f);
                } else if (friendly_towers.size() <= 3 && min_tw_d >= 13.5f && min_ed <= 22.0f && obs.tick >= 30) {
                    eligible = true;
                    sc = 65.f;
                }
                if (eligible && sc > best_tb_sc) {
                    best_tb_sc = sc;
                    tower_builder_id = su.id;
                }
            }
        }

        Vec2 army_goal = obs.zone_center;
        const FlowField* army_ff = &intel.center_field;
        FlowField dynamic_enemy_ff;
        if (fresh_cnt >= 1) {
            army_goal = enemy_centroid;
            if (obs.tick > 650 && dist(army_goal, obs.zone_center) > obs.zone_radius - 3.0f) {
                army_goal = obs.zone_center + (army_goal - obs.zone_center).norm() * std::max(0.f, obs.zone_radius - 5.0f);
            }
            dynamic_enemy_ff = intel.build_flow(map, army_goal, true);
            army_ff = &dynamic_enemy_ff;
        } else if (most_recent_id >= 0 && obs.tick - most_recent_tick <= 80) {
            army_goal = tracker.enemies[most_recent_id].pos;
            if (obs.tick > 650 && dist(army_goal, obs.zone_center) > obs.zone_radius - 3.0f) {
                army_goal = obs.zone_center;
            }
            dynamic_enemy_ff = intel.build_flow(map, army_goal, true);
            army_ff = &dynamic_enemy_ff;
        } else {
            int best_w = -1;
            float best_wd = 1e9f;
            for (int wi = 0; wi < (int)map.watchtowers.size(); ++wi) {
                bool ours = false;
                for (const auto& tw : obs.towers) {
                    if (tw.is_watchtower && dist(tw.pos, map.watchtowers[wi]) < 1.0f && tw.owner == obs.team) {
                        ours = true; break;
                    }
                }
                if (!ours && dist(map.watchtowers[wi], obs.zone_center) <= obs.zone_radius + 8.0f) {
                    float d = dist(my_centroid, map.watchtowers[wi]);
                    if (d < best_wd) { best_wd = d; best_w = wi; }
                }
            }
            if (best_w >= 0 && obs.tick < 650) {
                army_goal = map.watchtowers[best_w];
                army_ff = &intel.watchtower_fields[best_w];
            } else if (obs.tick > 250) {
                float sweep_r = std::min(obs.zone_radius * 0.78f, 44.0f);
                float ang = (float)((obs.tick / 55) % 6) * (PI_F / 3.0f) + 0.3f;
                Vec2 probe = obs.zone_center + Vec2{std::cos(ang), std::sin(ang)} * sweep_r;
                probe.x = clampf(probe.x, 4.f, (float)MAP_W - 5.f);
                probe.y = clampf(probe.y, 4.f, (float)MAP_H - 5.f);
                if (obs.tick < 420 && dist(my_centroid, opp_spawn) > 28.f) probe = opp_spawn;
                army_goal = probe;
                dynamic_enemy_ff = intel.build_flow(map, army_goal, true);
                army_ff = &dynamic_enemy_ff;
            } else if (primary_wt_idx >= 0 && primary_wt_idx < (int)intel.watchtower_fields.size()) {
                army_goal = map.watchtowers[primary_wt_idx];
                army_ff = &intel.watchtower_fields[primary_wt_idx];
            }
        }

        Vec2 advance_dir = (army_goal - my_centroid).norm();

        pool.parallel_for(n, [&](int idx) {
            const UnitObs& u = obs.my_units[idx];
            UnitCmd cmd;
            cmd.unit_id = u.id;
            if (u.freeze_timer > 0) { cmds[idx] = cmd; return; }

            struct CandEnemy {
                const TrackedEnemy* te;
                Vec2 pos_now;
                float d_now;
                bool active_aura;
            };
            std::vector<CandEnemy> near_enemies;
            near_enemies.reserve(24);
            float nearest_d = 1e9f;
            float nearest_melee_d = 1e9f;
            float enemy_power_14 = 0.f;

            for (int eid : active_enemies) {
                const TrackedEnemy& te = tracker.enemies[eid];
                if (obs.tick - te.obs_tick > 15) continue;
                Vec2 p_now = tracker.predict_pos(map, te, (float)obs.tick);
                float d = dist(u.pos, p_now);
                if (d < 26.0f) {
                    near_enemies.push_back({&te, p_now, d, tracker.aura_likely_active(te, obs.tick)});
                    if (d < nearest_d) nearest_d = d;
                    if (te.cls == UnitClass::MELEE && d < nearest_melee_d) nearest_melee_d = d;
                    if (d <= 14.5f) {
                        enemy_power_14 += (te.cls == UnitClass::MELEE ? 1.5f : 1.0f) * (0.4f + 0.6f * te.hp / std::max(1.f, te.max_hp));
                    }
                }
            }

            float friendly_power_14 = 0.f;
            int friendly_melees_14 = 0;
            Vec2 sep{0.f, 0.f};
            float my_cd = intel.cliff_d(u.pos);
            float cliff_sep_boost = (my_cd < 4.9f) ? 1.25f : 0.f;
            float melee_combat_sep = (u.cls == UnitClass::MELEE && nearest_d < 15.0f) ? 2.05f : 1.45f;

            for (int j = 0; j < n; ++j) {
                if (j == idx) continue;
                const UnitObs& a = obs.my_units[j];
                float d = dist(u.pos, a.pos);
                if (d <= 14.5f) {
                    friendly_power_14 += (a.cls == UnitClass::MELEE ? 1.5f : 1.0f) * (0.4f + 0.6f * a.hp / std::max(1.f, a.max_hp));
                    if (a.cls == UnitClass::MELEE) friendly_melees_14++;
                }
                float desired_sep = ((u.cls == UnitClass::MELEE) ? melee_combat_sep : 2.25f) + cliff_sep_boost;
                if (d > 0.01f && d < desired_sep) {
                    sep = sep + (u.pos - a.pos).norm() * ((desired_sep - d) / desired_sep);
                }
            }

            Vec2 sprayer_evade{0.f, 0.f};
            bool in_sprayer_danger = false;
            for (const SprayerObs* sp : enemy_sprayers) {
                float d = dist(u.pos, sp->pos);
                if (d <= 11.4f && has_los(map, sp->pos, u.pos)) {
                    in_sprayer_danger = true;
                    Vec2 away = (u.pos - sp->pos).norm();
                    Vec2 to_cluster = (my_centroid - sp->pos).norm();
                    Vec2 perp{-to_cluster.y, to_cluster.x};
                    if (dot(perp, u.pos - sp->pos) < 0) perp = perp * -1.f;
                    sprayer_evade = sprayer_evade + (away * 0.65f + perp * 0.70f).norm();
                }
            }

            auto finalize_move = [&](Vec2 desired_dir, float sep_w = 0.65f) {
                Vec2 move = desired_dir;
                if (in_sprayer_danger) {
                    move = move * 0.30f + sprayer_evade.norm() * 1.05f;
                }
                if (sep.len2() > 0.001f) {
                    move = move + sep * sep_w;
                }
                if (obs.tick >= 460) {
                    float dz = dist(u.pos, obs.zone_center);
                    if (dz > obs.zone_radius - 3.0f) {
                        Vec2 zin = (obs.zone_center - u.pos).norm();
                        float w = (dz > obs.zone_radius - 0.5f) ? 2.8f : 1.0f;
                        move = move + zin * w;
                    }
                }
                bool cliff_threat = (nearest_melee_d < 15.5f) || (nearest_d < 12.0f);
                if (my_cd < 4.85f && (cliff_threat || my_cd < 2.8f)) {
                    Vec2 away_c = intel.cliff_repel_vec(map, u.pos, 4.9f);
                    if (away_c.len2() > 0.001f) {
                        Vec2 ac = away_c.norm();
                        if (!cliff_threat && dot(ac, desired_dir) < 0.f) {
                            ac = ac - desired_dir * dot(ac, desired_dir);
                            if (ac.len2() > 0.001f) ac = ac.norm();
                        }
                        float cw = 0.6f;
                        if (cliff_threat) {
                            if (u.cls != UnitClass::MELEE) cw = (my_cd < 3.8f ? 2.4f : 1.55f);
                            else if (u.push_cd > 3 && nearest_melee_d < 7.5f) cw = (my_cd < 3.8f ? 1.75f : 1.05f);
                            else cw = (my_cd < 3.0f ? 1.25f : 0.65f);
                        }
                        move = move + ac * cw;
                    }
                }
                if (move.len2() < 1e-5f) move = {1.f, 0.f};
                move = move.norm();

                float look = get_spec(u.cls).speed * DT * 1.45f;
                if (!is_clear_point(map, u.pos + move * look, 0.36f)) {
                    bool ok = false;
                    for (float ang : {0.4f, -0.4f, 0.85f, -0.85f, 1.3f, -1.3f, 1.8f, -1.8f, 2.5f, -2.5f}) {
                        Vec2 cand = rot_vec(move, ang);
                        if (is_clear_point(map, u.pos + cand * look, 0.36f)) {
                            move = cand; ok = true; break;
                        }
                    }
                    if (!ok) move = {0.f, 0.f};
                }
                if (move.len2() < 1e-5f) {
                    cmd.type = CmdType::IDLE;
                } else {
                    cmd.type = CmdType::MOVE;
                    cmd.dx = move.x;
                    cmd.dy = move.y;
                }
                cmds[idx] = cmd;
            };

            auto smart_kite_dir = [&](float range_cutoff) -> Vec2 {
                Vec2 away{0.f, 0.f};
                for (const auto& ce : near_enemies) {
                    if (ce.d_now < range_cutoff) {
                        away = away + (u.pos - ce.pos_now).norm() * (1.0f / std::max(1.f, ce.d_now));
                    }
                }
                if (away.len2() < 1e-4f) return (my_centroid - u.pos).norm();
                Vec2 d = (away.norm() * 0.78f + (my_centroid - u.pos).norm() * 0.32f).norm();
                auto kite_safe = [&](Vec2 dir) -> bool {
                    Vec2 p1 = u.pos + dir * 2.0f;
                    Vec2 p2 = u.pos + dir * 4.0f;
                    return is_clear_point(map, p1, 0.38f) && is_clear_point(map, p2, 0.38f)
                        && intel.cliff_d(p1) >= 4.2f && intel.cliff_d(p2) >= 4.2f;
                };
                if (kite_safe(d)) return d;
                for (float ang : {0.45f, -0.45f, 0.9f, -0.9f, 1.35f, -1.35f, 1.8f, -1.8f, 2.3f, -2.3f}) {
                    Vec2 cd = rot_vec(d, ang);
                    if (kite_safe(cd)) return cd;
                }
                for (float ang : {0.6f, -0.6f, 1.2f, -1.2f, 1.7f, -1.7f}) {
                    Vec2 cd = rot_vec(d, ang);
                    if (is_clear_point(map, u.pos + cd * 2.0f, 0.38f) && intel.cliff_d(u.pos + cd * 2.0f) >= 2.8f) return cd;
                }
                return d;
            };

            // =========================================================================
            // CLASS 1: MELEE (破阵锋卫)
            // =========================================================================
            if (u.cls == UnitClass::MELEE) {
                if (u.push_cd == 0 && !near_enemies.empty()) {
                    float best_push_score = -1e9f;
                    Vec2 best_push_dir{1.f, 0.f};
                    static const float cos75 = std::cos(75.0f * PI_F / 180.0f);

                    std::vector<Vec2> cand_dirs;
                    cand_dirs.reserve(24);
                    for (int a = 0; a < 16; ++a) {
                        float th = (float)a * (2.0f * PI_F / 16.0f);
                        cand_dirs.push_back({std::cos(th), std::sin(th)});
                    }
                    for (const auto& ce : near_enemies) {
                        if (ce.d_now <= 4.0f) {
                            int ex = (int)std::floor(ce.pos_now.x), ey = (int)std::floor(ce.pos_now.y);
                            float bcd = 100.f;
                            Vec2 cdir{0.f, 0.f};
                            for (int dy = -5; dy <= 5; ++dy) {
                                for (int dx = -5; dx <= 5; ++dx) {
                                    if (map.at(ex + dx, ey + dy) == Tile::CLIFF) {
                                        Vec2 cp{(float)(ex + dx) + 0.5f, (float)(ey + dy) + 0.5f};
                                        float cdist = dist(ce.pos_now, cp);
                                        if (cdist < bcd) { bcd = cdist; cdir = (cp - ce.pos_now).norm(); }
                                    }
                                }
                            }
                            if (bcd < 6.0f) cand_dirs.push_back(cdir);
                        }
                    }

                    for (const Vec2& dir : cand_dirs) {
                        float sc = 0.f;
                        int hits = 0;
                        for (const auto& ce : near_enemies) {
                            if (ce.d_now > 3.85f) continue;
                            Vec2 to_e = ce.pos_now - u.pos;
                            float d = to_e.len();
                            bool hit = (d <= 1.5f) || (d <= 3.75f && dot(to_e.norm(), dir) >= cos75);
                            if (!hit) continue;
                            hits++;
                            int outcome = intel.trace_push(map, ce.pos_now, dir, PUSH_DISTANCE);
                            if (outcome == 2) sc += 340.f + ce.te->hp * 0.5f;
                            else if (outcome == 1) sc += 52.f;
                            else sc += 20.f;
                            if (ce.te->charge_ticks > 0) sc += 38.f;
                            if (ce.te->hp <= 18.f) sc += 42.f;
                            if (ce.te->cls == UnitClass::MELEE && dist(ce.pos_now, my_caster_centroid) < 8.0f) {
                                if (dot(dir, ce.pos_now - my_caster_centroid) > 0.2f) sc += 38.f;
                            }
                        }
                        if (hits > 0 && sc > best_push_score) {
                            best_push_score = sc;
                            best_push_dir = dir;
                        }
                    }
                    if (best_push_score >= 42.0f) {
                        cmd.type = CmdType::PUSH;
                        cmd.dx = best_push_dir.x;
                        cmd.dy = best_push_dir.y;
                        cmds[idx] = cmd;
                        return;
                    }
                }

                if (u.atk_cd <= 0.f) {
                    const CandEnemy* best_atk = nullptr;
                    float best_atk_sc = -1e9f;
                    for (const auto& ce : near_enemies) {
                        if (ce.d_now <= 3.05f) {
                            float sc = (ce.te->hp <= 30.f ? 220.f : 0.f) + (150.f - ce.te->hp * 0.3f);
                            if (ce.te->cls == UnitClass::FIRE || ce.te->cls == UnitClass::ICE) sc += 50.f;
                            if (ce.te->charge_ticks > 0) sc += 35.f;
                            if (sc > best_atk_sc) { best_atk_sc = sc; best_atk = &ce; }
                        }
                    }
                    if (best_atk) {
                        cmd.type = CmdType::ATTACK;
                        cmd.target_id = best_atk->te->id;
                        cmds[idx] = cmd;
                        return;
                    }
                    for (const Tower* tw : enemy_temp_towers) {
                        if (dist(u.pos, tw->pos) <= 3.2f) {
                            cmd.type = CmdType::ATTACK;
                            cmd.target_id = tw->id;
                            cmd.tx = tw->pos.x; cmd.ty = tw->pos.y;
                            cmds[idx] = cmd;
                            return;
                        }
                    }
                }

                auto dash_safe = [&](Vec2 dir) -> bool {
                    Vec2 land = intel.dash_landing(map, u.pos, dir);
                    if (dist(u.pos, land) < 2.2f) return false;
                    if (intel.cliff_d(land) < 2.75f && u.push_cd > 1) {
                        for (const auto& ce : near_enemies) {
                            if (ce.te->cls == UnitClass::MELEE && dist(ce.pos_now, land) < 5.2f) return false;
                        }
                    }
                    return true;
                };

                if (u.dash_recast_timer > 0) {
                    if ((u.hp < 105.f && enemy_power_14 > friendly_power_14 * 0.85f) || in_sprayer_danger) {
                        Vec2 esc = in_sprayer_danger ? sprayer_evade : (my_caster_centroid - u.pos);
                        if (esc.len2() > 0.1f) {
                            Vec2 d = esc.norm();
                            if (has_los(map, u.pos, u.pos + d * 3.5f)) {
                                cmd.type = CmdType::DASH; cmd.dx = d.x; cmd.dy = d.y;
                                cmds[idx] = cmd; return;
                            }
                        }
                    }
                    const CandEnemy* chase = nullptr;
                    float best_sc = -1e9f;
                    for (const auto& ce : near_enemies) {
                        if (ce.d_now > 3.1f && ce.d_now <= 11.0f && has_los(map, u.pos, ce.pos_now)) {
                            Vec2 d = (ce.pos_now - u.pos).norm();
                            if (!dash_safe(d)) continue;
                            float sc = (ce.te->cls == UnitClass::FIRE || ce.te->cls == UnitClass::ICE ? 65.f : 22.f) - ce.d_now * 2.0f - ce.te->hp * 0.15f;
                            if (intel.cliff_d(ce.pos_now) < 4.5f && u.push_cd == 0) sc += 55.f;
                            if (sc > best_sc) { best_sc = sc; chase = &ce; }
                        }
                    }
                    if (chase && (u.dash_recast_timer <= 4 || chase->d_now <= 8.5f)) {
                        Vec2 d = (chase->pos_now - u.pos).norm();
                        cmd.type = CmdType::DASH; cmd.dx = d.x; cmd.dy = d.y;
                        cmds[idx] = cmd; return;
                    }
                } else if (u.dash_cd == 0) {
                    const CandEnemy* dive = nullptr;
                    float best_sc = -1e9f;
                    bool casters_supporting = (caster_cnt == 0) || (dist(u.pos, my_caster_centroid) <= 13.5f);
                    bool team_ready = (friendly_power_14 >= enemy_power_14 * 0.50f && casters_supporting)
                                   || (friendly_melees_14 >= 3 && casters_supporting)
                                   || (enemy_power_14 <= 3.5f);
                    if (team_ready) {
                        for (const auto& ce : near_enemies) {
                            if (ce.d_now >= 4.0f && ce.d_now <= 14.8f && has_los(map, u.pos, ce.pos_now)) {
                                Vec2 d = (ce.pos_now - u.pos).norm();
                                if (!dash_safe(d)) continue;
                                float sc = -ce.d_now * 1.3f;
                                if (ce.te->cls == UnitClass::FIRE || ce.te->cls == UnitClass::ICE || ce.te->cls == UnitClass::WATER) sc += 52.f;
                                if (ce.te->charge_ticks > 0) sc += 42.f;
                                if (ce.te->hp < 80.f) sc += 30.f;
                                if (intel.cliff_d(ce.pos_now) < 4.5f && u.push_cd <= 4) sc += 55.f;
                                if (dist(ce.pos_now, my_caster_centroid) < 8.5f) sc += 48.f;
                                if (sc > best_sc) { best_sc = sc; dive = &ce; }
                            }
                        }
                    }
                    if (dive && best_sc > 10.0f) {
                        Vec2 d = (dive->pos_now - u.pos).norm();
                        cmd.type = CmdType::DASH; cmd.dx = d.x; cmd.dy = d.y;
                        cmds[idx] = cmd; return;
                    }
                    if (u.hp < 85.f && enemy_power_14 > friendly_power_14 * 1.15f && nearest_d < 7.0f) {
                        Vec2 d = (my_caster_centroid - u.pos).norm();
                        if (has_los(map, u.pos, u.pos + d * 3.5f)) {
                            cmd.type = CmdType::DASH; cmd.dx = d.x; cmd.dy = d.y;
                            cmds[idx] = cmd; return;
                        }
                    }
                }

                if (!near_enemies.empty()) {
                    const CandEnemy* tgt = nullptr;
                    float best_sc = -1e9f;
                    for (const auto& ce : near_enemies) {
                        float sc = -ce.d_now;
                        if (ce.te->cls == UnitClass::FIRE || ce.te->cls == UnitClass::ICE) sc += 4.5f;
                        if (intel.cliff_d(ce.pos_now) < 4.5f && u.push_cd <= 10) sc += 4.5f;
                        if (dist(ce.pos_now, my_caster_centroid) < 8.0f) sc += 5.5f;
                        if (sc > best_sc) { best_sc = sc; tgt = &ce; }
                    }
                    if (tgt) {
                        bool overextended = (u.hp < 120.f && friendly_power_14 < enemy_power_14 * 0.55f && dist(u.pos, my_caster_centroid) > 15.f);
                        if (overextended || (tgt->d_now > 9.5f && friendly_power_14 < enemy_power_14 * 0.45f && enemy_power_14 > 4.0f)) {
                            finalize_move((my_caster_centroid - u.pos).norm(), 0.55f);
                        } else {
                            finalize_move(intel.steer_dir(map, u.pos, tgt->pos_now, nullptr), 0.55f);
                        }
                        return;
                    }
                }
                finalize_move(intel.steer_dir(map, u.pos, army_goal, army_ff), 0.5f);
                return;
            }

            // =========================================================================
            // CLASS 2: FIRE (火攻兵)
            // =========================================================================
            if (u.cls == UnitClass::FIRE) {
                if (u.atk_cd <= 0.f) {
                    float cur_ratio = clampf((float)u.charge_ticks / 15.0f, 0.f, 1.f);
                    float cur_range = 10.0f + 8.0f * cur_ratio;
                    float cur_dmg   = 20.0f + 26.0f * cur_ratio;

                    const CandEnemy* best_shot = nullptr;
                    Vec2 best_aim{};
                    float best_sc = -1e9f;
                    float best_exp_dmg = 0.f;
                    float best_mult = 1.f;
                    int best_freeze_rem = -1;

                    for (const auto& ce : near_enemies) {
                        if (ce.d_now > 18.8f) continue;
                        float flight_ticks = ce.d_now / 3.2f;
                        Vec2 pred = tracker.predict_pos(map, *ce.te, (float)obs.tick + flight_ticks);
                        float dp = dist(u.pos, pred);
                        if (dp > cur_range + 0.05f) continue;
                        if (!has_los(map, u.pos, pred)) continue;

                        float mult = 1.0f;
                        int freeze_rem = ce.te->freeze_until_tick - obs.tick;
                        if (freeze_rem >= (int)std::ceil(dp / 3.2f)) {
                            mult = 2.0f;
                        } else if (ce.active_aura) {
                            if (ce.te->aura == Element::ICE) mult = 2.0f;
                            else if (ce.te->aura == Element::WATER) mult = 1.5f;
                        }
                        float expected_dmg = cur_dmg * mult;
                        float already_claimed = (float)claimed_dmg[ce.te->id].load(std::memory_order_relaxed) * 0.1f;
                        bool overkilled = (already_claimed >= ce.te->hp * 1.15f);

                        float sc = expected_dmg * 2.2f - dp * 0.55f;
                        if (!overkilled && expected_dmg >= ce.te->hp - already_claimed) sc += 170.f;
                        if (overkilled) sc -= 220.f;
                        if (mult >= 1.9f) sc += 145.f;
                        else if (mult >= 1.4f) sc += 65.f;
                        else if (about_to_wet[ce.te->id]) sc += 30.f;
                        if (cur_ratio >= 0.8f && intel.trace_push(map, pred, (pred - u.pos).norm(), 2.5f) == 2) {
                            sc += 195.f;
                        }
                        if (ce.te->cls == UnitClass::MELEE && dp < 7.0f) sc += 32.f;

                        if (sc > best_sc) {
                            best_sc = sc;
                            best_shot = &ce;
                            best_aim = pred;
                            best_exp_dmg = expected_dmg;
                            best_mult = mult;
                            best_freeze_rem = freeze_rem;
                        }
                    }

                    bool should_release = false;
                    if (best_shot) {
                        int flight_t = (int)std::ceil(dist(u.pos, best_aim) / 3.2f);
                        if (u.charge_ticks >= 15) should_release = true;
                        else if (best_exp_dmg >= best_shot->te->hp) should_release = true;
                        else if (u.charge_ticks >= 8 && best_freeze_rem >= flight_t && best_freeze_rem <= flight_t + 2) should_release = true;
                        else if (u.charge_ticks >= 12 && (nearest_melee_d < 6.0f || in_sprayer_danger || dist(u.pos, best_aim) > 16.5f)) should_release = true;
                        else if (u.charge_ticks >= 14 && best_mult >= 1.5f) should_release = true;
                        else if (nearest_melee_d < 3.9f) should_release = true;
                    }

                    if (should_release && best_shot) {
                        claimed_dmg[best_shot->te->id].fetch_add((int)std::lround(best_exp_dmg * 10.f), std::memory_order_relaxed);
                        cmd.type = CmdType::RELEASE;
                        cmd.tx = best_aim.x;
                        cmd.ty = best_aim.y;
                        cmds[idx] = cmd;
                        return;
                    }

                    if (!best_shot && u.charge_ticks >= 14) {
                        for (const Tower* tw : enemy_temp_towers) {
                            if (dist(u.pos, tw->pos) <= cur_range && has_los(map, u.pos, tw->pos)) {
                                cmd.type = CmdType::RELEASE;
                                cmd.tx = tw->pos.x; cmd.ty = tw->pos.y;
                                cmds[idx] = cmd;
                                return;
                            }
                        }
                    }

                    bool any_in_charge_range = false;
                    Vec2 threat_dir{0.f, 0.f};
                    for (const auto& ce : near_enemies) {
                        if (ce.d_now <= 20.5f && has_los(map, u.pos, ce.pos_now)) {
                            any_in_charge_range = true;
                        }
                        if (ce.d_now < 9.5f) {
                            threat_dir = threat_dir + (u.pos - ce.pos_now).norm() * (1.0f / std::max(1.f, ce.d_now));
                        }
                    }
                    if (!any_in_charge_range) {
                        for (const Tower* tw : enemy_temp_towers) {
                            if (dist(u.pos, tw->pos) <= 18.0f && has_los(map, u.pos, tw->pos)) {
                                any_in_charge_range = true; break;
                            }
                        }
                    }

                    if (u.charge_ticks > 0 || any_in_charge_range) {
                        Vec2 kdir = (threat_dir.len2() > 0.001f) ? threat_dir.norm() : (in_sprayer_danger ? sprayer_evade.norm() : Vec2{0.f, 0.f});
                        if (kdir.len2() > 0.001f && (!is_clear_point(map, u.pos + kdir * 0.4f, 0.36f) || intel.cliff_d(u.pos + kdir * 1.0f) < 3.6f)) {
                            kdir = {0.f, 0.f};
                        }
                        cmd.type = CmdType::CHARGE;
                        cmd.dx = kdir.x;
                        cmd.dy = kdir.y;
                        cmds[idx] = cmd;
                        return;
                    }
                }

                if (!near_enemies.empty()) {
                    if (nearest_melee_d < 10.8f || nearest_d < 9.5f) {
                        finalize_move(smart_kite_dir(12.0f), 0.65f);
                        return;
                    } else if (nearest_d > 16.5f) {
                        Vec2 tgt = near_enemies[0].pos_now;
                        for (const auto& ce : near_enemies) if (ce.d_now < dist(u.pos, tgt)) tgt = ce.pos_now;
                        finalize_move(intel.steer_dir(map, u.pos, tgt, nullptr), 0.55f);
                        return;
                    } else {
                        finalize_move((my_centroid - u.pos).norm() * 0.2f, 0.7f);
                        return;
                    }
                }
                if (u.atk_cd <= 0.f) {
                    for (const Tower* tw : enemy_temp_towers) {
                        if (dist(u.pos, tw->pos) <= 10.0f && has_los(map, u.pos, tw->pos)) {
                            cmd.type = CmdType::RELEASE; cmd.tx = tw->pos.x; cmd.ty = tw->pos.y;
                            cmds[idx] = cmd; return;
                        }
                    }
                }
                finalize_move(intel.steer_dir(map, u.pos, army_goal, army_ff), 0.55f);
                return;
            }

            // =========================================================================
            // CLASS 3: ICE (冰投手)
            // =========================================================================
            if (u.cls == UnitClass::ICE) {
                if (u.atk_cd <= 0.f && !near_enemies.empty()) {
                    const int m = (int)near_enemies.size();
                    std::vector<Vec2> preds(m);
                    for (int a = 0; a < m; ++a) {
                        preds[a] = tracker.predict_pos(map, *near_enemies[a].te, (float)(obs.tick + 5));
                    }

                    std::vector<Vec2> cands;
                    cands.reserve(m * 2);
                    for (int a = 0; a < m; ++a) {
                        if (dist(u.pos, preds[a]) <= 18.0f) cands.push_back(preds[a]);
                    }
                    for (int a = 0; a < m; ++a) {
                        if (dist(u.pos, preds[a]) > 18.0f) continue;
                        for (int b = a + 1; b < m; ++b) {
                            if (dist(preds[a], preds[b]) <= 4.6f) {
                                cands.push_back((preds[a] + preds[b]) * 0.5f);
                            }
                        }
                    }

                    float best_lob_sc = -1e9f;
                    Vec2 best_lob{};
                    bool found_lob = false;

                    for (const Vec2& raw : cands) {
                        Vec2 diff = raw - u.pos;
                        float d = diff.len();
                        if (d > 17.8f) continue;
                        Vec2 aim = raw;
                        if (d < 5.0f) {
                            Vec2 dir = d > 0.05f ? diff * (1.0f / d) : Vec2{1.f, 0.f};
                            aim = u.pos + dir * 5.0f;
                        } else if (d > 16.0f) {
                            aim = u.pos + diff * (16.0f / d);
                        }
                        aim.x = clampf(aim.x, 1.f, (float)MAP_W - 2.f);
                        aim.y = clampf(aim.y, 1.f, (float)MAP_H - 2.f);

                        float sc = 0.f;
                        for (int b = 0; b < m; ++b) {
                            float sd = dist(aim, preds[b]);
                            if (sd <= 2.4f) {
                                float falloff = 22.0f - 13.0f * (sd / 2.4f);
                                const auto& ce = near_enemies[b];
                                sc += falloff;
                                bool wet = (ce.active_aura && ce.te->aura == Element::WATER) || about_to_wet[ce.te->id];
                                if (wet) sc += 135.f;
                                else if (ce.active_aura && ce.te->aura == Element::FIRE) sc += 55.f;
                                else if (!ce.active_aura) sc += 25.f;
                                if (ce.te->charge_ticks > 0) sc += 28.f;
                                if (ce.te->cls == UnitClass::MELEE && ce.d_now < 8.5f) sc += 18.f;
                                if (sd < 1.3f && intel.cliff_d(preds[b]) < 2.6f) sc += 105.f;
                            }
                        }
                        if (sc > best_lob_sc) {
                            best_lob_sc = sc;
                            best_lob = aim;
                            found_lob = true;
                        }
                    }

                    if (found_lob && best_lob_sc >= 14.0f) {
                        cmd.type = CmdType::ATTACK;
                        cmd.tx = best_lob.x;
                        cmd.ty = best_lob.y;
                        cmds[idx] = cmd;
                        return;
                    }
                }

                if (!near_enemies.empty()) {
                    if (nearest_melee_d < 8.2f || nearest_d < 6.8f) {
                        finalize_move(smart_kite_dir(9.5f), 0.65f);
                        return;
                    } else if (nearest_d > 15.0f) {
                        Vec2 tgt = near_enemies[0].pos_now;
                        for (const auto& ce : near_enemies) if (ce.d_now < dist(u.pos, tgt)) tgt = ce.pos_now;
                        finalize_move(intel.steer_dir(map, u.pos, tgt, nullptr), 0.55f);
                        return;
                    } else {
                        finalize_move((my_centroid - u.pos).norm() * 0.15f, 0.7f);
                        return;
                    }
                }
                finalize_move(intel.steer_dir(map, u.pos, army_goal, army_ff), 0.55f);
                return;
            }

            // =========================================================================
            // CLASS 4: WATER (喷水兵)
            // =========================================================================
            if (u.cls == UnitClass::WATER) {
                if (u.atk_cd <= 0.f && u.water_channel_ticks == 0 && !near_enemies.empty()) {
                    const int m = (int)near_enemies.size();
                    std::vector<Vec2> preds(m);
                    for (int a = 0; a < m; ++a) {
                        preds[a] = tracker.predict_pos(map, *near_enemies[a].te, (float)(obs.tick + 6));
                    }

                    static const float cos30 = std::cos(30.0f * PI_F / 180.0f);
                    std::vector<Vec2> dirs;
                    dirs.reserve(24);
                    for (int a = 0; a < 16; ++a) {
                        float th = (float)a * (2.0f * PI_F / 16.0f);
                        dirs.push_back({std::cos(th), std::sin(th)});
                    }
                    for (const Vec2& p : preds) {
                        if (dist(u.pos, p) <= 11.2f) dirs.push_back((p - u.pos).norm());
                    }

                    float best_sc = -1e9f;
                    Vec2 best_dir{1.f, 0.f};
                    for (const Vec2& dir : dirs) {
                        float sc = 0.f;
                        for (int b = 0; b < m; ++b) {
                            Vec2 to_e = preds[b] - u.pos;
                            float d = to_e.len();
                            if (d <= 10.6f && (d < 0.3f || dot(to_e * (1.0f / d), dir) >= cos30)) {
                                if (!has_los(map, u.pos, preds[b])) continue;
                                const auto& ce = near_enemies[b];
                                sc += 25.f;
                                if (ce.active_aura && ce.te->aura == Element::ICE) sc += 135.f;
                                if (ce.te->cls == UnitClass::MELEE) sc += 48.f;
                                if (ce.te->charge_ticks > 0) sc += 32.f;
                                if (dist(ce.pos_now, my_caster_centroid) < 8.0f) sc += 25.f;
                                if (intel.trace_push(map, preds[b], dir, 1.4f) == 2) sc += 120.f;
                            }
                        }
                        if (sc > best_sc) { best_sc = sc; best_dir = dir; }
                    }

                    if (best_sc >= 24.0f) {
                        Vec2 aim = u.pos + best_dir * 6.0f;
                        cmd.type = CmdType::ATTACK;
                        cmd.dx = best_dir.x; cmd.dy = best_dir.y;
                        cmd.tx = aim.x; cmd.ty = aim.y;
                        cmds[idx] = cmd;
                        return;
                    }
                }

                if (!near_enemies.empty()) {
                    if (nearest_melee_d < 6.8f) {
                        finalize_move(smart_kite_dir(8.5f), 0.6f);
                        return;
                    } else if (nearest_d > 10.2f) {
                        Vec2 tgt = near_enemies[0].pos_now;
                        for (const auto& ce : near_enemies) if (ce.d_now < dist(u.pos, tgt)) tgt = ce.pos_now;
                        finalize_move(intel.steer_dir(map, u.pos, tgt, nullptr), 0.55f);
                        return;
                    } else {
                        finalize_move((my_centroid - u.pos).norm() * 0.2f, 0.65f);
                        return;
                    }
                }
                finalize_move(intel.steer_dir(map, u.pos, army_goal, army_ff), 0.55f);
                return;
            }

            // =========================================================================
            // CLASS 5: SCOUT (哨兵)
            // =========================================================================
            if (u.build_ticks > 0) {
                if (nearest_melee_d > 6.5f && nearest_d > 7.5f) {
                    cmd.type = CmdType::BUILD_TOWER;
                    cmds[idx] = cmd;
                    return;
                }
            }

            if (u.id == tower_builder_id && !in_sprayer_danger) {
                cmd.type = CmdType::BUILD_TOWER;
                cmds[idx] = cmd;
                return;
            }

            int assigned_wt = -1;
            for (int wi = 0; wi < (int)map.watchtowers.size() && wi < 16; ++wi) {
                if (wt_scout_assign[wi] == u.id) { assigned_wt = wi; break; }
            }
            if (assigned_wt >= 0 && nearest_d > 13.0f) {
                Vec2 wt_pos = map.watchtowers[assigned_wt];
                if (dist(u.pos, wt_pos) > 2.5f) {
                    finalize_move(intel.steer_dir(map, u.pos, wt_pos, &intel.watchtower_fields[assigned_wt]), 0.4f);
                    return;
                } else {
                    cmd.type = CmdType::IDLE;
                    cmds[idx] = cmd;
                    return;
                }
            }

            if (u.atk_cd <= 0.f) {
                const CandEnemy* best_tgt = nullptr;
                Vec2 best_aim{};
                float best_sc = -1e9f;
                for (const auto& ce : near_enemies) {
                    if (ce.d_now > 13.2f) continue;
                    Vec2 pred = tracker.predict_pos(map, *ce.te, (float)obs.tick + ce.d_now / 2.8f);
                    float dp = dist(u.pos, pred);
                    if (dp <= 12.5f && has_los(map, u.pos, pred)) {
                        float already_claimed = (float)claimed_dmg[ce.te->id].load(std::memory_order_relaxed) * 0.1f;
                        bool overkilled = (already_claimed >= ce.te->hp * 1.15f);
                        float sc = 40.f - dp * 0.8f;
                        if (!overkilled && ce.te->hp - already_claimed <= 17.f) sc += 160.f;
                        if (overkilled) sc -= 200.f;
                        if (ce.te->cls == UnitClass::FIRE || ce.te->cls == UnitClass::ICE) sc += 30.f;
                        if (sc > best_sc) { best_sc = sc; best_tgt = &ce; best_aim = pred; }
                    }
                }
                const Tower* best_tw = nullptr;
                float best_tw_sc = -1e9f;
                for (const Tower* tw : enemy_temp_towers) {
                    float dt = dist(u.pos, tw->pos);
                    if (dt <= 12.5f && has_los(map, u.pos, tw->pos)) {
                        float sc = 50.f - dt * 0.5f + (tw->hp <= 34.f ? 50.f : 0.f);
                        if (sc > best_tw_sc) { best_tw_sc = sc; best_tw = tw; }
                    }
                }

                if (best_tw && (!best_tgt || best_tw_sc > best_sc)) {
                    cmd.type = CmdType::ATTACK;
                    cmd.tx = best_tw->pos.x; cmd.ty = best_tw->pos.y;
                    cmd.target_id = best_tw->id;
                    cmds[idx] = cmd;
                    return;
                }
                if (best_tgt) {
                    claimed_dmg[best_tgt->te->id].fetch_add(170, std::memory_order_relaxed);
                    cmd.type = CmdType::ATTACK;
                    cmd.tx = best_aim.x; cmd.ty = best_aim.y;
                    cmd.target_id = best_tgt->te->id;
                    cmds[idx] = cmd;
                    return;
                }
            }

            if (!near_enemies.empty()) {
                if (nearest_d < 9.8f) {
                    finalize_move(smart_kite_dir(11.2f), 0.65f);
                    return;
                } else if (nearest_d > 14.0f) {
                    Vec2 tgt = near_enemies[0].pos_now;
                    for (const auto& ce : near_enemies) if (ce.d_now < dist(u.pos, tgt)) tgt = ce.pos_now;
                    finalize_move(intel.steer_dir(map, u.pos, tgt, nullptr), 0.55f);
                    return;
                } else {
                    finalize_move((my_centroid - u.pos).norm() * 0.15f, 0.7f);
                    return;
                }
            }

            if (melee_cnt >= 3 && dot(u.pos - my_melee_centroid, advance_dir) > 0.5f) {
                finalize_move((my_melee_centroid - advance_dir * 1.5f - u.pos).norm(), 0.55f);
                return;
            }
            finalize_move(intel.steer_dir(map, u.pos, army_goal, army_ff), 0.5f);
        });

        return cmds;
    }
};

int main() {
    MyContestantBot bot;
    return elemwar::run_stdio_bot(bot);
}
