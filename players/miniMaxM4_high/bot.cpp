// =====================================================================================
//  《元素战争·锋刃》 选手程序  —  miniMaxM4_high
//  架构：
//    1) 地图实时解析：可走格、悬崖距离场、悬崖斥力向量、墙距（完全基于 INIT/MAP 下发的 MapData）
//    2) 情报融合：合并全部友军目击（0.3s 延迟），维护每个敌人的位置 / 速度 / 血量 / 元素 / 蓄力
//    3) 目标点决策 + Dijkstra 流场（含悬崖代价），3 线程并行逐单位微操
//    4) 兵种微操：近战两段突进 + 定向推崖；火攻蓄力 18 格狙击 + 提前量；冰投落点聚类；
//       喷水隐向封位；哨兵建塔 + 放风筝
//    5) 蛇形选人：地图特征 + 对手已选阵容的边际价值贪心反选
// =====================================================================================
#include "include/bot_sdk.hpp"
#include <cmath>
#include <cstring>
#include <queue>
#include <climits>
#include <chrono>

using namespace elemwar;

static constexpr int MW = MAP_W, MH = MAP_H, MN = MW * MH;

// ---- lightweight self-diagnostics (written to bot_dbg.txt at exit)
struct Dbg {
    std::atomic<long> cmd[5][8]{};
    std::atomic<long> fireNoTgt{0}, fireNoLos{0}, fireRange{0}, fireOk{0};
    std::atomic<long> iceNoTgt{0}, iceOk{0}, waterNoTgt{0}, waterOk{0};
    std::atomic<long> ticks{0}, units{0};
    std::atomic<long> maxUs{0}, sumUs{0}, planUs{0}, planMax{0}, fieldCalls{0}, maxTick{0};
    ~Dbg() {
        FILE* f = std::fopen("bot_dbg.txt", "w");
        if (!f) return;
        std::fprintf(f, "ticks=%ld units=%ld maxDecideUs=%ld(at tick %ld) avgUs=%ld planAvgUs=%ld planMaxUs=%ld fieldCalls=%ld\n",
                     ticks.load(), units.load(), maxUs.load(), maxTick.load(), sumUs.load() / std::max(1L, ticks.load()),
                     planUs.load() / std::max(1L, ticks.load()), planMax.load(), fieldCalls.load());
        const char* cn[5] = {"SCOUT","MELEE","FIRE","ICE","WATER"};
        const char* tn[8] = {"IDLE","MOVE","ATTACK","CHARGE","RELEASE","DASH","PUSH","BUILD"};
        for (int c = 0; c < 5; ++c) {
            std::fprintf(f, "%-6s", cn[c]);
            for (int t = 0; t < 8; ++t) std::fprintf(f, " %s=%ld", tn[t], cmd[c][t].load());
            std::fprintf(f, "\n");
        }
        std::fprintf(f, "fire ok=%ld noTgt=%ld noLos=%ld range=%ld\n", fireOk.load(), fireNoTgt.load(), fireNoLos.load(), fireRange.load());
        std::fprintf(f, "ice ok=%ld noTgt=%ld | water ok=%ld noTgt=%ld\n", iceOk.load(), iceNoTgt.load(), waterOk.load(), waterNoTgt.load());
        std::fclose(f);
    }
};
static Dbg dbg;

struct Track {
    int id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 pos{}, vel{}, prev{};
    float hp = 0.f, max_hp = 100.f;
    Element aura = Element::NONE;
    int freeze = 0, charge = 0;
    int tick = -999, prev_tick = -999;
    bool valid = false;
};

class MiniMaxBot : public IBot {
public:
    std::string name() const override { return "miniMaxM4_high"; }

    // ------------------------------------------------------------------ state
    MapData mp;
    bool ready = false;
    int my_team = 0;
    int obs_tick = 0;
    std::array<uint8_t, MN> pass{};
    std::array<float, MN> cliffD{};
    std::array<float, MN> wallD{};
    std::array<float, MN> awayX{}, awayY{};
    std::array<float, MN> field{};
    std::array<float, MN> fieldZone{};
    std::array<Track, 100> tracks{};
    Vec2 goal{60.f, 40.f};
    Vec2 goalZone{60.f, 40.f};
    Vec2 slowC{60.f, 40.f};   // centroid of ranged support
    Vec2 meleeC{60.f, 40.f};  // centroid of the melee line
    Vec2 fireC{60.f, 40.f};   // centroid of fire units
    float armyNear = 99.f;    // distance from our army centre to the nearest known enemy
    bool outnumbered = false; // enemy has more units around our centre than we do
    int focusId = -1;         // shared focus target for the fire line
    std::array<float, MN> fieldB{}, fieldC{};   // two flanking lanes for the melee line
    Vec2 goalB{60.f, 40.f}, goalC{60.f, 40.f};
    std::array<float, MN> fieldTower{};
    Vec2 towerGoal{60.f, 40.f};
    int tower_field_tick = -999;
    std::array<char, 100> duty{};   // 1 = watchtower capture squad
    std::array<int, 100> fireReach{}, iceReach{};
    std::array<Vec2, 100> pp{}, pp8{};   // per-tick cached predictions (now / 8 ticks ahead)
    std::array<char, 100> trkOk{};   // how many of our fire / ice units can hit each enemy
    float cohesion = 0.f;     // distance between melee blob and ranged blob
    int field_tick = -999;
    int fieldB_tick = -999;
    int zone_field_tick = -999;
    int n_towers_built = 0;

    // ------------------------------------------------------------------ helpers
    inline bool walk(int x, int y) const { return x >= 0 && y >= 0 && x < MW && y < MH && pass[y * MW + x]; }
    inline bool walkPos(Vec2 p) const { return walk((int)std::floor(p.x), (int)std::floor(p.y)); }
    inline Tile tileAt(Vec2 p) const {
        int x = (int)std::floor(p.x), y = (int)std::floor(p.y);
        if (x < 0 || y < 0 || x >= MW || y >= MH) return Tile::WALL;
        return mp.tiles[y * MW + x];
    }
    inline float cliffDist(Vec2 p) const {
        int x = (int)std::floor(p.x), y = (int)std::floor(p.y);
        if (x < 0 || y < 0 || x >= MW || y >= MH) return 0.f;
        return cliffD[y * MW + x];
    }
    inline Vec2 away(Vec2 p) const {
        int x = (int)std::floor(p.x), y = (int)std::floor(p.y);
        if (x < 0 || y < 0 || x >= MW || y >= MH) return Vec2{0.f, 0.f};
        return Vec2{awayX[y * MW + x], awayY[y * MW + x]};
    }

