// 《元素战争·锋刃》 V3 — hyflash4_high contestant
// Generic MapData analysis, parallel flow-fields, 0.3s-delay velocity tracking,
// cliff-kill push optimization, elemental combo targeting, network/vision play.
#include "include/bot_sdk.hpp"
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <numeric>
#include <queue>
#include <unordered_map>

using namespace elemwar;

namespace {

constexpr int CELLS = MAP_W * MAP_H;
constexpr float INF = 1e9f;
constexpr int COST_O = 10;
constexpr int COST_D = 14;
constexpr int NDIR = 16;
constexpr float DIRX[NDIR] = {1.f, .92388f, .70711f, .38268f, 0.f, -.38268f, -.70711f, -.92388f,
                              -1.f, -.92388f, -.70711f, -.38268f, 0.f, .38268f, .70711f, .92388f};
constexpr float DIRY[NDIR] = {0.f, .38268f, .70711f, .92388f, 1.f, .92388f, .70711f, .38268f,
                              0.f, -.38268f, -.70711f, -.92388f, -1.f, -.92388f, -.70711f, -.38268f};

inline int cid(int x, int y) { return y * MAP_W + x; }
inline int cell_of(Vec2 p) { return cid((int)std::floor(p.x), (int)std::floor(p.y)); }
inline bool in_bounds(int x, int y) { return x >= 0 && x < MAP_W && y >= 0 && y < MAP_H; }

inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
inline float angle_diff(float a, float b) {
    float d = std::fabs(a - b);
    while (d > PI_F) d = 2.f * PI_F - d;
    return d;
}

struct EnemyTrack {
    int id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 pos{};
    Vec2 vel{};
    float hp = 0.f, max_hp = 100.f;
    int last_tick = -999;
    Element aura = Element::NONE;
    int freeze = 0, charge = 0;
    int obs_count = 0;
    int first_tick = -999;
    Vec2 first_pos{};
    float confidence = 0.f;
};

struct SprayerTrack {
    int id = -1;
    int team = 0;
    Vec2 pos{};
    int seen_tick = 0;
    int fuse = 5;
};

struct MapInfo {
    uint8_t tile[CELLS];
    float cliff_dist[CELLS]; // in cells (10-cost units /10)
    float nav_cost[CELLS];   // extra traversal cost near cliffs
    std::vector<Vec2> watchtowers;
    Vec2 spawn_blue{}, spawn_red{};
    float wall_ratio = 0.f, cliff_ratio = 0.f;
    // static fields (cost units, 10 per cell)
    std::vector<float> wt_field[8];
    int nwt = 0;

    void init(const MapData& m) {
        wall_ratio = cliff_ratio = 0.f;
        for (int i = 0; i < CELLS; ++i) {
            tile[i] = (uint8_t)m.tiles[i];
            if (tile[i] == 1) wall_ratio += 1.f;
            else if (tile[i] == 2) cliff_ratio += 1.f;
        }
        wall_ratio /= CELLS;
        cliff_ratio /= CELLS;
        watchtowers = m.watchtowers;
        spawn_blue = m.spawn_blue;
        spawn_red = m.spawn_red;
        nwt = std::min(8, (int)watchtowers.size());
        compute_cliff_dist();
        for (int i = 0; i < CELLS; ++i) {
            nav_cost[i] = (tile[i] == 0) ? std::max(0.f, 5.0f - cliff_dist[i]) * 22.f : 0.f;
        }
        for (int k = 0; k < nwt; ++k) {
            std::vector<std::pair<int, float>> seeds;
            seeds.push_back({safe_open(watchtowers[k], 3.0f), 0.f});
            wt_field[k] = dijkstra(seeds, nav_cost);
        }
    }

    bool walk(int x, int y) const {
        return in_bounds(x, y) && tile[cid(x, y)] == 0;
    }
    bool walk(Vec2 p) const {
        return walk((int)std::floor(p.x), (int)std::floor(p.y));
    }
    int safe_open(Vec2 p, float min_cliff) const {
        int cx = clampf(std::floor(p.x), 1, MAP_W - 2);
        int cy = clampf(std::floor(p.y), 1, MAP_H - 2);
        if (walk(cx, cy) && cliff_dist[cid(cx, cy)] >= min_cliff) return cid(cx, cy);
        int fallback = -1; float fb = INF;
        for (int r = 1; r < 30; ++r) {
            int best = -1; float bd = INF;
            for (int dy = -r; dy <= r; ++dy) {
                for (int dx = -r; dx <= r; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
                    int x = cx + dx, y = cy + dy;
                    if (!walk(x, y)) continue;
                    float cd = cliff_dist[cid(x, y)];
                    float d = (float)(dx * dx + dy * dy);
                    if (cd >= min_cliff && d < bd) { bd = d; best = cid(x, y); }
                    if (fallback < 0 || (d + std::max(0.f, min_cliff - cd) * 40.f) < fb) {
                        fb = d + std::max(0.f, min_cliff - cd) * 40.f; fallback = cid(x, y);
                    }
                }
            }
            if (best >= 0) return best;
        }
        return fallback >= 0 ? fallback : nearest_open(p);
    }

    int nearest_open(Vec2 p) const {
        int cx = clampf(std::floor(p.x), 1, MAP_W - 2);
        int cy = clampf(std::floor(p.y), 1, MAP_H - 2);
        if (walk(cx, cy)) return cid(cx, cy);
        for (int r = 1; r < 25; ++r) {
            int best = -1; float bd = INF;
            for (int dy = -r; dy <= r; ++dy) {
                for (int dx = -r; dx <= r; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
                    int x = cx + dx, y = cy + dy;
                    if (!walk(x, y)) continue;
                    float d = (float)(dx * dx + dy * dy);
                    if (d < bd) { bd = d; best = cid(x, y); }
                }
            }
            if (best >= 0) return best;
        }
        return cid(1, 1);
    }

    // Dijkstra with 8-neighbor, no corner-cutting, optional extra traversal cost per cell
    std::vector<float> dijkstra(const std::vector<std::pair<int, float>>& seeds,
                                const float* extra) const {
        static const int DX[8] = {1, 1, 0, -1, -1, -1, 0, 1};
        static const int DY[8] = {0, 1, 1, 1, 0, -1, -1, -1};
        static const int DC[8] = {COST_O, COST_D, COST_O, COST_D, COST_O, COST_D, COST_O, COST_D};
        std::vector<float> dist(CELLS, INF);
        // radix-like bucket queue (costs <= 1300; simple priority_queue is fast enough)
        using P = std::pair<float, int>;
        std::priority_queue<P, std::vector<P>, std::greater<P>> pq;
        for (auto& s : seeds) {
            if (s.second < dist[s.first]) { dist[s.first] = s.second; pq.push({s.second, s.first}); }
        }
        while (!pq.empty()) {
            auto [d, c] = pq.top(); pq.pop();
            if (d > dist[c] + 1e-4f) continue;
            int x = c % MAP_W, y = c / MAP_W;
            for (int k = 0; k < 8; ++k) {
                int nx = x + DX[k], ny = y + DY[k];
                if (!walk(nx, ny)) continue;
                if (k & 1) { // diagonal: forbid cutting corners
                    if (!walk(x + DX[k], y) || !walk(x, y + DY[k])) continue;
                }
                float nc = d + DC[k] + (extra ? extra[cid(nx, ny)] : 0.f);
                int ni = cid(nx, ny);
                if (nc < dist[ni]) { dist[ni] = nc; pq.push({nc, ni}); }
            }
        }
        return dist;
    }

