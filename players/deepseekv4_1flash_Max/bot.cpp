// Elemental War: Vanguard — VanguardMind contestant
// C++20, zero external dependencies. All navigation and tactics are derived from the
// MapData passed in through the protocol (no map-specific coordinates or routes).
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

constexpr int MW = MAP_W;
constexpr int MH = MAP_H;
constexpr int NC = MW * MH;
constexpr float BIG = 1e30f;
constexpr float TAU = 6.28318530717958647692f;

inline Vec2 vmul(Vec2 a, float s) { return {a.x * s, a.y * s}; }
inline float clampf(float x, float a, float b) { return x < a ? a : (x > b ? b : x); }
inline float norm_angle(float a) {
    while (a > PI_F) a -= TAU;
    while (a < -PI_F) a += TAU;
    return a;
}
inline float class_speed(UnitClass c) {
    switch (c) {
        case UnitClass::SCOUT: return 6.6f;
        case UnitClass::MELEE: return 6.0f;
        case UnitClass::FIRE: return 4.4f;
        case UnitClass::ICE: return 4.4f;
        case UnitClass::WATER: return 4.6f;
    }
    return 4.5f;
}
inline float class_range(UnitClass c) {
    switch (c) {
        case UnitClass::SCOUT: return 12.5f;
        case UnitClass::MELEE: return 3.0f;
        case UnitClass::FIRE: return 18.0f;
        case UnitClass::ICE: return 16.0f;
        case UnitClass::WATER: return 11.0f;
    }
    return 10.f;
}

struct EnemyTrack {
    bool valid = false;
    Vec2 pos{};              // position snapshot at sightTick
    Vec2 vel{};              // smoothed units / tick
    int sightTick = -100000;
    int lastSeenObs = -100000;
    int hp = 0;
    int maxHp = 1;
    int freeze = 0;
    int charge = 0;
    Element aura = Element::NONE;
    UnitClass cls = UnitClass::SCOUT;
};

struct PathCache {
    std::vector<Vec2> pts;
    int idx = 0;
    int goalCell = -1;
    int lastTick = -100000;
};

struct HeapNode {
    float f;
    int idx;
    bool operator<(const HeapNode& o) const { return f > o.f; } // min heap
};

struct AStarScratch {
    std::array<float, NC> g;
    std::array<int, NC> parent;
    std::array<uint32_t, NC> stampArr;
    uint32_t stamp = 0;
    AStarScratch() { stampArr.fill(0); }
};

static inline int cell_index(Vec2 p) {
    int x = (int)std::floor(p.x), y = (int)std::floor(p.y);
    if (x < 0) x = 0; else if (x >= MW) x = MW - 1;
    if (y < 0) y = 0; else if (y >= MH) y = MH - 1;
    return y * MW + x;
}

// ---------------------------------------------------------------------------
class VanguardMind : public IBot {
    ThreadPool pool{MAX_BOT_THREADS};
    MapData M;
    int myTeam = 0;
    Roster myRoster{};
    Roster oppRoster{};

    std::array<uint8_t, NC> walk{};
    std::array<uint16_t, NC> cliffDist{};
    std::array<float, NC> cellCost{};
    std::array<uint8_t, NC> wallDist{};

    bool prepared = false;
    bool initialised = false;
    float cliffRatio = 0.f, wallRatio = 0.f;
    Vec2 ownSpawn{60.f, 40.f};
    Vec2 enemySpawn{60.f, 40.f};
    Vec2 mapCenter{60.f, 40.f};
    float spawnRadius = 10.f;

    std::array<EnemyTrack, 100> tracks{};
    std::array<PathCache, 100> paths{};
    std::array<Vec2, 100> squadGoal{};
    std::array<uint8_t, 100> squadActive{};
    int numSquads = 0;
    std::array<uint8_t, 100> builderRole{};
    std::array<uint8_t, 100> localIndex{};
    std::array<int, 100> lastTarget{};
    std::array<int, 100> lastDashTick{};
    std::array<int, 100> lastMoveTick{};
    Vec2 teamCentroid{60.f, 40.f};
    int aliveOwn = 50;
    int aliveSeenEnemy = 0;
    int aliveEstimateEnemy = 50;

    static AStarScratch& scratch() {
        thread_local AStarScratch s;
        return s;
    }

public:
    std::string name() const override { return "VanguardMind"; }

