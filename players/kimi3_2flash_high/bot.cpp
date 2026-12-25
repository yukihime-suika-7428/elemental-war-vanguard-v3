// Elemental War: Vanguard — Contestant Bot V3
// Deterministic single-threaded core, bounded-lead velocity prediction, hysteresis movement,
// cliff-edge safety field, A* with strict time budget guard, dynamic counter-draft.
#include "include/bot_sdk.hpp"
#include <cmath>
#include <chrono>
#include <vector>
#include <unordered_map>
#include <queue>

using namespace elemwar;

namespace {
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

struct EnemyTrack {
    bool valid = false;
    int id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 pos{};
    Vec2 vel{};
    float hp = 0.f, max_hp = 100.f;
    Element aura = Element::NONE;
    int freeze_timer = 0;
    int charge_ticks = 0;
    int last_obs_tick = -1000;
};
} // namespace

class MyContestantBot : public IBot {
    int my_team_ = 0;
    Roster my_final_{}, opp_final_{};

    bool map_ready_ = false;
    std::array<uint8_t, MAP_W * MAP_H> pass_{};
    std::array<uint8_t, MAP_W * MAP_H> cliff_d_{};
    std::array<Vec2, MAP_W * MAP_H> away_cliff_{};
    std::array<uint8_t, MAP_W * MAP_H> wall_d_{};
    std::vector<Vec2> watch_pos_;

    std::vector<float> g_score_;
    std::vector<int> came_from_, visit_stamp_, closed_stamp_;
    int gen_counter_ = 0;

    struct PathState {
        std::vector<Vec2> waypoints;
        int wp_idx = 0;
        Vec2 goal{};
        int last_calc_tick = -1000;
        Vec2 anchor_pos{};
        int anchor_tick = -1;
        Vec2 last_move{1.f, 0.f};
    };
    std::unordered_map<int, PathState> paths_;
    std::vector<EnemyTrack> tracks_{256};
    mutable std::vector<Vec2> prev_move_{256, Vec2{1.f, 0.f}};
    std::unordered_map<int, int> locked_tid_;
    std::array<int, 6> focus_ids_{}; int focus_cnt_ = 0;

    std::chrono::steady_clock::time_point tick_start_;
    int astar_calls_ = 0;
    std::vector<float> fb_dist_;
    int fb_tick_ = -1000;
    Vec2 fb_goal_{};

    void compute_fallback_field(const MapData& map, Vec2 goal) {
        if (fb_dist_.size() != MAP_W * MAP_H) fb_dist_.assign(MAP_W * MAP_H, 1e9f);
        std::fill(fb_dist_.begin(), fb_dist_.end(), 1e9f);
        int gi = cell_of(goal);
        if (!pass_[gi]) {
            int gx = gi % MAP_W, gy = gi / MAP_W, best_i = -1;
            for (int r = 1; r <= 8 && best_i < 0; ++r) {
                for (int dy = -r; dy <= r && best_i < 0; ++dy) {
                    for (int dx = -r; dx <= r; ++dx) {
                        int nx = gx + dx, ny = gy + dy;
                        if (nx < 1 || nx >= MAP_W - 1 || ny < 1 || ny >= MAP_H - 1) continue;
                        int ni = ny * MAP_W + nx;
                        if (pass_[ni]) { best_i = ni; break; }
                    }
                }
            }
            if (best_i < 0) return;
            gi = best_i;
        }
        struct N { float d; int i; };
        struct C { bool operator()(const N& a, const N& b) const { return a.d > b.d; } };
        std::priority_queue<N, std::vector<N>, C> pq;
        fb_dist_[gi] = 0.f;
        pq.push({0.f, gi});
        const int dx8[8] = {1,-1,0,0,1,1,-1,-1}, dy8[8] = {0,0,1,-1,1,-1,1,-1};
        while (!pq.empty()) {
            N cur = pq.top(); pq.pop();
            if (cur.d > fb_dist_[cur.i] + 1e-4f) continue;
            int cx = cur.i % MAP_W, cy = cur.i / MAP_W;
            for (int k = 0; k < 8; ++k) {
                int nx = cx + dx8[k], ny = cy + dy8[k];
                if (nx < 0 || nx >= MAP_W || ny < 0 || ny >= MAP_H) continue;
                int ni = ny * MAP_W + nx;
                if (!pass_[ni]) continue;
                if (k >= 4 && (!pass_[cy * MAP_W + nx] || !pass_[ny * MAP_W + cx])) continue;
                int cd = cliff_d_[ni];
                float pen = (cd <= 1 ? 0.8f : (cd == 2 ? 0.25f : 0.f)) + (wall_d_[ni] <= 1 ? 0.08f : 0.f);
                float nd = cur.d + (k < 4 ? 1.f : 1.414f) + pen;
                if (nd < fb_dist_[ni] - 1e-4f) { fb_dist_[ni] = nd; pq.push({nd, ni}); }
            }
        }
        fb_tick_ = last_tick_seen_;
        fb_goal_ = goal;
    }

    Vec2 fallback_dir(Vec2 from) const {
        if (fb_dist_.empty()) return {0.f, 0.f};
        int ci = cell_of(from);
        float best_v = fb_dist_[ci];
        int bi = ci;
        int cx = ci % MAP_W, cy = ci / MAP_W;
        const int dx8[8] = {1,-1,0,0,1,1,-1,-1}, dy8[8] = {0,0,1,-1,1,-1,1,-1};
        for (int k = 0; k < 8; ++k) {
            int nx = cx + dx8[k], ny = cy + dy8[k];
            if (nx < 0 || nx >= MAP_W || ny < 0 || ny >= MAP_H) continue;
            int ni = ny * MAP_W + nx;
            if (!pass_[ni]) continue;
            if (k >= 4 && (!pass_[cy * MAP_W + nx] || !pass_[ny * MAP_W + cx])) continue;
            if (fb_dist_[ni] < best_v - 1e-4f) { best_v = fb_dist_[ni]; bi = ni; }
        }
        if (bi == ci) return {0.f, 0.f};
        Vec2 target{(bi % MAP_W) + 0.5f, (bi / MAP_W) + 0.5f};
        Vec2 d = target - from;
        return d.len() > 1e-4f ? d.norm() : Vec2{0.f, 0.f};
    }
    int last_tick_seen_ = 0;
    std::array<int, 256> chg_nolos_ticks_{};