    void compute_cliff_dist() {
        std::vector<int> seeds;
        for (int i = 0; i < CELLS; ++i) {
            if (tile[i] == 2) { cliff_dist[i] = 0.f; seeds.push_back(i); }
            else cliff_dist[i] = INF;
        }
        // BFS 8-neighbors from cliffs through ANY non-wall cell (cliff_dist measures geometric cliff proximity)
        static const int DX[8] = {1, 1, 0, -1, -1, -1, 0, 1};
        static const int DY[8] = {0, 1, 1, 1, 0, -1, -1, -1};
        static const int DC[8] = {10, 14, 10, 14, 10, 14, 10, 14};
        using P = std::pair<float, int>;
        std::priority_queue<P, std::vector<P>, std::greater<P>> pq;
        for (int c : seeds) pq.push({0.f, c});
        while (!pq.empty()) {
            auto [d, c] = pq.top(); pq.pop();
            if (d > cliff_dist[c] + 1e-4f) continue;
            int x = c % MAP_W, y = c / MAP_W;
            for (int k = 0; k < 8; ++k) {
                int nx = x + DX[k], ny = y + DY[k];
                if (!in_bounds(nx, ny) || tile[cid(nx, ny)] == 1) continue;
                float nd = d + DC[k];
                int ni = cid(nx, ny);
                if (nd < cliff_dist[ni]) { cliff_dist[ni] = nd; pq.push({nd, ni}); }
            }
        }
        for (int i = 0; i < CELLS; ++i) cliff_dist[i] *= 0.1f;
    }

    float sample(const std::vector<float>& f, Vec2 p) const {
        int c = nearest_open(p);
        float v = f[c];
        return v >= INF * 0.5f ? INF : v;
    }
    float cliff_at(Vec2 p) const {
        if (!in_bounds((int)p.x, (int)p.y)) return 0.f;
        return cliff_dist[cid((int)p.x, (int)p.y)];
    }
    bool los(Vec2 a, Vec2 b) const {
        Vec2 d = b - a;
        float L = d.len();
        if (L < 0.25f) return true;
        int steps = std::max(1, (int)std::ceil(L * 2.5f));
        for (int i = 1; i < steps; ++i) {
            float t = (float)i / steps;
            int x = (int)std::floor(a.x + d.x * t), y = (int)std::floor(a.y + d.y * t);
            if (!in_bounds(x, y) || tile[cid(x, y)] == 1) return false;
        }
        return true;
    }
    // Simulate a knockback of `dist` along unit vector d from p; returns 2=cliff kill, 1=wall hit, 0=normal
    int knockback_result(Vec2 p, Vec2 d, float dist) const {
        Vec2 cur = p;
        float step = 0.25f;
        for (float s = step; s <= dist + 1e-4f; s += step) {
            Vec2 q = p + d * std::min(s, dist);
            if (!in_bounds((int)q.x, (int)q.y)) return 1;
            uint8_t t = tile[cid((int)q.x, (int)q.y)];
            if (t == 2) return 2;
            if (t == 1) return 1;
            cur = q;
        }
        return 0;
    }
};

// Detection of whether a push/knockback direction leads to a cliff
inline Vec2 push_target(Vec2 e, Vec2 d, float pd, const MapInfo& mi) {
    Vec2 cur = e;
    float step = 0.25f;
    for (float s = step; s <= pd + 1e-4f; s += step) {
        Vec2 q = e + d * std::min(s, pd);
        int x = (int)std::floor(q.x), y = (int)std::floor(q.y);
        if (!in_bounds(x, y)) break;
        uint8_t t = mi.tile[cid(x, y)];
        if (t == 1) break;
        if (t == 2) return q;
        cur = q;
    }
    return cur;
}

struct SharedState {
    std::unordered_map<int, EnemyTrack> enemies;
    std::vector<EnemyTrack> elist;
    std::vector<SprayerTrack> sprayers;
    std::vector<float> f_goal, f_enemy, f_melee, f_lane[3];
    float wall_cost[CELLS];
    int tick = 0;
    Vec2 zone_center{60.f, 40.f};
    float zone_radius = 74.f;
    Vec2 my_spawn{12.f, 40.f}, enemy_spawn{108.f, 40.f};
    int n_my = 0, n_enemy_est = 50;
    float ally_centroid_x = 60.f, ally_centroid_y = 40.f;
    std::vector<int> tower_owner; // by index into map.watchtowers
    std::vector<int> tower_cap;
    std::vector<int> assigned_wt; // per unit id, watchtower index or -1
    int focus_id[3] = {-1, -1, -1};
    struct IcePlan { Vec2 pos; int impact_tick; };
    std::vector<IcePlan> ice_plans;
};

class MyBot : public IBot {
    ThreadPool pool{MAX_BOT_THREADS};
    MapInfo mi;
    SharedState st;
    bool initialized = false;
    Roster my_roster{{6, 12, 12, 10, 10}}, opp_roster{{6, 12, 12, 10, 10}};
    int my_team = 0;
    int last_build_tick = -999;
    int planned_builders = 0;
    std::vector<int> build_assign; // unit id -> 1 should build
    uint64_t rng = 0x9e3779b97f4a7c15ULL;

    float rand01() {
        rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
        return (float)((rng * 0x2545F4914F6CDD1DULL) >> 64) / 4294967296.f;
    }

    // ---------- DRAFT ----------
    std::vector<int> target_roster(const MapData& map, const Roster& opp) const {
        // base: balanced combined-arms with strong ranged firepower
        float t[5] = {5.0f, 13.0f, 13.0f, 11.0f, 8.0f};
        // map geometry
        if (mi.cliff_ratio > 0.045f) { t[1] += 2.0f; t[4] += 1.0f; t[3] -= 1.0f; t[2] -= 1.0f; }
        if (mi.cliff_ratio > 0.11f)  { t[1] += 2.0f; t[4] += 1.0f; t[3] -= 1.0f; t[2] -= 1.5f; }
        if (mi.wall_ratio > 0.09f)   { t[3] += 3.0f; t[2] -= 1.5f; t[1] -= 1.0f; t[4] -= 0.5f; }
        if (mi.wall_ratio > 0.18f)   { t[3] += 2.0f; t[2] -= 1.0f; t[0] -= 0.5f; }
        if (map.watchtowers.size() >= 4) { t[0] += 1.5f; t[1] -= 0.5f; t[2] -= 0.5f; }
        if (map.watchtowers.size() >= 5) { t[0] += 1.0f; t[4] -= 0.5f; }
        // counter opponent composition (scaled to 50)
        float s = 50.f / std::max(1, opp.counts[0] + opp.counts[1] + opp.counts[2] + opp.counts[3] + opp.counts[4]);
        float o[5]; for (int i = 0; i < 5; ++i) o[i] = opp.counts[i] * s;
        if (o[1] >= 15.f) { // heavy melee: freeze + water + knockback
            float ex = o[1] - 14.f;
            t[4] += ex * 0.35f; t[3] += ex * 0.30f;
            t[1] -= ex * 0.35f; t[2] -= ex * 0.20f; t[0] -= ex * 0.10f;
        }
        float ranged = o[2] + o[3] + o[4];
        if (ranged >= 30.f) { // heavy ranged: close the gap, but keep our own firepower
            float ex = ranged - 29.f;
            t[1] += ex * 0.30f; t[0] += ex * 0.10f;
            t[3] -= ex * 0.20f; t[2] -= ex * 0.10f;
        }
        if (o[2] >= 12.f) { t[1] += 1.5f; t[4] += 1.0f; t[2] -= 0.5f; }
        if (o[3] >= 12.f) { t[1] += 1.5f; t[0] += 0.5f; t[3] -= 0.5f; }
        if (o[0] >= 8.f)  { t[1] += 1.0f; t[2] += 0.5f; t[0] -= 0.5f; }
        // floors ensure no fatal composition hole
        t[0] = clampf(t[0], 4.f, 8.f);
        t[1] = clampf(t[1], 10.f, 17.f);
        t[2] = clampf(t[2], 11.f, 17.f);
        t[3] = clampf(t[3], 9.f, 15.f);
        t[4] = clampf(t[4], 6.f, 13.f);
        float sum = 0; for (int i = 0; i < 5; ++i) sum += t[i];
        for (int i = 0; i < 5; ++i) t[i] = t[i] * 50.f / sum;
        return {(int)std::lround(t[0]), (int)std::lround(t[1]), (int)std::lround(t[2]),
                (int)std::lround(t[3]), (int)std::lround(t[4])};
    }

public:
    std::string name() const override { return "hyflash4_high"; }