    // -----------------------------------------------------------------------
    // Draft: a robust fire/ice "melt" core, with a few empirically calibrated
    // counter-draft pivots. All thresholds use projected final counts, never
    // raw early-pick counts (which caused silly overreactions in V1..V3).
    // -----------------------------------------------------------------------
    std::vector<UnitClass> draft_pick(const MapData& map, int /*team*/, int /*turn*/, int pick_count,
                                      const Roster& my_cur, const Roster& opp_cur) override {
        prepare_map(map);
        // {SCOUT, MELEE, FIRE, ICE, WATER}. Composition follows terrain
        // geometry, never a map id: cliff-heavy arenas reward our 20-vanguard
        // push/dash army; tight stone mazes reward lobbed ice; the rest use
        // the melt core (best fixed roster in a 270-game self-play round robin,
        // 66.7% overall).
        std::array<int, 5> tgt = {4, 10, 19, 15, 2};
        if (cliffRatio > 0.060f) tgt = {4, 20, 13, 8, 5};
        else if (wallRatio > 0.095f) tgt = {4, 10, 19, 14, 3};
        // The opponent's public counts are visible, but a 270-game round-robin
        // showed that premature counter-pivots (from extrapolating 14 picks)
        // were exploited by later flexibility. Melt is the robust equilibrium;
        // we therefore commit to it and keep our own late picks hidden in plan.
        (void)opp_cur;

        // Never reduce below picks already made, keep total exactly 50.
        std::array<int, 5> cur = my_cur.counts;
        for (int c = 0; c < 5; ++c) if (tgt[c] < cur[c]) tgt[c] = cur[c];
        int sum = 0; for (int c = 0; c < 5; ++c) sum += tgt[c];
        while (sum > 50) {
            int bi = -1; float bv = -1e9f;
            for (int c = 0; c < 5; ++c) {
                if (tgt[c] <= cur[c]) continue;
                float v = (float)tgt[c] + (c == 1 ? -1.5f : 0.f);
                if (v > bv) { bv = v; bi = c; }
            }
            if (bi < 0) break;
            --tgt[bi]; --sum;
        }
        while (sum < 50) {
            int bi = 0; float bv = -1e9f;
            for (int c = 0; c < 5; ++c) {
                float pref = (c == 2 ? 1.2f : c == 1 ? 0.8f : c == 3 ? 0.5f : 0.f) + (float)tgt[c] * 0.05f;
                if (pref > bv) { bv = pref; bi = c; }
            }
            ++tgt[bi]; ++sum;
        }

        std::vector<UnitClass> picks;
        picks.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int bestC = 1; float bestV = -1e9f;
            for (int c = 0; c < 5; ++c) {
                float deficit = (float)(tgt[c] - cur[c]);
                float v = deficit * 10.f;
                // Slight priority to scarce, high-impact roles early.
                if (cur[c] == 0) v += (c == 3 ? 1.1f : c == 4 ? 0.8f : c == 2 ? 0.7f : c == 1 ? 1.0f : 0.5f);
                if (v > bestV + 1e-4f) { bestV = v; bestC = c; }
            }
            ++cur[bestC];
            picks.push_back((UnitClass)bestC);
        }
        return picks;
    }

    void on_draft_complete(const MapData& map, int team, const Roster& rb, const Roster& rr) override {
        prepare_map(map);
        myTeam = team;
        myRoster = rb;
        oppRoster = rr;
        aliveEstimateEnemy = 0;
        for (int c = 0; c < 5; ++c) aliveEstimateEnemy += (team == 0 ? rr.counts[c] : rb.counts[c]);
    }

    // -----------------------------------------------------------------------
    // Map preparation: distance transforms and path-cost field.
    // -----------------------------------------------------------------------
    void prepare_map(const MapData& map) {
        if (prepared && M.tiles == map.tiles && M.watchtowers.size() == map.watchtowers.size()) {
            M = map;
            return;
        }
        M = map;
        prepared = true;
        int nCliff = 0, nWall = 0;
        for (int y = 0; y < MH; ++y) for (int x = 0; x < MW; ++x) {
            int i = y * MW + x;
            walk[i] = (M.tiles[i] == Tile::OPEN) ? 1 : 0;
            if (M.tiles[i] == Tile::CLIFF) ++nCliff;
            if (M.tiles[i] == Tile::WALL) ++nWall;
        }
        cliffRatio = (float)nCliff / (float)NC;
        wallRatio = (float)nWall / (float)NC;
        mapCenter = {MW * 0.5f, MH * 0.5f};

        // Multi-source 8-neighbour BFS from all non-walkable tiles.
        std::queue<int> q;
        cliffDist.fill(9999);
        for (int i = 0; i < NC; ++i) {
            if (M.tiles[i] == Tile::CLIFF) { cliffDist[i] = 0; q.push(i); }
        }
        const int ddx[8] = {1,-1,0,0,1,1,-1,-1};
        const int ddy[8] = {0,0,1,-1,1,-1,1,-1};
        while (!q.empty()) {
            int cur = q.front(); q.pop();
            int cx = cur % MW, cy = cur / MW;
            int nd = cliffDist[cur] + 1;
            for (int k = 0; k < 8; ++k) {
                int nx = cx + ddx[k], ny = cy + ddy[k];
                if (nx < 0 || ny < 0 || nx >= MW || ny >= MH) continue;
                int ni = ny * MW + nx;
                if (cliffDist[ni] > nd) { cliffDist[ni] = (uint16_t)nd; q.push(ni); }
            }
        }
        // BFS distance to blocking terrain (walls or cliff), for gentle safety preference.
        wallDist.fill(250);
        std::queue<int> qb;
        for (int i = 0; i < NC; ++i) if (!walk[i]) { wallDist[i] = 0; qb.push(i); }
        while (!qb.empty()) {
            int cur = qb.front(); qb.pop();
            int cx = cur % MW, cy = cur / MW;
            int nd = wallDist[cur] + 1;
            for (int k = 0; k < 4; ++k) {
                int nx = cx + ddx[k], ny = cy + ddy[k];
                if (nx < 0 || ny < 0 || nx >= MW || ny >= MH) continue;
                int ni = ny * MW + nx;
                if (wallDist[ni] > nd) { wallDist[ni] = (uint8_t)std::min(nd, 250); qb.push(ni); }
            }
        }
        for (int i = 0; i < NC; ++i) {
            float c = 1.0f;
            int cd = cliffDist[i];
            if (cd <= 1) c += 4.0f;
            else if (cd <= 2) c += 2.0f;
            else if (cd <= 3) c += 0.9f;
            else if (cd <= 4) c += 0.55f;
            else if (cd <= 5) c += 0.2f;
            if (wallDist[i] <= 1) c += 0.12f;
            cellCost[i] = c;
        }
        for (auto& p : paths) { p.pts.clear(); p.idx = 0; p.goalCell = -1; p.lastTick = -100000; }
        tracks = {};
        squadActive.fill(0);
        builderRole.fill(0);
        lastTarget.fill(-1);
        lastDashTick.fill(-100000);
        lastMoveTick.fill(-100000);
        initialised = false;
    }

    // -----------------------------------------------------------------------
    // Visibility / tracking utilities
    // -----------------------------------------------------------------------
    inline Vec2 predict_now(const EnemyTrack& t, int tick) const {
        float dt = (float)(tick - t.sightTick);
        if (dt < 0.f) dt = 0.f;
        return {t.pos.x + t.vel.x * dt, t.pos.y + t.vel.y * dt};
    }

    inline bool track_live(const EnemyTrack& t, int tick, int maxAge = 5) const {
        if (!t.valid || t.hp <= 0) return false;
        int age = tick - t.sightTick;
        return age >= -1 && age <= maxAge;
    }

    void update_tracks(const TeamObs& obs) {
        std::array<Sighting, 100> best;
        std::array<int, 100> bestTick;
        bestTick.fill(-1000000000);
        for (const auto& u : obs.my_units) {
            for (const auto& s : u.visible_enemies) {
                int id = s.unit_id;
                if (id < 0 || id >= 100) continue;
                if (s.tick > bestTick[id]) { bestTick[id] = s.tick; best[id] = s; }
            }
        }
        for (int id = 0; id < 100; ++id) {
            if (bestTick[id] < 0) continue;
            const Sighting& s = best[id];
            EnemyTrack& t = tracks[id];
            if (t.valid && s.tick <= t.sightTick) {
                // Same or older snapshot: only refresh presence.
                t.lastSeenObs = obs.tick;
                continue;
            }
            if (t.valid) {
                int dt = s.tick - t.sightTick;
                if (dt >= 1 && dt <= 5) {
                    Vec2 raw = vmul(s.pos - t.pos, 1.0f / (float)dt);
                    // Smooth noise but keep responsiveness: newest sample dominates.
                    t.vel = vmul(t.vel, 0.32f) + vmul(raw, 0.68f);
                } else {
                    t.vel = {0.f, 0.f};
                }
                float cap = class_speed(s.cls) * 0.1f * 1.32f;
                float vl = t.vel.len();
                if (vl > cap && vl > 1e-5f) t.vel = vmul(t.vel, cap / vl);
            } else {
                t.valid = true;
                t.vel = {0.f, 0.f};
            }
            t.pos = s.pos;
            t.sightTick = s.tick;
            t.lastSeenObs = obs.tick;
            t.hp = std::max(0, (int)std::ceil(s.hp));
            t.maxHp = std::max(1, (int)std::ceil(s.max_hp));
            t.freeze = s.freeze_timer;
            t.charge = s.charge_ticks;
            t.aura = s.aura;
            t.cls = s.cls;
        }
        // Retire very old intelligence (TTL by observation age).
        aliveSeenEnemy = 0;
        for (int id = 0; id < 100; ++id) {
            EnemyTrack& t = tracks[id];
            if (!t.valid) continue;
            if (obs.tick - t.lastSeenObs > INTEL_TTL_TICKS) {
                t.valid = false;
            } else if (obs.tick - t.lastSeenObs <= 12) {
                ++aliveSeenEnemy;
            }
        }
    }

    // -----------------------------------------------------------------------
    // Target selection / spatial helpers
    // -----------------------------------------------------------------------
    float target_score(const UnitObs& u, const EnemyTrack& t, int tick) const {
        Vec2 p = predict_now(t, tick);
        float d = dist(u.pos, p);
        float sc = d;
        float hpf = (float)t.hp / (float)std::max(1, t.maxHp);
        sc -= 4.5f * (1.f - clampf(hpf, 0.f, 1.f)); // wounded targets are precious
        if (t.charge > 0) sc -= 2.5f;
        if (t.freeze > 0) sc -= 1.5f;
        if (u.cls == UnitClass::SCOUT) {
            // Out-of-range or blocked targets must never beat a shootable one
            // merely because of an aura/low-HP bonus.
            if (d > 12.5f) sc += 30.f + (d - 12.5f) * 7.f;
            if (!has_los(M, u.pos, p)) sc += 22.f;
            if (t.cls == UnitClass::MELEE && d < 6.f) sc -= 1.f;
        } else if (u.cls == UnitClass::FIRE) {
            if (d > 18.f) sc += 30.f + (d - 18.f) * 7.f;
            if (!has_los(M, u.pos, p)) sc += 26.f;
            if (t.aura == Element::ICE) sc -= 12.f;
            else if (t.aura == Element::WATER) sc -= 5.f;
            else if (t.aura == Element::FIRE) sc -= 0.8f;
        } else if (u.cls == UnitClass::ICE) {
            if (d > 16.f) sc += 30.f + (d - 16.f) * 6.f;
            if (d < 4.5f) sc += 12.f + (4.5f - d) * 3.0f;
            if (t.aura == Element::WATER) sc -= 5.f;
            else if (t.aura == Element::FIRE) sc -= 2.8f;
        } else if (u.cls == UnitClass::WATER) {
            if (d > 11.f) sc += 30.f + (d - 11.f) * 7.f;
            if (!has_los(M, u.pos, p)) sc += 18.f;
            if (t.aura == Element::ICE) sc -= 5.f;
            else if (t.aura == Element::FIRE) sc -= 2.5f;
        } else if (u.cls == UnitClass::MELEE) {
            if (t.cls == UnitClass::MELEE) sc += 2.8f;
            if (t.cls == UnitClass::FIRE || t.cls == UnitClass::ICE || t.cls == UnitClass::WATER) sc -= 1.4f;
            if (d > 22.f) sc += (d - 22.f) * 0.7f;
        }
        return sc;
    }

    int best_target(const UnitObs& u, int tick, int maxAge = 5) const {
        int best = -1; float bs = BIG;
        for (int id = 0; id < 100; ++id) {
            const EnemyTrack& t = tracks[id];
            if (!track_live(t, tick, maxAge)) continue;
            float s = target_score(u, t, tick);
            if (s < bs) { bs = s; best = id; }
        }
        return best;
    }

    Vec2 nearest_open(Vec2 p) const {
        int sx = (int)std::floor(p.x), sy = (int)std::floor(p.y);
        sx = std::clamp(sx, 0, MW - 1); sy = std::clamp(sy, 0, MH - 1);
        int si = sy * MW + sx;
        if (walk[si]) return {sx + 0.5f, sy + 0.5f};
        for (int r = 1; r <= 30; ++r) {
            float bd = BIG; Vec2 bp{60.f, 40.f}; bool found = false;
            for (int dy = -r; dy <= r; ++dy) for (int dx = -r; dx <= r; ++dx) {
                if (std::abs(dx) != r && std::abs(dy) != r) continue;
                int x = sx + dx, y = sy + dy;
                if (x < 0 || y < 0 || x >= MW || y >= MH) continue;
                if (!walk[y * MW + x]) continue;
                Vec2 q{x + 0.5f, y + 0.5f};
                float dd = dist2(q, p);
                if (dd < bd) { bd = dd; bp = q; found = true; }
            }
            if (found) return bp;
        }
        return {60.f, 40.f};
    }

    bool direct_clear(Vec2 a, Vec2 b, bool safeCliff = true) const {
        float d = dist(a, b);
        if (d < 1e-4f) return true;
        int n = std::max(1, (int)std::ceil(d * 3.5f));
        for (int i = 0; i <= n; ++i) {
            Vec2 p = a + vmul(b - a, (float)i / (float)n);
            int ix = (int)std::floor(p.x), iy = (int)std::floor(p.y);
            if (ix < 0 || iy < 0 || ix >= MW || iy >= MH) return false;
            int ci = iy * MW + ix;
            if (!walk[ci]) return false;
            if (safeCliff && i > 0 && cliffDist[ci] < 3) return false;
        }
        return true;
    }

    // A* on the 120x80 grid with cliff-proximity costs.  Returns cell-center waypoints.
    bool astar(Vec2 from, Vec2 goal, std::vector<Vec2>& out) const {
        out.clear();
        int sx = std::clamp((int)std::floor(from.x), 0, MW - 1);
        int sy = std::clamp((int)std::floor(from.y), 0, MH - 1);
        int gx = std::clamp((int)std::floor(goal.x), 0, MW - 1);
        int gy = std::clamp((int)std::floor(goal.y), 0, MH - 1);
        int si = sy * MW + sx, gi = gy * MW + gx;
        if (!walk[si]) { Vec2 q = nearest_open(from); sx = (int)q.x; sy = (int)q.y; si = sy * MW + sx; }
        if (!walk[gi]) { Vec2 q = nearest_open(goal); gx = (int)q.x; gy = (int)q.y; gi = gy * MW + gx; }
        if (si == gi) { out.push_back({gx + 0.5f, gy + 0.5f}); return true; }

        AStarScratch& S = scratch();
        ++S.stamp;
        if (S.stamp == 0) { S.stampArr.fill(0); ++S.stamp; }
        const uint32_t st = S.stamp;
        std::vector<HeapNode> heap;
        heap.reserve(256);
        S.stampArr[si] = st; S.g[si] = 0.f; S.parent[si] = -1;
        float h0 = std::hypot((float)(gx - sx), (float)(gy - sy));
        heap.push_back({h0, si});

        const int ddx[8] = {1,-1,0,0,1,1,-1,-1};
        const int ddy[8] = {0,0,1,-1,1,-1,1,-1};
        bool found = false;
        int expansions = 0;
        while (!heap.empty()) {
            std::pop_heap(heap.begin(), heap.end());
            HeapNode cur = heap.back(); heap.pop_back();
            int ci = cur.idx;
            if (S.stampArr[ci] != st) continue;
            if (cur.f > S.g[ci] + 1e-4f) continue; // stale heap entry
            if (ci == gi) { found = true; break; }
            if (++expansions > 12000) break;
            int cx = ci % MW, cy = ci / MW;
            for (int k = 0; k < 8; ++k) {
                int nx = cx + ddx[k], ny = cy + ddy[k];
                if (nx < 0 || ny < 0 || nx >= MW || ny >= MH) continue;
                int ni = ny * MW + nx;
                if (!walk[ni]) continue;
                if (ddx[k] != 0 && ddy[k] != 0) {
                    if (!walk[cy * MW + nx] || !walk[ny * MW + cx]) continue;
                }
                float step = (ddx[k] != 0 && ddy[k] != 0) ? 1.41421356f : 1.0f;
                float ng = S.g[ci] + step * cellCost[ni];
                if (S.stampArr[ni] != st) {
                    S.stampArr[ni] = st; S.g[ni] = ng; S.parent[ni] = ci;
                    float h = std::hypot((float)(gx - nx), (float)(gy - ny));
                    heap.push_back({ng + h, ni});
                    std::push_heap(heap.begin(), heap.end());
                } else if (ng + 1e-4f < S.g[ni]) {
                    S.g[ni] = ng; S.parent[ni] = ci;
                    float h = std::hypot((float)(gx - nx), (float)(gy - ny));
                    heap.push_back({ng + h, ni});
                    std::push_heap(heap.begin(), heap.end());
                }
            }
        }
        if (!found) return false;
        std::vector<int> rev;
        rev.reserve(128);
        for (int c = gi; c != -1; c = S.parent[c]) {
            rev.push_back(c);
            if (c == si) break;
            if (rev.size() > (size_t)NC + 2) break;
        }
        std::reverse(rev.begin(), rev.end());
        for (int c : rev) {
            if (c == si) continue;
            out.push_back({(c % MW) + 0.5f, (c / MW) + 0.5f});
        }
        if (out.empty()) out.push_back({gx + 0.5f, gy + 0.5f});
        return true;
    }

    Vec2 move_dir(int uid, Vec2 pos, Vec2 goal, int tick) {
        Vec2 g = goal;
        int gcx = std::clamp((int)std::floor(g.x), 0, MW - 1);
        int gcy = std::clamp((int)std::floor(g.y), 0, MH - 1);
        int gci = gcy * MW + gcx;
        if (!walk[gci]) g = nearest_open(g);
        float d = dist(pos, g);
        if (d < 0.12f) return {0.f, 0.f};
        if (direct_clear(pos, g, true)) return vmul(g - pos, 1.0f / d);

        PathCache& pc = paths[uid];
        int tgci = cell_index(g);
        bool recompute = (pc.goalCell != tgci) || (tick - pc.lastTick > 7) || pc.idx >= (int)pc.pts.size();
        if (recompute) {
            bool ok = astar(pos, g, pc.pts);
            pc.idx = 0; pc.goalCell = tgci; pc.lastTick = tick;
            if (!ok || pc.pts.empty()) {
                Vec2 v = g - pos; float l = v.len();
                return l > 1e-4f ? vmul(v, 1.f / l) : Vec2{0.f, 0.f};
            }
        }
        while (pc.idx < (int)pc.pts.size()) {
            const Vec2& wp = pc.pts[pc.idx];
            if (dist(pos, wp) < 0.52f) { ++pc.idx; continue; }
            if (pc.idx + 1 < (int)pc.pts.size() && direct_clear(pos, pc.pts[pc.idx + 1], true)) ++pc.idx;
            else break;
        }
        if (pc.idx >= (int)pc.pts.size()) return {0.f, 0.f};
        Vec2 v = pc.pts[pc.idx] - pos; float l = v.len();
        if (l < 1e-4f) return {0.f, 0.f};
        return vmul(v, 1.f / l);
    }

    inline UnitCmd make_move(const UnitObs& u, Vec2 d) {
        UnitCmd c; c.unit_id = u.id; c.type = CmdType::MOVE; c.dx = d.x; c.dy = d.y;
        return c;
    }

    // -----------------------------------------------------------------------
    // Initial squad plan: distribute around the 3 closest watchtowers.
    // -----------------------------------------------------------------------
    void initialise_army(const TeamObs& obs) {
        initialised = true;
        Vec2 cen{0.f, 0.f};
        for (const auto& u : obs.my_units) cen = cen + u.pos;
        if (!obs.my_units.empty()) cen = vmul(cen, 1.0f / obs.my_units.size());
        ownSpawn = cen;

        // Pick whichever seeded spawn is farther: robust to side swap.
        float db = dist(cen, M.spawn_blue), dr = dist(cen, M.spawn_red);
        enemySpawn = (db > dr) ? M.spawn_blue : M.spawn_red;

        int nwt = (int)M.watchtowers.size();
        int k = std::min(3, nwt);
        std::vector<int> ord(nwt);
        for (int i = 0; i < nwt; ++i) ord[i] = i;
        std::sort(ord.begin(), ord.end(), [&](int a, int b) {
            return dist2(ownSpawn, M.watchtowers[a]) < dist2(ownSpawn, M.watchtowers[b]);
        });
        std::vector<int> chosen;
        for (int i = 0; i < k; ++i) chosen.push_back(ord[i]);
        numSquads = std::max(1, k);

        // Mix roles by round-robin over unit ids. This also gives each tower squad
        // melee, ice, fire, water and scout coverage.
        int ordinal = 0;
        for (const auto& u : obs.my_units) {
            localIndex[u.id] = (uint8_t)ordinal;
            int slot = (ordinal % std::max(1, k));
            if (k > 0) {
                int chosenTower = chosen[std::min(slot, (int)chosen.size() - 1)];
                squadGoal[u.id] = M.watchtowers[chosenTower];
            } else {
                // Degenerate map with no watchtowers: advance as one battle group.
                squadGoal[u.id] = enemySpawn;
            }
            squadActive[u.id] = 1;
            ++ordinal;
        }
        // Some scouts become engineers; assign roles evenly.
        int sidx = 0;
        for (const auto& u : obs.my_units) if (u.cls == UnitClass::SCOUT) {
            builderRole[u.id] = (sidx % 2 == 0) ? 1 : 0;
            ++sidx;
        }
    }

    // Assign the three mixed squads to distinct watchtowers (or distinct flank
    // approach lines when no unowned towers remain).  This avoids feeding the
    // entire army through a single chokepoint / into one area attack.
    void update_squad_objectives(const TeamObs& obs) {
        if (numSquads <= 0) return;
        int k = numSquads;
        std::array<Vec2, 3> sc{};
        std::array<int, 3> sn{};
        for (const auto& u : obs.my_units) {
            int s = localIndex[u.id] % k;
            sc[s] = sc[s] + u.pos; ++sn[s];
        }
        for (int s = 0; s < k; ++s) if (sn[s] > 0) sc[s] = vmul(sc[s], 1.0f / (float)sn[s]);

        struct WT { Vec2 p; int owner; };
        std::vector<WT> unowned;
        for (const auto& t : obs.towers) if (t.is_watchtower && t.owner != myTeam) unowned.push_back({t.pos, t.owner});

        std::array<Vec2, 3> goal{};
        std::array<bool, 3> assigned{};
        std::array<bool, 64> reserved{};
        // Keep squads on towers they are already attacking / capturing.
        // Find a representative unit for each squad and test its current goal.
        std::array<int, 3> repId; repId.fill(-1);
        for (const auto& u : obs.my_units) {
            int s = localIndex[u.id] % k;
            if (repId[s] < 0) repId[s] = u.id;
        }
        for (int s = 0; s < k; ++s) {
            if (repId[s] < 0) continue;
            Vec2 cg = squadGoal[repId[s]];
            for (int j = 0; j < (int)unowned.size(); ++j) {
                if (!reserved[j] && dist2(cg, unowned[j].p) < 0.03f) {
                    goal[s] = unowned[j].p; assigned[s] = true; reserved[j] = true; break;
                }
            }
        }
        // Fresh assignments: pick the closest not-yet-reserved unowned tower.
        for (int s = 0; s < k; ++s) {
            if (assigned[s] || repId[s] < 0) continue;
            int bi = -1; float bd = BIG;
            for (int j = 0; j < (int)unowned.size(); ++j) {
                if (reserved[j]) continue;
                float d = dist(sc[s], unowned[j].p);
                if (d < bd) { bd = d; bi = j; }
            }
            if (bi >= 0) {
                goal[s] = unowned[bi].p; assigned[s] = true; reserved[bi] = true;
            }
        }
        // Remaining squads (or all once every tower is held) take separated
        // approach lines toward the opposing seed.  The offset is perpendicular
        // to the attack axis, so they cannot all be caught by one cone/AOE.
        Vec2 axis = enemySpawn - teamCentroid;
        if (axis.len() < 2.f) axis = obs.zone_center - teamCentroid;
        if (axis.len() < 1e-3f) axis = {1.f, 0.f};
        Vec2 perp = {-axis.norm().y, axis.norm().x};
        const float side[3] = {0.f, 13.f, -13.f};
        for (int s = 0; s < k; ++s) {
            if (assigned[s] || repId[s] < 0) continue;
            Vec2 g = enemySpawn + vmul(perp, side[s % 3]);
            goal[s] = nearest_open(g);
        }
        for (const auto& u : obs.my_units) {
            int s = localIndex[u.id] % k;
            squadGoal[u.id] = goal[s];
            squadActive[u.id] = 1;
        }
    }

    Vec2 objective_for(const UnitObs& u, const TeamObs& obs) const {
        // The squad objective is refreshed centrally once per tick so that the
        // three mixed squads take different towers / flank lines.
        if (squadActive[u.id]) return squadGoal[u.id];
        int bestT = -1; float bs = BIG;
        for (const auto& t : obs.towers) {
            if (!t.is_watchtower || t.owner == myTeam) continue;
            float d = dist(u.pos, t.pos);
            if (t.owner == -1 && t.cap_team == myTeam) d -= 4.f;
            if (t.owner >= 0 && t.owner != myTeam) d -= 1.5f;
            if (d < bs) { bs = d; bestT = (int)(&t - obs.towers.data()); }
        }
        if (bestT >= 0) return obs.towers[bestT].pos;
        // All towers held: hunt at the far seed, then drift to zone centre.
        if (obs.tick < 1300) return enemySpawn;
        return obs.zone_center;
    }

    Vec2 zone_guard(Vec2 goal, const UnitObs& u, const TeamObs& obs) const {
        // Once the zone starts biting, never choose a goal outside it.
        if (obs.tick < 450) return goal;
        float safeR = std::max(0.5f, obs.zone_radius - 2.0f);
        float dp = dist(u.pos, obs.zone_center);
        if (dp > safeR) return obs.zone_center;
        if (dist(goal, obs.zone_center) > safeR) {
            Vec2 v = goal - obs.zone_center; float l = v.len();
            if (l > 1e-4f) return obs.zone_center + vmul(v, safeR / l);
        }
        return goal;
    }

    // -----------------------------------------------------------------------
    // Generic ranged movement: hold a comfortable ring, retreat under pressure.
    // -----------------------------------------------------------------------
    // Prefer a nearby spot at least four tiles from any pit whenever a combat
    // movement goal would otherwise end on a ledge.
    Vec2 safe_goal(Vec2 g, Vec2 from) const {
        int gi = cell_index(g);
        if (walk[gi] && cliffDist[gi] >= 4) return g;
        int cx = std::clamp((int)std::floor(g.x), 0, MW - 1);
        int cy = std::clamp((int)std::floor(g.y), 0, MH - 1);
        float bs = BIG; Vec2 bp = g; bool found = false;
        for (int r = 1; r <= 8 && !found; ++r) {
            for (int dy = -r; dy <= r; ++dy) for (int dx = -r; dx <= r; ++dx) {
                if (std::abs(dx) != r && std::abs(dy) != r) continue;
                int x = cx + dx, y = cy + dy;
                if (x < 0 || y < 0 || x >= MW || y >= MH) continue;
                int ci = y * MW + x;
                if (!walk[ci] || cliffDist[ci] < 4) continue;
                Vec2 c{x + 0.5f, y + 0.5f};
                float s = dist2(c, g) + 0.04f * dist2(c, from);
                if (s < bs) { bs = s; bp = c; found = true; }
            }
        }
        return found ? bp : g;
    }

    // True when the unit currently stands in the two-cell lethal-push band.
    // Choose a short open ray that strictly increases clearance from the pit.
    bool cliff_escape_goal(const UnitObs& u, Vec2& goal) const {
        int ci0 = cell_index(u.pos);
        int cur = cliffDist[ci0];
        if (cur > 2) return false;
        float bestScore = -BIG; Vec2 best = u.pos; bool found = false;
        for (int a = 0; a < 32; ++a) {
            float ang = (float)a * TAU / 32.f;
            Vec2 d{std::cos(ang), std::sin(ang)};
            for (float L : {2.0f, 3.0f, 4.5f, 6.0f}) {
                int n = std::max(2, (int)std::ceil(L * 4.f));
                bool ok = true; int mincd = 9999; int lastcd = cur;
                for (int i = 1; i <= n; ++i) {
                    Vec2 q = u.pos + vmul(d, L * (float)i / (float)n);
                    int x = (int)std::floor(q.x), y = (int)std::floor(q.y);
                    if (x < 0 || y < 0 || x >= MW || y >= MH) { ok = false; break; }
                    int qi = y * MW + x;
                    if (!walk[qi]) { ok = false; break; }
                    mincd = std::min(mincd, (int)cliffDist[qi]);
                    lastcd = cliffDist[qi];
                }
                if (!ok || mincd < cur) continue;
                if (lastcd <= cur) continue;
                float sc = (float)lastcd * 10.f - L * 0.15f;
                if (sc > bestScore) { bestScore = sc; best = u.pos + vmul(d, L); found = true; }
            }
        }
        if (!found) return false;
        goal = best;
        return true;
    }

    Vec2 ranged_goal(const UnitObs& u, int targetId, float ring, const TeamObs& obs) {
        Vec2 p = u.pos;
        if (targetId < 0) return objective_for(u, obs);
        const EnemyTrack& mt = tracks[targetId];
        Vec2 tp = predict_now(mt, obs.tick);
        float td = dist(p, tp);

        Vec2 rep{0.f, 0.f}; float nearD = BIG; int nearId = -1;
        for (int id = 0; id < 100; ++id) {
            const EnemyTrack& t = tracks[id];
            if (!track_live(t, obs.tick, 7)) continue;
            Vec2 ep = predict_now(t, obs.tick);
            float d = dist(p, ep);
            if (d < nearD) { nearD = d; nearId = id; }
            float rr = ring + 2.5f;
            if (d < rr && d > 1e-3f) {
                Vec2 away = vmul(p - ep, 1.0f / d);
                float w = (rr - d) / rr;
                if (t.cls == UnitClass::MELEE) w *= 1.65f;
                if (d < 5.f) w *= 1.5f;
                rep = rep + vmul(away, w);
            }
        }
        if (nearId < 0 || nearD > ring + 8.f) {
            if (td > ring + 1.2f) return safe_goal(tp, p);
            return p; // keep position and shoot
        }
        // Too close to the closest hostile: back away along combined repulsion.
        if (nearD < ring - 0.65f) {
            Vec2 dir = rep;
            if (dir.len() < 0.05f) dir = p - predict_now(tracks[nearId], obs.tick);
            if (dir.len() > 1e-4f) dir = dir.norm();
            return safe_goal(p + vmul(dir, 5.0f + std::min(3.0f, ring - nearD)), p);
        }
        // At a good range: approach or strafe.
        if (td > ring + 1.3f) return safe_goal(tp, p);
        Vec2 to = tp - p; float tl = to.len();
        if (tl < 1e-3f) return p + Vec2{2.5f, 0.f};
        Vec2 perp{-to.y / tl, to.x / tl};
        float sgn = ((localIndex[u.id] & 1) ? 1.f : -1.f);
        return safe_goal(p + vmul(perp, 3.2f * sgn), p);
    }

    // -----------------------------------------------------------------------
    // Per-unit planner
    // -----------------------------------------------------------------------
    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        if (!prepared) prepare_map(map);
        if (!initialised) initialise_army(obs);
        myTeam = obs.team;
        update_tracks(obs);

        aliveOwn = (int)obs.my_units.size();
        Vec2 cen{0.f, 0.f};
        for (const auto& u : obs.my_units) cen = cen + u.pos;
        if (!obs.my_units.empty()) cen = vmul(cen, 1.0f / obs.my_units.size());
        teamCentroid = cen;
        update_squad_objectives(obs);

        int n = (int)obs.my_units.size();
        std::vector<UnitCmd> cmds(n);
        pool.parallel_for(n, [&](int idx) {
            const UnitObs& u = obs.my_units[idx];
            auto v = plan_unit(u, obs);
            cmds[idx] = v.empty() ? UnitCmd{u.id, CmdType::IDLE, 0.f, 0.f, 0.f, 0.f, -1} : v[0];
        });
        return cmds;
    }

    bool point_open_ish(Vec2 p) const {
        int x = (int)std::floor(p.x), y = (int)std::floor(p.y);
        if (x < 0 || y < 0 || x >= MW || y >= MH) return false;
        int ci = y * MW + x;
        return walk[ci] && cliffDist[ci] >= 2;
    }

    // React to a known enemy sprayer whose direction is deliberately hidden.
    // Moving tangentially widens the angular miss; radial component exits range.
    bool sprayer_dodge(const UnitObs& u, const TeamObs& obs, Vec2& outGoal) {
        int dangerId = -1; float dangerD = BIG;
        for (const auto& sp : obs.sprayers) {
            if (sp.team == myTeam) continue;
            float d = dist(u.pos, sp.pos);
            if (d <= 11.9f && d < dangerD) { dangerD = d; dangerId = (int)(&sp - obs.sprayers.data()); }
        }
        if (dangerId < 0) return false;
        const SprayerObs& sp = obs.sprayers[dangerId];
        Vec2 r = u.pos - sp.pos; float rl = r.len();
        if (rl < 0.05f) { outGoal = u.pos + Vec2{3.f, 0.f}; return true; }
        r = vmul(r, 1.f / rl);
        Vec2 tangent{-r.y, r.x};
        Vec2 c1 = u.pos + vmul(r * 0.40f + tangent * 0.92f, 4.5f);
        Vec2 c2 = u.pos + vmul(r * 0.40f + tangent * -0.92f, 4.5f);
        bool ok1 = point_open_ish(c1), ok2 = point_open_ish(c2);
        Vec2 cand = c1;
        if (!ok1 && ok2) cand = c2;
        else if (ok1 && ok2) {
            if (dist(c1, teamCentroid) < dist(c2, teamCentroid)) cand = c1; else cand = c2;
        } else if (!ok1 && !ok2) {
            outGoal = u.pos + vmul(r, 5.f);
            return true;
        }
        outGoal = cand;
        return true;
    }

    bool dash_clear(Vec2 from, Vec2 dir, float want) const {
        if (dir.len() < 1e-4f) return false;
        Vec2 d = dir.norm();
        int steps = std::max(2, (int)std::ceil(want * 3.5f));
        for (int i = 1; i <= steps; ++i) {
            Vec2 p = from + vmul(d, want * (float)i / (float)steps);
            int x = (int)std::floor(p.x), y = (int)std::floor(p.y);
            if (x < 0 || y < 0 || x >= MW || y >= MH) return false;
            if (!walk[y * MW + x]) return false;
        }
        return true;
    }

    std::vector<UnitCmd> plan_unit(const UnitObs& u, const TeamObs& obs) {
        std::vector<UnitCmd> out;
        UnitCmd idle; idle.unit_id = u.id;
        if (u.freeze_timer > 0) { out.push_back(idle); return out; }
        const int tick = obs.tick;

        // Hidden-direction enemy sprayers: evade first unless we are mid-release.
        Vec2 dodgeGoal{};
        bool dodging = sprayer_dodge(u, obs, dodgeGoal);
        bool chargingWithFire = (u.cls == UnitClass::FIRE && u.charge_ticks > 0);

        // The worst mistake possible against a push army is lingering inside the
        // two-tile pit band.  Climb out immediately; melee may use a free dash.
        if (!dodging) {
            Vec2 cg{};
            if (cliff_escape_goal(u, cg)) {
                Vec2 md = move_dir(u.id, u.pos, cg, tick);
                if (u.cls == UnitClass::MELEE && u.dash_recast_timer > 0 && dash_clear(u.pos, md, 7.5f)) {
                    UnitCmd c; c.unit_id = u.id; c.type = CmdType::DASH; c.dx = md.x; c.dy = md.y;
                    out.push_back(c);
                } else {
                    out.push_back(make_move(u, md));
                }
                return out;
            }
        }

        // -------------------------------------------------------------------
        if (u.cls == UnitClass::SCOUT) {
            // Dedicated engineers take a 3s pause when reasonably safe near a tower.
            bool wantBuild = builderRole[u.id] && !u.built_tower;
            bool building = u.build_ticks > 0;
            float nearbyEnemy = BIG;
            for (int id = 0; id < 100; ++id) if (track_live(tracks[id], tick, 7))
                nearbyEnemy = std::min(nearbyEnemy, dist(u.pos, predict_now(tracks[id], tick)));
            bool buildZone = false;
            for (const auto& wt : M.watchtowers)
                if (dist(u.pos, wt) < 13.f) buildZone = true;
            if (tick > 80 && dist(u.pos, ownSpawn) > 22.f) buildZone = true;
            if (dodging) {
                out.push_back(make_move(u, move_dir(u.id, u.pos, dodgeGoal, tick)));
                return out;
            }
            if (wantBuild && nearbyEnemy > 11.f && (building || (tick >= 22 && buildZone))) {
                UnitCmd c; c.unit_id = u.id; c.type = CmdType::BUILD_TOWER;
                out.push_back(c); return out;
            }
            int tid = best_target(u, tick, 5);
            if (tid >= 0 && u.atk_cd <= 0.f) {
                const EnemyTrack& t = tracks[tid];
                Vec2 pp = predict_now(t, tick);
                float d0 = dist(u.pos, pp);
                int flight = (int)std::ceil(d0 / 2.8f);
                Vec2 aim = predict_now(t, tick + flight);
                float da = dist(u.pos, aim);
                if (da <= 12.45f && has_los(M, u.pos, aim)) {
                    UnitCmd c; c.unit_id = u.id; c.type = CmdType::ATTACK;
                    c.tx = aim.x; c.ty = aim.y;
                    Vec2 dv = aim - u.pos; float dl = dv.len(); if (dl > 1e-4f) { c.dx = dv.x / dl; c.dy = dv.y / dl; }
                    c.target_id = tid;
                    out.push_back(c); return out;
                }
            }
            Vec2 goal = ranged_goal(u, tid, 10.4f, obs);
            goal = zone_guard(goal, u, obs);
            out.push_back(make_move(u, move_dir(u.id, u.pos, goal, tick)));
            return out;
        }

        // -------------------------------------------------------------------
        if (u.cls == UnitClass::FIRE) {
            if (dodging && !chargingWithFire) {
                out.push_back(make_move(u, move_dir(u.id, u.pos, dodgeGoal, tick)));
                return out;
            }
            if (chargingWithFire) {
                // Pick the best shootable target for this release.
                int tid = -1; float bs = BIG; Vec2 aim{};
                for (int id = 0; id < 100; ++id) {
                    const EnemyTrack& t = tracks[id];
                    if (!track_live(t, tick, 6)) continue;
                    Vec2 p0 = predict_now(t, tick);
                    float d0 = dist(u.pos, p0);
                    float fl = std::ceil(d0 / 3.2f);
                    Vec2 ap = predict_now(t, tick + (int)fl);
                    float da = dist(u.pos, ap);
                    if (da > 18.05f) continue;
                    if (!has_los(M, u.pos, ap)) continue;
                    float sc = target_score(u, t, tick) - 1.5f;
                    if (t.aura == Element::ICE) sc -= 4.f;
                    if (sc < bs) { bs = sc; tid = id; aim = ap; }
                }
                bool releaseNow = (u.charge_ticks >= 14);
                if (tid < 0) {
                    // Lost sight: release toward the last remembered point if plausible.
                    int lt = lastTarget[u.id];
                    if (lt >= 0 && tracks[lt].valid && tick - tracks[lt].sightTick <= 9) {
                        Vec2 ap = predict_now(tracks[lt], tick);
                        tid = lt; aim = ap;
                    }
                }
                if (tid >= 0) lastTarget[u.id] = tid; else lastTarget[u.id] = -1;
                if (releaseNow || tid < 0) {
                    if (tid < 0) {
                        Vec2 base = u.pos + Vec2{0.2f, 0.f};
                        aim = base;
                    }
                    UnitCmd c; c.unit_id = u.id; c.type = CmdType::RELEASE;
                    c.tx = aim.x; c.ty = aim.y;
                    Vec2 dv = aim - u.pos; float dl = dv.len(); if (dl > 1e-4f) { c.dx = dv.x / dl; c.dy = dv.y / dl; }
                    out.push_back(c); return out;
                }
                UnitCmd c; c.unit_id = u.id; c.type = CmdType::CHARGE; c.dx = 0.f; c.dy = 0.f;
                out.push_back(c); return out;
            }

            int tid = best_target(u, tick, 5);
            if (tid >= 0 && u.atk_cd <= 0.f) {
                const EnemyTrack& t = tracks[tid];
                Vec2 p0 = predict_now(t, tick);
                float d0 = dist(u.pos, p0);
                float fl = std::ceil((d0 + 0.5f) / 3.2f);
                Vec2 ap = predict_now(t, tick + (int)fl);
                float da = dist(u.pos, ap);
                if (da <= 18.0f && has_los(M, u.pos, ap)) {
                    lastTarget[u.id] = tid;
                    UnitCmd c; c.unit_id = u.id; c.type = CmdType::CHARGE; c.dx = 0.f; c.dy = 0.f;
                    out.push_back(c); return out;
                }
            }
            Vec2 goal = ranged_goal(u, tid, 14.0f, obs);
            goal = zone_guard(goal, u, obs);
            out.push_back(make_move(u, move_dir(u.id, u.pos, goal, tick)));
            return out;
        }

        // -------------------------------------------------------------------
        if (u.cls == UnitClass::ICE) {
            if (dodging) { out.push_back(make_move(u, move_dir(u.id, u.pos, dodgeGoal, tick))); return out; }
            if (u.atk_cd <= 0.f) {
                // Evaluate every predicted enemy position as an AOE centre.
                float bestScore = -1.f; Vec2 bestAim{}; int bestPrim = -1;
                for (int id = 0; id < 100; ++id) {
                    const EnemyTrack& t = tracks[id];
                    if (!track_live(t, tick, 6)) continue;
                    Vec2 cc = predict_now(t, tick + 5);
                    float d = dist(u.pos, cc);
                    if (d < 4.0f || d > 16.0f) continue;
                    // Engine clamps aims inside 5..16 along the ray: evaluate the real aim point.
                    Vec2 eff = cc;
                    if (d < 5.f) {
                        Vec2 dir = (cc - u.pos).norm();
                        eff = u.pos + vmul(dir, 5.0f);
                    }
                    float areaScore = 0.f;
                    for (int j = 0; j < 100; ++j) {
                        const EnemyTrack& e = tracks[j];
                        if (!track_live(e, tick, 6)) continue;
                        Vec2 ep = predict_now(e, tick + 5);
                        float de = dist(eff, ep);
                        if (de <= 2.45f) {
                            float w = 1.0f + 0.8f * (1.f - clampf((float)e.hp / (float)std::max(1,e.maxHp), 0.f, 1.f));
                            w *= 1.f - 0.16f * (de / 2.45f);
                            if (e.aura == Element::WATER) w += 0.9f;
                            else if (e.aura == Element::FIRE) w += 0.35f;
                            if (e.cls == UnitClass::MELEE) w += 0.15f;
                            areaScore += w;
                        }
                    }
                    // Prefer a little range safety and do not fling boulders miles beyond max range.
                    areaScore -= 0.015f * std::max(0.f, d - 13.f);
                    if (areaScore > bestScore) { bestScore = areaScore; bestAim = eff; bestPrim = id; }
                }
                if (bestPrim >= 0 && bestScore > 0.55f) {
                    UnitCmd c; c.unit_id = u.id; c.type = CmdType::ATTACK;
                    c.tx = bestAim.x; c.ty = bestAim.y;
                    Vec2 dv = bestAim - u.pos; float dl = dv.len(); if (dl > 1e-4f) { c.dx = dv.x / dl; c.dy = dv.y / dl; }
                    out.push_back(c); return out;
                }
            }
            int tid = best_target(u, tick, 5);
            Vec2 goal = ranged_goal(u, tid, 11.2f, obs);
            goal = zone_guard(goal, u, obs);
            out.push_back(make_move(u, move_dir(u.id, u.pos, goal, tick)));
            return out;
        }

        // -------------------------------------------------------------------
        if (u.cls == UnitClass::WATER) {
            if (dodging) { out.push_back(make_move(u, move_dir(u.id, u.pos, dodgeGoal, tick))); return out; }
            if (u.atk_cd <= 0.f && u.water_channel_ticks == 0) {
                // The sprayer detonates about six ticks after our command.  The
                // opponent only learns its position (never its direction), so lead
                // 8..9 ticks from the freshly observed snapshot and sweep the cone.
                int lead = 8;
                float bestVal = 0.f, bestAng = 0.f;
                const int ANG = 48;
                for (int a = 0; a < ANG; ++a) {
                    float ang = -PI_F + (float)a * TAU / (float)ANG;
                    Vec2 dir{std::cos(ang), std::sin(ang)};
                    float val = 0.f;
                    for (int id = 0; id < 100; ++id) {
                        const EnemyTrack& t = tracks[id];
                        if (!track_live(t, tick, 6)) continue;
                        Vec2 ep = predict_now(t, tick + lead);
                        Vec2 v = ep - u.pos; float d = v.len();
                        if (d > 11.05f || d < 0.01f) continue;
                        float cs = (v.x * dir.x + v.y * dir.y) / d;
                        if (cs < 0.848048f) continue; // cos32 deg, no aiming slack
                        if (!has_los(M, u.pos, ep)) continue;
                        float w = 1.0f + 0.5f * (1.f - clampf((float)t.hp / (float)std::max(1,t.maxHp), 0.f, 1.f));
                        if (t.aura == Element::ICE) w += 0.5f;
                        else if (t.aura == Element::FIRE) w += 0.3f;
                        val += w;
                    }
                    if (val > bestVal + 1e-4f) { bestVal = val; bestAng = ang; }
                }
                if (bestVal > 0.f) {
                    Vec2 d{std::cos(bestAng), std::sin(bestAng)};
                    UnitCmd c; c.unit_id = u.id; c.type = CmdType::ATTACK;
                    c.dx = d.x; c.dy = d.y;
                    c.tx = u.pos.x + d.x * 11.0f; c.ty = u.pos.y + d.y * 11.0f;
                    out.push_back(c); return out;
                }
            }
            int tid = best_target(u, tick, 5);
            Vec2 goal = ranged_goal(u, tid, 8.8f, obs);
            goal = zone_guard(goal, u, obs);
            out.push_back(make_move(u, move_dir(u.id, u.pos, goal, tick)));
            return out;
        }

        // -------------------------------------------------------------------
        // MELEE
        if (u.cls == UnitClass::MELEE) {
            if (dodging && u.dash_recast_timer > 0) {
                Vec2 dg = move_dir(u.id, u.pos, dodgeGoal, tick);
                if (dash_clear(u.pos, dg, 7.5f)) {
                    UnitCmd c; c.unit_id = u.id; c.type = CmdType::DASH; c.dx = dg.x; c.dy = dg.y; out.push_back(c); return out;
                }
            }
            if (dodging) { out.push_back(make_move(u, move_dir(u.id, u.pos, dodgeGoal, tick))); return out; }
            int tid = best_target(u, tick, 5);
            Vec2 tp{}; float td = BIG;
            if (tid >= 0) { tp = predict_now(tracks[tid], tick); td = dist(u.pos, tp); }

            // --- Push evaluation (48 direction sweep, terrain-kill aware) ---
            if (u.push_cd <= 0) {
                struct NE { int id; Vec2 p; int hp; int charge; };
                std::vector<NE> near;
                for (int id = 0; id < 100; ++id) {
                    const EnemyTrack& t = tracks[id];
                    if (!track_live(t, tick, 5)) continue;
                    Vec2 ep = predict_now(t, tick);
                    if (dist(u.pos, ep) <= 4.25f) near.push_back({id, ep, t.hp, t.charge});
                }
                if (!near.empty()) {
                    float bestScore = -BIG; Vec2 bestDir{}; int bestHits = 0, bestKills = 0;
                    const int PN = 48;
                    for (int a = 0; a < PN; ++a) {
                        float ang = (float)a * TAU / (float)PN;
                        Vec2 dir{std::cos(ang), std::sin(ang)};
                        int hits = 0, kills = 0; float score = 0.f;
                        for (const auto& e : near) {
                            Vec2 diff = e.p - u.pos; float d = diff.len();
                            if (d > 4.18f) continue;
                            if (d > 1.55f) {
                                float cs = (diff.x * dir.x + diff.y * dir.y) / std::max(1e-4f, d);
                                if (cs < 0.258819f) continue;
                            }
                            bool kill = false, wall = false;
                            for (int st = 1; st <= 18; ++st) {
                                Vec2 q = e.p + vmul(dir, 0.25f * (float)st);
                                int ix = (int)std::floor(q.x), iy = (int)std::floor(q.y);
                                if (ix < 0 || iy < 0 || ix >= MW || iy >= MH) { wall = true; break; }
                                Tile tt = M.tiles[iy * MW + ix];
                                if (tt == Tile::CLIFF) { kill = true; break; }
                                if (tt == Tile::WALL) { wall = true; break; }
                            }
                            ++hits;
                            float v = 18.f;
                            if (kill) { ++kills; v += 52.f; }
                            else if (wall) v += 8.f;
                            if (e.charge > 0) v += 12.f;
                            if (e.hp <= 18) v += 8.f;
                            Vec2 away = e.p - teamCentroid;
                            float al = away.len();
                            if (al > 1e-4f) v += 7.f * (dir.x * away.x + dir.y * away.y) / al;
                            score += v;
                        }
                        if (hits > 0 && score > bestScore) {
                            bestScore = score; bestDir = dir; bestHits = hits; bestKills = kills;
                        }
                    }
                    if (bestScore > 19.0f) {
                        UnitCmd c; c.unit_id = u.id; c.type = CmdType::PUSH;
                        c.dx = bestDir.x; c.dy = bestDir.y; c.tx = u.pos.x + bestDir.x * 4.5f; c.ty = u.pos.y + bestDir.y * 4.5f;
                        out.push_back(c); return out;
                    }
                }
            }

            if (tid >= 0 && td <= 3.05f && u.atk_cd <= 0.f) {
                UnitCmd c; c.unit_id = u.id; c.type = CmdType::ATTACK; c.target_id = tid;
                out.push_back(c); return out;
            }

            // Dash logic: initiate on a mid-range victim, use the free recast to
            // chase, evade, or (when idle) to travel faster.
            bool haveSecond = u.dash_recast_timer > 0;
            bool firstReady = u.dash_cd <= 0;
            Vec2 movePreferred{};
            if (tid >= 0) {
                Vec2 dv = tp - u.pos; float dl = dv.len();
                if (dl > 1e-4f) movePreferred = vmul(dv, 1.f / dl);
            } else {
                Vec2 g = zone_guard(objective_for(u, obs), u, obs);
                movePreferred = move_dir(u.id, u.pos, g, tick);
            }
            if (haveSecond && tid >= 0 && td > 3.1f && td <= 16.5f && u.hp > 45) {
                if (dash_clear(u.pos, movePreferred, std::min(7.5f, td))) {
                    UnitCmd c; c.unit_id = u.id; c.type = CmdType::DASH; c.dx = movePreferred.x; c.dy = movePreferred.y;
                    out.push_back(c); return out;
                }
            }
            if (haveSecond && tid < 0 && movePreferred.len() > 1e-4f && dash_clear(u.pos, movePreferred, 7.5f)) {
                UnitCmd c; c.unit_id = u.id; c.type = CmdType::DASH; c.dx = movePreferred.x; c.dy = movePreferred.y;
                out.push_back(c); return out;
            }
            // Emergency free dash out of a melee pile when badly hurt.
            if (haveSecond && u.hp < 85 && tid >= 0 && td < 5.2f) {
                Vec2 esc = (teamCentroid - u.pos).norm();
                Vec2 away = (u.pos - tp).norm();
                Vec2 ed = (esc * 0.55f + away * 0.45f).norm();
                if (dash_clear(u.pos, ed, 7.5f)) {
                    UnitCmd c; c.unit_id = u.id; c.type = CmdType::DASH; c.dx = ed.x; c.dy = ed.y;
                    out.push_back(c); return out;
                }
            }
            if (!haveSecond && firstReady && tid >= 0 && td >= 5.8f && td <= 15.0f && u.hp > 75) {
                if (dash_clear(u.pos, movePreferred, std::min(7.5f, td))) {
                    UnitCmd c; c.unit_id = u.id; c.type = CmdType::DASH; c.dx = movePreferred.x; c.dy = movePreferred.y;
                    out.push_back(c); return out;
                }
            }

            Vec2 goal;
            if (tid >= 0) goal = tp;
            else goal = zone_guard(objective_for(u, obs), u, obs);
            goal = zone_guard(goal, u, obs);
            out.push_back(make_move(u, move_dir(u.id, u.pos, goal, tick)));
            return out;
        }

        out.push_back(idle);
        return out;
    }
};

} // namespace

int main() {
    VanguardMind bot;
    return elemwar::run_stdio_bot(bot);
}