    Vec2 clampWalk(Vec2 from, Vec2 to) const {
        if (walkPos(to)) return to;
        for (int k = 1; k <= 8; ++k) {
            Vec2 p = from + (to - from) * (1.f - k * 0.125f);
            if (walkPos(p)) return p;
        }
        return from;
    }

    // predicted position of an enemy `ahead` ticks from now
    Vec2 pred(const Track& t, float ahead) const {
        float dt = (float)(obs_tick - t.tick) + ahead;
        if (dt < 0.f) dt = 0.f;
        if (dt > 14.f) dt = 14.f;
        return clampWalk(t.pos, t.pos + t.vel * dt);
    }

    bool cliffKill(Vec2 p, Vec2 dir, float d) const {
        for (float s = 0.4f; s <= d + 1e-3f; s += 0.4f) {
            Tile t = tileAt(p + dir * s);
            if (t == Tile::CLIFF) return true;
            if (t == Tile::WALL) return false;
        }
        return false;
    }
    bool wallHit(Vec2 p, Vec2 dir, float d) const {
        for (float s = 0.4f; s <= d + 1e-3f; s += 0.4f) {
            Tile t = tileAt(p + dir * s);
            if (t == Tile::WALL) return true;
            if (t == Tile::CLIFF) return false;
        }
        return false;
    }

    // ------------------------------------------------------------------ map precompute
    void precompute(const MapData& m, const TeamObs& obs) {
        mp = m;
        my_team = obs.team;
        for (int i = 0; i < MN; ++i) pass[i] = (m.tiles[i] == Tile::OPEN) ? 1 : 0;

        auto bfs = [&](std::array<float, MN>& out, Tile target) {
            out.fill(99.f);
            std::vector<int> q;
            q.reserve(MN);
            for (int y = 0; y < MH; ++y)
                for (int x = 0; x < MW; ++x)
                    if (m.tiles[y * MW + x] == target) { out[y * MW + x] = 0.f; q.push_back(y * MW + x); }
            size_t head = 0;
            while (head < q.size()) {
                int i = q[head++];
                int x = i % MW, y = i / MW;
                float d = out[i];
                if (d >= 8.f) continue;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (!dx && !dy) continue;
                        int nx = x + dx, ny = y + dy;
                        if (nx < 0 || ny < 0 || nx >= MW || ny >= MH) continue;
                        float nd = d + ((dx && dy) ? 1.414f : 1.f);
                        if (nd < out[ny * MW + nx]) { out[ny * MW + nx] = nd; q.push_back(ny * MW + nx); }
                    }
            }
        };
        bfs(cliffD, Tile::CLIFF);
        bfs(wallD, Tile::WALL);