    std::vector<UnitClass> draft_pick(const MapData& map, int team, int /*turn*/, int pick_count,
                                      const Roster& my_cur, const Roster& opp_cur) override {
        if (!initialized) { mi.init(map); initialized = true; }
        my_team = team;
        auto tgt = target_roster(map, opp_cur);
        int total = 0; for (int i = 0; i < 5; ++i) total += tgt[i];
        // enforce sum 50
        while (total > 50) { int bi = 0; for (int i = 1; i < 5; ++i) if (tgt[i] > tgt[bi]) bi = i; tgt[bi]--; total--; }
        while (total < 50) { tgt[1]++; total++; }
        Roster cur = my_cur;
        std::vector<UnitClass> picks;
        picks.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int done = 0; for (int c = 0; c < 5; ++c) done += cur.counts[c];
            int remain = 50 - done;
            int best_c = 1; float best_score = -1e9f;
            for (int c = 0; c < 5; ++c) {
                int deficit = tgt[c] - cur.counts[c];
                float sc = (float)deficit;
                // avoid ending with zero of a key class
                if (cur.counts[c] == 0 && remain <= 3 && deficit > 0) sc += 1.5f;
                // first picks: secure core melee & ice
                if (done <= 2) { if (c == 1) sc += 0.6f; if (c == 3) sc += 0.3f; }
                if (sc > best_score) { best_score = sc; best_c = c; }
            }
            cur.counts[best_c]++;
            picks.push_back((UnitClass)best_c);
        }
        return picks;
    }

    void on_draft_complete(const MapData& map, int team, const Roster& rb, const Roster& rr) override {
        my_team = team;
        if (!initialized) { mi.init(map); initialized = true; }
        my_roster = (team == 0) ? rb : rr;
        opp_roster = (team == 0) ? rr : rb;
        st.my_spawn = (team == 0) ? map.spawn_blue : map.spawn_red;
        st.enemy_spawn = (team == 0) ? map.spawn_red : map.spawn_blue;
    }

    // ---------- MAIN DECIDE ----------
    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        if (!initialized) { mi.init(map); initialized = true; }
        st.tick = obs.tick;
        st.zone_center = obs.zone_center;
        st.zone_radius = obs.zone_radius;
        st.n_my = (int)obs.my_units.size();
        obs_allies_snapshot = obs.my_units; // read-only snapshot for separation
        st.ice_plans.clear();
        for (int i = 0; i < 100; ++i) {
            if (planned_ice_tick[i] >= st.tick && planned_ice_tick[i] <= st.tick + 5)
                st.ice_plans.push_back({planned_ice_pos[i], planned_ice_tick[i]});
        }
        st.elist.clear();
        st.sprayers.clear();
        st.assigned_wt.assign(100, -1);

        // 1. Update enemy tracks from union of all sightings (each sighting carries its obs tick)
        update_enemies(obs);
        update_sprayers(obs);
        float sx = 0.f, sy = 0.f;
        for (const auto& u : obs.my_units) { sx += u.pos.x; sy += u.pos.y; }
        st.ally_centroid_x = sx / std::max(1, st.n_my);
        st.ally_centroid_y = sy / std::max(1, st.n_my);

        // 2. Watchtower ownership & capture state
        st.tower_owner.assign(mi.nwt, -1);
        st.tower_cap.assign(mi.nwt, 0);
        for (const auto& tw : obs.towers) {
            if (!tw.is_watchtower) continue;
            for (int k = 0; k < mi.nwt; ++k) {
                if (dist(tw.pos, mi.watchtowers[k]) < 1.5f) {
                    st.tower_owner[k] = tw.owner;
                    st.tower_cap[k] = tw.cap_team == my_team ? tw.cap_ticks : -tw.cap_ticks;
                    break;
                }
            }
        }

        // 3. Compute flow fields in parallel (max 3 threads)
        // Defensive anchor: hold on our side of the map near forward relay towers,
        // shifting toward zone center as the safe zone shrinks.
        float anchor_frac = 0.38f + 0.42f * (1.f - clampf(st.zone_radius / 74.f, 0.f, 1.f));
        Vec2 anchor = st.my_spawn + (st.zone_center - st.my_spawn) * anchor_frac;
        int gcell = mi.safe_open(anchor, 4.0f);
        std::vector<std::pair<int, float>> goal_seed{{gcell, 0.f}};
        std::vector<std::pair<int, float>> enemy_seed, melee_seed;
        for (const auto& e : st.elist) {
            if (e.confidence < 0.25f) continue;
            enemy_seed.push_back({mi.nearest_open(e.pos), 0.f});
            if (e.cls == UnitClass::MELEE) melee_seed.push_back({mi.nearest_open(e.pos), 0.f});
        }

        // lane waypoints around zone center, perpendicular to spawn->center axis
        Vec2 axis = (st.zone_center - st.my_spawn).norm();
        Vec2 perp{-axis.y, axis.x};
        float lane_off = std::min(16.f, st.zone_radius * 0.22f);
        std::vector<std::pair<int, float>> lane_seed[3];
        for (int k = 0; k < 3; ++k) {
            float o = (k - 1) * lane_off;
            Vec2 lp = anchor + perp * o;
            lp.x = clampf(lp.x, 2.f, MAP_W - 3.f); lp.y = clampf(lp.y, 2.f, MAP_H - 3.f);
            lane_seed[k].push_back({mi.safe_open(lp, 5.0f), 0.f});
        }
        pool.parallel_for(6, [&](int i) {
            if (i == 0) st.f_goal = mi.dijkstra(goal_seed, mi.nav_cost);
            else if (i == 1) st.f_enemy = enemy_seed.empty() ? std::vector<float>(CELLS, INF) : mi.dijkstra(enemy_seed, mi.nav_cost);
            else if (i == 2) st.f_melee = melee_seed.empty() ? std::vector<float>(CELLS, INF) : mi.dijkstra(melee_seed, mi.nav_cost);
            else if (i >= 3) st.f_lane[i - 3] = mi.dijkstra(lane_seed[i - 3], mi.nav_cost);
        });

        // 3b. Shared focus-fire targets (concentrate damage to secure kills)
        compute_focus(obs);
        // 4. Assign watchtower capture tasks
        assign_watchtowers(obs);
        // 5. Plan temp tower building
        plan_builders(obs);

