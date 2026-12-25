#pragma once
/**
 * Zero-dependency C++20 Bot SDK for 《元素战争·锋刃》 (Elemental War: Vanguard).
 * Features:
 *   1. Alternating Snake Draft (1-2-2-...-2-1) support via IBot::draft_pick()
 *   2. Built-in ThreadPool strictly capped at MAX_BOT_THREADS = 3 (1 main + 2 workers = 3 threads total!)
 *   3. Fast ASCII stdio wire protocol compatible with Windows Job Object memory & thread limits.
 *
 * Wire protocol:
 *   Engine -> Bot (once):
 *     INIT <map_id> <team> <swap_sides> <first_pick_team> <max_threads> <mem_limit_mb> <obs_delay>
 *     MAP <map_name> <W> <H> <bx> <by> <rx> <ry> <n_wt>
 *     <wt_x> <wt_y>  (repeated n_wt times)
 *     <row_0> ... <row_H-1>  ('.'=OPEN, '#'=WALL, 'X'=CLIFF)
 *     ENDMAP
 *
 *   Snake Draft (51 turns total: first picks 1, second picks 2, first picks 2, ..., first picks 1):
 *     Engine -> active Bot:
 *       DRAFT <turn> <pick_count> <my_0> <my_1> <my_2> <my_3> <my_4> <opp_0> <opp_1> <opp_2> <opp_3> <opp_4>
 *     Bot -> Engine:
 *       PICK <cls0> [cls1]
 *   Engine -> both Bots after turn 50:
 *     DRAFT_DONE <b0> <b1> <b2> <b3> <b4> <r0> <r1> <r2> <r3> <r4>
 *
 *   Match Loop:
 *     Engine -> Bot: TICK ... ENDTICK
 *     Bot -> Engine: CMDS <n> ... ENDCMDS
 *     Engine -> Bot: QUIT
 */
#include "common.hpp"
#include <atomic>
#include <condition_variable>
#include <functional>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace elemwar {

// Strictly capped 3-thread parallel helper:
// Spawns at most (MAX_BOT_THREADS - 1) = 2 background worker threads so Main + 2 Workers = 3 OS threads total!
class ThreadPool {
    std::vector<std::thread> workers;
    std::mutex mtx;
    std::condition_variable cv_work;
    std::condition_variable cv_done;
    std::function<void(int, int)> current_fn;
    int total_items = 0;
    std::atomic<int> next_idx{0};
    int generation = 0;
    int active_workers = 0;
    bool stopping = false;

    void worker_loop() {
        int my_gen = 0;
        while (true) {
            {
                std::unique_lock<std::mutex> lk(mtx);
                cv_work.wait(lk, [&] { return stopping || generation != my_gen; });
                if (stopping) return;
                my_gen = generation;
            }
            while (true) {
                int i = next_idx.fetch_add(1, std::memory_order_relaxed);
                if (i >= total_items) break;
                current_fn(i, i + 1);
            }
            {
                std::lock_guard<std::mutex> lk(mtx);
                active_workers--;
                if (active_workers == 0) cv_done.notify_one();
            }
        }
    }

public:
    explicit ThreadPool(int total_threads = MAX_BOT_THREADS) {
        int capped = std::clamp(total_threads, 1, MAX_BOT_THREADS);
        int bg = capped - 1;
        workers.reserve(bg);
        for (int i = 0; i < bg; ++i) {
            workers.emplace_back([this] { worker_loop(); });
        }
    }

    ~ThreadPool() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            stopping = true;
            cv_work.notify_all();
        }
        for (auto& w : workers) if (w.joinable()) w.join();
    }

    int thread_count() const { return 1 + (int)workers.size(); }

    // Execute fn(index) for index in [0, count) across main thread + up to 2 worker threads (total <= 3 threads)
    void parallel_for(int count, const std::function<void(int)>& fn) {
        if (count <= 0) return;
        if (workers.empty() || count <= 1) {
            for (int i = 0; i < count; ++i) fn(i);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(mtx);
            current_fn = [&](int a, int) { fn(a); };
            total_items = count;
            next_idx.store(0, std::memory_order_relaxed);
            active_workers = (int)workers.size();
            generation++;
        }
        cv_work.notify_all();
        // Main thread also participates so all 3 threads do productive work!
        while (true) {
            int i = next_idx.fetch_add(1, std::memory_order_relaxed);
            if (i >= total_items) break;
            fn(i);
        }
        std::unique_lock<std::mutex> lk(mtx);
        cv_done.wait(lk, [&] { return active_workers == 0; });
    }
};