    void init_map(const MapData& map) {
        map_ready_ = true;
        for (int i = 0; i < MAP_W * MAP_H; ++i) pass_[i] = (map.tiles[i] == Tile::OPEN) ? 1 : 0;

        std::queue<int> q;
        std::vector<int> src_cliff(MAP_W * MAP_H, -1);
        cliff_d_.fill(255);
        for (int i = 0; i < MAP_W * MAP_H; ++i) {
            if (map.tiles[i] == Tile::CLIFF) { cliff_d_[i] = 0; src_cliff[i] = i; q.push(i); }
        }
        const int dx4[4] = {1, -1, 0, 0}, dy4[4] = {0, 0, 1, -1};
        while (!q.empty()) {
            int cur = q.front(); q.pop();
            int cx = cur % MAP_W, cy = cur / MAP_W;
            int nd = cliff_d_[cur] + 1;
            if (nd >= 10) continue;
            for (int k = 0; k < 4; ++k) {
                int nx = cx + dx4[k], ny = cy + dy4[k];
                if (nx < 0 || nx >= MAP_W || ny < 0 || ny >= MAP_H) continue;
                int ni = ny * MAP_W + nx;
                if (cliff_d_[ni] > nd) { cliff_d_[ni] = (uint8_t)nd; src_cliff[ni] = src_cliff[cur]; q.push(ni); }
            }
        }
        for (int i = 0; i < MAP_W * MAP_H; ++i) {
            int sc = src_cliff[i];
            if (sc < 0) { away_cliff_[i] = {1.f, 0.f}; continue; }
            float dx = float(i % MAP_W - sc % MAP_W);
            float dy = float(i / MAP_W - sc / MAP_W);
            float l = std::sqrt(dx * dx + dy * dy);
            away_cliff_[i] = l > 1e-4f ? Vec2{dx / l, dy / l} : Vec2{1.f, 0.f};
        }
        wall_d_.fill(255);
        for (int i = 0; i < MAP_W * MAP_H; ++i) {
            if (map.tiles[i] == Tile::WALL) { wall_d_[i] = 0; q.push(i); }
        }
        while (!q.empty()) {
            int cur = q.front(); q.pop();
            int cx = cur % MAP_W, cy = cur / MAP_W;
            int nd = wall_d_[cur] + 1;
            if (nd >= 6) continue;
            for (int k = 0; k < 4; ++k) {
                int nx = cx + dx4[k], ny = cy + dy4[k];
                if (nx < 0 || nx >= MAP_W || ny < 0 || ny >= MAP_H) continue;
                int ni = ny * MAP_W + nx;
                if (wall_d_[ni] > nd) { wall_d_[ni] = (uint8_t)nd; q.push(ni); }
            }
        }
        watch_pos_ = map.watchtowers;
        g_score_.resize(MAP_W * MAP_H);
        came_from_.resize(MAP_W * MAP_H);
        visit_stamp_.assign(MAP_W * MAP_H, 0);
        closed_stamp_.assign(MAP_W * MAP_H, 0);
    }

