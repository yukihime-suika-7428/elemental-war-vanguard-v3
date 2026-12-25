// 《元素战争·锋刃》V3 重赛通用 Bot
// 单线程决策（避免沙盒把运行时工作线程计入 3 核限制），不依赖任何固定地图坐标。
#include "include/bot_sdk.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <vector>

using namespace elemwar;

namespace {

constexpr int INF_DIST = 1000000;

struct Track {
    bool seen = false;
    int id = -1;
    UnitClass cls = UnitClass::MELEE;
    Vec2 pos{};
    Vec2 vel{};
    int sight_tick = -1;
    float hp = 0.f;
    float max_hp = 1.f;
    Element aura = Element::NONE;
    int freeze = 0;
    int charge = 0;

    Vec2 future(int current_tick, int lead_ticks) const {
        int age = std::max(0, current_tick - sight_tick) + lead_ticks;
        float decay = age > 30 ? std::max(0.f, 1.f - (age - 30) / 30.f) : 1.f;
        return pos + vel * (float)age * DT * decay;
    }
};

struct Field {
    std::vector<int> dist;
    Vec2 goal{};
    int tick = -10000;
    bool sources = false;

    void clear() {
        std::fill(dist.begin(), dist.end(), INF_DIST);
    }
};

} // namespace

class VanguardBot : public IBot {
public:
    std::string name() const override { return "vanguard_general"; }

    VanguardBot() {
        enemy_field_.dist.assign(MAP_W * MAP_H, INF_DIST);
        point_field_.dist.assign(MAP_W * MAP_H, INF_DIST);
        bfs_queue_.reserve(MAP_W * MAP_H);
        for (auto& t : tracks_) t.id = -1;
        for (auto& p : build_site_) p = Vec2{-1.f, -1.f};
        site_tick_.fill(-10000);
    }

    // ---------------- 选人 ----------------
    std::vector<UnitClass> draft_pick(
        const MapData& map, int /*team*/, int /*turn*/, int pick_count,
        const Roster& my_cur, const Roster& opp_cur) override {
        prepare_map(map);

        Roster target = draft_target(opp_cur);
        Roster cur = my_cur;
        std::vector<UnitClass> out;
        out.reserve(pick_count);

        for (int k = 0; k < pick_count; ++k) {
            int best = 1;
            float best_score = -1e9f;
            for (int c = 0; c < 5; ++c) {
                // 轻微随机化由当前缺口主导；避免最后一轮目标归一化抖动。
                float deficit = (float)(target.counts[c] - cur.counts[c]);
                float urgency = deficit * 2.0f;
                if (cur.counts[c] == 0 && target.counts[c] > 0) urgency += 1.5f;
                if (urgency > best_score) {
                    best_score = urgency;
                    best = c;
                }
            }
            cur.counts[best]++;
            out.push_back((UnitClass)best);
        }
        return out;
    }

    void on_draft_complete(const MapData& map, int team,
                          const Roster& mine, const Roster& opp) override {
        prepare_map(map);
        last_my_roster_ = mine;
        last_opp_roster_ = opp;
        roster_known_ = true;
        draft_team_ = team;
    }

    // ---------------- 主决策 ----------------
    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        prepare_map(map);
        update_tracks(obs);

        const int tick = obs.tick;
        update_centroids(obs, tick);
        update_enemy_field(obs, tick);
        update_objective_field(obs, tick);

        std::vector<UnitCmd> cmds;
        cmds.reserve(obs.my_units.size());

        for (int idx = 0; idx < (int)obs.my_units.size(); ++idx) {
            const UnitObs& u = obs.my_units[idx];
            UnitCmd cmd;
            cmd.unit_id = u.id;

            if (u.freeze_timer > 0) {
                cmds.push_back(cmd);
                continue;
            }

            Vec2 sep = separation(u, obs);
            Vec2 hazard = water_danger(u, obs, tick) + cliff_danger(u, tick);
            bool zone_emergency = is_zone_emergency(obs, u.pos);

            switch (u.cls) {
                case UnitClass::SCOUT:
                    cmd = decide_scout(u, obs, tick, sep, hazard, zone_emergency);
                    break;
                case UnitClass::MELEE:
                    cmd = decide_melee(u, obs, tick, sep, hazard, zone_emergency);
                    break;
                case UnitClass::FIRE:
                    cmd = decide_fire(u, obs, tick, sep, hazard, zone_emergency);
                    break;
                case UnitClass::ICE:
                    cmd = decide_ice(u, obs, tick, sep, hazard, zone_emergency);
                    break;
                case UnitClass::WATER:
                    cmd = decide_water(u, obs, tick, sep, hazard, zone_emergency);
                    break;
            }

            if (cmd.type == CmdType::MOVE && (cmd.dx != 0.f || cmd.dy != 0.f)) {
                Vec2 d{cmd.dx, cmd.dy};
                d = local_safety(u.pos, d, sep, hazard);
                if (d.len2() > 1e-5f) {
                    d = d.norm();
                    cmd.dx = d.x;
                    cmd.dy = d.y;
                } else {
                    cmd.type = CmdType::IDLE;
                    cmd.dx = cmd.dy = 0.f;
                }
            }
            cmds.push_back(cmd);
        }
        return cmds;
    }

