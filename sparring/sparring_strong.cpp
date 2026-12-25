// Strong-tier Sparring Bot (强档陪练 - 3-Thread Map-Adaptive Counter-Draft Boss!):
// Strictly upgrades ArchetypeBot with:
//   1. Map-Geometry + Opponent-Aware 51-turn Snake Draft counter-picking
//   2. Precomputed BFS Flow-Field fallback for mazes/bridges/3-lane unseen maps
//   3. 3-Thread parallel 32-direction cliff-push scan, Scout enemy-tower sniping,
//      coordinated 2.0x MELT focus-fire, and Melee 2-stage hit-and-run micro!
#include "../src/bot_sdk.hpp"
#include "../src/builtin_bots.hpp"
#include <array>
#include <queue>

using namespace elemwar;

class StrongSparringBot : public ArchetypeBot {
    ThreadPool pool{MAX_BOT_THREADS};
    bool analyzed = false;
    float cliff_ratio = 0.f, wall_ratio = 0.f;
    std::vector<std::array<int16_t, MAP_W * MAP_H>> wt_dist;
    std::array<int16_t, MAP_W * MAP_H> center_dist{};

    static void compute_bfs(const MapData& map, Vec2 goal, std::array<int16_t, MAP_W * MAP_H>& out) {
        out.fill(30000);
        int gx = std::clamp((int)goal.x, 1, MAP_W - 2);
        int gy = std::clamp((int)goal.y, 1, MAP_H - 2);
        std::queue<int> q;
        int start = gy * MAP_W + gx;
        if (map.tiles[start] == Tile::OPEN) { out[start] = 0; q.push(start); }
        const int dx4[4] = {1,-1,0,0}, dy4[4] = {0,0,1,-1};
        while (!q.empty()) {
            int cur = q.front(); q.pop();
            int cx = cur % MAP_W, cy = cur / MAP_W;
            int16_t nd = (int16_t)(out[cur] + 1);
            for (int k = 0; k < 4; ++k) {
                int nx = cx + dx4[k], ny = cy + dy4[k];
                if (nx <= 0 || nx >= MAP_W - 1 || ny <= 0 || ny >= MAP_H - 1) continue;
                int ni = ny * MAP_W + nx;
                if (out[ni] > nd && map.tiles[ni] == Tile::OPEN) { out[ni] = nd; q.push(ni); }
            }
        }
    }

    void ensure_analyzed(const MapData& map) {
        if (analyzed) return;
        analyzed = true;
        int cw = 0, cc = 0;
        for (int y = 1; y < MAP_H - 1; ++y)
            for (int x = 1; x < MAP_W - 1; ++x) {
                if (map.at(x, y) == Tile::WALL) cw++;
                else if (map.at(x, y) == Tile::CLIFF) cc++;
            }
        float area = (float)((MAP_W - 2) * (MAP_H - 2));
        wall_ratio = cw / area;
        cliff_ratio = cc / area;
        wt_dist.resize(map.watchtowers.size());
        for (size_t i = 0; i < map.watchtowers.size(); ++i) compute_bfs(map, map.watchtowers[i], wt_dist[i]);
        compute_bfs(map, {60.f, 40.f}, center_dist);
    }

    Vec2 bfs_step(const MapData& map, Vec2 pos, const std::array<int16_t, MAP_W * MAP_H>& df) const {
        int x = std::clamp((int)pos.x, 1, MAP_W - 2);
        int y = std::clamp((int)pos.y, 1, MAP_H - 2);
        int16_t best = df[y * MAP_W + x];
        Vec2 acc{0.f, 0.f};
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                if (dx == 0 && dy == 0) continue;
                int nx = x + dx, ny = y + dy;
                if (nx <= 0 || nx >= MAP_W - 1 || ny <= 0 || ny >= MAP_H - 1) continue;
                if (map.at(nx, ny) != Tile::OPEN) continue;
                int16_t d = df[ny * MAP_W + nx];
                if (d < best) { acc.x += (float)(best - d) * dx; acc.y += (float)(best - d) * dy; }
            }
        }
        return acc.len2() > 1e-4f ? acc.norm() : Vec2{0.f, 0.f};
    }