    double elapsed_ms() const {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tick_start_).count();
    }

    static int cell_of(Vec2 p) {
        int x = std::clamp((int)std::floor(p.x), 0, MAP_W - 1);
        int y = std::clamp((int)std::floor(p.y), 0, MAP_H - 1);
        return y * MAP_W + x;
    }

    float enter_cost(int idx) const {
        float c = 0.f;
        int cd = cliff_d_[idx];
        if (cd <= 1) c += 14.f;
        else if (cd == 2) c += 5.f;
        else if (cd == 3) c += 1.5f;
        if (wall_d_[idx] <= 1) c += 0.5f;
        return c;
    }

    bool line_clear(const MapData& map, Vec2 a, Vec2 b) const {
        Vec2 d = b - a;
        float L = d.len();
        if (L < 0.3f) return true;
        int steps = std::max(1, (int)std::ceil(L * 2.5f));
        for (int i = 1; i <= steps; ++i) {
            if (map.at_pos(a + d * ((float)i / steps)) != Tile::OPEN) return false;
        }
        return true;
    }

    std::vector<Vec2> find_path(const MapData& map, Vec2 start, Vec2 goal) {
        std::vector<Vec2> out;
        int si = cell_of(start), gi = cell_of(goal);
        if (!pass_[si]) return out;
        if (!pass_[gi]) {
            int best_i = -1; float best_d = 1e9f;
            int gx = gi % MAP_W, gy = gi / MAP_W;
            for (int r = 1; r <= 6; ++r) {
                for (int dy = -r; dy <= r; ++dy) {
                    for (int dx = -r; dx <= r; ++dx) {
                        int nx = gx + dx, ny = gy + dy;
                        if (nx < 1 || nx >= MAP_W - 1 || ny < 1 || ny >= MAP_H - 1) continue;
                        int ni = ny * MAP_W + nx;
                        if (pass_[ni]) {
                            float d = float(dx * dx + dy * dy);
                            if (d < best_d) { best_d = d; best_i = ni; }
                        }
                    }
                }
                if (best_i >= 0) break;
            }
            if (best_i < 0) return out;
            gi = best_i;
        }

        gen_counter_++;
        struct Node { float f; int idx; };
        struct Cmp { bool operator()(const Node& a, const Node& b) const { return a.f > b.f; } };
        std::priority_queue<Node, std::vector<Node>, Cmp> open;
        g_score_[si] = 0.f;
        visit_stamp_[si] = gen_counter_;
        came_from_[si] = -1;
        auto h_fn = [](int a, int b) {
            int ax = a % MAP_W, ay = a / MAP_W, bx = b % MAP_W, by = b / MAP_W;
            int dx = std::abs(ax - bx), dy = std::abs(ay - by);
            return float(10 * std::max(dx, dy) + 4 * std::min(dx, dy)) * 1.05f;
        };
        open.push({h_fn(si, gi), si});
        int found = -1, expansions = 0;
        const int max_expand = 1100;
        const int d8x[8] = {1, -1, 0, 0, 1, 1, -1, -1};
        const int d8y[8] = {0, 0, 1, -1, 1, -1, 1, -1};
        while (!open.empty() && expansions < max_expand) {
            Node cur = open.top(); open.pop();
            if (closed_stamp_[cur.idx] == gen_counter_) continue;
            closed_stamp_[cur.idx] = gen_counter_;
            expansions++;
            if (cur.idx == gi) { found = cur.idx; break; }
            int cx = cur.idx % MAP_W, cy = cur.idx / MAP_W;
            for (int k = 0; k < 8; ++k) {
                int nx = cx + d8x[k], ny = cy + d8y[k];
                if (nx < 0 || nx >= MAP_W || ny < 0 || ny >= MAP_H) continue;
                int ni = ny * MAP_W + nx;
                if (!pass_[ni] || closed_stamp_[ni] == gen_counter_) continue;
                if (k >= 4 && (!pass_[cy * MAP_W + nx] || !pass_[ny * MAP_W + cx])) continue;
                float ng = g_score_[cur.idx] + (k < 4 ? 1.0f : 1.414f) + enter_cost(ni);
                if (visit_stamp_[ni] != gen_counter_ || ng < g_score_[ni]) {
                    visit_stamp_[ni] = gen_counter_;
                    g_score_[ni] = ng;
                    came_from_[ni] = cur.idx;
                    open.push({ng + h_fn(ni, gi), ni});
                }
            }
        }
        if (found < 0) return out;
        std::vector<int> rev;
        rev.reserve(256);
        for (int c = found; c != -1 && (int)rev.size() < 600; c = came_from_[c]) rev.push_back(c);
        std::reverse(rev.begin(), rev.end());
        std::vector<Vec2> pts;
        for (size_t i = 1; i < rev.size(); ++i) pts.push_back({float(rev[i] % MAP_W) + 0.5f, float(rev[i] / MAP_W) + 0.5f});
        Vec2 cur_p = start;
        size_t i = 0;
        while (i < pts.size()) {
            size_t best_j = i;
            for (size_t j = std::min(pts.size() - 1, i + 5); j > i; --j) {
                if (line_clear(map, cur_p, pts[j])) { best_j = j; break; }
            }
            out.push_back(pts[best_j]);
            cur_p = pts[best_j];
            i = best_j + 1;
        }
        return out;
    }

    Vec2 nav_dir(const MapData& map, const UnitObs& u, Vec2 goal, int tick) {
        Vec2 to_g = goal - u.pos;
        float gd = to_g.len();
        if (gd < 0.3f) return {0.f, 0.f};
        Vec2 dir = to_g * (1.f / gd);

        auto& ps = paths_[u.id];
        // Stuck check
        if (ps.anchor_tick < 0 || tick - ps.anchor_tick >= 12) {
            if (ps.anchor_tick >= 0 && dist(u.pos, ps.anchor_pos) < 0.7f) {
                ps.last_calc_tick = -1000;
                ps.waypoints.clear();
            }
            ps.anchor_pos = u.pos;
            ps.anchor_tick = tick;
        }

        if (line_clear(map, u.pos, goal) && gd < 25.f) {
            return dir;
        }

        float goal_shift = dist(ps.goal, goal);
        bool time_ok = elapsed_ms() < 18.0 && astar_calls_ < 18;
        bool need_new = ps.waypoints.empty() || (ps.last_calc_tick < 0) ||
                        (tick - ps.last_calc_tick > 25 && goal_shift > 3.5f) ||
                        (ps.wp_idx >= (int)ps.waypoints.size() && goal_shift > 2.0f);
        if (need_new && time_ok) {
            astar_calls_++;
            ps.waypoints = find_path(map, u.pos, goal);
            ps.wp_idx = 0;
            ps.goal = goal;
            ps.last_calc_tick = tick;
        }
        while (ps.wp_idx < (int)ps.waypoints.size() && dist(u.pos, ps.waypoints[ps.wp_idx]) < 1.2f) ps.wp_idx++;
        if (ps.wp_idx < (int)ps.waypoints.size()) {
            Vec2 dw = ps.waypoints[ps.wp_idx] - u.pos;
            if (dw.len() > 0.05f) return dw.norm();
        }
        // Global maze fallback: only when A* could not find a route and straight line is blocked by walls
        if (!line_clear(map, u.pos, goal) && elapsed_ms() < 20.0) {
            if (fb_tick_ < 0 || (tick - fb_tick_) > 25 || dist(fb_goal_, goal) > 6.f) {
                compute_fallback_field(map, goal);
            }
            Vec2 fd = fallback_dir(u.pos);
            if (fd.len() > 0.1f) return fd;
        }
        return dir;
    }

    Vec2 finalize_move(const MapData& map, const UnitObs& u, Vec2 desired, float inertia = 0.35f) const {
        if (u.freeze_timer > 0) return {0.f, 0.f};
        Vec2 prev = (u.id < (int)prev_move_.size()) ? prev_move_[u.id] : Vec2{1.f, 0.f};
        Vec2 d = desired;
        if (d.len() < 1e-4f) {
            // When desired is near zero, allow pure separation micro-adjust if needed, else gentle drift along prev
            d = prev * 0.15f;
        } else {
            d = d.norm();
        }
        Vec2 comb = (d * (1.f - inertia) + prev * inertia).norm();

        // Try directions close to comb that are OPEN at multiple probe distances
        for (int i = 0; i < 20; ++i) {
            float ang_off;
            switch (i) {
                case 0: ang_off = 0.f; break;
                case 1: ang_off = 0.3f; break;
                case 2: ang_off = -0.3f; break;
                case 3: ang_off = 0.6f; break;
                case 4: ang_off = -0.6f; break;
                case 5: ang_off = 1.0f; break;
                case 6: ang_off = -1.0f; break;
                case 7: ang_off = 1.4f; break;
                case 8: ang_off = -1.4f; break;
                case 9: ang_off = 1.9f; break;
                case 10: ang_off = -1.9f; break;
                case 11: ang_off = 2.4f; break;
                case 12: ang_off = -2.4f; break;
                case 13: ang_off = 2.8f; break;
                case 14: ang_off = -2.8f; break;
                default: ang_off = 3.14159f; break;
            }
            float cs = std::cos(ang_off), sn = std::sin(ang_off);
            Vec2 cand{comb.x * cs - comb.y * sn, comb.x * sn + comb.y * cs};
            bool ok = true;
            for (float s = 0.25f; s <= 0.85f; s += 0.3f) {
                if (map.at_pos(u.pos + cand * s) != Tile::OPEN) { ok = false; break; }
            }
            if (ok) {
                if (u.id < (int)prev_move_.size()) prev_move_[u.id] = cand;
                return cand;
            }
        }
        return {0.f, 0.f};
    }

    Vec2 cliff_pull_vec(Vec2 pos, float strength = 1.f) const {
        int ci = cell_of(pos);
        int cd = cliff_d_[ci];
        Vec2 r{0.f, 0.f};
        if (cd <= 1) r = away_cliff_[ci] * 2.8f;
        else if (cd == 2) r = away_cliff_[ci] * 1.9f;
        else if (cd == 3) r = away_cliff_[ci] * 0.8f;
        return r * strength;
    }

    Vec2 separation_vec(const UnitObs& u, const std::vector<UnitObs>& allies, float r_ranged, float r_melee, bool is_ranged) const {
        Vec2 sep{0.f, 0.f};
        for (const auto& a : allies) {
            if (a.id == u.id) continue;
            float rr = (a.cls == UnitClass::MELEE) ? r_melee : r_ranged;
            Vec2 diff = u.pos - a.pos;
            float l2 = diff.len2();
            if (l2 < rr * rr && l2 > 1e-4f) {
                float l = std::sqrt(l2);
                sep = sep + diff * ((rr - l) / rr / l);
            }
        }
        if (sep.len() > 1.2f) sep = sep.norm() * 1.2f;
        return sep * (is_ranged ? 1.25f : 0.7f);
    }

    Vec2 predict_pos(const EnemyTrack& tr, int now_tick, float extra_sec) const {
        float dt_s = clampf((float)(now_tick - tr.last_obs_tick) * 0.1f + extra_sec, 0.f, 2.0f);
        Vec2 lead = tr.vel * (dt_s * 10.f);
        if (lead.len() > 3.2f) lead = lead.norm() * 3.2f; // cap lead offset to avoid wild velocity noise
        Vec2 p = tr.pos + lead;
        p.x = clampf(p.x, 1.f, MAP_W - 1.f);
        p.y = clampf(p.y, 1.f, MAP_H - 1.f);
        return p;
    }

    float base_unit_value(UnitClass c) const {
        switch (c) {
            case UnitClass::FIRE: return 24.f;
            case UnitClass::ICE: return 24.f;
            case UnitClass::WATER: return 20.f;
            case UnitClass::SCOUT: return 17.f;
            case UnitClass::MELEE: return 12.f;
        }
        return 15.f;
    }

    Vec2 push_landing(const MapData& map, Vec2 pos, Vec2 dir, float max_d, bool& fell_off) const {
        fell_off = false;
        Vec2 last = pos;
        for (float s = 0.4f; s <= max_d + 1e-3f; s += 0.4f) {
            Vec2 p = pos + dir * s;
            Tile t = map.at_pos(p);
            if (t == Tile::WALL) return last;
            if (t == Tile::CLIFF) { fell_off = true; return p; }
            last = p;
        }
        return last;
    }

    UnitCmd cmd_move(const UnitObs& u, Vec2 dir) const {
        UnitCmd c; c.unit_id = u.id; c.type = CmdType::MOVE;
        Vec2 n = dir.len() > 1e-4f ? dir.norm() : Vec2{1.f, 0.f};
        c.dx = n.x; c.dy = n.y;
        return c;
    }

