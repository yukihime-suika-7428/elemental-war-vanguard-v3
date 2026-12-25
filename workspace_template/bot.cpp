// Starter C++20 Contestant Bot for 《元素战争·锋刃》 (Elemental War: Vanguard)
// Build with: .\build_bot.bat   (produces bot.exe)
// Constraints:
//   - Max 3 concurrent threads (use elemwar::ThreadPool(MAX_BOT_THREADS))
//   - Hard 512 MB memory limit (Windows Job Object)
//   - 0.3s (3-tick) opponent observation delay -> use velocity lead prediction!
//   - 51-turn Snake Draft (1-2-2-...-2-1) -> adapt to BOTH map geometry & opponent picks!
//   - Works on ANY unseen hidden map received dynamically via `map` (MapData)!
#include "include/bot_sdk.hpp"
#include <cmath>

using namespace elemwar;

class MyContestantBot : public IBot {
    ThreadPool pool{MAX_BOT_THREADS}; // Up to 3 threads (1 main + 2 workers)!

public:
    std::string name() const override { return "my_bot"; }

    // Called on each of your turns during the 51-turn 1-2-2-...-2-1 Snake Draft
    std::vector<UnitClass> draft_pick(
        const MapData& /*map*/, int /*team*/, int /*turn*/, int pick_count,
        const Roster& my_cur, const Roster& /*opp_cur*/) override {
        // TODO: Analyze `map` (cliffs, walls, watchtowers) & `opp_cur` to counter-draft dynamically!
        Roster target{{6, 12, 12, 10, 10}};
        target.normalize();
        Roster cur = my_cur;
        std::vector<UnitClass> picks;
        picks.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int best_c = 1, best_def = -999;
            for (int c = 0; c < 5; ++c) {
                int def = target.counts[c] - cur.counts[c];
                if (def > best_def) { best_def = def; best_c = c; }
            }
            cur.counts[best_c]++;
            picks.push_back((UnitClass)best_c);
        }
        return picks;
    }

    // Called every tick (10 Hz, 50 ms team budget). Own state is real-time; enemy sightings have 0.3s (3-tick) delay.
    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        const int n = (int)obs.my_units.size();
        std::vector<UnitCmd> cmds(n);

        pool.parallel_for(n, [&](int idx) {
            const UnitObs& u = obs.my_units[idx];
            UnitCmd cmd;
            cmd.unit_id = u.id;
            if (u.freeze_timer > 0) { cmds[idx] = cmd; return; }

            // Basic starter logic: move toward zone center & attack nearest enemy
            const Sighting* near = nullptr;
            float best_d = 1e9f;
            for (const auto& e : u.visible_enemies) {
                float d = dist(u.pos, e.pos);
                if (d < best_d) { best_d = d; near = &e; }
            }

            if (near && u.atk_cd <= 0.f) {
                if (u.cls == UnitClass::MELEE && best_d <= 3.0f) {
                    cmd.type = CmdType::ATTACK; cmd.target_id = near->unit_id;
                    cmds[idx] = cmd; return;
                }
                if (u.cls == UnitClass::FIRE && best_d <= 10.f && has_los(map, u.pos, near->pos)) {
                    cmd.type = CmdType::RELEASE; cmd.tx = near->pos.x; cmd.ty = near->pos.y;
                    cmds[idx] = cmd; return;
                }
                if (u.cls == UnitClass::ICE && best_d >= 5.f && best_d <= 16.f) {
                    cmd.type = CmdType::ATTACK; cmd.tx = near->pos.x; cmd.ty = near->pos.y;
                    cmds[idx] = cmd; return;
                }
                if (u.cls == UnitClass::WATER && best_d <= 11.f && u.water_channel_ticks == 0) {
                    cmd.type = CmdType::ATTACK; cmd.tx = near->pos.x; cmd.ty = near->pos.y;
                    cmds[idx] = cmd; return;
                }
                if (u.cls == UnitClass::SCOUT && best_d <= 12.5f && has_los(map, u.pos, near->pos)) {
                    cmd.type = CmdType::ATTACK; cmd.tx = near->pos.x; cmd.ty = near->pos.y;
                    cmds[idx] = cmd; return;
                }
            }

            Vec2 goal = near ? near->pos : obs.zone_center;
            Vec2 dir = (goal - u.pos).norm();
            cmd.type = CmdType::MOVE;
            cmd.dx = dir.x;
            cmd.dy = dir.y;
            cmds[idx] = cmd;
        });
        return cmds;
    }
};

int main() {
    MyContestantBot bot;
    return elemwar::run_stdio_bot(bot);
}