private:
    // ---------------- 地图分析与 BFS ----------------
    MapData map_;
    bool map_ready_ = false;
    int cliff_tiles_ = 0;
    int wall_tiles_ = 0;
    float cliff_ratio_ = 0.f;
    float wall_ratio_ = 0.f;

    Field enemy_field_;
    Field point_field_;
    std::vector<int> bfs_queue_;

    Vec2 my_centroid_{60.f, 40.f};
    Vec2 enemy_centroid_{60.f, 40.f};
    bool enemy_centroid_valid_ = false;

    bool roster_known_ = false;
    int draft_team_ = 0;
    Roster last_my_roster_{};
    Roster last_opp_roster_{};

    std::array<Track, 100> tracks_;
    std::array<Vec2, 100> build_site_;
    std::array<int, 100> site_tick_;

    void prepare_map(const MapData& m) {
        if (map_ready_ && m.map_id == map_.map_id && m.name == map_.name) return;
        map_ = m;
        map_ready_ = true;
        cliff_tiles_ = wall_tiles_ = 0;
        for (Tile t : map_.tiles) {
            if (t == Tile::CLIFF) ++cliff_tiles_;
            else if (t == Tile::WALL) ++wall_tiles_;
        }
        cliff_ratio_ = cliff_tiles_ / (float)(MAP_W * MAP_H);
        wall_ratio_ = wall_tiles_ / (float)(MAP_W * MAP_H);
        enemy_field_.tick = point_field_.tick = -10000;
    }

    static int cell_idx(int x, int y) { return y * MAP_W + x; }

    bool walkable_cell(int x, int y) const {
        if (x < 1 || y < 1 || x >= MAP_W - 1 || y >= MAP_H - 1) return false;
        Tile t = map_.at(x, y);
        return t == Tile::OPEN;
    }

    bool clear_segment(Vec2 a, Vec2 b, float step = 0.35f) const {
        float L = dist(a, b);
        int n = std::max(1, (int)std::ceil(L / step));
        for (int i = 1; i <= n; ++i) {
            Vec2 p = a + (b - a) * ((float)i / n);
            if (map_.at_pos(p) != Tile::OPEN) return false;
        }
        return true;
    }

    Vec2 nearest_open(Vec2 p) const {
        int cx = std::clamp((int)std::floor(p.x), 1, MAP_W - 2);
        int cy = std::clamp((int)std::floor(p.y), 1, MAP_H - 2);
        if (walkable_cell(cx, cy)) return Vec2{cx + 0.5f, cy + 0.5f};

        for (int r = 1; r < 30; ++r) {
            for (int dy = -r; dy <= r; ++dy) {
                for (int dx = -r; dx <= r; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
                    int x = cx + dx, y = cy + dy;
                    if (walkable_cell(x, y)) return Vec2{x + 0.5f, y + 0.5f};
                }
            }
        }
        return Vec2{60.f, 40.f};
    }

    void bfs_sources(const std::vector<Vec2>& goals, Field& f) {
        f.dist.assign(MAP_W * MAP_H, INF_DIST);
        bfs_queue_.clear();
        for (Vec2 g : goals) {
            Vec2 ng = nearest_open(g);
            int x = (int)ng.x, y = (int)ng.y;
            int id = cell_idx(x, y);
            if (f.dist[id] == 0) continue;
            f.dist[id] = 0;
            bfs_queue_.push_back(id);
        }

        size_t head = 0;
        static const int dx4[4] = {1, -1, 0, 0};
        static const int dy4[4] = {0, 0, 1, -1};
        while (head < bfs_queue_.size()) {
            int id = bfs_queue_[head++];
            int x = id % MAP_W, y = id / MAP_W;
            int nd = f.dist[id] + 1;
            for (int k = 0; k < 4; ++k) {
                int nx = x + dx4[k], ny = y + dy4[k];
                if (!walkable_cell(nx, ny)) continue;
                int nid = cell_idx(nx, ny);
                if (f.dist[nid] > nd) {
                    f.dist[nid] = nd;
                    bfs_queue_.push_back(nid);
                }
            }
        }
    }

    void bfs_goal(Vec2 goal, Field& f) {
        std::vector<Vec2> gs{goal};
        bfs_sources(gs, f);
        f.goal = goal;
        f.sources = false;
    }

    Vec2 field_direction(const Field& f, Vec2 p, Vec2 fallback) const {
        if (f.dist.empty()) return fallback;
        int x = (int)std::floor(p.x), y = (int)std::floor(p.y);
        x = std::clamp(x, 0, MAP_W - 1);
        y = std::clamp(y, 0, MAP_H - 1);
        int id = cell_idx(x, y);
        if (f.dist[id] == INF_DIST) return fallback;
        if (f.dist[id] <= 1) {
            Vec2 d = f.goal - p;
            return d.len2() > 1e-5f ? d.norm() : fallback;
        }

        static const int dx4[4] = {1, -1, 0, 0};
        static const int dy4[4] = {0, 0, 1, -1};
        int best = f.dist[id];
        Vec2 best_dir{};
        bool found = false;
        for (int k = 0; k < 4; ++k) {
            int nx = x + dx4[k], ny = y + dy4[k];
            if (nx < 0 || ny < 0 || nx >= MAP_W || ny >= MAP_H) continue;
            int nid = cell_idx(nx, ny);
            if (f.dist[nid] < best) {
                best = f.dist[nid];
                best_dir = Vec2{nx + 0.5f - p.x, ny + 0.5f - p.y};
                found = true;
            }
        }
        if (!found || best_dir.len2() < 1e-5f) return fallback;
        return best_dir.norm();
    }

    Vec2 escape_direction(const Field& f, Vec2 p) const {
        if (f.dist.empty()) return Vec2{};
        int x = std::clamp((int)p.x, 1, MAP_W - 2);
        int y = std::clamp((int)p.y, 1, MAP_H - 2);
        int id = cell_idx(x, y);
        if (f.dist[id] >= INF_DIST) return Vec2{};

        static const int dx4[4] = {1, -1, 0, 0};
        static const int dy4[4] = {0, 0, 1, -1};
        int best = f.dist[id];
        Vec2 dir{};
        for (int k = 0; k < 4; ++k) {
            int nx = x + dx4[k], ny = y + dy4[k];
            if (!walkable_cell(nx, ny)) continue;
            int nid = cell_idx(nx, ny);
            if (f.dist[nid] > best) {
                best = f.dist[nid];
                dir = Vec2{nx + 0.5f - p.x, ny + 0.5f - p.y};
            }
        }
        return dir.len2() > 1e-5f ? dir.norm() : Vec2{};
    }

    // ---------------- BP ----------------
    Roster draft_target(const Roster& opp) const {
        Roster t{};
        float cliff = cliff_ratio_;
        float wall = wall_ratio_;

        t.counts[(int)UnitClass::SCOUT] = 5 + (map_.watchtowers.size() <= 3 ? 1 : 0);
        t.counts[(int)UnitClass::MELEE] = 13 + (int)std::lround(cliff * 28.f);
        t.counts[(int)UnitClass::FIRE] = 13 + (opp.counts[(int)UnitClass::ICE] >= 13 ? 1 : 0);
        t.counts[(int)UnitClass::ICE] = 11 + (int)std::lround(wall * 24.f);
        t.counts[(int)UnitClass::WATER] = 8 + (int)std::lround(cliff * 24.f);

        int enemy_melee = opp.counts[(int)UnitClass::MELEE];
        int enemy_ranged = opp.counts[(int)UnitClass::FIRE]
                         + opp.counts[(int)UnitClass::ICE]
                         + opp.counts[(int)UnitClass::WATER];

        if (enemy_melee >= 16) {
            t.counts[(int)UnitClass::WATER] += 3;
            t.counts[(int)UnitClass::ICE] += 2;
            t.counts[(int)UnitClass::FIRE] += 1;
            t.counts[(int)UnitClass::MELEE] -= 2;
        }
        int enemy_control = opp.counts[(int)UnitClass::ICE]
                          + opp.counts[(int)UnitClass::WATER];
        if (enemy_ranged >= 31 && enemy_control <= 19) {
            t.counts[(int)UnitClass::MELEE] += 2;
            t.counts[(int)UnitClass::SCOUT] += 1;
        } else if (enemy_control >= 20) {
            // 高冰/水控场下盲目补近战会被风筝和冻结，用火攻反应爆发反打。
            t.counts[(int)UnitClass::FIRE] += 2;
            t.counts[(int)UnitClass::SCOUT] += 1;
        }
        if (opp.counts[(int)UnitClass::WATER] >= 11 &&
            opp.counts[(int)UnitClass::ICE] < 9) {
            t.counts[(int)UnitClass::MELEE] += 2;
            t.counts[(int)UnitClass::FIRE] += 1;
        }
        if (opp.counts[(int)UnitClass::SCOUT] >= 8) {
            t.counts[(int)UnitClass::FIRE] += 2;
            t.counts[(int)UnitClass::MELEE] += 1;
        }

        for (int& c : t.counts) c = std::clamp(c, 2, 24);
        int sum = 0;
        for (int c : t.counts) sum += c;
        // 按比例缩放至 50，保留兵种结构。
        Roster out{};
        int assigned = 0;
        for (int i = 0; i < 5; ++i) {
            out.counts[i] = std::max(2, (int)std::floor(t.counts[i] * 50.f / sum));
            assigned += out.counts[i];
        }
        while (assigned < 50) {
            int k = 0;
            for (int i = 1; i < 5; ++i)
                if (out.counts[i] * sum < t.counts[i] * 50) k = i;
            out.counts[k]++;
            assigned++;
        }
        while (assigned > 50) {
            int k = 1;
            for (int i = 1; i < 5; ++i)
                if (out.counts[i] > out.counts[k]) k = i;
            if (out.counts[k] <= 2) k = 0;
            out.counts[k]--;
            assigned--;
        }
        return out;
    }

    // ---------------- 敌情跟踪 ----------------
    void update_tracks(const TeamObs& obs) {
        for (const UnitObs& u : obs.my_units) {
            for (const Sighting& s : u.visible_enemies) {
                if (s.unit_id < 0 || s.unit_id >= 100) continue;
                Track& t = tracks_[s.unit_id];
                if (!t.seen || s.tick >= t.sight_tick) {
                    if (t.seen && s.tick > t.sight_tick) {
                        float dt = (s.tick - t.sight_tick) * DT;
                        if (dt > 0.02f && dt < 1.5f) {
                            Vec2 inst = (s.pos - t.pos) * (1.f / dt);
                            float maxv = 8.5f;
                            if (inst.len() > maxv) inst = inst.norm() * maxv;
                            t.vel = t.vel * 0.45f + inst * 0.55f;
                        }
                    }
                    t.seen = true;
                    t.id = s.unit_id;
                    t.cls = s.cls;
                    t.pos = s.pos;
                    t.sight_tick = s.tick;
                    t.hp = s.hp;
                    t.max_hp = std::max(1.f, s.max_hp);
                    t.aura = s.aura;
                    t.freeze = s.freeze_timer;
                    t.charge = s.charge_ticks;
                }
            }
        }
    }

    void update_centroids(const TeamObs& obs, int tick) {
        Vec2 mine{};
        int mn = 0;
        for (const UnitObs& u : obs.my_units) {
            mine = mine + u.pos;
            ++mn;
        }
        if (mn > 0) my_centroid_ = mine * (1.f / mn);

        Vec2 enemy{};
        int en = 0;
        for (const Track& t : tracks_) {
            if (!t.seen || tick - t.sight_tick > 24) continue;
            enemy = enemy + t.future(tick, 0);
            ++en;
        }
        if (en > 0) {
            enemy_centroid_ = enemy * (1.f / en);
            enemy_centroid_valid_ = true;
        } else if (tick > 30) {
            enemy_centroid_valid_ = false;
        }
    }

    void update_enemy_field(const TeamObs& obs, int tick) {
        if (tick - enemy_field_.tick < 2 && enemy_field_.tick > 0) return;
        std::vector<Vec2> src;
        src.reserve(32);
        for (const Track& t : tracks_) {
            if (!t.seen || tick - t.sight_tick > 30) continue;
            src.push_back(t.future(tick, 0));
        }
        if (src.empty()) {
            enemy_field_.clear();
            enemy_field_.tick = tick;
            enemy_field_.sources = false;
            enemy_field_.goal = my_centroid_;
            return;
        }
        bfs_sources(src, enemy_field_);
        enemy_field_.tick = tick;
        enemy_field_.sources = true;
        enemy_field_.goal = src.front();
    }

    Vec2 army_objective(const TeamObs& obs) const {
        if (is_zone_emergency(obs, my_centroid_)) return obs.zone_center;

        Vec2 best_tower{};
        float best_d = 1e9f;
        bool found = false;
        for (const Tower& tw : obs.towers) {
            if (!tw.is_watchtower || tw.owner == obs.team) continue;
            float d = dist(my_centroid_, tw.pos);
            if (d < best_d) {
                best_d = d;
                best_tower = tw.pos;
                found = true;
            }
        }
        if (found) return best_tower;

        if (enemy_centroid_valid_) return enemy_centroid_;
        return Vec2{(map_.spawn_blue.x + map_.spawn_red.x) * 0.5f,
                    (map_.spawn_blue.y + map_.spawn_red.y) * 0.5f};
    }

    void update_objective_field(const TeamObs& obs, int tick) {
        Vec2 goal = army_objective(obs);
        int gx = (int)goal.x, gy = (int)goal.y;
        int oldx = (int)point_field_.goal.x, oldy = (int)point_field_.goal.y;
        if (tick - point_field_.tick < 12 && std::abs(gx - oldx) < 4 && std::abs(gy - oldy) < 4)
            return;
        bfs_goal(goal, point_field_);
        point_field_.tick = tick;
    }

    bool is_zone_emergency(const TeamObs& obs, Vec2 p) const {
        if (obs.tick < 430) return false;
        return dist(p, obs.zone_center) > std::max(8.f, obs.zone_radius - 3.5f);
    }

    // ---------------- 通用运动 ----------------
    Vec2 separation(const UnitObs& u, const TeamObs& obs) const {
        Vec2 push{};
        float spacing = u.cls == UnitClass::MELEE ? 1.45f : 2.15f;
        for (const UnitObs& o : obs.my_units) {
            if (o.id == u.id) continue;
            float other_spacing = o.cls == UnitClass::MELEE ? 1.45f : 2.15f;
            float want = 0.5f * (spacing + other_spacing);
            Vec2 d = u.pos - o.pos;
            float dd = d.len();
            if (dd > 0.01f && dd < want) {
                float f = (want - dd) / want;
                push = push + d.norm() * f * 1.55f;
            }
        }
        return push;
    }

    Vec2 water_danger(const UnitObs& u, const TeamObs& obs, int tick) const {
        Vec2 danger{};
        for (const SprayerObs& sp : obs.sprayers) {
            if (sp.team == obs.team) continue;
            // 敌方朝向永远未知：在喷发前后按圆形危险区做保守规避。
            float remain = (float)sp.fuse_ticks;
            if (remain < -2 || remain > 12) continue;
            Vec2 d = u.pos - sp.pos;
            float dd = d.len();
            if (dd < 10.5f && dd > 0.01f) {
                float urgency = remain <= 6 ? 1.8f : 0.8f;
                danger = danger + d.norm() * ((10.5f - dd) / 10.5f * urgency);
            }
        }
        return danger;
    }

    bool enemy_close(const Vec2& p, int tick, float radius, bool melee_only) const {
        for (const Track& t : tracks_) {
            if (!t.seen || tick - t.sight_tick > 8) continue;
            if (melee_only && t.cls != UnitClass::MELEE) continue;
            if (dist(p, t.future(tick, 0)) <= radius) return true;
        }
        return false;
    }

    Vec2 cliff_danger(const UnitObs& u, int tick) const {
        // 只有敌方近战/贴脸威胁时才刻意离开崖边，避免影响正常过桥阵型。
        if (!enemy_close(u.pos, tick, 5.4f, false)) return Vec2{};
        int cx = (int)std::floor(u.pos.x), cy = (int)std::floor(u.pos.y);
        Vec2 away{};
        for (int y = cy - 5; y <= cy + 5; ++y) {
            for (int x = cx - 5; x <= cx + 5; ++x) {
                if (map_.at(x, y) != Tile::CLIFF) continue;
                Vec2 cp{x + 0.5f, y + 0.5f};
                Vec2 d = u.pos - cp;
                float dd = d.len();
                if (dd < 5.2f && dd > 0.01f)
                    away = away + d.norm() * ((5.2f - dd) / 5.2f);
            }
        }
        return away.len2() > 1e-5f ? away.norm() * 1.7f : Vec2{};
    }

    bool near_cliff(const Vec2& p, float radius) const {
        int cx = (int)std::floor(p.x), cy = (int)std::floor(p.y);
        int r = (int)std::ceil(radius);
        for (int y = cy - r; y <= cy + r; ++y)
            for (int x = cx - r; x <= cx + r; ++x)
                if (map_.at(x, y) == Tile::CLIFF &&
                    dist(p, Vec2{x + 0.5f, y + 0.5f}) <= radius)
                    return true;
        return false;
    }

    Vec2 local_safety(Vec2 pos, Vec2 wanted, const Vec2& sep, const Vec2& hazard) const {
        Vec2 d = wanted + sep * 0.75f + hazard * 1.6f;
        if (d.len2() < 1e-6f) return d;
        d = d.norm();

        Vec2 probe = pos + d * 1.1f;
        if (map_.at_pos(probe) == Tile::OPEN && clear_segment(pos, pos + d * 1.4f))
            return d;

        // 撞墙/崖边时向两侧滑动，避免原地发呆。
        float angles[8] = {0.5f, -0.5f, 1.0f, -1.0f, 1.57f, -1.57f, 2.2f, -2.2f};
        for (float a : angles) {
            float c = std::cos(a), s = std::sin(a);
            Vec2 r{d.x * c - d.y * s, d.x * s + d.y * c};
            if (map_.at_pos(pos + r * 1.1f) == Tile::OPEN &&
                clear_segment(pos, pos + r * 1.4f))
                return r;
        }
        return Vec2{};
    }

    Vec2 navigate_to(const UnitObs& u, Vec2 goal, const Field& field,
                     const Vec2& sep, const Vec2& hazard) const {
        Vec2 direct = goal - u.pos;
        Vec2 base;
        if (direct.len2() < 1e-4f) {
            base = Vec2{};
        } else if (clear_segment(u.pos, goal)) {
            base = direct.norm();
        } else {
            Vec2 fb = direct.norm();
            base = field_direction(field, u.pos, fb);
        }
        return local_safety(u.pos, base, sep, hazard);
    }

    Vec2 kite_dir(const UnitObs& u, Vec2 threat, float min_range, float max_range,
                  const Vec2& sep, const Vec2& hazard, int salt) const {
        Vec2 away = u.pos - threat;
        float d = away.len();
        Vec2 dir{};
        if (d < min_range) {
            dir = away.norm();
        } else if (d > max_range) {
            dir = (threat - u.pos).norm();
        } else {
            Vec2 n = away.norm();
            float side = ((u.id + salt) & 1) ? 1.f : -1.f;
            Vec2 perp{-n.y * side, n.x * side};
            dir = perp * 0.9f + n * 0.18f;
        }

        // 残血风筝时不要一路逃到边角：离队伍过远则向友军重心收拢。
        Vec2 to_group = my_centroid_ - u.pos;
        if (to_group.len() > 9.f)
            dir = dir * 0.78f + to_group.norm() * 0.22f;
        if (dir.len2() < 1e-5f) dir = away.norm();
        return local_safety(u.pos, dir.norm(), sep, hazard);
    }

    const Sighting* choose_visible(const UnitObs& u, float& out_d,
                                  float bias_extra = 0.f) const {
        const Sighting* best = nullptr;
        float best_score = 1e9f;
        for (const Sighting& e : u.visible_enemies) {
            float d = dist(u.pos, e.pos);
            float hp_frac = e.hp / std::max(1.f, e.max_hp);
            float score = d + hp_frac * 4.0f - class_bias(u.cls, e.cls) - bias_extra;
            if (e.freeze_timer > 0) score -= 2.5f;
            if (e.charge_ticks > 0 && u.cls == UnitClass::MELEE) score -= 3.f;
            if (u.cls == UnitClass::FIRE) {
                if (e.aura == Element::ICE) score -= 7.f;
                else if (e.aura == Element::WATER) score -= 5.f;
            } else if (u.cls == UnitClass::ICE && e.aura == Element::WATER) {
                score -= 4.f;
            } else if (u.cls == UnitClass::WATER && e.aura == Element::ICE) {
                score -= 5.f;
            }
            if (score < best_score) {
                best_score = score;
                best = &e;
                out_d = d;
            }
        }
        return best;
    }

    float class_bias(UnitClass me, UnitClass e) const {
        int c = (int)e;
        switch (me) {
            case UnitClass::MELEE:
                if (c == (int)UnitClass::FIRE) return 7.f;
                if (c == (int)UnitClass::ICE) return 6.f;
                if (c == (int)UnitClass::WATER) return 5.f;
                if (c == (int)UnitClass::SCOUT) return 4.f;
                return 0.f;
            case UnitClass::FIRE:
                if (c == (int)UnitClass::ICE) return 5.f;
                if (c == (int)UnitClass::WATER) return 4.f;
                if (c == (int)UnitClass::SCOUT) return 3.f;
                return 1.f;
            case UnitClass::ICE:
                if (c == (int)UnitClass::FIRE) return 4.f;
                if (c == (int)UnitClass::MELEE) return 3.f;
                if (c == (int)UnitClass::WATER) return 3.f;
                return 1.5f;
            case UnitClass::WATER:
                if (c == (int)UnitClass::MELEE) return 4.f;
                if (c == (int)UnitClass::FIRE) return 3.f;
                return 1.5f;
            case UnitClass::SCOUT:
                if (c == (int)UnitClass::FIRE) return 3.f;
                if (c == (int)UnitClass::WATER) return 2.f;
                return 1.f;
        }
        return 0.f;
    }

    Vec2 lead_position(int enemy_id, const Sighting& s, int current_tick,
                       int lead_ticks) const {
        if (enemy_id >= 0 && enemy_id < 100 && tracks_[enemy_id].seen) {
            return tracks_[enemy_id].future(current_tick, lead_ticks);
        }
        return s.pos;
    }

    Vec2 nearest_threat(const UnitObs& u, float& out_d, int max_age = 8) const {
        Vec2 p = u.pos;
        float bd = 1e9f;
        for (const Track& t : tracks_) {
            if (!t.seen || u.id < 0) continue;
            int age = u_obs_tick_ - t.sight_tick;
            if (age > max_age) continue;
            Vec2 q = t.future(u_obs_tick_, 0);
            float d = dist(u.pos, q);
            bool melee_threat = t.cls == UnitClass::MELEE || d < 7.f;
            if (melee_threat && d < bd) {
                bd = d;
                p = q;
            }
        }
        out_d = bd;
        return p;
    }

    int u_obs_tick_ = 0;

    // ---------------- 各兵种 ----------------
    UnitCmd decide_scout(const UnitObs& u, const TeamObs& obs, int tick,
                         const Vec2& sep, const Vec2& hazard, bool zone_emg) {
        u_obs_tick_ = tick;
        UnitCmd c;
        c.unit_id = u.id;
        float target_d = 1e9f;
        const Sighting* e = choose_visible(u, target_d);
        float threat_d = 1e9f;
        Vec2 threat = nearest_threat(u, threat_d);

        if (threat_d < 6.5f || (u.hp < u.max_hp * 0.35f && threat_d < 9.f)) {
            Vec2 d = kite_dir(u, threat, 8.f, 12.5f, sep, hazard, 11);
            if (d.len2() > 1e-5f) {
                c.type = CmdType::MOVE; c.dx = d.x; c.dy = d.y;
                return c;
            }
        }

        if (e && target_d <= 12.5f && has_los(map_, u.pos, e->pos) && u.atk_cd <= 0.f) {
            Vec2 aim = lead_position(e->unit_id, *e, tick,
                                     (int)std::ceil(target_d / 28.f / DT));
            c.type = CmdType::ATTACK;
            c.target_id = e->unit_id;
            c.tx = aim.x; c.ty = aim.y;
            return c;
        }

        if (zone_emg) {
            Vec2 d = navigate_to(u, obs.zone_center, point_field_, sep, hazard);
            c.type = CmdType::MOVE; c.dx = d.x; c.dy = d.y;
            return c;
        }

        // 优先占领未归属瞭望塔。
        Vec2 tower{};
        bool has_tower = false;
        float td = 1e9f;
        for (const Tower& tw : obs.towers) {
            if (!tw.is_watchtower || tw.owner == obs.team) continue;
            float d = dist(u.pos, tw.pos);
            if (d < td) { td = d; tower = tw.pos; has_tower = true; }
        }
        if (has_tower) {
            if (td > 3.8f) {
                Vec2 d = navigate_to(u, tower, point_field_, sep, hazard);
                c.type = CmdType::MOVE; c.dx = d.x; c.dy = d.y;
            } else {
                c.type = CmdType::IDLE;
            }
            return c;
        }

        // 没有可占塔时，在前线后方架设临时中继。
        if (!u.built_tower) {
            Vec2 site = build_site_for(u, tick);
            float sd = dist(u.pos, site);
            bool safe_to_build = threat_d > 8.5f || !enemy_centroid_valid_;
            if (u.build_ticks > 0 && threat_d > 4.5f) safe_to_build = true;
            if (safe_to_build) {
                if (sd > 1.8f) {
                    Vec2 d = navigate_to(u, site, point_field_, sep, hazard);
                    c.type = CmdType::MOVE; c.dx = d.x; c.dy = d.y;
                } else {
                    c.type = CmdType::BUILD_TOWER;
                }
                return c;
            }
        }

        Vec2 goal = enemy_centroid_valid_ ? enemy_centroid_
                    : Vec2{(map_.spawn_blue.x + map_.spawn_red.x) * .5f,
                           (map_.spawn_blue.y + map_.spawn_red.y) * .5f};
        Vec2 d = navigate_to(u, goal, enemy_field_, sep, hazard);
        c.type = CmdType::MOVE; c.dx = d.x; c.dy = d.y;
        return c;
    }

    Vec2 build_site_for(const UnitObs& u, int tick) {
        Vec2& site = build_site_[u.id];
        if (site.x > 0.f && tick - site_tick_[u.id] < 400 &&
            map_.at_pos(site) == Tile::OPEN) {
            return site;
        }
        Vec2 forward = enemy_centroid_valid_ ? (enemy_centroid_ - my_centroid_).norm()
                                             : Vec2{1.f, 0.f};
        Vec2 side{-forward.y, forward.x};
        int salt = u.id % 7;
        float side_off = (salt - 3) * 2.2f;
        float depth = 11.f + (salt % 3) * 2.5f;
        Vec2 base = my_centroid_ + forward * depth + side * side_off;
        for (int r = 0; r < 14; ++r) {
            Vec2 cand = base + side * ((r % 2 ? 1 : -1) * (r * 1.4f))
                             + forward * ((r / 2) * 1.2f);
            cand = nearest_open(cand);
            if (dist(cand, enemy_centroid_valid_ ? enemy_centroid_ : Vec2{60,40}) > 7.f) {
                site = cand;
                site_tick_[u.id] = tick;
                return site;
            }
        }
        site = nearest_open(base);
        site_tick_[u.id] = tick;
        return site;
    }

    UnitCmd decide_melee(const UnitObs& u, const TeamObs& obs, int tick,
                        const Vec2& sep, const Vec2& hazard, bool zone_emg) {
        u_obs_tick_ = tick;
        UnitCmd c;
        c.unit_id = u.id;
        float d = 1e9f;
        const Sighting* e = choose_visible(u, d);

        if (zone_emg && (!e || d > 13.f)) {
            Vec2 mv = navigate_to(u, obs.zone_center, point_field_, sep, hazard);
            c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            return c;
        }

        // 推崖 / 撞墙 / 打断优先。
        if (u.push_cd <= 0) {
            Vec2 push_dir;
            float push_score = 0.f;
            if (evaluate_push(u, tick, push_dir, push_score)) {
                c.type = CmdType::PUSH;
                c.dx = push_dir.x; c.dy = push_dir.y;
                return c;
            }
        }

        float cliff_threat_d = 1e9f;
        Vec2 cliff_threat = nearest_threat(u, cliff_threat_d, 6);
        if (cliff_threat_d < 3.8f && near_cliff(u.pos, 4.3f)) {
            Vec2 dodge = (u.pos - cliff_threat).norm() * 0.75f + cliff_danger(u, tick);
            if (dodge.len2() > 1e-5f) {
                dodge = dodge.norm();
                if (u.dash_recast_timer > 0 || u.dash_cd <= 0) {
                    c.type = CmdType::DASH;
                    c.dx = dodge.x; c.dy = dodge.y;
                } else {
                    c.type = CmdType::MOVE;
                    c.dx = dodge.x; c.dy = dodge.y;
                }
                return c;
            }
        }

        if (e && d <= 3.15f && u.atk_cd <= 0.f) {
            Vec2 aim = lead_position(e->unit_id, *e, tick, 1);
            c.type = CmdType::ATTACK;
            c.target_id = e->unit_id;
            c.tx = aim.x; c.ty = aim.y;
            return c;
        }

        float hp_frac = u.hp / std::max(1.f, u.max_hp);
        float threat_d = 1e9f;
        Vec2 threat = nearest_threat(u, threat_d, 6);

        // 低血量时利用第二段位移撤离。
        if (hp_frac < 0.32f && threat_d < 7.f) {
            Vec2 away = (u.pos - threat).norm();
            if (u.dash_recast_timer > 0) {
                c.type = CmdType::DASH; c.dx = away.x; c.dy = away.y;
                return c;
            }
            if (u.dash_cd <= 0) {
                c.type = CmdType::DASH; c.dx = away.x; c.dy = away.y;
                return c;
            }
            Vec2 mv = local_safety(u.pos, away, sep, hazard);
            c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            return c;
        }

        if (e) {
            Vec2 aim = lead_position(e->unit_id, *e, tick, 3);
            Vec2 to = aim - u.pos;
            float ad = to.len();
            Vec2 dir = to.norm();

            bool can_dash = (u.dash_cd <= 0 || u.dash_recast_timer > 0);
            if (can_dash && ad > 4.2f && ad < 14.5f) {
                c.type = CmdType::DASH;
                c.dx = dir.x; c.dy = dir.y;
                c.tx = aim.x; c.ty = aim.y;
                return c;
            }

            if (ad > 2.8f) {
                Vec2 mv = navigate_to(u, aim, enemy_field_, sep, hazard);
                c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
                return c;
            }
        }

        Vec2 goal = zone_emg ? obs.zone_center
                   : enemy_centroid_valid_ ? enemy_centroid_
                   : Vec2{(map_.spawn_blue.x + map_.spawn_red.x) * .5f, 40.f};
        const Field& f = zone_emg ? point_field_ : enemy_field_;
        Vec2 mv = navigate_to(u, goal, f, sep, hazard);
        c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
        return c;
    }

    bool evaluate_push(const UnitObs& u, int tick, Vec2& out_dir, float& out_score) {
        float best = 0.f;
        Vec2 best_dir{};
        Vec2 base_dir{1.f, 0.f};

        for (const Sighting& e : u.visible_enemies) {
            Vec2 ep = lead_position(e.unit_id, e, tick, 2);
            Vec2 to = ep - u.pos;
            float d = to.len();
            if (d > 3.9f || d < 0.01f) continue;
            Vec2 fwd = to.norm();

            float angles[5] = {0.f, -0.45f, 0.45f, -0.9f, 0.9f};
            for (float a : angles) {
                float cs = std::cos(a), sn = std::sin(a);
                Vec2 dir{fwd.x * cs - fwd.y * sn, fwd.x * sn + fwd.y * cs};
                float score = 4.f;

                // 对推击扇形内所有近期敌人评估地形收益。
                for (const Track& tr : tracks_) {
                    if (!tr.seen || tick - tr.sight_tick > 8) continue;
                    Vec2 q = tr.future(tick, 1);
                    Vec2 rel = q - u.pos;
                    float qd = rel.len();
                    if (qd > 4.1f) continue;
                    Vec2 rn = rel.norm();
                    if (dot(rn, dir) < 0.25f) continue;

                    Vec2 end = q + dir * PUSH_DISTANCE;
                    bool cliff_end = map_.at_pos(end) == Tile::CLIFF;
                    bool cliff_path = !clear_segment(q, end, 0.45f) &&
                                     segment_crosses(q, end, Tile::CLIFF);
                    bool wall_end = map_.at_pos(end) == Tile::WALL;
                    if (cliff_end || cliff_path) score += 120.f;
                    else if (wall_end) score += 22.f;
                    else {
                        // 崖边附近也给较高预期分。
                        for (float r = 2.5f; r <= 5.0f; r += 0.8f) {
                            if (map_.at_pos(q + dir * r) == Tile::CLIFF) score += 18.f;
                        }
                    }
                    if (tr.charge > 0) score += 10.f;
                    if (tr.cls == UnitClass::FIRE || tr.cls == UnitClass::ICE) score += 5.f;
                }

                if (score > best) {
                    best = score;
                    best_dir = dir;
                }
            }
        }

        if (best >= 14.f) {
            out_dir = best_dir;
            out_score = best;
            return true;
        }
        out_score = best;
        return false;
    }

    bool segment_crosses(Vec2 a, Vec2 b, Tile tile) const {
        float L = dist(a, b);
        int n = std::max(1, (int)std::ceil(L / 0.35f));
        for (int i = 1; i <= n; ++i) {
            Vec2 p = a + (b - a) * ((float)i / n);
            if (map_.at_pos(p) == tile) return true;
        }
        return false;
    }

    UnitCmd decide_fire(const UnitObs& u, const TeamObs& obs, int tick,
                        const Vec2& sep, const Vec2& hazard, bool zone_emg) {
        u_obs_tick_ = tick;
        UnitCmd c;
        c.unit_id = u.id;
        float d = 1e9f;
        const Sighting* e = choose_visible(u, d);
        float threat_d = 1e9f;
        Vec2 threat = nearest_threat(u, threat_d);

        if (zone_emg && (!e || d > 15.f)) {
            Vec2 mv = navigate_to(u, obs.zone_center, point_field_, sep, hazard);
            c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            return c;
        }

        if (u.charge_ticks > 0) {
            bool danger = threat_d < 6.2f || u.hp < u.max_hp * 0.28f;
            if (u.charge_ticks >= 15 || danger || !e) {
                Vec2 aim = e ? lead_position(e->unit_id, *e, tick,
                                (int)std::ceil(d / 32.f / DT) + 1)
                             : (u.pos + fire_last_dir_[u.id] * 16.f);
                c.type = CmdType::RELEASE;
                c.tx = aim.x; c.ty = aim.y;
                if (e) c.target_id = e->unit_id;
                return c;
            }
            Vec2 mv = threat_d < 10.f
                ? kite_dir(u, threat, 9.f, 16.f, sep, hazard, 21)
                : local_safety(u.pos, Vec2{}, sep, hazard);
            c.type = CmdType::CHARGE;
            c.dx = mv.x; c.dy = mv.y;
            return c;
        }

        if (e) {
            Vec2 aim = lead_position(e->unit_id, *e, tick,
                                     (int)std::ceil(d / 32.f / DT) + 1);
            fire_last_dir_[u.id] = (aim - u.pos).norm();

            bool safe_to_charge = threat_d > 8.5f && d >= 8.5f && d <= 17.5f &&
                                  has_los(map_, u.pos, aim);
            if (safe_to_charge && u.atk_cd <= 0.f) {
                c.type = CmdType::CHARGE;
                return c;
            }

            if (d <= 10.2f && has_los(map_, u.pos, aim) && u.atk_cd <= 0.f) {
                c.type = CmdType::ATTACK;
                c.target_id = e->unit_id;
                c.tx = aim.x; c.ty = aim.y;
                return c;
            }

            if (d < 7.5f || threat_d < 7.5f) {
                Vec2 mv = kite_dir(u, threat_d < d ? threat : e->pos,
                                   9.f, 15.f, sep, hazard, 22);
                c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
                return c;
            }

            Vec2 mv = navigate_to(u, aim, enemy_field_, sep, hazard);
            c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            return c;
        }

        if (threat_d < 8.f) {
            Vec2 mv = kite_dir(u, threat, 9.f, 15.f, sep, hazard, 23);
            c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            return c;
        }
        Vec2 goal = zone_emg ? obs.zone_center
                   : enemy_centroid_valid_ ? enemy_centroid_ : obs.zone_center;
        Vec2 mv = navigate_to(u, goal, zone_emg ? point_field_ : enemy_field_, sep, hazard);
        c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
        return c;
    }

    std::array<Vec2, 100> fire_last_dir_;

    UnitCmd decide_ice(const UnitObs& u, const TeamObs& obs, int tick,
                       const Vec2& sep, const Vec2& hazard, bool zone_emg) {
        u_obs_tick_ = tick;
        UnitCmd c;
        c.unit_id = u.id;
        float d = 1e9f;
        const Sighting* e = choose_visible(u, d);
        float threat_d = 1e9f;
        Vec2 threat = nearest_threat(u, threat_d);

        if (zone_emg && (!e || d > 15.f)) {
            Vec2 mv = navigate_to(u, obs.zone_center, point_field_, sep, hazard);
            c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            return c;
        }

        if (threat_d < 5.8f || (e && d < 5.2f)) {
            Vec2 from = threat_d < d ? threat : (e ? e->pos : threat);
            Vec2 mv = kite_dir(u, from, 7.5f, 14.5f, sep, hazard, 31);
            c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            return c;
        }

        if (e && u.atk_cd <= 0.f && d >= 5.0f && d <= 16.2f) {
            Vec2 best_aim = lead_position(e->unit_id, *e, tick, 5);
            float best_value = -1.f;
            for (const Sighting& q : u.visible_enemies) {
                if (dist(u.pos, q.pos) > 16.5f) continue;
                Vec2 qaim = lead_position(q.unit_id, q, tick, 5);
                float hits = 0.f;
                for (const Sighting& r : u.visible_enemies) {
                    Vec2 rp = lead_position(r.unit_id, r, tick, 5);
                    if (dist(qaim, rp) <= 2.4f)
                        hits += 1.f + (1.f - r.hp / std::max(1.f, r.max_hp)) * 0.4f;
                }
                if (hits > best_value) {
                    best_value = hits;
                    best_aim = qaim;
                }
            }
            c.type = CmdType::ATTACK;
            c.target_id = e->unit_id;
            c.tx = best_aim.x; c.ty = best_aim.y;
            return c;
        }

        if (e) {
            Vec2 aim = lead_position(e->unit_id, *e, tick, 5);
            if (d > 16.f) {
                Vec2 mv = navigate_to(u, aim, enemy_field_, sep, hazard);
                c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            } else {
                Vec2 mv = kite_dir(u, aim, 8.f, 14.5f, sep, hazard, 32);
                c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            }
            return c;
        }

        Vec2 goal = zone_emg ? obs.zone_center
                   : enemy_centroid_valid_ ? enemy_centroid_ : obs.zone_center;
        Vec2 mv = navigate_to(u, goal, zone_emg ? point_field_ : enemy_field_, sep, hazard);
        c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
        return c;
    }

    UnitCmd decide_water(const UnitObs& u, const TeamObs& obs, int tick,
                         const Vec2& sep, const Vec2& hazard, bool zone_emg) {
        u_obs_tick_ = tick;
        UnitCmd c;
        c.unit_id = u.id;
        float d = 1e9f;
        const Sighting* e = choose_visible(u, d);
        float threat_d = 1e9f;
        Vec2 threat = nearest_threat(u, threat_d);

        if (zone_emg && (!e || d > 10.f)) {
            Vec2 mv = navigate_to(u, obs.zone_center, point_field_, sep, hazard);
            c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            return c;
        }

        if (u.water_channel_ticks > 0) {
            c.type = CmdType::IDLE;
            return c;
        }

        if (e && u.atk_cd <= 0.f) {
            Vec2 future = lead_position(e->unit_id, *e, tick, 5);
            float fd = dist(u.pos, future);
            Vec2 dir = (future - u.pos).norm();
            // 对正在冲脸/追击的敌人命中率最高；过远则不浪费装置。
            float chase_bonus = dot(dir, (u.pos - e->pos).norm()) > 0.2f ? 2.f : 0.f;
            if (((d < 9.5f && fd < 11.2f) || (threat_d < 7.5f && fd < 11.5f)) &&
                fd > 1.0f) {
                c.type = CmdType::ATTACK;
                c.target_id = e->unit_id;
                c.tx = future.x; c.ty = future.y;
                c.dx = dir.x; c.dy = dir.y;
                (void)chase_bonus;
                return c;
            }
        }

        if (threat_d < 5.2f || (e && d < 4.8f)) {
            Vec2 from = threat_d < d ? threat : e->pos;
            Vec2 mv = kite_dir(u, from, 6.5f, 10.5f, sep, hazard, 41);
            c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            return c;
        }

        if (e && d > 10.5f) {
            Vec2 aim = lead_position(e->unit_id, *e, tick, 3);
            Vec2 mv = navigate_to(u, aim, enemy_field_, sep, hazard);
            c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
            return c;
        }

        Vec2 goal = zone_emg ? obs.zone_center
                   : enemy_centroid_valid_ ? enemy_centroid_ : obs.zone_center;
        Vec2 mv = navigate_to(u, goal, zone_emg ? point_field_ : enemy_field_, sep, hazard);
        c.type = CmdType::MOVE; c.dx = mv.x; c.dy = mv.y;
        return c;
    }
};

int main() {
    VanguardBot bot;
    return elemwar::run_stdio_bot(bot);
}