public:
    std::string name() const override { return "vanguard_pro"; }

    std::vector<UnitClass> draft_pick(
        const MapData& map, int team, int turn, int pick_count,
        const Roster& my_cur, const Roster& opp_cur) override {
        int n_open = 0, n_cliff = 0, n_wall = 0;
        for (int i = 0; i < MAP_W * MAP_H; ++i) {
            if (map.tiles[i] == Tile::CLIFF) { n_cliff++; n_open++; }
            else if (map.tiles[i] == Tile::WALL) n_wall++;
            else n_open++;
        }
        float cliff_r = float(n_cliff) / std::max(1, n_open);
        float wall_r = float(n_wall) / float(MAP_W * MAP_H);

        float base[5] = {8.f, 12.f, 16.f, 10.f, 4.f};
        // Smooth counter profiles
        float pm[5] = {7.f, 10.f, 13.f, 12.f, 8.f};   // vs heavy melee: ICE+WATER control
        float pf[5] = {6.f, 12.f, 18.f, 12.f, 2.f};   // vs heavy fire/ranged: FIRE+ICE power
        float ps[5] = {6.f, 12.f, 20.f, 8.f, 4.f};    // vs scout swarm: FIRE volley

        float otot = 1.f;
        for (int c = 0; c < 5; ++c) otot += (float)opp_cur.counts[c];
        float fm = opp_cur.counts[1] / otot;
        float ff = opp_cur.counts[2] / otot;
        float fs = opp_cur.counts[0] / otot;

        auto ramp = [](float x, float a, float b) { return clampf((x - a) / (b - a), 0.f, 1.f); };
        float wm = ramp(fm, 0.24f, 0.46f);
        float wf = ramp(ff, 0.30f, 0.58f);
        float ws = ramp(fs, 0.24f, 0.40f);

        float t[5];
        for (int c = 0; c < 5; ++c) {
            float v = base[c] * (1.f - 0.5f * wm - 0.5f * wf - 0.5f * ws)
                    + (pm[c] * wm + pf[c] * wf + ps[c] * ws) * 0.5f;
            // Normalize weights properly: scale by sum of weights
            t[c] = v;
        }
        // Renormalize weighted sum properly
        float wsum = 1.f + wm + wf + ws;
        float targ[5];
        for (int c = 0; c < 5; ++c) {
            targ[c] = (base[c] + pm[c]*wm + pf[c]*wf + ps[c]*ws) / wsum;
        }
        // Map geometry adjustments (trigger only on pronounced hidden-map geometry)
        if (cliff_r > 0.11f) { targ[1] += 2.f; targ[3] -= 1.f; targ[2] -= 1.f; }
        if (wall_r > 0.12f) { targ[3] += 3.f; targ[0] += 1.f; targ[2] -= 4.f; }
        // Clamp sensible floors
        targ[0] = std::max(4.f, targ[0]); targ[1] = std::max(8.f, targ[1]); targ[2] = std::max(8.f, targ[2]);
        Roster target{{(int)std::lround(targ[0]), (int)std::lround(targ[1]), (int)std::lround(targ[2]), (int)std::lround(targ[3]), (int)std::lround(targ[4])}};
        target.normalize();
        Roster cur = my_cur;
        std::vector<UnitClass> picks;
        picks.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int best_c = 1;
            float best_def = -1e9f;
            for (int c = 0; c < 5; ++c) {
                float def = float(target.counts[c] - cur.counts[c]);
                float noise = ((turn * 5 + k * 11 + c * 29) % 7) * 0.04f;
                if (def + noise > best_def) { best_def = def + noise; best_c = c; }
            }
            cur.counts[best_c]++;
            picks.push_back((UnitClass)best_c);
        }
        return picks;
    }

    void on_draft_complete(const MapData& /*map*/, int team, const Roster& rb, const Roster& rr) override {
        my_team_ = team;
        my_final_ = (team == 0 ? rb : rr);
        opp_final_ = (team == 0 ? rr : rb);
    }

    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        tick_start_ = std::chrono::steady_clock::now();
        astar_calls_ = 0;
        last_tick_seen_ = obs.tick;
        if (!map_ready_) init_map(map);
        const int tick = obs.tick;
        const int n = (int)obs.my_units.size();
        std::vector<UnitCmd> cmds(n);

        for (const auto& u : obs.my_units) {
            for (const auto& s : u.visible_enemies) {
                int id = s.unit_id;
                if (id < 0) continue;
                if (id >= (int)tracks_.size()) tracks_.resize(id + 64);
                auto& tr = tracks_[id];
                if (tr.valid && s.tick < tr.last_obs_tick) continue;
                int dt_obs = s.tick - tr.last_obs_tick;
                Vec2 new_vel{0.f, 0.f};
                if (tr.valid && dt_obs > 0 && dt_obs <= 25) {
                    Vec2 delta = s.pos - tr.pos;
                    if (delta.len() < 22.f) {
                        new_vel = delta * (1.f / dt_obs);
                        float vl = new_vel.len();
                        if (vl > 0.7f) new_vel = new_vel * (0.7f / vl);
                    }
                } else if (tr.valid && dt_obs == 0) continue;
                tr.vel = tr.valid ? ((dt_obs > 8) ? new_vel : tr.vel * 0.55f + new_vel * 0.45f) : Vec2{0.f, 0.f};
                tr.valid = true;
                tr.id = id; tr.cls = s.cls; tr.pos = s.pos;
                tr.hp = s.hp; tr.max_hp = s.max_hp; tr.aura = s.aura;
                tr.freeze_timer = s.freeze_timer; tr.charge_ticks = s.charge_ticks;
                tr.last_obs_tick = s.tick;
            }
        }

        Vec2 ally_centroid{0.f, 0.f}, melee_centroid{0.f, 0.f};
        int melee_cnt = 0;
        for (const auto& u : obs.my_units) {
            ally_centroid = ally_centroid + u.pos;
            if (u.cls == UnitClass::MELEE) { melee_centroid = melee_centroid + u.pos; melee_cnt++; }
        }
        if (n > 0) ally_centroid = ally_centroid * (1.f / n);
        melee_centroid = melee_cnt > 0 ? melee_centroid * (1.f / melee_cnt) : ally_centroid;

        Vec2 enemy_centroid{0.f, 0.f};
        int known_foes = 0;
        for (auto& tr : tracks_) {
            if (tr.valid && tr.hp > 0.f && (tick - tr.last_obs_tick) <= 30) {
                enemy_centroid = enemy_centroid + tr.pos; known_foes++;
            } else if (tr.valid && (tick - tr.last_obs_tick) > 45) tr.valid = false;
        }
        bool has_enemy_centroid = known_foes > 0;
        if (has_enemy_centroid) enemy_centroid = enemy_centroid * (1.f / known_foes);

        std::vector<Vec2> ally_pos(n);
        for (int i = 0; i < n; ++i) ally_pos[i] = obs.my_units[i].pos;

        std::vector<Vec2> own_temp_towers, friendly_relays;
        for (const auto& tw : obs.towers) {
            if (!tw.alive) continue;
            if (tw.owner == obs.team) {
                friendly_relays.push_back(tw.pos);
                if (!tw.is_watchtower) own_temp_towers.push_back(tw.pos);
            }
        }
        std::vector<Vec2> enemy_sprayers;
        for (const auto& sp : obs.sprayers) if (sp.team != obs.team) enemy_sprayers.push_back(sp.pos);

        std::vector<int> wt_assigned(obs.towers.size(), 0);

        // Compute team focus-fire priority targets (low HP & near friendly army)
        {
            std::vector<std::pair<float, int>> scored;
            for (const auto& tr : tracks_) {
                if (!tr.valid || tr.hp <= 0.f || (tick - tr.last_obs_tick) > 12) continue;
                float d_ally = dist(tr.pos, ally_centroid);
                if (d_ally > 55.f) continue;
                float sc = (1.f - tr.hp / std::max(1.f, tr.max_hp)) * 60.f + base_unit_value(tr.cls) - d_ally * 0.8f;
                scored.push_back({-sc, tr.id});
            }
            std::sort(scored.begin(), scored.end());
            focus_cnt_ = 0;
            focus_ids_.fill(-1);
            for (auto& pr : scored) {
                if (focus_cnt_ >= 5) break;
                focus_ids_[focus_cnt_++] = pr.second;
            }
        }

        for (int idx = 0; idx < n; ++idx) {
            const UnitObs& u = obs.my_units[idx];
            UnitCmd cmd; cmd.unit_id = u.id;
            if (u.freeze_timer > 0) { cmds[idx] = cmd; continue; }

            const Sighting* nearest_s = nullptr;
            float nearest_d = 1e9f;
            Vec2 threat_sum{0.f, 0.f};
            float threat_wsum = 0.f;
            for (const auto& s : u.visible_enemies) {
                if (s.hp <= 0.f) continue;
                float d = dist(u.pos, s.pos);
                if (d < nearest_d) { nearest_d = d; nearest_s = &s; }
                if (d < 13.f && d > 0.2f) {
                    float w = (13.f - d) / 13.f;
                    if (s.cls == UnitClass::MELEE) w *= 1.4f;
                    threat_sum = threat_sum + s.pos * w;
                    threat_wsum += w;
                }
            }
            Vec2 threat_dir = threat_wsum > 0.f ? (u.pos - threat_sum * (1.f / threat_wsum)).norm() : Vec2{0.f, 0.f};

            auto pred_of = [&](const Sighting& s, float extra_s) -> Vec2 {
                if (s.unit_id >= 0 && s.unit_id < (int)tracks_.size() && tracks_[s.unit_id].valid)
                    return predict_pos(tracks_[s.unit_id], tick, extra_s);
                return s.pos;
            };

            Vec2 zone_pull{0.f, 0.f};
            if (obs.zone_radius < 74.f) {
                float zd = dist(u.pos, obs.zone_center);
                float margin = std::max(0.f, obs.zone_radius - 7.f);
                if (zd > margin) zone_pull = (obs.zone_center - u.pos).norm() * 2.f;
            }

            Vec2 macro_goal = has_enemy_centroid ? enemy_centroid : obs.zone_center;
            if (tick < 350) {
                for (size_t ti = 0; ti < obs.towers.size(); ++ti) {
                    const auto& tw = obs.towers[ti];
                    if (!tw.is_watchtower || tw.owner == obs.team || !tw.alive) continue;
                    float d_me = dist(u.pos, tw.pos);
                    if (d_me < 11.f && wt_assigned[ti] < 2 && ((u.id + tw.id) % 4 == 0 || d_me < 4.5f)) {
                        macro_goal = tw.pos;
                        wt_assigned[ti]++;
                        break;
                    }
                }
            }

            if (u.cls == UnitClass::MELEE) {
                // Build push evaluation: only high-value pushes (cliff kills, wall slams, charge interrupts, peel, 3+ AOE)
                if (u.push_cd <= 0) {
                    Vec2 cand_dirs[24]; int nc = 0;
                    for (const auto& s : u.visible_enemies) {
                        float d = dist(u.pos, s.pos);
                        if (d <= 4.0f && d > 0.01f && nc < 16) cand_dirs[nc++] = (s.pos - u.pos).norm();
                    }
                    for (int k = 0; k < 16 && nc < 24; ++k) {
                        float a = k * (2.f * PI_F / 16.f);
                        cand_dirs[nc++] = {std::cos(a), std::sin(a)};
                    }
                    float best_ps = 0.f; Vec2 best_pd{0.f, 0.f}; int best_kind = 0;
                    for (int c = 0; c < nc; ++c) {
                        Vec2 dir = cand_dirs[c];
                        float sc = 0.f; int hits = 0, cl_kills = 0, interrupts = 0;
                        for (const auto& s : u.visible_enemies) {
                            Vec2 diff = s.pos - u.pos; float d = diff.len();
                            if (d > 3.8f || d < 0.01f) continue;
                            bool in_cone = (d <= 1.5f) || (dot(diff * (1.f / d), dir) >= 0.2588f);
                            if (!in_cone) continue;
                            hits++;
                            bool fell = false;
                            Vec2 land = push_landing(map, s.pos, dir, 4.5f, fell);
                            if (fell) { sc += 130.f; cl_kills++; continue; }
                            float moved = dist(land, s.pos);
                            if (moved < 3.4f) sc += 28.f; // wall slam +26 dmg + stuck
                            if (s.charge_ticks >= 7) { sc += 30.f; interrupts++; }
                            if (s.cls == UnitClass::MELEE) {
                                // Peel melee off us or our nearby ranged
                                for (const auto& a : obs.my_units) {
                                    if (a.id != u.id && a.cls != UnitClass::MELEE && dist(a.pos, u.pos) < 6.f) { sc += 18.f; break; }
                                }
                            }
                            if (u.hp < 85.f) sc += 10.f; // emergency space
                        }
                        if (hits >= 3) sc += 35.f; // big AOE disruption
                        if (cl_kills > 0) sc += 20.f;
                        if (sc > best_ps) { best_ps = sc; best_pd = dir; best_kind = (cl_kills > 0 ? 2 : 1); }
                    }
                    if (best_ps >= 32.f) {
                        cmd.type = CmdType::PUSH;
                        cmd.dx = best_pd.x; cmd.dy = best_pd.y;
                        cmds[idx] = cmd; continue;
                    }
                }

                // Target selection with sticky lock to prevent oscillating between close targets
                int prev_lock = locked_tid_.count(u.id) ? locked_tid_[u.id] : -1;
                const Sighting* best_t = nullptr;
                const Sighting* locked_s = nullptr;
                float best_sc = -1e9f, locked_sc = -1e9f;
                for (const auto& s : u.visible_enemies) {
                    if (s.hp <= 0.f) continue;
                    float d = dist(u.pos, s.pos);
                    float sc = base_unit_value(s.cls) * 0.6f + (1.f - s.hp / std::max(1.f, s.max_hp)) * 32.f - d * 3.2f;
                    if (s.unit_id == prev_lock) { locked_s = &s; locked_sc = sc; }
                    int foes_t = 0, friends_t = 0;
                    for (const auto& s2 : u.visible_enemies) if (dist(s2.pos, s.pos) < 8.f) foes_t++;
                    for (const auto& p : ally_pos) if (dist(p, s.pos) < 12.f) friends_t++;
                    if (foes_t > friends_t + 2 && d > 8.f) sc -= (foes_t - friends_t) * 5.f;
                    if (sc > best_sc) { best_sc = sc; best_t = &s; }
                }
                if (locked_s && (locked_sc >= best_sc - 14.f || dist(u.pos, locked_s->pos) < 4.f)) {
                    best_t = locked_s;
                }
                if (best_t) locked_tid_[u.id] = best_t->unit_id;
                else locked_tid_.erase(u.id);

                if (best_t) {
                    Vec2 tpos = best_t->pos;
                    float d = dist(u.pos, tpos);
                    // Small lead only for closing medium range; direct pursuit at close range
                    Vec2 aim_pt = (d > 5.f) ? pred_of(*best_t, 0.2f) : tpos;
                    aim_pt.x = clampf(aim_pt.x, 1.f, MAP_W - 1.f); aim_pt.y = clampf(aim_pt.y, 1.f, MAP_H - 1.f);

                    bool can_dash = (u.dash_cd <= 0 || u.dash_recast_timer > 0);
                    if (can_dash && d > 3.6f && d <= 14.2f) {
                        Vec2 ddir = (tpos - u.pos).norm();
                        float dash_d = std::min(7.4f, std::max(3.2f, d - 1.6f));
                        Vec2 dest = u.pos + ddir * dash_d;
                        if (line_clear(map, u.pos, dest) && map.at_pos(dest) == Tile::OPEN && cliff_d_[cell_of(dest)] >= 2) {
                            int foes_near_dest = 0, allies_near_dest = 0;
                            for (const auto& e : u.visible_enemies) if (dist(dest, e.pos) < 8.f) foes_near_dest++;
                            for (const auto& p : ally_pos) if (dist(dest, p) < 13.f) allies_near_dest++;
                            // Dive aggressively: use 1st dash freely on close targets; 2nd free dash on fleeing ranged
                            if (u.dash_recast_timer > 0 || d <= 7.3f || foes_near_dest <= allies_near_dest + 2 || best_t->hp < 90.f) {
                                cmd.type = CmdType::DASH;
                                cmd.dx = ddir.x; cmd.dy = ddir.y;
                                cmd.tx = dest.x; cmd.ty = dest.y;
                                cmds[idx] = cmd; continue;
                            }
                        }
                    }
                    if (d <= 3.05f && u.atk_cd <= 0.f) {
                        cmd.type = CmdType::ATTACK;
                        cmd.target_id = best_t->unit_id;
                        cmd.tx = tpos.x; cmd.ty = tpos.y;
                        cmds[idx] = cmd; continue;
                    }
                    Vec2 dir = (line_clear(map, u.pos, tpos)) ? ((aim_pt - u.pos).norm()) : nav_dir(map, u, tpos, tick);
                    // Only apply separation when NOT trying to close the last meters
                    Vec2 sep = (d > 3.2f) ? separation_vec(u, obs.my_units, 1.6f, 1.2f, false) * 0.5f : Vec2{0.f, 0.f};
                    Vec2 cpull = cliff_pull_vec(u.pos, d > 5.f ? 0.8f : 0.3f);
                    Vec2 md = dir + cpull + sep;
                    if (zone_pull.len() > 0.1f) md = md + zone_pull;
                    cmds[idx] = cmd_move(u, finalize_move(map, u, md, 0.25f));
                    continue;
                }

                Vec2 goal = (zone_pull.len() > 0.1f) ? obs.zone_center : macro_goal;
                Vec2 dir = nav_dir(map, u, goal, tick) + cliff_pull_vec(u.pos, 0.8f) + separation_vec(u, obs.my_units, 2.0f, 1.5f, false);
                cmds[idx] = cmd_move(u, finalize_move(map, u, dir, 0.35f));
                continue;
            }

            // Ranged & Scout
            float safe_dist = 8.5f, ideal_dist = 12.0f;
            if (u.cls == UnitClass::FIRE) { safe_dist = 7.2f; ideal_dist = 13.5f; }
            else if (u.cls == UnitClass::ICE) { safe_dist = 8.0f; ideal_dist = 11.5f; }
            else if (u.cls == UnitClass::WATER) { safe_dist = 6.8f; ideal_dist = 8.5f; }
            else if (u.cls == UnitClass::SCOUT) { safe_dist = 9.0f; ideal_dist = 11.5f; }

            // SCOUT tower building (connected to network!)
            if (u.cls == UnitClass::SCOUT) {
                if (u.build_ticks > 0 && (!nearest_s || nearest_d > 9.f)) {
                    cmd.type = CmdType::BUILD_TOWER;
                    cmds[idx] = cmd; continue;
                } else if (u.build_ticks == 0 && !u.built_tower && tick < 320 && own_temp_towers.size() < 7 && (u.id % 3 != 0)) {
                    // Find friendly relay in [10, 23] with LOS so link forms reliably
                    bool linkable = false;
                    for (const auto& rp : friendly_relays) {
                        float rd = dist(u.pos, rp);
                        if (rd >= 9.f && rd <= 23.f && has_los(map, u.pos, rp)) { linkable = true; break; }
                    }
                    float dc = dist(u.pos, obs.zone_center);
                    if (linkable && (!nearest_s || nearest_d > 20.f) && dc > 12.f && dc < 50.f &&
                        map.at_pos(u.pos) == Tile::OPEN && cliff_d_[cell_of(u.pos)] >= 4) {
                        cmd.type = CmdType::BUILD_TOWER;
                        cmds[idx] = cmd; continue;
                    }
                }
            }

            const Sighting* best_target = nullptr;
            Vec2 best_aim{};
            float best_t_score = -1e9f;
            Vec2 position_ref{}; // point to keep at ideal_dist

            if (u.cls == UnitClass::FIRE) {
                float cur_max_r = (u.charge_ticks > 0) ? (10.0f + 8.0f * std::min(15, u.charge_ticks) / 15.f) : 10.0f;
                float search_r = (u.charge_ticks > 0) ? std::min(18.0f, cur_max_r + 0.5f) : 17.5f;
                for (const auto& s : u.visible_enemies) {
                    if (s.hp <= 0.f) continue;
                    float d = dist(u.pos, s.pos);
                    if (d > search_r) continue;
                    float t_extra = (u.charge_ticks > 0) ? (std::max(0, 12 - u.charge_ticks) * 0.1f + d / 32.f) : (0.3f + d / 32.f);
                    Vec2 aim = pred_of(s, t_extra);
                    if (!has_los(map, u.pos, aim) || !has_los(map, u.pos, s.pos)) continue;
                    float sc = base_unit_value(s.cls) - d * 1.2f + (1.f - s.hp / std::max(1.f, s.max_hp)) * 35.f;
                    if (s.aura == Element::ICE) sc += 85.f; // 2x MELT finisher
                    for (int fi = 0; fi < focus_cnt_; ++fi) if (focus_ids_[fi] == s.unit_id) { sc += 28.f; break; }
                    if (s.unit_id == (locked_tid_.count(u.id) ? locked_tid_[u.id] : -1)) sc += 16.f;
                    else if (s.aura == Element::WATER) sc += 25.f;
                    if (s.freeze_timer > 0) sc += 12.f;
                    if (cliff_d_[cell_of(s.pos)] <= 2) sc += 10.f;
                    if (sc > best_t_score) { best_t_score = sc; best_target = &s; best_aim = aim; }
                }

                if (u.charge_ticks >= 14) {
                    if (best_target) {
                        cmd.type = CmdType::RELEASE; cmd.tx = best_aim.x; cmd.ty = best_aim.y;
                        cmds[idx] = cmd; continue;
                    }
                    if (nearest_s && nearest_d <= 15.f && has_los(map, u.pos, nearest_s->pos)) {
                        cmd.type = CmdType::RELEASE; cmd.tx = nearest_s->pos.x; cmd.ty = nearest_s->pos.y;
                        if (u.id < 256) chg_nolos_ticks_[u.id] = 0;
                        cmds[idx] = cmd; continue;
                    }
                    if (nearest_s && nearest_d <= 18.f) {
                        int& hold = chg_nolos_ticks_[u.id];
                        hold++;
                        if (hold >= 15) {
                            hold = 0;
                            Vec2 aim_rel = pred_of(*nearest_s, dist(u.pos, nearest_s->pos) / 32.f);
                            cmd.type = CmdType::RELEASE; cmd.tx = aim_rel.x; cmd.ty = aim_rel.y;
                            cmds[idx] = cmd; continue;
                        }
                    }
                    // No target in range at all while holding full charge: do not crawl at 1.8 speed, step normally
                    if (nearest_s == nullptr) {
                        cmds[idx] = cmd_move(u, (macro_goal - u.pos).norm());
                        continue;
                    }
                } else if (u.charge_ticks > 0) {
                    float cr = 10.0f + 8.0f * u.charge_ticks / 15.f;
                    if (best_target && u.charge_ticks >= 11 && dist(u.pos, best_aim) <= cr + 0.3f &&
                        (u.charge_ticks >= 13 || best_t_score > 90.f || nearest_d < 7.f)) {
                        cmd.type = CmdType::RELEASE; cmd.tx = best_aim.x; cmd.ty = best_aim.y;
                        cmds[idx] = cmd; continue;
                    }
                    // Keep charging with slow reposition away from threats or away from ledges
                    Vec2 mv{0.f, 0.f};
                    if (nearest_s && nearest_d < safe_dist + 1.5f) mv = (u.pos - nearest_s->pos).norm() * 0.8f;
                    mv = mv + cliff_pull_vec(u.pos, 0.8f) + separation_vec(u, obs.my_units, 3.0f, 1.6f, true);
                    cmd.type = CmdType::CHARGE;
                    cmd.dx = mv.x; cmd.dy = mv.y;
                    cmds[idx] = cmd; continue;
                } else if (best_target && u.atk_cd <= 0.f) {
                    if (nearest_d < 6.2f && dist(u.pos, best_target->pos) <= 10.f) {
                        cmd.type = CmdType::RELEASE; cmd.tx = best_target->pos.x; cmd.ty = best_target->pos.y;
                        cmds[idx] = cmd; continue;
                    }
                    Vec2 mv = (nearest_d < safe_dist + 1.f) ? (u.pos - nearest_s->pos).norm() : Vec2{0.f, 0.f};
                    cmd.type = CmdType::CHARGE;
                    cmd.dx = mv.x; cmd.dy = mv.y;
                    cmds[idx] = cmd; continue;
                } else if (u.atk_cd <= 0.f && nearest_s && nearest_d <= 9.8f && has_los(map, u.pos, nearest_s->pos)) {
                    cmd.type = CmdType::RELEASE; cmd.tx = nearest_s->pos.x; cmd.ty = nearest_s->pos.y;
                    cmds[idx] = cmd; continue;
                }
                position_ref = best_target ? best_target->pos : (nearest_s ? nearest_s->pos : Vec2{0.f, 0.f});
            } else if (u.cls == UnitClass::ICE) {
                if (u.atk_cd <= 0.f) {
                    for (const auto& s : u.visible_enemies) {
                        if (s.hp <= 0.f) continue;
                        float d = dist(u.pos, s.pos);
                        if (d > 16.4f) continue;
                        Vec2 pred = pred_of(s, 0.55f);
                        Vec2 base_vec = pred - u.pos;
                        float bd = base_vec.len();
                        base_vec = bd > 0.01f ? base_vec * (1.f / bd) : Vec2{1.f, 0.f};
                        Vec2 center_l = u.pos + base_vec * clampf(bd, 5.3f, 15.5f);
                        Vec2 offsets[5] = {{0,0}, {-base_vec.y * 0.9f, base_vec.x * 0.9f}, {base_vec.y * 0.9f, -base_vec.x * 0.9f}, base_vec * 0.9f, base_vec * -0.9f};
                        for (int oi = 0; oi < 5; ++oi) {
                            Vec2 L = center_l + offsets[oi];
                            L.x = clampf(L.x, 0.8f, MAP_W - 0.8f);
                            L.y = clampf(L.y, 0.8f, MAP_H - 0.8f);
                            float ld = dist(u.pos, L);
                            if (ld < 5.1f || ld > 15.9f) continue;
                            float sc = 0.f; int hits = 0;
                            for (const auto& e2 : u.visible_enemies) {
                                if (e2.hp <= 0.f) continue;
                                float ed = dist(L, pred_of(e2, 0.55f));
                                if (ed <= 2.4f) {
                                    hits++;
                                    float dmg = 22.f - 13.f * (ed / 2.4f);
                                    sc += dmg;
                                    if (e2.aura == Element::WATER && e2.freeze_timer == 0) sc += 26.f;
                                    if (e2.hp <= dmg + 3.f) sc += 18.f;
                                    if (ed <= 1.3f && cliff_d_[cell_of(e2.pos)] <= 2) sc += 20.f;
                                }
                            }
                            sc -= oi * 1.2f;
                            if (hits > 0 && sc > best_t_score) { best_t_score = sc; best_target = &s; best_aim = L; }
                        }
                    }
                    if (best_target && best_t_score >= 10.f) {
                        cmd.type = CmdType::ATTACK; cmd.tx = best_aim.x; cmd.ty = best_aim.y;
                        cmds[idx] = cmd; continue;
                    }
                }
                position_ref = best_target ? best_target->pos : (nearest_s ? nearest_s->pos : Vec2{0.f, 0.f});
            } else if (u.cls == UnitClass::WATER) {
                if (u.water_channel_ticks > 0) { cmd.type = CmdType::IDLE; cmds[idx] = cmd; continue; }
                if (u.atk_cd <= 0.f && nearest_s && nearest_d <= 9.8f) {
                    float best_w = 0.f; Vec2 best_dir{0.f, 0.f};
                    for (const auto& s : u.visible_enemies) {
                        if (s.hp <= 0.f) continue;
                        Vec2 diff = pred_of(s, 0.6f) - u.pos;
                        float pd = diff.len();
                        if (pd > 11.0f || pd < 0.2f) continue;
                        Vec2 dir = diff.norm();
                        float w = 0.f;
                        for (const auto& e2 : u.visible_enemies) {
                            Vec2 ed = pred_of(e2, 0.6f) - u.pos;
                            float el = ed.len();
                            if (el <= 11.0f && el > 0.1f && dot(ed * (1.f / el), dir) >= 0.848f) {
                                w += 1.f + (e2.cls == UnitClass::MELEE ? 0.6f : 0.f);
                            }
                        }
                        if (w > best_w) { best_w = w; best_dir = dir; }
                    }
                    if (best_w > 0.4f) {
                        cmd.type = CmdType::ATTACK;
                        cmd.dx = best_dir.x; cmd.dy = best_dir.y;
                        cmd.tx = u.pos.x + best_dir.x * 6.f; cmd.ty = u.pos.y + best_dir.y * 6.f;
                        cmds[idx] = cmd; continue;
                    }
                }
                position_ref = nearest_s ? nearest_s->pos : Vec2{0.f, 0.f};
            } else if (u.cls == UnitClass::SCOUT) {
                if (u.atk_cd <= 0.f) {
                    for (const auto& s : u.visible_enemies) {
                        if (s.hp <= 0.f) continue;
                        float d = dist(u.pos, s.pos);
                        if (d > 12.5f) continue;
                        Vec2 aim = pred_of(s, d / 28.0f);
                        if (!has_los(map, u.pos, aim)) continue;
                        float sc = base_unit_value(s.cls) - d * 1.5f + (1.f - s.hp / std::max(1.f, s.max_hp)) * 30.f;
                        for (int fi = 0; fi < focus_cnt_; ++fi) if (focus_ids_[fi] == s.unit_id) { sc += 25.f; break; }
                        if (s.unit_id == (locked_tid_.count(u.id) ? locked_tid_[u.id] : -1)) sc += 14.f;
                        if (sc > best_t_score) { best_t_score = sc; best_target = &s; best_aim = aim; }
                    }
                    if (best_target) {
                        cmd.type = CmdType::ATTACK; cmd.tx = best_aim.x; cmd.ty = best_aim.y;
                        cmds[idx] = cmd; continue;
                    }
                    for (const auto& tw : obs.towers) {
                        if (!tw.is_watchtower && tw.alive && tw.owner != obs.team && tw.owner != -1) {
                            float d = dist(u.pos, tw.pos);
                            if (d <= 12.2f && has_los(map, u.pos, tw.pos)) {
                                cmd.type = CmdType::ATTACK; cmd.tx = tw.pos.x; cmd.ty = tw.pos.y; cmd.target_id = tw.id;
                                cmds[idx] = cmd; continue;
                            }
                        }
                    }
                }
                position_ref = nearest_s ? nearest_s->pos : Vec2{0.f, 0.f};
            }

            if (best_target) locked_tid_[u.id] = best_target->unit_id;
            // Smooth kiting + spacing movement (NO oscillation)
            Vec2 desired{0.f, 0.f};
            if (zone_pull.len() > 0.1f) {
                desired = zone_pull.norm() * 1.8f + cliff_pull_vec(u.pos, 1.2f);
            } else if (nearest_s && nearest_d < safe_dist + 1.0f) {
                // Too close: kite away from threat + tangential orbit + away from cliffs + spread from allies
                Vec2 away = threat_wsum > 0.f ? threat_dir : (u.pos - nearest_s->pos).norm();
                Vec2 tang{-away.y, away.x};
                if ((u.id & 1) == 1) tang = tang * -1.f;
                desired = (away * 1.3f + tang * 0.65f) + cliff_pull_vec(u.pos, 1.6f) +
                          separation_vec(u, obs.my_units, 3.0f, 1.8f, true) +
                          (ally_centroid - u.pos).norm() * 0.35f;
            } else if (position_ref.len2() > 1e-4f) {
                float rd = dist(u.pos, position_ref);
                if (u.atk_cd > 0) {
                    Vec2 away = (u.pos - position_ref).norm();
                    Vec2 tang{-away.y, away.x};
                    if ((u.id & 1) == 1) tang = tang * -1.f;
                    if (rd > ideal_dist + 2.5f && nearest_d >= safe_dist) {
                        // Out of effective range: commit to direct closing instead of shallow spiraling
                        Vec2 to_p = position_ref - u.pos;
                        Vec2 approach = line_clear(map, u.pos, position_ref) ? to_p.norm() : nav_dir(map, u, position_ref, tick);
                        desired = approach + separation_vec(u, obs.my_units, 2.6f, 1.6f, true) * 0.6f + cliff_pull_vec(u.pos, 1.0f);
                    } else {
                        float radial = (rd < ideal_dist - 1.5f) ? 0.65f : 0.05f;
                        desired = (tang * 0.7f + away * radial) + cliff_pull_vec(u.pos, 1.0f) + separation_vec(u, obs.my_units, 3.2f, 1.7f, true);
                    }
                } else {
                    // Ready to shoot but no shot taken (no LOS or out of range): move to acquire shot
                    if (rd > ideal_dist + 1.5f || !has_los(map, u.pos, position_ref)) {
                        Vec2 to_ref = position_ref - u.pos;
                        if (line_clear(map, u.pos, position_ref)) desired = to_ref.norm();
                        else desired = nav_dir(map, u, position_ref, tick);
                    } else {
                        // In range & LOS but on internal condition: hold with spread micro-adjust
                        desired = separation_vec(u, obs.my_units, 3.2f, 1.7f, true) + cliff_pull_vec(u.pos, 1.0f);
                    }
                }
            } else {
                // No enemy at all: advance toward macro goal, ranged keeps slightly behind frontline
                Vec2 goal = macro_goal;
                if (u.cls != UnitClass::SCOUT && melee_cnt > 0 && dist(u.pos, melee_centroid) > 16.f && dist(u.pos, macro_goal) < 30.f) {
                    // Stay with the group rather than trickling
                    goal = (melee_centroid + macro_goal) * 0.5f;
                }
                if (dist(u.pos, goal) > 2.f) desired = nav_dir(map, u, goal, tick);
                desired = desired + separation_vec(u, obs.my_units, 2.8f, 1.6f, true) + cliff_pull_vec(u.pos, 1.0f);
            }

            for (const auto& sp_pos : enemy_sprayers) {
                Vec2 d = u.pos - sp_pos; float l = d.len();
                if (l < 7.5f && l > 0.1f) desired = desired + (d * (1.f / l)) * ((7.5f - l) * 0.18f);
            }

            Vec2 mv = finalize_move(map, u, desired, u.atk_cd > 0 ? 0.25f : 0.2f);
            if (desired.len() < 0.15f && mv.len() < 0.2f) {
                cmds[idx] = cmd; cmds[idx].type = CmdType::IDLE;
            } else {
                cmds[idx] = cmd_move(u, mv);
            }
        }
        return cmds;
    }
};

int main() {
    MyContestantBot bot;
    return elemwar::run_stdio_bot(bot);
}