inline int run_stdio_bot(IBot& bot) {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    std::string tag;
    if (!(std::cin >> tag) || tag != "INIT") return 1;
    int map_id = 0, team = 0, swap_sides = 0, first_pick = 0, max_threads = MAX_BOT_THREADS, mem_mb = (int)BOT_MEMORY_LIMIT_MB, obs_delay = OBS_DELAY_TICKS;
    std::cin >> map_id >> team >> swap_sides >> first_pick >> max_threads >> mem_mb >> obs_delay;

    MapData map;
    map.map_id = map_id;
    std::string mtag;
    if ((std::cin >> mtag) && mtag == "MAP") {
        int mw = MAP_W, mh = MAP_H, nwt = 0;
        std::cin >> map.name >> mw >> mh
                 >> map.spawn_blue.x >> map.spawn_blue.y
                 >> map.spawn_red.x >> map.spawn_red.y >> nwt;
        map.watchtowers.resize(nwt);
        for (int i = 0; i < nwt; ++i) {
            std::cin >> map.watchtowers[i].x >> map.watchtowers[i].y;
        }
        map.tiles.fill(Tile::WALL);
        for (int y = 0; y < mh; ++y) {
            std::string row;
            std::cin >> row;
            for (int x = 0; x < mw && x < (int)row.size(); ++x) {
                char ch = row[x];
                map.tiles[y * MAP_W + x] = (ch == '#') ? Tile::WALL : (ch == 'X' ? Tile::CLIFF : Tile::OPEN);
            }
        }
        std::string endm;
        std::cin >> endm; // "ENDMAP"
    } else {
        map = build_map(map_id);
        if (swap_sides) std::swap(map.spawn_blue, map.spawn_red);
    }

    while (std::cin >> tag) {
        if (tag == "QUIT") break;

        if (tag == "DRAFT") {
            int turn = 0, pick_count = 1;
            Roster my_cur{{0, 0, 0, 0, 0}}, opp_cur{{0, 0, 0, 0, 0}};
            std::cin >> turn >> pick_count
                     >> my_cur.counts[0] >> my_cur.counts[1] >> my_cur.counts[2] >> my_cur.counts[3] >> my_cur.counts[4]
                     >> opp_cur.counts[0] >> opp_cur.counts[1] >> opp_cur.counts[2] >> opp_cur.counts[3] >> opp_cur.counts[4];
            auto picks = bot.draft_pick(map, team, turn, pick_count, my_cur, opp_cur);
            while ((int)picks.size() < pick_count) picks.push_back(UnitClass::MELEE);
            std::cout << "PICK";
            for (int k = 0; k < pick_count; ++k) {
                int c = std::clamp((int)picks[k], 0, 4);
                std::cout << " " << c;
            }
            std::cout << "\n" << std::flush;
            continue;
        }

        if (tag == "DRAFT_DONE") {
            Roster rb{{0, 0, 0, 0, 0}}, rr{{0, 0, 0, 0, 0}};
            std::cin >> rb.counts[0] >> rb.counts[1] >> rb.counts[2] >> rb.counts[3] >> rb.counts[4]
                     >> rr.counts[0] >> rr.counts[1] >> rr.counts[2] >> rr.counts[3] >> rr.counts[4];
            bot.on_draft_complete(map, team, rb, rr);
            continue;
        }

        if (tag != "TICK") continue;
        TeamObs obs;
        obs.team = team;
        int nu = 0, nt = 0, ns = 0;
        std::cin >> obs.tick >> obs.zone_center.x >> obs.zone_center.y >> obs.zone_radius >> nu >> nt >> ns;
        obs.my_units.reserve(nu);
        obs.towers.reserve(nt);
        obs.sprayers.reserve(ns);

        for (int i = 0; i < nu; ++i) {
            std::string ut; std::cin >> ut; // "U"
            UnitObs u;
            int cls_i = 0, built_i = 0, aura_i = 0, net_i = 0, ne = 0;
            std::cin >> u.id >> cls_i >> u.pos.x >> u.pos.y >> u.hp >> u.max_hp >> u.atk_cd
                     >> u.charge_ticks >> u.build_ticks >> built_i
                     >> u.dash_cd >> u.dash_recast_timer >> u.push_cd >> u.water_channel_ticks
                     >> aura_i >> u.freeze_timer >> u.slow_timer >> net_i >> ne;
            u.cls = (UnitClass)cls_i;
            u.built_tower = (built_i != 0);
            u.aura = (Element)aura_i;
            u.in_network = (net_i != 0);
            u.visible_enemies.reserve(ne);
            for (int j = 0; j < ne; ++j) {
                std::string et; std::cin >> et; // "E"
                Sighting s;
                int ecls = 0, eaura = 0;
                std::cin >> s.unit_id >> ecls >> s.pos.x >> s.pos.y >> s.hp >> s.max_hp
                         >> eaura >> s.freeze_timer >> s.charge_ticks >> s.tick;
                s.cls = (UnitClass)ecls;
                s.aura = (Element)eaura;
                u.visible_enemies.push_back(s);
            }
            obs.my_units.push_back(std::move(u));
        }
        for (int i = 0; i < nt; ++i) {
            std::string tt; std::cin >> tt; // "T"
            Tower tw;
            int wt = 0;
            std::cin >> tw.id >> wt >> tw.owner >> tw.pos.x >> tw.pos.y >> tw.hp >> tw.cap_team >> tw.cap_ticks;
            tw.is_watchtower = (wt != 0);
            tw.max_hp = tw.is_watchtower ? 9999.f : 120.f;
            tw.vision = tw.is_watchtower ? 20.f : 14.f;
            tw.relay  = tw.is_watchtower ? 30.f : 26.f;
            obs.towers.push_back(tw);
        }
        for (int i = 0; i < ns; ++i) {
            std::string st; std::cin >> st; // "S"
            SprayerObs sp;
            int dk = 0;
            std::cin >> sp.id >> sp.team >> sp.pos.x >> sp.pos.y >> sp.dx >> sp.dy >> sp.fuse_ticks >> dk;
            sp.dir_known = (dk != 0);
            obs.sprayers.push_back(sp);
        }
        std::cin >> tag; // "ENDTICK"

        auto cmds = bot.decide(map, obs);
        std::cout << "CMDS " << cmds.size() << "\n";
        for (const auto& c : cmds) {
            std::cout << c.unit_id << " " << (int)c.type << " "
                      << c.dx << " " << c.dy << " " << c.tx << " " << c.ty << " " << c.target_id << "\n";
        }
        std::cout << "ENDCMDS\n" << std::flush;
    }
    return 0;
}

} // namespace elemwar