        // Track stuck units (potential-field local minima)
        for (const auto& u : obs.my_units) {
            if (u.id < 0 || u.id >= 100) continue;
            if (dist(u.pos, prev_pos[u.id]) < 0.35f) stuck_ticks[u.id]++;
            else stuck_ticks[u.id] = 0;
            prev_pos[u.id] = u.pos;
        }

        // 6. Per-unit decisions in parallel
        std::vector<UnitCmd> cmds(obs.my_units.size());
        pool.parallel_for((int)obs.my_units.size(), [&](int idx) {
            cmds[idx] = decide_unit(map, obs, obs.my_units[idx]);
        });
        return cmds;
    }

private:
    void update_enemies(const TeamObs& obs) {
        // Gather freshest sighting per (id,tick)
        struct Raw { int id; int tick; Vec2 pos; float hp, max_hp; UnitClass cls;
                     Element aura; int freeze, charge; };
        std::vector<Raw> raws;
        raws.reserve(256);
        for (const auto& u : obs.my_units) {
            for (const auto& s : u.visible_enemies) {
                raws.push_back({s.unit_id, s.tick, s.pos, s.hp, s.max_hp, s.cls, s.aura, s.freeze_timer, s.charge_ticks});
            }
        }
        std::sort(raws.begin(), raws.end(), [](const Raw& a, const Raw& b) {
            if (a.id != b.id) return a.id < b.id;
            return a.tick < b.tick;
        });
        int prev_id = -1, prev_tick = -999;
        for (const auto& r : raws) {
            if (r.id == prev_id && r.tick == prev_tick) continue;
            prev_id = r.id; prev_tick = r.tick;
            auto& e = st.enemies[r.id];
            if (e.id < 0) {
                e.id = r.id; e.cls = r.cls; e.first_tick = r.tick; e.first_pos = r.pos;
                e.last_tick = r.tick; e.pos = r.pos; e.hp = r.hp; e.max_hp = r.max_hp;
                e.aura = r.aura; e.freeze = r.freeze; e.charge = r.charge;
                e.obs_count = 1; e.confidence = 1.f;
            } else {
                // velocity from previous observation to this newer one
                if (r.tick > e.last_tick) {
                    float dt = 0.1f * (r.tick - e.last_tick);
                    if (dt > 0.01f) {
                        Vec2 v = (r.pos - e.pos) * (1.f / dt);
                        if (v.len() <= 9.f) e.vel = e.vel * 0.35f + v * 0.65f;
                    }
                    e.last_tick = r.tick;
                }
                e.pos = r.pos; e.hp = r.hp; e.max_hp = r.max_hp; e.cls = r.cls;
                e.aura = r.aura; e.freeze = r.freeze; e.charge = r.charge;
                e.obs_count++;
                e.confidence = 1.f;
            }
        }
        // Predict to current tick & filter stale
        for (auto& kv : st.enemies) {
            auto& e = kv.second;
            if (e.confidence <= 0.f) continue;
            int age = st.tick - e.last_tick;
            float lead = std::min(6, std::max(0, age)) * 0.1f;
            float vlen = e.vel.len();
            if (vlen > 7.5f) e.vel = e.vel.norm() * 7.5f;
            // decay confidence with staleness (avoid firing at ghosts)
            e.confidence = clampf(1.f - std::max(0, age - 3) * 0.11f, 0.f, 1.f);
            if (age > 12) { e.confidence = 0.f; continue; }
            Vec2 pred = e.pos + e.vel * lead;
            // clip prediction to walkable cells (if predicted into wall/cliff, clamp)
            if (!mi.walk(pred)) {
                pred = e.pos + e.vel * (lead * 0.5f);
                if (!mi.walk(pred)) pred = e.pos;
            }
            e.pos = pred;
            e.last_tick = st.tick; // mark as consumed for this tick
        }
        st.elist.clear();
        for (auto& kv : st.enemies) if (kv.second.confidence > 0.2f) st.elist.push_back(kv.second);
        // count recent unique enemies as estimate
        st.n_enemy_est = (int)st.elist.size();
    }

    void update_sprayers(const TeamObs& obs) {
        for (const auto& sp : obs.sprayers) {
            if (sp.team == my_team) continue;
            bool found = false;
            for (const auto& t : st.sprayers) if (t.id == sp.id) { found = true; break; }
            if (!found) st.sprayers.push_back({sp.id, sp.team, sp.pos, st.tick, sp.fuse_ticks});
        }
        std::vector<SprayerTrack> keep;
        for (auto& t : st.sprayers) if (st.tick - t.seen_tick <= 8 && t.fuse > 0) {
            t.fuse = std::max(0, t.fuse - 1);
            if (t.fuse > 0) keep.push_back(t);
        }
        st.sprayers = std::move(keep);
        if (st.sprayers.size() > 40) st.sprayers.resize(40);
    }

    void compute_focus(const TeamObs& obs) {
        st.focus_id[0] = st.focus_id[1] = st.focus_id[2] = -1;
        struct Cand { int id; float sc; };
        std::vector<Cand> cs;
        for (const auto& e : st.elist) {
            if (e.confidence < 0.35f) continue;
            float sc = 0.f;
            int allies_in_range = 0;
            for (const auto& u : obs.my_units) {
                float d = dist(u.pos, e.pos);
                float r = (u.cls == UnitClass::ICE) ? 16.f : (u.cls == UnitClass::FIRE ? 18.f :
                          (u.cls == UnitClass::SCOUT ? 12.5f : (u.cls == UnitClass::WATER ? 11.f : 8.f)));
                if (d <= r) allies_in_range++;
            }
            sc += allies_in_range * 3.f;
            sc += (1.f - e.hp / std::max(1.f, e.max_hp)) * 90.f;
            if (e.hp < 50.f) sc += 90.f;
            if (e.aura == Element::ICE || e.aura == Element::WATER) sc += 30.f;
            else if (e.aura != Element::NONE) sc += 15.f;
            if (e.cls == UnitClass::FIRE || e.cls == UnitClass::ICE) sc += 22.f;
            if (e.cls == UnitClass::SCOUT) sc += 10.f;
            if (e.freeze > 0) sc += 20.f;
            cs.push_back({e.id, sc});
        }
        std::sort(cs.begin(), cs.end(), [](const Cand& a, const Cand& b){ return a.sc > b.sc; });
        for (int i = 0; i < std::min(3, (int)cs.size()); ++i) st.focus_id[i] = cs[i].id;
    }

    void assign_watchtowers(const TeamObs& obs) {
        // Only fast, long-vision scouts capture watchtowers; melee stay with the main force
        std::vector<int> wts;
        for (int k = 0; k < mi.nwt; ++k) {
            if (st.tower_owner[k] == my_team) continue;
            if (mi.cliff_at(mi.watchtowers[k]) < 3.0f) continue;
            bool enemy_near = false;
            for (const auto& e : st.elist) {
                if (e.confidence > 0.3f && dist(e.pos, mi.watchtowers[k]) < 14.f) { enemy_near = true; break; }
            }
            if (enemy_near) continue;
            wts.push_back(k);
        }
        if (wts.empty()) return;
        std::vector<bool> taken(mi.nwt, false);
        for (const auto& u : obs.my_units) {
            if (u.cls != UnitClass::SCOUT) continue;
            int best = -1; float bs = INF;
            for (int k : wts) {
                if (taken[k]) continue;
                float d = dist(u.pos, mi.watchtowers[k]);
                float zc = dist(mi.watchtowers[k], st.zone_center);
                float sc = d + 0.5f * zc;
                if (sc < bs) { bs = sc; best = k; }
            }
            if (best >= 0 && bs < 24.f) {
                st.assigned_wt[u.id] = best;
                taken[best] = true;
                if (std::all_of(taken.begin(), taken.end(), [](bool b){return b;})) break;
            }
        }
    }

    void plan_builders(const TeamObs& obs) {
        build_assign.assign(100, 0);
        // Every scout builds ONE forward relay tower once it has advanced ~12 cells from spawn
        if (st.tick > 260) return;
        for (const auto& u : obs.my_units) {
            if (u.cls != UnitClass::SCOUT || u.built_tower) continue;
            if (u.build_ticks > 0) { build_assign[u.id] = 1; continue; }
            float d_enemy = mi.sample(st.f_enemy, u.pos) * 0.1f;
            float d_spawn = dist(u.pos, st.my_spawn);
            if (d_spawn < 12.f || d_enemy < 11.f) continue;
            build_assign[u.id] = 1;
        }
    }

    // Predict enemy position at `ticks_ahead` from track
    Vec2 lead_pos(const EnemyTrack& e, float ticks_ahead) const {
        float t = std::min(ticks_ahead, 7.f) * e.confidence;
        Vec2 p = e.pos + e.vel * (0.1f * t);
        if (!mi.walk(p)) p = e.pos;
        return p;
    }

    // Score an enemy as target for unit u
    float target_score(const UnitObs& u, const EnemyTrack& e, float d) const {
        float sc = 0.f;
        // class priority
        switch (e.cls) {
            case UnitClass::SCOUT: sc += 18.f; break;
            case UnitClass::ICE:   sc += 20.f; break;
            case UnitClass::FIRE:  sc += 20.f; break;
            case UnitClass::WATER: sc += 15.f; break;
            case UnitClass::MELEE: sc += 10.f; break;
        }
        // low hp finish & shared focus fire
        sc += (1.f - e.hp / std::max(1.f, e.max_hp)) * 55.f;
        if (e.hp < 45.f) sc += 45.f;
        if (e.id == st.focus_id[0]) sc += 110.f;
        else if (e.id == st.focus_id[1]) sc += 55.f;
        else if (e.id == st.focus_id[2]) sc += 25.f;
        // elemental combo
        if (u.cls == UnitClass::FIRE) {
            if (e.aura == Element::ICE) sc += 85.f;     // melt x2
            else if (e.aura == Element::WATER) sc += 25.f; // vaporize x1.5
            for (const auto& ip : st.ice_plans) {
                if (dist(e.pos, ip.pos) < 2.6f && ip.impact_tick - st.tick <= 4) { sc += 110.f; break; }
            }
        } else if (u.cls == UnitClass::ICE) {
            if (e.aura == Element::FIRE) sc += 22.f;    // reverse melt x1.5
            else if (e.aura == Element::WATER) sc += 38.f; // freeze
        } else if (u.cls == UnitClass::WATER) {
            if (e.aura == Element::ICE) sc += 15.f;     // freeze
            if (e.aura == Element::FIRE) sc += 15.f;    // vaporize setup
        }
        // distance
        sc -= d * 1.1f;
        // frozen / charging / building targets
        if (e.freeze > 0) sc += 12.f;
        if (e.charge > 0) sc += 10.f;
        return sc;
    }

    const EnemyTrack* best_target(const UnitObs& u, float max_d, bool need_los) const {
        const EnemyTrack* best = nullptr;
        float bs = -1e9f;
        for (const auto& e : st.elist) {
            if (e.confidence < 0.3f) continue;
            Vec2 ep = lead_pos(e, 2.f);
            float d = dist(u.pos, ep);
            if (d > max_d) continue;
            if (need_los && !mi.los(u.pos, ep)) continue;
            float sc = target_score(u, e, d);
            if (sc > bs) { bs = sc; best = &e; }
        }
        return best;
    }

    // Generic direction steering: minimize goal field + tactical penalties
    Vec2 steer(const UnitObs& u, const std::vector<float>& goal_field,
               float approach_enemy, float kite_melee, float zone_w, float sep_w,
               Vec2 explicit_goal = Vec2{0.f, 0.f}, float explicit_w = 0.f) const {
        float cur_goal = mi.sample(goal_field, u.pos);
        float cur_melee = mi.sample(st.f_melee, u.pos);
        float cur_enemy = mi.sample(st.f_enemy, u.pos);
        float best_score = -1e9f;
        Vec2 best_dir{0.f, 0.f};
        bool allow_stay = true;
        for (int a = -1; a < NDIR; ++a) {
            Vec2 d = (a < 0) ? Vec2{0.f, 0.f} : Vec2{DIRX[a], DIRY[a]};
            float look1 = (a < 0) ? 0.f : 1.5f;
            float look2 = (a < 0) ? 0.f : 3.2f;
            Vec2 p1 = u.pos + d * look1;
            Vec2 p2 = u.pos + d * look2;
            float score = 0.f;
            if (a >= 0) {
                if (!mi.walk(p1)) continue;
                if (!mi.walk(p2)) score -= 80.f;
                // goal field descent (units 10 per cell)
                if (cur_goal < INF * 0.5f) {
                    float g1 = mi.sample(goal_field, p1);
                    float g2 = mi.sample(goal_field, p2);
                    if (g1 < INF * 0.5f) score += 2.0f * (cur_goal - g1) * 0.1f;
                    if (g2 < INF * 0.5f) score += 1.2f * (cur_goal - g2) * 0.1f;
                }
                // enemy approach / avoidance
                if (std::fabs(approach_enemy) > 0.01f && cur_enemy < INF * 0.5f) {
                    float e1 = mi.sample(st.f_enemy, p1);
                    if (e1 < INF * 0.5f) score += approach_enemy * (cur_enemy - e1) * 0.1f;
                }
                if (kite_melee > 0.01f && cur_melee < INF * 0.5f) {
                    float m1 = mi.sample(st.f_melee, p1);
                    float m2 = mi.sample(st.f_melee, p2);
                    if (m1 < INF * 0.5f) score += kite_melee * (m1 - cur_melee) * 0.1f;
                    if (m2 < INF * 0.5f) score += kite_melee * 0.5f * (m2 - cur_melee) * 0.1f;
                }
                // explicit goal attraction
                if (explicit_w > 0.01f) {
                    float d1 = dist(p1, explicit_goal), d0 = dist(u.pos, explicit_goal);
                    score += explicit_w * (d0 - d1);
                }
                // cliff safety (stronger when enemy melee nearby)
                float cd1 = mi.cliff_at(p1);
                float enemy_pressure = 0.f;
                for (const auto& e : st.elist) {
                    if (e.cls == UnitClass::MELEE && e.confidence > 0.3f) {
                        float ed0 = dist(u.pos, e.pos);
                        if (ed0 < 14.f) enemy_pressure = std::max(enemy_pressure, (14.f - ed0) / 14.f);
                    }
                }
                float cliff_margin = 5.2f + enemy_pressure * 2.0f;
                if (cd1 < cliff_margin)
                    score -= (cliff_margin - cd1) * (cliff_margin - cd1) * (8.0f + enemy_pressure * 8.0f);
                // zone boundary
                float z1 = dist(p1, st.zone_center);
                if (z1 > st.zone_radius - 3.f) {
                    float over = z1 - st.zone_radius + 3.f;
                    score -= (over * 1.2f + over * over * 0.6f) * zone_w;
                }
                // enemy sprayer danger
                for (const auto& sp : st.sprayers) {
                    float sd = dist(p1, sp.pos);
                    if (sd > 11.5f) continue;
                    score -= 3.0f * (11.5f - sd) * 0.2f;
                    // estimate aim direction toward our nearby units
                    Vec2 aim = (u.pos - sp.pos).norm();
                    Vec2 rel = (p1 - sp.pos).norm();
                    float ang = std::acos(clampf(dot(aim, rel), -1.f, 1.f));
                    if (ang < 0.75f && sd > 1.f) score -= 8.f;
                }
                // Reactive elemental-risk avoidance: ICE aura invites 2x melt from FIRE,
                // WATER aura invites freeze from ICE.
                if (u.aura == Element::ICE || u.aura == Element::WATER) {
                    for (const auto& e : st.elist) {
                        if (e.confidence < 0.3f) continue;
                        bool threat = (u.aura == Element::ICE && e.cls == UnitClass::FIRE) ||
                                      (u.aura == Element::WATER && e.cls == UnitClass::ICE);
                        if (!threat) continue;
                        float er = dist(p1, e.pos);
                        if (er < 18.f && mi.los(p1, e.pos))
                            score -= (18.f - er) * 0.9f;
                    }
                }
                // enemy melee threat & push-to-cliff lethality
                for (const auto& e : st.elist) {
                    if (e.cls != UnitClass::MELEE || e.confidence < 0.3f) continue;
                    float ed = dist(p1, e.pos);
                    if (ed < 6.f && u.cls != UnitClass::MELEE) score -= (6.f - ed) * 1.6f * kite_melee;
                    if (ed < 9.f) {
                        // enemy can push in ANY of 16 discrete directions roughly away from them;
                        // if any such push sends us off a cliff, this position is lethal
                        Vec2 away = (p1 - e.pos).norm();
                        bool lethal = false;
                        for (int a = 0; a < NDIR && !lethal; ++a) {
                            Vec2 pd{DIRX[a], DIRY[a]};
                            if (dot(pd, away) < 0.25f) continue;
                            if (mi.knockback_result(p1, pd, 4.5f) == 2) lethal = true;
                        }
                        if (lethal) score -= 220.f;
                        if (ed < 5.f && mi.cliff_at(p1) < 5.5f)
                            score -= (5.5f - mi.cliff_at(p1)) * 7.f;
                    }
                }
                // separation from allies (linear & light)
                if (sep_w > 0.01f) {
                    for (const auto& a : obs_allies_snapshot) {
                        if (a.id == u.id) continue;
                        float ad = dist(p1, a.pos);
                        if (ad < 1.7f) score -= sep_w * (1.7f - ad) * 1.4f;
                    }
                }
                // formation cohesion anchored to frontline (scouts ahead, ranged 6-8 behind melee)
                Vec2 fwd = (st.enemy_spawn - st.my_spawn).norm();
                float offs[5] = {2.f, 0.f, -10.f, -7.f, -4.f};
                float msum = 0.f; int mcnt = 0; float sup = -1e9f;
                for (const auto& a : obs_allies_snapshot) {
                    float ap = dot(a.pos, fwd);
                    if (a.cls == UnitClass::MELEE) { msum += ap; mcnt++; }
                    if (a.cls == UnitClass::SCOUT || a.cls == UnitClass::ICE || a.cls == UnitClass::FIRE)
                        sup = std::max(sup, ap);
                }
                float front = (mcnt > 0) ? msum / mcnt
                                         : dot(Vec2{st.ally_centroid_x, st.ally_centroid_y}, fwd);
                float target_proj = front + offs[(int)u.cls];
                score += 0.55f * (target_proj - dot(p1, fwd));
                if (u.cls == UnitClass::MELEE && sup > -1e8f && dot(p1, fwd) > sup + 5.f)
                    score -= (dot(p1, fwd) - sup - 5.f) * 2.0f;
                // momentum
                Vec2 ld = last_dir[u.id];
                if (ld.len2() > 0.01f) score += 0.45f * dot(d, ld);
            }
            if (allow_stay) score -= 1.2f; // slight inertia penalty to staying still
            if (score > best_score) { best_score = score; best_dir = d; }
        }
        return best_dir;
    }

    std::vector<UnitObs> obs_allies_snapshot;
    Vec2 last_dir[100];
    Vec2 prev_pos[100];
    int stuck_ticks[100] = {};
    Vec2 planned_ice_pos[100];
    int planned_ice_tick[100] = {};

    // Pick best PUSH direction for melee
    bool choose_push(const UnitObs& u, Vec2& out_dir, float& out_score) const {
        bool any = false;
        out_score = 0.f; out_dir = {1.f, 0.f};
        for (int a = 0; a < NDIR; ++a) {
            Vec2 d{DIRX[a], DIRY[a]};
            float sc = 0.f; int hits = 0;
            for (const auto& e : st.elist) {
                if (e.confidence < 0.3f) continue;
                Vec2 ep = lead_pos(e, 1.f);
                Vec2 rel = ep - u.pos;
                float ed = rel.len();
                if (ed > 3.8f + 0.5f) {
                    // point-blank 1.5 all-direction still applies if very close
                    continue;
                }
                if (ed < 1.5f) {
                    // always hit
                } else {
                    float cosv = clampf(dot(rel.norm(), d), -1.f, 1.f);
                    if (std::acos(cosv) > 75.f * PI_F / 180.f) continue;
                }
                hits++;
                Vec2 dest = push_target(ep, d, 4.5f, mi);
                uint8_t dt = (dest.x >= 0 && dest.x < MAP_W && dest.y >= 0 && dest.y < MAP_H)
                             ? mi.tile[cid((int)dest.x, (int)dest.y)] : 1;
                if (dt == 2) sc += 320.f + (1.f - e.hp / std::max(1.f, e.max_hp)) * 20.f;
                else {
                    sc += 22.f + (e.cls == UnitClass::ICE || e.cls == UnitClass::FIRE ? 10.f : 0.f);
                    if (dt == 1) sc += 8.f; // wall bonus
                }
                if (e.charge >= 8) sc += 35.f;   // interrupt charged FIRE shot
                if (hits >= 2) sc += 20.f;       // multi-hit value
                sc += (1.f - e.hp / std::max(1.f, e.max_hp)) * 12.f;
            }
            if (hits > 0) {
                any = true;
                if (sc > out_score) { out_score = sc; out_dir = d; }
            }
        }
        return any && out_score >= 50.f;
    }

    UnitCmd decide_unit(const MapData& /*map*/, const TeamObs& obs, const UnitObs& u) {
        UnitCmd cmd;
        cmd.unit_id = u.id;
        if (u.freeze_timer > 0) return cmd;
        cmd.type = CmdType::MOVE;
        cmd.dx = 1.f; cmd.dy = 0.f;

        // Cohesive lane assignment: main force center, scouts & a few flankers on outer lanes
        int lane = 1;
        if (u.cls == UnitClass::SCOUT) lane = (u.id % 2) ? 0 : 2;
        else if (u.id % 6 == 0) lane = (u.id % 12 == 0) ? 0 : 2;
        const std::vector<float>* gfield = &st.f_lane[lane];
        float approach = 0.f, kite = 0.f, zone_w = 1.f, sep = 1.0f;
        Vec2 ex_goal{0.f, 0.f}; float ex_w = 0.f;

        // Dynamic range control based on nearest known enemy
        float near_e = INF;
        for (const auto& e : st.elist) {
            if (e.confidence > 0.3f) near_e = std::min(near_e, dist(u.pos, e.pos));
        }
        float dmin = 0.f, dmax = 3.f;
        switch (u.cls) {
            case UnitClass::MELEE: dmin = 0.f;  dmax = 3.5f;  sep = 0.55f; break;
            case UnitClass::SCOUT: dmin = 8.f;  dmax = 12.f;  sep = 1.1f;  break;
            case UnitClass::FIRE:  dmin = 9.f;  dmax = 16.f;  sep = 1.3f;  break;
            case UnitClass::ICE:   dmin = 8.f;  dmax = 14.5f; sep = 1.3f;  break;
            case UnitClass::WATER: dmin = 5.f;  dmax = 9.5f;  sep = 1.1f;  break;
        }
        if (near_e > dmax) { approach = 1.7f; kite = 0.25f; }
        else if (near_e < dmin) { approach = 0.0f; kite = 1.6f; }
        else { approach = 0.35f; kite = 0.65f; }
        if (u.cls == UnitClass::MELEE) {
            // hold defensive line until enemies are within engagement range
            approach = (near_e < 19.f) ? 2.1f : 0.25f;
            kite = 0.15f;
        }
        // Zone containment: never lose the shrink war by wandering outside the safe circle
        if (dist(u.pos, st.zone_center) > st.zone_radius - 4.f) {
            ex_goal = st.zone_center;
            ex_w = 4.5f;
            kite *= 0.35f;
        }

        // Watchtower capture assignment: route along cliff-safe field
        if (st.assigned_wt[u.id] >= 0) {
            int wk = st.assigned_wt[u.id];
            gfield = &mi.wt_field[wk];
            Vec2 wpos = mi.watchtowers[wk];
            if (dist(u.pos, wpos) <= 3.6f) {
                ex_goal = wpos; ex_w = 0.3f;
            }
        }

        // ---- Actions (attack / skills) ----
        const EnemyTrack* tgt = nullptr;
        Vec2 tp{};
        float td = 1e9f;

        if (u.cls == UnitClass::MELEE) {
            // 1) High-value PUSH (cliff kill / multi-hit / interrupt) takes priority
            if (u.push_cd <= 0.f) {
                Vec2 pdir; float pscore;
                if (choose_push(u, pdir, pscore)) {
                    cmd.type = CmdType::PUSH; cmd.dx = pdir.x; cmd.dy = pdir.y;
                    return cmd;
                }
            }
            // 2) Sustained melee attack (30 dmg / 0.7s)
            tgt = best_target(u, 4.5f, false);
            if (tgt && u.atk_cd <= 0.f) {
                tp = lead_pos(*tgt, 1.f); td = dist(u.pos, tp);
                if (td <= 3.2f) {
                    cmd.type = CmdType::ATTACK; cmd.target_id = tgt->id;
                    cmd.dx = (tp - u.pos).norm().x; cmd.dy = (tp - u.pos).norm().y;
                    return cmd;
                }
            }
            // 3) DASH (including free second dash)
            bool can_dash = ((u.dash_cd <= 0.f) || (u.dash_recast_timer > 0)) &&
                            (((st.tick + u.id * 7) % 3 == 0) || u.dash_recast_timer > 0) &&
                            u.hp > u.max_hp * 0.35f;
            if (can_dash) {
                // pick best dash target within 15 cells (prefer squishy backline + safe landing)
                const EnemyTrack* dtgt = nullptr; float dbs = -1e9f;
                for (const auto& e : st.elist) {
                    if (e.confidence < 0.3f) continue;
                    Vec2 dp = lead_pos(e, 3.f);
                    float dd = dist(u.pos, dp);
                    if (dd < 3.8f || dd > 15.f) continue;
                    float sc = target_score(u, e, dd);
                    if (e.cls != UnitClass::MELEE) sc += 14.f; // jump the backline
                    Vec2 dir = (dp - u.pos).norm();
                    Vec2 land = u.pos + dir * 7.5f;
                    if (!mi.walk(land)) sc -= 100.f;
                    if (mi.cliff_at(land) < 2.5f) sc -= 40.f;
                    if (sc > dbs) { dbs = sc; dtgt = &e; }
                }
                if (dtgt) {
                    Vec2 dp = lead_pos(*dtgt, 3.f);
                    Vec2 dir = (dp - u.pos).norm();
                    Vec2 land = u.pos + dir * 7.5f;
                    if (mi.walk(land)) {
                        cmd.type = CmdType::DASH; cmd.dx = dir.x; cmd.dy = dir.y;
                        cmd.target_id = dtgt->id;
                        last_dir[u.id] = dir;
                        return cmd;
                    }
                } else if (u.dash_recast_timer > 0 && u.hp < u.max_hp * 0.5f) {
                    // free escape dash toward friendly centroid
                    Vec2 dir = Vec2{st.ally_centroid_x - u.pos.x, st.ally_centroid_y - u.pos.y}.norm();
                    if (mi.walk(u.pos + dir * 6.f)) {
                        cmd.type = CmdType::DASH; cmd.dx = dir.x; cmd.dy = dir.y;
                        return cmd;
                    }
                }
            }
        } else if (u.cls == UnitClass::SCOUT) {
            // Build relay tower early if assigned & safe
            if (build_assign[u.id] && !u.built_tower) {
                float de = mi.sample(st.f_enemy, u.pos) * 0.1f;
                if (de > 11.f || st.tick > 220) {
                    cmd.type = CmdType::BUILD_TOWER; cmd.dx = 0.f; cmd.dy = 0.f;
                    return cmd;
                }
            }
            tgt = best_target(u, 12.5f, true);
            if (tgt && u.atk_cd <= 0.f) {
                tp = lead_pos(*tgt, dist(u.pos, tgt->pos) / 28.f);
                if (dist(u.pos, tp) <= 12.8f && mi.los(u.pos, tp)) {
                    cmd.type = CmdType::ATTACK; cmd.tx = tp.x; cmd.ty = tp.y; cmd.target_id = tgt->id;
                    return cmd;
                }
            }
        } else if (u.cls == UnitClass::FIRE) {
            float near_melee = INF;
            for (const auto& e : st.elist) if (e.cls == UnitClass::MELEE && e.confidence > 0.3f)
                near_melee = std::min(near_melee, dist(u.pos, e.pos));
            // Find best target within current charge range
            float maxr = (u.charge_ticks >= 12) ? 18.2f : (u.charge_ticks >= 7 ? 15.0f : 10.3f);
            tgt = best_target(u, maxr, true);
            // Release conditions: full/high charge, or urgent close threat
            bool urgent = (near_melee < 5.5f && u.charge_ticks >= 3);
            bool full = (u.charge_ticks >= 12 && tgt != nullptr);
            bool maxed = (u.charge_ticks >= 15 && tgt != nullptr);
            bool imminent_ice = false;
            if (tgt) for (const auto& ip : st.ice_plans)
                if (dist(tgt->pos, ip.pos) < 2.6f && ip.impact_tick - st.tick <= 4) { imminent_ice = true; break; }
            bool combo = (u.charge_ticks >= 9 && tgt != nullptr &&
                          (tgt->aura == Element::ICE || tgt->aura == Element::WATER ||
                           tgt->hp < 35.f || imminent_ice));
            if (tgt && u.atk_cd <= 0.f && (full || maxed || combo || urgent)) {
                Vec2 aim = lead_pos(*tgt, dist(u.pos, tgt->pos) / 32.f);
                // charged knockback cliff-kill bonus: pick target/direction if available
                if (u.charge_ticks >= 12) {
                    for (const auto& e : st.elist) {
                        if (e.confidence < 0.3f) continue;
                        float d = dist(u.pos, e.pos);
                        if (d > 18.f || !mi.los(u.pos, e.pos)) continue;
                        Vec2 aim2 = lead_pos(e, d / 32.f);
                        Vec2 dir = (aim2 - u.pos).norm();
                        if (mi.knockback_result(aim2, dir, 2.5f) == 2) {
                            tgt = &e; aim = aim2; break;
                        }
                    }
                }
                cmd.type = CmdType::RELEASE; cmd.tx = aim.x; cmd.ty = aim.y; cmd.target_id = tgt->id;
                return cmd;
            }
            // Never crawl-charge while far from the front: close at full speed first
            float nearest_any = INF;
            for (const auto& e : st.elist) {
                if (e.confidence > 0.3f) nearest_any = std::min(nearest_any, dist(u.pos, e.pos));
            }
            bool has_shot = false;
            for (const auto& e : st.elist) {
                if (e.confidence > 0.3f && dist(u.pos, e.pos) <= 18.f && mi.los(u.pos, e.pos)) {
                    has_shot = true; break;
                }
            }
            if (has_shot && near_melee > 4.0f) {
                cmd.type = CmdType::CHARGE;
                Vec2 d = steer(u, *gfield, approach, kite, zone_w, sep, ex_goal, ex_w);
                cmd.dx = d.x * 0.8f; cmd.dy = d.y * 0.8f;
                return cmd;
            }
            if (tgt && u.atk_cd <= 0.f) {
                Vec2 aim = lead_pos(*tgt, dist(u.pos, tgt->pos) / 32.f);
                cmd.type = CmdType::RELEASE; cmd.tx = aim.x; cmd.ty = aim.y; cmd.target_id = tgt->id;
                return cmd;
            }
        } else if (u.cls == UnitClass::ICE) {
            // Find best lob point optimizing AOE over predicted enemy positions (+5 ticks flight)
            if (u.atk_cd <= 0.f && !st.elist.empty()) {
                Vec2 best_pt{}; float best_val = 0.f;
                std::vector<Vec2> cands;
                for (const auto& e : st.elist) {
                    if (e.confidence < 0.3f) continue;
                    cands.push_back(lead_pos(e, 5.f));
                }
                // also pair midpoints for clusters
                int nc = std::min(20, (int)cands.size());
                for (int i = 0; i < nc; ++i)
                    for (int j = i + 1; j < nc; ++j)
                        cands.push_back((cands[i] + cands[j]) * 0.5f);
                for (const Vec2& p : cands) {
                    float d = dist(u.pos, p);
                    if (d < 5.f || d > 16.f) continue;
                    float val = 0.f;
                    for (const auto& e : st.elist) {
                        if (e.confidence < 0.3f) continue;
                        Vec2 ep = lead_pos(e, 5.f);
                        float ed = dist(p, ep);
                        if (ed > 2.5f) continue;
                        float dm = 22.f - 13.f * (ed / 2.4f);
                        dm = std::max(9.f, dm);
                        if (e.aura == Element::FIRE) dm *= 1.5f;
                        else if (e.aura == Element::WATER) dm += 18.f; // freeze interrupts
                        val += dm * e.confidence;
                        if (e.id == st.focus_id[0]) val += 14.f;
                        if (e.aura == Element::NONE) { // setup melt for nearby friendly FIRE
                            for (const auto& f : obs_allies_snapshot)
                                if (f.cls == UnitClass::FIRE && dist(f.pos, ep) < 17.f) { val += 10.f; break; }
                        }
                        if (ed < 1.3f && mi.knockback_result(ep, (ep - p).norm(), 1.8f) == 2)
                            val += 160.f;
                        if (e.hp < dm + 5.f) val += 30.f;
                    }
                    if (val > best_val) { best_val = val; best_pt = p; }
                }
                if (best_val > 6.f) {
                    planned_ice_pos[u.id] = best_pt;
                    planned_ice_tick[u.id] = st.tick + 5;
                    cmd.type = CmdType::ATTACK; cmd.tx = best_pt.x; cmd.ty = best_pt.y;
                    return cmd;
                }
            }
        } else if (u.cls == UnitClass::WATER) {
            if (u.atk_cd <= 0.f && u.water_channel_ticks == 0) {
                // place sprayer when enemies are within ~10 (predict +6 ticks)
                Vec2 best_dir{}; float best_val = 0.f;
                for (int a = 0; a < NDIR; ++a) {
                    Vec2 d{DIRX[a], DIRY[a]};
                    float val = 0.f; int hits = 0;
                    for (const auto& e : st.elist) {
                        if (e.confidence < 0.35f) continue;
                        Vec2 ep = lead_pos(e, 6.f);
                        Vec2 rel = ep - u.pos;
                        float ed = rel.len();
                        if (ed > 11.5f || ed < 0.5f) continue;
                        float ang = std::acos(clampf(dot(rel.norm(), d), -1.f, 1.f));
                        if (ang > 32.f * PI_F / 180.f) continue;
                        hits++;
                        val += 20.f * e.confidence;
                        if (e.id == st.focus_id[0]) val += 12.f;
                        if (e.aura == Element::ICE) val += 18.f;
                        if (e.aura == Element::FIRE) val += 10.f;
                        if (e.aura == Element::NONE) {
                            for (const auto& f : obs_allies_snapshot)
                                if (f.cls == UnitClass::ICE && dist(f.pos, ep) < 16.f) { val += 8.f; break; }
                        }
                        if (mi.knockback_result(ep, d, 1.4f) == 2) val += 150.f;
                        if (e.hp < 25.f) val += 18.f;
                    }
                    if (val > best_val) { best_val = val; best_dir = d; }
                }
                if (best_val > 8.f) {
                    cmd.type = CmdType::ATTACK; cmd.tx = u.pos.x + best_dir.x * 5.f;
                    cmd.ty = u.pos.y + best_dir.y * 5.f;
                    return cmd;
                }
            }
        }

        // ---- Movement ----
        Vec2 dir = steer(u, *gfield, approach, kite, zone_w, sep, ex_goal, ex_w);
        if (stuck_ticks[u.id] >= 8) {
            // escape potential-field local minimum: head toward zone center with slight per-unit jitter
            Vec2 esc = (st.zone_center - u.pos).norm();
            float ang = ((u.id % 7) - 3) * 0.12f;
            Vec2 j{esc.x * std::cos(ang) - esc.y * std::sin(ang),
                   esc.x * std::sin(ang) + esc.y * std::cos(ang)};
            if (mi.walk(u.pos + j * 1.5f)) dir = j;
            stuck_ticks[u.id] = 0;
        }
        if (dir.len2() > 0.01f) {
            cmd.type = CmdType::MOVE; cmd.dx = dir.x; cmd.dy = dir.y;
            last_dir[u.id] = dir;
        }
        return cmd;
    }
};

} // namespace

int main() {
    MyBot bot;
    return elemwar::run_stdio_bot(bot);
}