        // cliff repulsion vectors (away from nearby cliffs)
        awayX.fill(0.f); awayY.fill(0.f);
        for (int y = 0; y < MH; ++y)
            for (int x = 0; x < MW; ++x) {
                int i = y * MW + x;
                if (!pass[i]) continue;
                float ax = 0.f, ay = 0.f;
                for (int dy = -3; dy <= 3; ++dy)
                    for (int dx = -3; dx <= 3; ++dx) {
                        int nx = x + dx, ny = y + dy;
                        if (nx < 0 || ny < 0 || nx >= MW || ny >= MH) continue;
                        if (m.tiles[ny * MW + nx] != Tile::CLIFF) continue;
                        float d2 = (float)(dx * dx + dy * dy);
                        float w = 1.f / (d2 + 0.5f);
                        ax -= dx * w; ay -= dy * w;
                    }
                float l = std::sqrt(ax * ax + ay * ay);
                if (l > 1e-4f) { awayX[i] = ax / l; awayY[i] = ay / l; }
            }
        ready = true;
    }

    void computeField(Vec2 g, std::array<float, MN>& f) const {
        dbg.fieldCalls++;
        f.fill(1e9f);
        int gx = (int)std::floor(g.x), gy = (int)std::floor(g.y);
        if (!walk(gx, gy)) {
            float best = 1e9f; int bx = gx, by = gy;
            for (int r = 1; r <= 8 && best > 1e8f; ++r)
                for (int dy = -r; dy <= r; ++dy)
                    for (int dx = -r; dx <= r; ++dx) {
                        int nx = gx + dx, ny = gy + dy;
                        if (!walk(nx, ny)) continue;
                        float d = (float)(dx * dx + dy * dy);
                        if (d < best) { best = d; bx = nx; by = ny; }
                    }
            gx = bx; gy = by;
        }
        if (gx < 0 || gy < 0 || gx >= MW || gy >= MH) return;
        // Dial's bucket queue, cost unit = 0.5 tile (max edge 15 < 64 buckets)
        static std::array<int, MN> di;
        static std::array<std::vector<int>, 64> buckets;
        for (auto& b : buckets) b.clear();
        di.fill(INT_MAX);
        int start = gy * MW + gx;
        di[start] = 0;
        buckets[0].push_back(start);
        int remaining = 1, cur = 0;
        while (remaining > 0 && cur < 4000) {
            auto& b = buckets[cur & 63];
            while (!b.empty()) {
                int i = b.back(); b.pop_back(); remaining--;
                if (di[i] != cur) continue;
                int x = i % MW, y = i / MW;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (!dx && !dy) continue;
                        int nx = x + dx, ny = y + dy;
                        if (!walk(nx, ny)) continue;
                        if (dx && dy && (!walk(x + dx, y) || !walk(x, y + dy))) continue;
                        int pen = 0;
                        float cd = cliffD[ny * MW + nx];
                        if (cd <= 3.f) pen = 12; else if (cd <= 4.5f) pen = 5; else if (cd <= 6.f) pen = 2;
                        int nd = cur + ((dx && dy) ? 3 : 2) + pen;
                        int n = ny * MW + nx;
                        if (nd < di[n]) { di[n] = nd; buckets[nd & 63].push_back(n); remaining++; }
                    }
            }
            cur++;
        }
        for (int i = 0; i < MN; ++i) f[i] = (di[i] == INT_MAX) ? 1e9f : (float)di[i] * 0.5f;
    }

    Vec2 armyDir(Vec2 p, int unitId, bool melee) const {
        if (!melee) return fieldDir(p, field, goal);                       // ranged stays on the centre line
        return (unitId & 1) ? fieldDir(p, fieldC, goalC) : fieldDir(p, fieldB, goalB);  // melee splits into two wings
    }

    Vec2 fieldDir(Vec2 p, const std::array<float, MN>& f, Vec2 g = Vec2{-1.f, -1.f}) const {
        int x = (int)std::floor(p.x), y = (int)std::floor(p.y);
        if (x < 0 || y < 0 || x >= MW || y >= MH) return Vec2{0.f, 0.f};
        float best = f[y * MW + x] + (g.x >= 0.f ? 0.02f * dist(Vec2{x + 0.5f, y + 0.5f}, g) : 0.f);
        Vec2 dir{0.f, 0.f};
        float bestScore = 1e9f;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                if (!dx && !dy) continue;
                int nx = x + dx, ny = y + dy;
                if (!walk(nx, ny)) continue;
                if (dx && dy && (!walk(x + dx, y) || !walk(x, y + dy))) continue;
                float v = f[ny * MW + nx];
                if (g.x >= 0.f) v += 0.02f * dist(Vec2{nx + 0.5f, ny + 0.5f}, g);   // break bucket ties
                if (v < bestScore) { bestScore = v; dir = Vec2{(float)dx, (float)dy}; }
            }
        if (bestScore > best) return Vec2{0.f, 0.f};
        return dir.norm();
    }

    // ------------------------------------------------------------------ draft
    std::vector<UnitClass> draft_pick(const MapData& map, int /*team*/, int /*turn*/, int pick_count,
                                      const Roster& my_cur, const Roster& opp_cur) override {
        int cliff = 0, wall = 0, open = 0;
        for (auto t : map.tiles) {
            if (t == Tile::CLIFF) cliff++; else if (t == Tile::WALL) wall++; else open++;
        }
        if (FORCE[0] >= 0) {
            Roster cur = my_cur;
            std::vector<UnitClass> picks;
            for (int k = 0; k < pick_count; ++k) {
                int bc = 1, bd = -999;
                for (int c = 0; c < 5; ++c) { int d = FORCE[c] - cur.counts[c]; if (d > bd) { bd = d; bc = c; } }
                cur.counts[bc]++;
                picks.push_back((UnitClass)bc);
            }
            return picks;
        }
        float tot = (float)(cliff + wall + open);
        float cf = cliff / tot * 6.f;   // normalised ~0..1
        float wf = std::max(0.f, wall / tot - 0.05f) * 5.f;
        float of = open / tot;
        if (cf > 1.f) cf = 1.f;
        if (wf > 1.f) wf = 1.f;

        const float base[5] = {0.55f, 0.90f, 0.78f, 0.72f, 0.45f};
        const int minc[5] = {8, 12, 12, 9, 4};
        auto val = [&](int c, const Roster& me, const Roster& op) {
            float v = base[c];
            float os = op.counts[0] / 50.f, om = op.counts[1] / 50.f;
            float ofi = op.counts[2] / 50.f, oi = op.counts[3] / 50.f, ow = op.counts[4] / 50.f;
            switch (c) {
                case 0: v += 0.10f * ofi + 0.05f * os + 0.05f * of; break;
                case 1: v += 0.20f * (ofi + oi) - 0.12f * om + 0.30f * cf; break;
                case 2: v += 0.32f * oi + 0.22f * ow + 0.10f * os + 0.10f * of; break;
                case 3: v += 0.32f * om + 0.16f * ow + 0.22f * wf + 0.10f * ofi; break;
                case 4: v += 0.22f * om + 0.16f * ofi + 0.22f * cf; break;
            }
            if (me.counts[c] < minc[c]) v += 0.38f;
            v -= 0.018f * (float)me.counts[c];
            return v;
        };

        Roster cur = my_cur;
        std::vector<UnitClass> picks;
        for (int k = 0; k < pick_count; ++k) {
            int best_c = 1; float best_v = -1e9f;
            for (int c = 0; c < 5; ++c) {
                float v = val(c, cur, opp_cur);
                if (v > best_v) { best_v = v; best_c = c; }
            }
            cur.counts[best_c]++;
            picks.push_back((UnitClass)best_c);
        }
        return picks;
    }

    // experiment hook (disabled when all -1)
    static constexpr int FORCE[5] = {-1, -1, -1, -1, -1};

    // ------------------------------------------------------------------ intel
    void ingest(const TeamObs& obs) {
        obs_tick = obs.tick;
        for (auto& t : tracks) if (t.valid && obs.tick - t.tick > 30) t.valid = false;
        for (const auto& u : obs.my_units)
            for (const auto& s : u.visible_enemies) {
                if (s.unit_id < 0 || s.unit_id >= 100) continue;
                Track& t = tracks[s.unit_id];
                if (t.valid && s.tick <= t.tick) continue;
                Vec2 npos = s.pos;
                if (t.valid && s.tick - t.tick >= 1 && s.tick - t.tick <= 8) {
                    Vec2 v = (npos - t.pos) * (1.f / (float)(s.tick - t.tick));
                    float sp = v.len();
                    if (sp > 7.5f) v = v * (7.5f / sp);
                    t.vel = t.vel * 0.4f + v * 0.6f;
                } else if (!t.valid) {
                    t.vel = Vec2{0.f, 0.f};
                }
                t.prev = t.pos; t.prev_tick = t.tick;
                t.id = s.unit_id; t.cls = s.cls; t.pos = npos;
                t.hp = s.hp; t.max_hp = s.max_hp; t.aura = s.aura;
                t.freeze = s.freeze_timer; t.charge = s.charge_ticks;
                t.tick = s.tick; t.valid = true;
            }
        n_towers_built = 0;
        for (const auto& tw : obs.towers) if (!tw.is_watchtower && tw.owner == my_team) n_towers_built++;
    }

    // ------------------------------------------------------------------ strategy
    void plan(const TeamObs& obs) {
        for (int k = 0; k < 100; ++k) {
            trkOk[k] = tracks[k].valid ? 1 : 0;
            if (trkOk[k]) { pp[k] = pred(tracks[k], 0.f); pp8[k] = pred(tracks[k], 8.f); }
        }

        // cohesion: keep the melee blob from out-running its ranged support
        Vec2 mc{0.f, 0.f}, sc{0.f, 0.f}; int nm = 0, ns = 0;
        for (const auto& u : obs.my_units) {
            if (u.cls == UnitClass::MELEE) { mc = mc + u.pos; nm++; }
            else { sc = sc + u.pos; ns++; }
        }
        if (nm > 0) mc = mc * (1.f / (float)nm);
        if (ns > 0) sc = sc * (1.f / (float)ns);
        slowC = sc;
        meleeC = mc;
        cohesion = (nm > 0 && ns > 0) ? dist(mc, sc) : 0.f;

        // elemental combo alignment: which enemies can our fire line reach / our ice mark?
        {
            Vec2 fc{0.f, 0.f}; int nf = 0;
            for (const auto& u : obs.my_units) if (u.cls == UnitClass::FIRE) { fc = fc + u.pos; nf++; }
            if (nf > 0) fireC = fc * (1.f / (float)nf);
            for (int k = 0; k < 100; ++k) {
                fireReach[k] = 0; iceReach[k] = 0;
                const Track& t = tracks[k];
                if (!t.valid || obs.tick - t.tick > 12) continue;
                Vec2 p = pred(t, 0.f);
                for (const auto& u : obs.my_units) {
                    float d = dist(u.pos, p);
                    if (u.cls == UnitClass::FIRE) { if (d <= 18.f && has_los(mp, u.pos, p)) fireReach[k]++; }
                    else if (u.cls == UnitClass::ICE) { if (d >= 4.5f && d <= 16.f) iceReach[k]++; }
                }
            }
            int best = -1; float bs = -1e9f;
            for (int k = 0; k < 100; ++k) {
                const Track& t = tracks[k];
                if (!t.valid || fireReach[k] == 0) continue;
                float sc = 0.75f * fireReach[k] + 2.2f * (1.f - t.hp / std::max(1.f, t.max_hp))
                         + (t.aura == Element::ICE ? 1.0f : 0.f) + (t.freeze > 0 ? 1.2f : 0.f)
                         + 0.5f * std::min(iceReach[k], 2)
                         - (t.cls == UnitClass::MELEE ? 0.5f : 0.f);
                if (sc > bs) { bs = sc; best = k; }
            }
            focusId = (best >= 0) ? tracks[best].id : -1;
        }

        // how close is the enemy army to ours?
        {
            Vec2 myC{0.f, 0.f}; int nm4 = 0;
            for (const auto& u : obs.my_units) { myC = myC + u.pos; nm4++; }
            armyNear = 99.f;
            outnumbered = false;
            if (nm4 > 0) {
                myC = myC * (1.f / (float)nm4);
                int mine = 0, theirs = 0;
                for (const auto& u : obs.my_units) if (dist(u.pos, myC) < 15.f) mine++;
                for (const auto& t : tracks) {
                    if (!t.valid || obs.tick - t.tick > 15) continue;
                    float d = dist(myC, pred(t, 0.f));
                    armyNear = std::min(armyNear, d);
                    if (d < 15.f) theirs++;
                }
                outnumbered = (theirs > (int)(mine * 1.15f) + 1);
            }
        }

        // enemy centroid from recent intel
        Vec2 ec{0.f, 0.f}; int ne = 0;
        for (const auto& t : tracks)
            if (t.valid && obs.tick - t.tick <= 20) { ec = ec + t.pos; ne++; }
        Vec2 newGoal;
        if (ne > 0) {
            ec = ec * (1.f / (float)ne);
            newGoal = ec;
        } else {
            // capture nearest not-owned watchtower
            Vec2 myC{0.f, 0.f}; int nm = 0;
            for (const auto& u : obs.my_units) { myC = myC + u.pos; nm++; }
            if (nm > 0) myC = myC * (1.f / (float)nm);
            float bd = 1e9f; int bi = -1;
            for (size_t i = 0; i < obs.towers.size(); ++i) {
                const Tower& tw = obs.towers[i];
                if (!tw.is_watchtower || tw.owner == my_team) continue;
                float d = dist(myC, tw.pos);
                if (d < bd) { bd = d; bi = (int)i; }
            }
            if (bi >= 0) newGoal = obs.towers[bi].pos;
            else newGoal = obs.zone_center;
        }
        // watchtower capture squad: 4 units peel off for the nearest tower we do not own
        {
            for (int i = 0; i < 100; ++i) duty[i] = 0;
            Vec2 myC{0.f, 0.f}; int nm2 = 0;
            for (const auto& u : obs.my_units) { myC = myC + u.pos; nm2++; }
            if (nm2 > 0) myC = myC * (1.f / (float)nm2);
            float bd = 1e9f; int bi = -1;
            for (size_t i = 0; i < obs.towers.size(); ++i) {
                const Tower& tw = obs.towers[i];
                if (!tw.is_watchtower || tw.owner == my_team) continue;
                float d = dist(myC, tw.pos) - 6.f * (float)(tw.owner == 1 - my_team); // contest enemy-owned first
                if (d < bd) { bd = d; bi = (int)i; }
            }
            if (bi >= 0 && bd < 42.f) {
                Vec2 tp = obs.towers[bi].pos;
                bool hot = false;
                for (const auto& t : tracks)
                    if (t.valid && obs.tick - t.tick <= 12 && dist(pred(t, 0.f), tp) < 7.f) { hot = true; break; }
                if (!hot) {
                    // pick the 4 closest units (scouts first: they are fast and can still spot)
                    int picked = 0;
                    for (int pass = 0; pass < 2 && picked < 4; ++pass)
                        for (const auto& u : obs.my_units) {
                            if (picked >= 4) break;
                            if (duty[u.id]) continue;
                            bool isScout = (u.cls == UnitClass::SCOUT);
                            if (pass == 0 && !isScout) continue;
                            if (pass == 1 && isScout) continue;
                            if (dist(u.pos, tp) > 34.f) continue;
                            duty[u.id] = 1;
                            picked++;
                        }
                    towerGoal = tp;
                    if (obs.tick - tower_field_tick >= 10) {
                        computeField(towerGoal, fieldTower);
                        tower_field_tick = obs.tick;
                    }
                }
            }
        }

        // keep goal inside safe zone
        float dz = dist(newGoal, obs.zone_center);
        float lim = std::max(2.f, obs.zone_radius - 6.f);
        if (dz > lim) newGoal = obs.zone_center + (newGoal - obs.zone_center) * (lim / dz);

        // two approach lanes: spread the army while far, merge when close
        {
            Vec2 myC{0.f, 0.f}; int nm3 = 0;
            for (const auto& u : obs.my_units) { myC = myC + u.pos; nm3++; }
            if (nm3 > 0) myC = myC * (1.f / (float)nm3);
            Vec2 toE = (newGoal - myC);
            float dd = toE.len();
            Vec2 perp = toE.norm();
            perp = Vec2{-perp.y, perp.x};
            float off = std::clamp((dd - 15.f) * 0.55f, 0.f, 11.f);
            goalB = newGoal + perp * off;
            goalC = newGoal - perp * off;
            float lim2 = std::max(2.f, obs.zone_radius - 5.f);
            for (Vec2* g : {&goalB, &goalC}) {
                float dz2 = dist(*g, obs.zone_center);
                if (dz2 > lim2) *g = obs.zone_center + (*g - obs.zone_center) * (lim2 / dz2);
            }
        }

        bool moved = dist(newGoal, goal) > 3.f;
        if (moved || obs.tick - field_tick >= 6) {
            goal = newGoal;
            computeField(goal, field);
            field_tick = obs.tick;
        }
        if (obs.tick - fieldB_tick >= 6) {
            computeField(goalB, fieldB);
            computeField(goalC, fieldC);
            fieldB_tick = obs.tick;
        }
        if (obs.tick - zone_field_tick >= 12) {
            goalZone = obs.zone_center;
            computeField(goalZone, fieldZone);
            zone_field_tick = obs.tick;
        }
    }

    // ------------------------------------------------------------------ micro
    Vec2 threat(Vec2 p, float radius) const {
        Vec2 acc{0.f, 0.f};
        for (int k = 0; k < 100; ++k) {
            if (!trkOk[k]) continue;
            const Track& t = tracks[k];
            Vec2 q = pp[k];
            float d = dist(p, q);
            if (d >= radius) continue;
            float w = (radius - d) / radius;
            if (t.cls == UnitClass::MELEE) w *= 2.4f;
            else if (t.cls == UnitClass::SCOUT) w *= 1.1f;
            else w *= 0.8f;
            if (d > 1e-3f) acc = acc + (p - q) * (w / d);
        }
        return acc;
    }

    Vec2 steer(const TeamObs& obs, const UnitObs& u, Vec2 want, float meleeThreat = 99.f) const {
        Vec2 d = want.norm();
        if (want.len2() < 1e-6f) d = Vec2{0.f, 0.f};
        // separation from allies
        for (const auto& a : obs.my_units) {
            if (a.id == u.id) continue;
            float dd = dist(u.pos, a.pos);
            if (dd < 2.1f && dd > 1e-3f) d = d + (u.pos - a.pos) * (0.85f * (2.1f - dd) / (2.1f * dd));
        }
        // cliff discipline: an enemy PUSH / knockback near a cliff is instant death
        float cd = cliffDist(u.pos);
        if (cd <= 4.0f) {
            Vec2 aw = away(u.pos);
            float w = 0.4f + 1.6f * (4.0f - cd) / 4.0f;
            if (meleeThreat < 6.0f) w *= 2.2f;
            d = d + aw * w;
        }
        if (d.len2() < 1e-6f) return Vec2{0.f, 0.f};
        d = d.norm();
        // walkability probe with rotation fallback
        for (int k = 0; k < 8; ++k) {
            float ang = (k % 2 == 0) ? (k / 2) * 0.5f : -(k / 2 + 1) * 0.5f;
            float cs = std::cos(ang), sn = std::sin(ang);
            Vec2 r{d.x * cs - d.y * sn, d.x * sn + d.y * cs};
            Vec2 np = u.pos + r * 0.65f;
            if (walkPos(np) && tileAt(u.pos + r * 0.65f) != Tile::CLIFF) return r;
        }
        return Vec2{0.f, 0.f};
    }

    void decideUnit(const TeamObs& obs, int i, std::vector<UnitCmd>& out) const {
        const UnitObs& u = obs.my_units[i];
        UnitCmd c;
        c.unit_id = u.id;
        if (u.freeze_timer > 0) { out[i] = c; return; }

        const bool outside = dist(u.pos, obs.zone_center) > obs.zone_radius - 1.2f;
        Vec2 mv{0.f, 0.f};
        bool wantMove = true;
        bool haveShot = false;

        // ---- scan enemies
        int nearId = -1; float nearD = 1e9f;
        int nearMelee = -1; float nearMeleeD = 1e9f;
        for (int k = 0; k < 100; ++k) {
            const Track& t = tracks[k];
            if (!t.valid) continue;
            Vec2 p = pp[k];
            float d = dist(u.pos, p);
            if (d < nearD) { nearD = d; nearId = k; }
            if (t.cls == UnitClass::MELEE && d < nearMeleeD) { nearMeleeD = d; nearMelee = k; }
        }

        switch (u.cls) {

        // ============================================================ MELEE
        case UnitClass::MELEE: {
            // target selection: dive the squishy backline first, hit back only when cornered
            int allies = 0;
            for (const auto& a : obs.my_units) if (a.id != u.id && dist(a.pos, u.pos) < 9.f) allies++;
            int tgt = -1; float bs = -1e9f;
            for (int k = 0; k < 100; ++k) {
                const Track& t = tracks[k];
                if (!t.valid || obs.tick - t.tick > 15) continue;
                Vec2 p = pp[k];
                float d = dist(u.pos, p);
                if (d > 30.f) continue;
                float s = -0.12f * d;
                if (t.cls == UnitClass::FIRE) s += 2.2f;
                else if (t.cls == UnitClass::ICE) s += 2.2f;
                else if (t.cls == UnitClass::WATER) s += 1.9f;
                else if (t.cls == UnitClass::SCOUT) s += 0.9f;
                s += 1.2f * (1.f - t.hp / std::max(1.f, t.max_hp));
                if (t.freeze > 0) s += 0.8f;
                if (d <= 4.2f) s += 2.6f;   // already in contact: finish the fight
                if (s > bs) { bs = s; tgt = k; }
            }

            // ---- PUSH evaluation (cliff kills are worth everything)
            if (u.push_cd <= 0) {
                // shortlist of enemies actually inside push reach
                int cand[24]; int nc = 0;
                for (int k = 0; k < 100 && nc < 24; ++k) {
                    if (!trkOk[k] || obs.tick - tracks[k].tick > 8) continue;
                    if (dist(u.pos, pp[k]) <= 3.7f) cand[nc++] = k;
                }
                float bestGain = 0.f; Vec2 bestDir{0.f, 0.f};
                for (int a = 0; a < 16 && nc > 0; ++a) {
                    float ang = a * (2.f * PI_F / 16.f);
                    Vec2 dir{std::cos(ang), std::sin(ang)};
                    int hits = 0, kills = 0, intr = 0, walls = 0;
                    for (int ci = 0; ci < nc; ++ci) {
                        int k = cand[ci];
                        const Track& t = tracks[k];
                        Vec2 p = pp[k];
                        Vec2 rel = p - u.pos;
                        float d = rel.len();
                        if (d > 3.7f) continue;
                        bool inCone = (d <= 1.5f);
                        if (!inCone && d > 1e-3f) {
                            float cs = (rel.x * dir.x + rel.y * dir.y) / d;
                            if (cs >= 0.2588f) inCone = true; // cos(75deg)
                        }
                        if (!inCone) continue;
                        hits++;
                        if (cliffKill(p, dir, 4.6f)) kills++;
                        else if (wallHit(p, dir, 4.6f)) walls++;
                        if (t.charge > 0) intr++;
                    }
                    float gain = kills * 100.f + hits * 9.f + walls * 5.f + intr * 12.f;
                    if (gain > bestGain) { bestGain = gain; bestDir = dir; }
                }
                if (bestGain >= 24.f) {
                    c.type = CmdType::PUSH; c.dx = bestDir.x; c.dy = bestDir.y;
                    out[i] = c; return;
                }
            }

            // free second dash: bail out toward the rest of the army when nearly dead
            if (u.dash_recast_timer > 0 && u.hp < 0.28f * u.max_hp && nearD < 6.f) {
                Vec2 esc = (meleeC - u.pos);
                if (esc.len2() < 4.f) esc = (slowC - u.pos);
                esc = esc.norm();
                if (!wallBetween(u.pos, u.pos + esc * 7.f)) {
                    c.type = CmdType::DASH; c.dx = esc.x; c.dy = esc.y;
                    out[i] = c; return;
                }
            }
            if (tgt >= 0) {
                const Track& t = tracks[tgt];
                Vec2 p = pp[tgt];
                float d = dist(u.pos, p);
                if (d <= 3.0f || dist(u.pos, t.pos) <= 3.0f) {
                    if (u.atk_cd <= 0.f) {
                        c.type = CmdType::ATTACK; c.target_id = t.id;
                        out[i] = c; return;
                    }
                    // hold position while waiting for cd, slight circle strafe
                    wantMove = false;
                } else {
                    bool canDash = (u.dash_cd <= 0 || u.dash_recast_timer > 0);
                    bool grouped = (allies >= 3) || d <= 9.f;
                    if (canDash && grouped && d >= 4.0f && d <= 16.5f && !wallBetween(u.pos, p)) {
                        Vec2 dir = (p - u.pos).norm();
                        c.type = CmdType::DASH; c.dx = dir.x; c.dy = dir.y;
                        out[i] = c; return;
                    }
                    if (has_los(mp, u.pos, p)) mv = (p - u.pos).norm();
                    else mv = armyDir(u.pos, u.id, u.cls == UnitClass::MELEE);
                    if (d > 11.f && cohesion > 15.f) mv = (slowC - u.pos).norm(); // wait for support
                }
            } else {
                mv = armyDir(u.pos, u.id, u.cls == UnitClass::MELEE);
                if (cohesion > 15.f) mv = (slowC - u.pos).norm();
            }
            break;
        }

        // ============================================================ SCOUT
        case UnitClass::SCOUT: {
            int tgt = -1; float bs = -1e9f;
            for (int k = 0; k < 100; ++k) {
                const Track& t = tracks[k];
                if (!t.valid || obs.tick - t.tick > 8) continue;
                Vec2 p = pp[k];
                float d = dist(u.pos, p);
                if (d > 12.4f || !has_los(mp, u.pos, p)) continue;
                float s = 2.f * (1.f - t.hp / std::max(1.f, t.max_hp));
                if (t.cls == UnitClass::FIRE || t.cls == UnitClass::ICE) s += 0.5f;
                if (t.cls == UnitClass::MELEE) s -= 0.4f;
                if (t.aura != Element::NONE) s += 0.2f;
                s -= 0.03f * d;
                if (s > bs) { bs = s; tgt = k; }
            }
            if (tgt >= 0 && u.atk_cd <= 0.f) {
                const Track& t = tracks[tgt];
                float d = dist(u.pos, t.pos);
                float lead = 3.f + d / 2.8f;
                Vec2 p = pred(t, lead);
                c.type = CmdType::ATTACK; c.tx = p.x; c.ty = p.y; c.target_id = t.id;
                out[i] = c; return;
            }
            // build relay tower when forward & safe
            if (!u.built_tower && u.build_ticks == 0 && nearD > 9.f && obs.tick > 25) {
                Vec2 mySpawn = (my_team == 0) ? mp.spawn_blue : mp.spawn_red;
                if (dist(u.pos, mySpawn) > 30.f && dist(u.pos, meleeC) < 16.f) {
                    c.type = CmdType::BUILD_TOWER;
                    out[i] = c; return;
                }
            }
            if (u.build_ticks > 0) { c.type = CmdType::BUILD_TOWER; out[i] = c; return; }

            if (nearMeleeD < 7.f) {
                mv = threat(u.pos, 8.f);
                if (mv.len2() < 1e-4f && nearMelee >= 0) mv = (u.pos - pp[nearMelee]).norm();
            } else if (tgt >= 0) {
                wantMove = false;
            } else {
                mv = armyDir(u.pos, u.id, u.cls == UnitClass::MELEE);
            }
            break;
        }

        // ============================================================ FIRE
        case UnitClass::FIRE: {
            // committed charge: never throw away a half-charged rocket
            if (u.charge_ticks > 0) {
                if (u.charge_ticks >= 15) {
                    int rk = -1; float bd = 1e9f;
                    for (int k = 0; k < 100; ++k) {
                        const Track& t = tracks[k];
                        if (!t.valid || obs.tick - t.tick > 8) continue;
                        Vec2 p = pred(t, 0.f);
                        float d = dist(u.pos, p);
                        if (d > 18.f || !has_los(mp, u.pos, p)) continue;
                        float sc = d - (t.aura == Element::ICE ? 6.f : 0.f) - (t.freeze > 0 ? 8.f : 0.f);
                        if (sc < bd) { bd = sc; rk = k; }
                    }
                    if (rk >= 0) {
                        const Track& t = tracks[rk];
                        float d = dist(u.pos, t.pos);
                        Vec2 p = pred(t, 3.f + d / 3.2f);
                        c.type = CmdType::RELEASE; c.tx = p.x; c.ty = p.y; c.target_id = t.id;
                    } else {
                        c.type = CmdType::RELEASE; c.tx = u.pos.x + 1.f; c.ty = u.pos.y;
                    }
                    out[i] = c; return;
                }
                Vec2 aw = steer(obs, u, threat(u.pos, 7.f));
                c.type = CmdType::CHARGE; c.dx = aw.x; c.dy = aw.y;
                out[i] = c; return;
            }
            int tgt = -1; float bs = -1e9f;
            bool losMiss = false;
            for (int k = 0; k < 100; ++k) {
                const Track& t = tracks[k];
                if (!t.valid || obs.tick - t.tick > 14) continue;
                Vec2 p = pp[k];
                float d = dist(u.pos, p);
                if (d > 18.f) continue;
                if (!has_los(mp, u.pos, p)) { losMiss = true; continue; }
                float s = 1.5f * (1.f - t.hp / std::max(1.f, t.max_hp));
                if (t.aura == Element::ICE) s += 1.4f;
                else if (t.aura == Element::WATER) s += 0.7f;
                if (t.freeze > 0) s += 1.6f;
                if (t.cls == UnitClass::MELEE) s -= 0.6f;
                else if (t.cls == UnitClass::FIRE || t.cls == UnitClass::ICE) s += 0.45f;
                if (t.charge > 0) s += 0.35f;
                s += 0.45f * (float)std::min(iceReach[k], 2);
                if (d < 6.f) s -= 1.0f;
                s -= 0.02f * d;
                if (s > bs) { bs = s; tgt = k; }
            }
            if (tgt >= 0) dbg.fireOk++; else { dbg.fireNoTgt++; if (losMiss) dbg.fireNoLos++; }
            if (tgt >= 0) {
                const Track& t = tracks[tgt];
                float d = dist(u.pos, t.pos);
                float lead = 3.f + d / 3.2f;
                Vec2 p = pred(t, lead);
                float dp = dist(u.pos, p);
                if (u.charge_ticks >= 15) {
                    c.type = CmdType::RELEASE; c.tx = p.x; c.ty = p.y; c.target_id = t.id;
                    out[i] = c; return;
                }
                if (u.atk_cd <= 0.f) {
                    if (dp > 10.5f) {
                        Vec2 awayV = threat(u.pos, 7.f);
                        c.type = CmdType::CHARGE;
                        Vec2 sd = steer(obs, u, awayV);
                        c.dx = sd.x; c.dy = sd.y;
                        out[i] = c; return;
                    } else {
                        c.type = CmdType::ATTACK; c.tx = p.x; c.ty = p.y; c.target_id = t.id;
                        out[i] = c; return;
                    }
                }
                wantMove = false;
            } else if (u.charge_ticks > 0) {
                // dump charge at any known enemy
                if (nearId >= 0) {
                    const Track& t = tracks[nearId];
                    Vec2 p = pred(t, 3.f);
                    c.type = CmdType::RELEASE; c.tx = p.x; c.ty = p.y;
                    out[i] = c; return;
                }
            }
            if (nearMeleeD < 7.5f) {
                mv = threat(u.pos, 9.f);
                if (mv.len2() < 1e-4f && nearMelee >= 0) mv = (u.pos - pp[nearMelee]).norm();
            } else if (tgt >= 0) {
                wantMove = false;
            } else {
                mv = armyDir(u.pos, u.id, u.cls == UnitClass::MELEE);
            }
            break;
        }

        // ============================================================ ICE
        case UnitClass::ICE: {
            int bestK = -1; float bs = -1e9f; Vec2 bestP{0.f, 0.f};
            for (int k = 0; k < 100; ++k) {
                const Track& t = tracks[k];
                if (!t.valid || obs.tick - t.tick > 10) continue;
                Vec2 p = pp8[k];
                float d = dist(u.pos, p);
                if (d > 16.5f || d < 3.2f) continue;
                float s = 0.f;
                for (int j = 0; j < 100; ++j) {
                    const Track& t2 = tracks[j];
                    if (!t2.valid || obs.tick - t2.tick > 10) continue;
                    Vec2 q = pp8[j];
                    float dd = dist(p, q);
                    if (dd > 2.4f) continue;
                    float w = 1.f - 0.45f * (dd / 2.4f);
                    if (t2.aura == Element::WATER) w *= 1.5f;      // freeze
                    else if (t2.aura == Element::FIRE) w *= 1.25f;  // reverse melt
                    if (t2.freeze > 0) w *= 0.6f;                   // already frozen
                    if (fireReach[j] > 0) w *= 1.6f;                // fire can follow up with a melt
                    s += w;
                }
                if (s > bs) { bs = s; bestK = k; bestP = p; }
            }
            if (bestK >= 0 && u.atk_cd <= 0.f) {
                c.type = CmdType::ATTACK; c.tx = bestP.x; c.ty = bestP.y;
                out[i] = c; return;
            }
            if (nearMeleeD < 6.f) {
                mv = threat(u.pos, 7.5f);
                if (mv.len2() < 1e-4f && nearMelee >= 0) mv = (u.pos - pp[nearMelee]).norm();
            } else if (bestK >= 0) {
                wantMove = false;
            } else {
                mv = armyDir(u.pos, u.id, u.cls == UnitClass::MELEE);
            }
            break;
        }

        // ============================================================ WATER
        case UnitClass::WATER: {
            if (u.atk_cd <= 0.f && u.water_channel_ticks == 0) {
                float bestS = 0.f; Vec2 bestDir{0.f, 0.f};
                for (int k = 0; k < 100; ++k) {
                    const Track& t = tracks[k];
                    if (!t.valid || obs.tick - t.tick > 8) continue;
                    Vec2 p = pp8[k];
                    Vec2 rel = p - u.pos;
                    float d = rel.len();
                    if (d > 11.5f || d < 0.8f) continue;
                    Vec2 dir = rel.norm();
                    float s = 0.f;
                    for (int j = 0; j < 100; ++j) {
                        const Track& t2 = tracks[j];
                        if (!t2.valid || obs.tick - t2.tick > 8) continue;
                        Vec2 q = pp8[j];
                        Vec2 r2 = q - u.pos;
                        float d2 = r2.len();
                        if (d2 > 11.f || d2 < 1e-3f) continue;
                        float cs = (r2.x * dir.x + r2.y * dir.y) / d2;
                        if (cs < 0.848f) continue; // cos(32deg)
                        s += 1.f;
                        if (t2.aura == Element::NONE && cliffKill(q, dir, 1.6f)) s += 2.5f;
                        if (t2.cls == UnitClass::MELEE) s += 0.4f;
                    }
                    if (s > bestS) { bestS = s; bestDir = dir; }
                }
                if (bestS < 0.5f && nearId >= 0 && nearD <= 12.f) {
                    Vec2 p = pp8[nearId];
                    Vec2 dir = (p - u.pos).norm();
                    bestS = 0.5f; bestDir = dir;
                }
                if (bestS >= 0.5f) {
                    c.type = CmdType::ATTACK;
                    c.tx = u.pos.x + bestDir.x * 8.f;
                    c.ty = u.pos.y + bestDir.y * 8.f;
                    out[i] = c; return;
                }
                haveShot = bestS > 0.f;
            }
            if (nearMeleeD < 5.5f) {
                mv = threat(u.pos, 7.f);
                if (mv.len2() < 1e-4f && nearMelee >= 0) mv = (u.pos - pp[nearMelee]).norm();
            } else if (haveShot) {
                wantMove = false;
            } else {
                mv = armyDir(u.pos, u.id, u.cls == UnitClass::MELEE);
            }
            break;
        }
        }

        // ---- dodge enemy sprayers (direction unknown -> break the prediction)
        if (!obs.sprayers.empty()) {
            for (const auto& sp : obs.sprayers) {
                if (sp.team == my_team) continue;
                int remain = sp.fuse_ticks - 3;
                if (remain <= 0) continue;
                float d = dist(u.pos, sp.pos);
                if (d < 11.5f) {
                    // reverse current heading: the enemy aimed at our predicted position
                    Vec2 rev{0.f, 0.f};
                    if (nearId >= 0) {
                        // move opposite to our own approach direction
                        Vec2 toE = (pp[nearId] - u.pos).norm();
                        rev = toE * -1.f;
                    }
                    Vec2 perp{-rev.y, rev.x};
                    mv = (rev * 0.8f + perp * 0.6f);
                    wantMove = true;
                }
            }
        }

        // ---- watchtower capture duty
        if (duty[u.id] && nearD > 5.f && dist(u.pos, towerGoal) > 3.5f) {
            Vec2 tf = fieldDir(u.pos, fieldTower, towerGoal);
            if (tf.len2() < 1e-6f) tf = (towerGoal - u.pos).norm();
            mv = tf;
            wantMove = true;
        }

        // ---- safe zone override
        if (outside) {
            Vec2 zf = fieldDir(u.pos, fieldZone, goalZone);
            if (zf.len2() < 1e-6f) zf = (obs.zone_center - u.pos).norm();
            mv = zf;
            wantMove = true;
        }

        if (wantMove && mv.len2() > 1e-6f) {
            Vec2 d = steer(obs, u, mv, nearMeleeD);
            if (d.len2() > 1e-6f) { c.type = CmdType::MOVE; c.dx = d.x; c.dy = d.y; }
        }
        out[i] = c;
    }

    bool wallBetween(Vec2 a, Vec2 b) const {
        Vec2 d = b - a;
        float L = d.len();
        int steps = std::max(1, (int)std::ceil(L * 1.5f));
        for (int i = 1; i <= steps; ++i) {
            Vec2 p = a + d * ((float)i / (float)steps);
            if (tileAt(p) == Tile::WALL) return true;
        }
        return false;
    }

    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        if (!ready) precompute(map, obs);
        ingest(obs);
        auto p0 = std::chrono::steady_clock::now();
        plan(obs);
        long pus = (long)std::chrono::duration_cast<std::chrono::microseconds>(
                       std::chrono::steady_clock::now() - p0).count();
        dbg.planUs += pus;
        if (pus > dbg.planMax.load()) dbg.planMax = pus;
        int n = (int)obs.my_units.size();
        std::vector<UnitCmd> cmds(n);
        auto t0 = std::chrono::steady_clock::now();
        // Serial micro on purpose: measured per-unit cost is ~15 us, so a whole frame takes <1 ms,
        // while Windows thread wake-up latency on a 3-thread pool spiked to >100 ms and blew the
        // 50 ms frame budget. Staying single-threaded is both faster and deterministic.
        for (int i = 0; i < n; ++i) decideUnit(obs, i, cmds);
        long us = (long)std::chrono::duration_cast<std::chrono::microseconds>(
                      std::chrono::steady_clock::now() - t0).count();
        dbg.sumUs += us;
        if (us > dbg.maxUs.load()) { dbg.maxUs = us; dbg.maxTick = obs.tick; }
        for (int i = 0; i < n; ++i) dbg.cmd[(int)obs.my_units[i].cls][(int)cmds[i].type]++;
        dbg.ticks++; dbg.units += n;
        return cmds;
    }
};

int main() {
    MiniMaxBot bot;
    return elemwar::run_stdio_bot(bot);
}
