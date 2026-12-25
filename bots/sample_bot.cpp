// Standalone external C++20 Bot example:
// Demonstrates:
//   1. Dynamic 1-2-2-...-2-1 Snake Draft counter-picking
//   2. Parallel multi-unit tactical search using elemwar::ThreadPool (capped at MAX_BOT_THREADS = 3!)
//   3. Isolated stdio IPC under Windows Job Object 512 MB memory limit
#include "../src/bot_sdk.hpp"
#include "../src/builtin_bots.hpp"

class ParallelSampleBot : public elemwar::CounterDraftBot {
    elemwar::ThreadPool pool{elemwar::MAX_BOT_THREADS}; // 1 main + 2 workers = 3 threads total!

public:
    ParallelSampleBot() : elemwar::CounterDraftBot("SampleBot_3T并行反选") {}

    std::vector<elemwar::UnitCmd> decide(const elemwar::MapData& map, const elemwar::TeamObs& obs) override {
        // Compute base commands from CounterDraftBot, then refine Melee push/dash directions in parallel across 3 threads!
        auto cmds = elemwar::CounterDraftBot::decide(map, obs);
        const int n = (int)obs.my_units.size();
        pool.parallel_for(n, [&](int idx) {
            const auto& u = obs.my_units[idx];
            if (u.freeze_timer > 0 || u.cls != elemwar::UnitClass::MELEE) return;
            // Extra 32-direction cliff-push scan in parallel on 3 threads!
            if (u.push_cd == 0 && !u.visible_enemies.empty()) {
                elemwar::Vec2 best_dir{};
                int best_sc = 0;
                float cos_half = std::cos(75.f * elemwar::PI_F / 180.f);
                for (int k = 0; k < 32; ++k) {
                    float ang = k * (2.f * elemwar::PI_F / 32.f);
                    elemwar::Vec2 pd{std::cos(ang), std::sin(ang)};
                    int sc = 0;
                    for (const auto& e : u.visible_enemies) {
                        elemwar::Vec2 rel = e.pos - u.pos;
                        float r = rel.len();
                        if (r > 3.75f) continue;
                        if (r > 1.5f && elemwar::dot(rel.norm(), pd) < cos_half) continue;
                        if (!elemwar::has_los(map, u.pos, e.pos)) continue;
                        sc += 10 + (e.charge_ticks > 0 ? 15 : 0);
                        for (int st = 1; st * 0.5f <= elemwar::PUSH_DISTANCE; ++st) {
                            elemwar::Tile t = map.at_pos(e.pos + pd * (st * 0.5f));
                            if (t == elemwar::Tile::CLIFF) { sc += 120; break; }
                            if (t == elemwar::Tile::WALL)  { sc += 16;  break; }
                        }
                    }
                    if (sc > best_sc) { best_sc = sc; best_dir = pd; }
                }
                if (best_sc >= 16) {
                    cmds[idx].type = elemwar::CmdType::PUSH;
                    cmds[idx].dx = best_dir.x;
                    cmds[idx].dy = best_dir.y;
                }
            }
        });
        return cmds;
    }
};

int main() {
    ParallelSampleBot bot;
    return elemwar::run_stdio_bot(bot);
}