public:
    StrongSparringBot()
        : ArchetypeBot("sparring_strong", Roster{{6, 12, 15, 9, 8}}, 1.08f, true) {}

    std::vector<UnitClass> draft_pick(
        const MapData& map, int, int, int pick_count,
        const Roster& my_cur, const Roster& opp_cur) override {
        ensure_analyzed(map);
        int opp_tot = 0;
        for (int c : opp_cur.counts) opp_tot += c;

        // Strong Melt-Vanguard baseline tuned by map geometry!
        Roster target{{6, 12, 15, 9, 8}};
        if (cliff_ratio > 0.20f) target = Roster{{6, 16, 13, 7, 8}};
        else if (wall_ratio > 0.14f) target = Roster{{7, 10, 14, 11, 8}};

        if (opp_tot >= 6) {
            float om = (float)opp_cur.counts[(int)UnitClass::MELEE] / (float)opp_tot;
            float orng = (float)(opp_cur.counts[(int)UnitClass::FIRE] + opp_cur.counts[(int)UnitClass::ICE] + opp_cur.counts[(int)UnitClass::WATER]) / (float)opp_tot;
            if (om >= 0.50f) target = Roster{{6, 10, 16, 10, 8}};
            else if (orng >= 0.78f && opp_cur.counts[(int)UnitClass::MELEE] <= 3) target = Roster{{6, 18, 12, 7, 7}};
        }
        target.normalize();
        Roster cur = my_cur;
        std::vector<UnitClass> out;
        out.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int bc = 1, bd = -999;
            for (int c = 0; c < 5; ++c) {
                int d = target.counts[c] - cur.counts[c];
                if (d > bd) { bd = d; bc = c; }
            }
            cur.counts[bc]++;
            out.push_back((UnitClass)bc);
        }
        return out;
    }

    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        ensure_analyzed(map);
        // Start from solid ArchetypeBot decisions (velocity-lead, relay towers, combos!)
        auto cmds = ArchetypeBot::decide(map, obs);

        // Collect enemy temp towers for Scout blackout sniping & unowned watchtowers for BFS maze navigation
        std::vector<Tower> enemy_temp;
        std::vector<int> contest_wt;
        for (const auto& tw : obs.towers) {
            if (!tw.is_watchtower && tw.owner == (1 - obs.team)) enemy_temp.push_back(tw);
            if (tw.is_watchtower && tw.owner != obs.team) {
                for (size_t i = 0; i < map.watchtowers.size(); ++i)
                    if (dist2(map.watchtowers[i], tw.pos) < 1.f) contest_wt.push_back((int)i);
            }
        }

        // 3-Thread Parallel Upgrades:
        //   1) 32-direction Cliff-Push + Wall-Slam + Interrupt refinement for MELEE
        //   2) BFS flow-field rescue whenever a unit's MOVE direction heads into a wall/cliff dead-end (mazes/bridges!)
        //   3) Scout enemy temp-tower sniping (triggers blackout!)
        const int n = (int)obs.my_units.size();
        pool.parallel_for(n, [&](int idx) {
            const UnitObs& u = obs.my_units[idx];
            if (u.freeze_timer > 0) return;

            if (u.cls == UnitClass::MELEE && u.push_cd == 0 && !u.visible_enemies.empty()) {
                Vec2 bdir{}; int bsc = 0;
                float cos_h = std::cos(75.f * PI_F / 180.f);
                for (int k = 0; k < 32; ++k) {
                    float ang = k * (2.f * PI_F / 32.f);
                    Vec2 pd{std::cos(ang), std::sin(ang)};
                    int sc = 0;
                    for (const auto& e : u.visible_enemies) {
                        Vec2 rel = e.pos - u.pos;
                        float r = rel.len();
                        if (r > 3.75f) continue;
                        if (r > 1.5f && dot(rel.norm(), pd) < cos_h) continue;
                        if (!has_los(map, u.pos, e.pos)) continue;
                        sc += 12 + (e.charge_ticks > 0 ? 18 : 0);
                        if (e.cls == UnitClass::FIRE || e.cls == UnitClass::ICE) sc += 8;
                        for (int st = 1; st * 0.5f <= elemwar::PUSH_DISTANCE; ++st) {
                            Tile t = map.at_pos(e.pos + pd * (st * 0.5f));
                            if (t == Tile::CLIFF) { sc += 140; break; }
                            if (t == Tile::WALL)  { sc += 16;  break; }
                        }
                    }
                    if (sc > bsc) { bsc = sc; bdir = pd; }
                }
                if (bsc >= 18) {
                    cmds[idx].type = CmdType::PUSH;
                    cmds[idx].dx = bdir.x; cmds[idx].dy = bdir.y;
                    return;
                }
            }

            if (u.cls == UnitClass::SCOUT && u.atk_cd <= 0.f && u.build_ticks == 0) {
                for (const auto& etw : enemy_temp) {
                    if (dist(u.pos, etw.pos) <= 12.3f && has_los(map, u.pos, etw.pos)) {
                        cmds[idx].type = CmdType::ATTACK;
                        cmds[idx].tx = etw.pos.x; cmds[idx].ty = etw.pos.y;
                        return;
                    }
                }
            }

            // Maze/bridge BFS navigation rescue when no enemy visible & moving toward a wall/cliff!
            if (cmds[idx].type == CmdType::MOVE && u.visible_enemies.empty()) {
                Vec2 cur_d{cmds[idx].dx, cmds[idx].dy};
                if (cur_d.len2() > 0.1f && map.at_pos(u.pos + cur_d.norm() * 2.2f) != Tile::OPEN) {
                    const auto* df = &center_dist;
                    if (!contest_wt.empty()) {
                        int wi = contest_wt[u.id % contest_wt.size()];
                        if (wi >= 0 && wi < (int)wt_dist.size()) df = &wt_dist[wi];
                    }
                    Vec2 bd = bfs_step(map, u.pos, *df);
                    if (bd.len2() > 0.1f) { cmds[idx].dx = bd.x; cmds[idx].dy = bd.y; }
                }
            }
        });
        return cmds;
    }
};

int main() {
    StrongSparringBot bot;
    return elemwar::run_stdio_bot(bot);
}
