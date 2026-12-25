#include "common.hpp"
#include "engine.hpp"
#include "builtin_bots.hpp"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#endif

using namespace elemwar;

// ============================================================================
// External C++ Bot IPC Adapter (Windows Job Object Memory Limit + Thread Cap!)
// ============================================================================
#ifdef _WIN32
inline int count_process_threads(DWORD pid) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    int cnt = 0;
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid) cnt++;
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return cnt;
}

class ProcessBot : public IBot {
    std::string exe_path;
    std::string bot_name;
    HANDLE hChildInW = nullptr, hChildOutR = nullptr;
    HANDLE hJob = nullptr;
    PROCESS_INFORMATION pi{};
    std::string read_buf;
    int map_id_saved = 0, swap_saved = 0, first_pick_saved = 0;
    size_t mem_limit_mb = BOT_MEMORY_LIMIT_MB;
    int max_threads = MAX_BOT_THREADS;
    bool initialized = false;
    bool disqualified = false;
    std::string dq_reason;

public:
    int peak_threads = 0;
    double peak_mem_mb = 0.0;
    int thread_violations = 0;

private:
    bool write_all(const std::string& s) {
        if (disqualified || !hChildInW) return false;
        DWORD written = 0, total = 0;
        while (total < s.size()) {
            if (!WriteFile(hChildInW, s.data() + total, (DWORD)(s.size() - total), &written, nullptr)) return false;
            total += written;
        }
        return true;
    }

    bool read_line(std::string& line) {
        if (disqualified || !hChildOutR) return false;
        while (true) {
            auto nl = read_buf.find('\n');
            if (nl != std::string::npos) {
                line = read_buf.substr(0, nl);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                read_buf.erase(0, nl + 1);
                return true;
            }
            char tmp[4096];
            DWORD got = 0;
            if (!ReadFile(hChildOutR, tmp, sizeof(tmp), &got, nullptr) || got == 0) return false;
            read_buf.append(tmp, got);
        }
    }

    void sample_limits() {
        if (!pi.hProcess || disqualified) return;
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof(pmc);
        if (K32GetProcessMemoryInfo(pi.hProcess, (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) {
            double mb = (double)pmc.PeakPagefileUsage / (1024.0 * 1024.0);
            if (mb > peak_mem_mb) peak_mem_mb = mb;
        }
        int tc = count_process_threads(pi.dwProcessId);
        if (tc > peak_threads) peak_threads = tc;
        // Note: Windows 10/11 automatically attaches 2-3 idle NTDLL TppWorkerThreads to console processes.
        // True parallel CPU execution is hardware-capped to max_threads (3) cores via Job Object Affinity;
        // we also terminate if total OS threads exceed max_threads + 4 (catching runaway thread spawning).
        if (tc > max_threads + 4) {
            thread_violations++;
            if (thread_violations >= 3) {
                disqualified = true;
                dq_reason = "Runaway OS thread count (" + std::to_string(tc) + " > " + std::to_string(max_threads + 4) + ")";
                std::cerr << "[SANDBOX] Bot " << bot_name << " terminated: " << dq_reason << "\n";
                TerminateProcess(pi.hProcess, 9);
            }
        }
    }

    void ensure_init(const MapData& mp, int team) {
        if (initialized) return;
        initialized = true;
        std::ostringstream oss;
        oss << "INIT " << mp.map_id << " " << team << " " << swap_saved << " "
            << first_pick_saved << " " << max_threads << " " << mem_limit_mb << " " << OBS_DELAY_TICKS << "\n";
        oss << "MAP " << mp.name << " " << MAP_W << " " << MAP_H << " "
            << mp.spawn_blue.x << " " << mp.spawn_blue.y << " "
            << mp.spawn_red.x << " " << mp.spawn_red.y << " "
            << mp.watchtowers.size() << "\n";
        for (const Vec2& wt : mp.watchtowers) oss << wt.x << " " << wt.y << "\n";
        for (int y = 0; y < MAP_H; ++y) {
            for (int x = 0; x < MAP_W; ++x) {
                Tile t = mp.at(x, y);
                oss << (t == Tile::WALL ? '#' : (t == Tile::CLIFF ? 'X' : '.'));
            }
            oss << "\n";
        }
        oss << "ENDMAP\n";
        write_all(oss.str());
    }

public:
    ProcessBot(std::string exe, int map_id, bool swap_sides, int first_pick = 0,
               size_t mem_mb = BOT_MEMORY_LIMIT_MB, int max_thr = MAX_BOT_THREADS,
               std::string extra_args = "")
        : exe_path(std::move(exe)), map_id_saved(map_id), swap_saved(swap_sides ? 1 : 0),
          first_pick_saved(first_pick), mem_limit_mb(mem_mb), max_threads(max_thr) {
        bot_name = std::filesystem::path(exe_path).stem().string();
        SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        HANDLE hChildInR = nullptr, hChildOutW = nullptr;
        CreatePipe(&hChildInR, &hChildInW, &sa, 0);
        CreatePipe(&hChildOutR, &hChildOutW, &sa, 0);
        SetHandleInformation(hChildInW, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(hChildOutR, HANDLE_FLAG_INHERIT, 0);

        // Create Windows Job Object enforcing:
        //   1. Hard Process + Job commit memory cap (512 MB) so runaway bots cannot OOM host!
        //   2. Hard CPU Affinity mask pinning bot to at most `max_threads` (3) logical cores!
        //   3. Kill-on-Close so child processes never leak!
        hJob = CreateJobObjectA(nullptr, nullptr);
        if (!hJob) throw std::runtime_error("CreateJobObjectA failed");
        DWORD_PTR proc_mask = 0, sys_mask = 0;
        GetProcessAffinityMask(GetCurrentProcess(), &proc_mask, &sys_mask);
        DWORD_PTR cap_mask = 0;
        int picked_cores = 0;
        for (int bit = 0; bit < 64 && picked_cores < max_threads; ++bit) {
            DWORD_PTR m = (DWORD_PTR(1) << bit);
            if (proc_mask & m) { cap_mask |= m; picked_cores++; }
        }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_PROCESS_MEMORY |
            JOB_OBJECT_LIMIT_JOB_MEMORY |
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (cap_mask != 0) {
            jeli.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_AFFINITY;
            jeli.BasicLimitInformation.Affinity = cap_mask;
        }
        jeli.ProcessMemoryLimit = mem_limit_mb * 1024ULL * 1024ULL;
        jeli.JobMemoryLimit     = mem_limit_mb * 1024ULL * 1024ULL;
        if (!SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
            CloseHandle(hJob);
            throw std::runtime_error("SetInformationJobObject memory/affinity limit failed");
        }

        STARTUPINFOA si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = hChildInR;
        si.hStdOutput = hChildOutW;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);

        std::string cmd = "\"" + exe_path + "\"" + (extra_args.empty() ? "" : (" " + extra_args));
        // Spawn SUSPENDED so Job Object memory cap applies before the child executes its first instruction!
        BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
        CloseHandle(hChildInR);
        CloseHandle(hChildOutW);
        if (!ok) {
            CloseHandle(hJob);
            throw std::runtime_error("Failed to launch bot process: " + exe_path);
        }
        if (!AssignProcessToJobObject(hJob, pi.hProcess)) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            CloseHandle(hJob);
            throw std::runtime_error("AssignProcessToJobObject failed for: " + exe_path);
        }
        ResumeThread(pi.hThread);
    }

    ~ProcessBot() override {
        sample_limits();
        if (hChildInW) { write_all("QUIT\n"); CloseHandle(hChildInW); }
        if (hChildOutR) CloseHandle(hChildOutR);
        if (pi.hProcess) {
            WaitForSingleObject(pi.hProcess, 400);
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
        if (hJob) CloseHandle(hJob);
    }

    std::string name() const override { return bot_name; }
    bool is_disqualified() const { return disqualified; }

    std::vector<UnitClass> draft_pick(
        const MapData& mp, int team, int turn, int pick_count,
        const Roster& my_cur, const Roster& opp_cur) override {
        ensure_init(mp, team);
        std::ostringstream oss;
        oss << "DRAFT " << turn << " " << pick_count;
        for (int c = 0; c < 5; ++c) oss << " " << my_cur.counts[c];
        for (int c = 0; c < 5; ++c) oss << " " << opp_cur.counts[c];
        oss << "\n";
        write_all(oss.str());

        std::vector<UnitClass> picks;
        std::string line;
        if (read_line(line)) {
            std::istringstream iss(line);
            std::string tag;
            iss >> tag;
            int c = 1;
            while ((int)picks.size() < pick_count && (iss >> c)) {
                picks.push_back((UnitClass)std::clamp(c, 0, 4));
            }
        }
        while ((int)picks.size() < pick_count) picks.push_back(UnitClass::MELEE);
        if (turn % 10 == 0) sample_limits();
        return picks;
    }

    void on_draft_complete(const MapData& mp, int team, const Roster& rb, const Roster& rr) override {
        ensure_init(mp, team);
        std::ostringstream oss;
        oss << "DRAFT_DONE";
        for (int c = 0; c < 5; ++c) oss << " " << rb.counts[c];
        for (int c = 0; c < 5; ++c) oss << " " << rr.counts[c];
        oss << "\n";
        write_all(oss.str());
        sample_limits();
    }

    std::vector<UnitCmd> decide(const MapData&, const TeamObs& obs) override {
        if (disqualified) return {};
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2);
        oss << "TICK " << obs.tick << " " << obs.zone_center.x << " " << obs.zone_center.y
            << " " << obs.zone_radius << " " << obs.my_units.size() << " " << obs.towers.size()
            << " " << obs.sprayers.size() << "\n";
        for (const auto& u : obs.my_units) {
            oss << "U " << u.id << " " << (int)u.cls << " " << u.pos.x << " " << u.pos.y << " "
                << u.hp << " " << u.max_hp << " " << u.atk_cd << " " << u.charge_ticks << " "
                << u.build_ticks << " " << (u.built_tower ? 1 : 0) << " "
                << u.dash_cd << " " << u.dash_recast_timer << " " << u.push_cd << " " << u.water_channel_ticks << " "
                << (int)u.aura << " " << u.freeze_timer << " " << u.slow_timer << " "
                << (u.in_network ? 1 : 0) << " " << u.visible_enemies.size() << "\n";
            for (const auto& e : u.visible_enemies) {
                oss << "E " << e.unit_id << " " << (int)e.cls << " " << e.pos.x << " " << e.pos.y << " "
                    << e.hp << " " << e.max_hp << " " << (int)e.aura << " "
                    << e.freeze_timer << " " << e.charge_ticks << " " << e.tick << "\n";
            }
        }
        for (const auto& tw : obs.towers) {
            oss << "T " << tw.id << " " << (tw.is_watchtower ? 1 : 0) << " " << tw.owner << " "
                << tw.pos.x << " " << tw.pos.y << " " << tw.hp << " " << tw.cap_team << " " << tw.cap_ticks << "\n";
        }
        for (const auto& sp : obs.sprayers) {
            oss << "S " << sp.id << " " << sp.team << " " << sp.pos.x << " " << sp.pos.y << " "
                << sp.dx << " " << sp.dy << " " << sp.fuse_ticks << " " << (sp.dir_known ? 1 : 0) << "\n";
        }
        oss << "ENDTICK\n";
        write_all(oss.str());

        std::vector<UnitCmd> cmds;
        std::string line;
        if (read_line(line)) {
            std::istringstream iss(line);
            std::string tag; int n = 0;
            iss >> tag >> n;
            cmds.reserve(n);
            for (int i = 0; i < n && read_line(line); ++i) {
                std::istringstream cs(line);
                UnitCmd c; int ct = 0;
                cs >> c.unit_id >> ct >> c.dx >> c.dy >> c.tx >> c.ty >> c.target_id;
                c.type = (CmdType)ct;
                cmds.push_back(c);
            }
            read_line(line); // ENDCMDS
        }
        if (obs.tick % 25 == 0) sample_limits();
        return cmds;
    }
};
#endif

// ============================================================================
// Comprehensive Deterministic Unit Tests (6 Tests!)
// ============================================================================
int run_self_tests(const char* self_exe_path) {
    std::cout << "=== Running Elemental War C++20 Self-Tests ===\n";

    // Test 1: MELEE 2-Stage Dash Distance (15u), Free Recast Window, & Cliff-Edge Safety
    {
        Engine e;
        Roster r{{0, 50, 0, 0, 0}};
        e.init(0, 1, r, r);
        Unit& m = e.units[0];
        m.pos = {20.f, 40.f};
        e.step({{0, CmdType::DASH, 1.f, 0.f}}, {});
        assert(std::abs(m.pos.x - 27.5f) < 0.35f);
        assert(m.dash_recast_timer == 25 && m.dash_cd == 0);
        for (int i = 0; i < 10; ++i) e.step({}, {});
        assert(m.dash_recast_timer == 15);
        e.step({{0, CmdType::DASH, 1.f, 0.f}}, {});
        assert(std::abs(m.pos.x - 35.0f) < 0.4f);
        assert(m.dash_recast_timer == 0 && m.dash_cd == 70);

        m.pos = {50.5f, 23.f}; m.dash_cd = 0; m.dash_recast_timer = 0;
        e.step({{0, CmdType::DASH, 1.f, 0.f}}, {});
        assert(m.alive && m.pos.x < 54.0f);
        std::cout << "[PASS] Test 1: MELEE 2-Stage Dash (7.5+7.5=15u), Free Recast Window & Cliff Safety\n";
    }

    // Test 2: MELEE Directional PUSH -> Cliff Instant Kill + Interrupts Fire Charge & Scout Tower Build!
    {
        Engine e;
        Roster rb{{0, 50, 0, 0, 0}}, rr{{10, 0, 40, 0, 0}};
        e.init(0, 2, rb, rr);
        Unit& me = e.units[0];
        Unit& enemy_fire = e.units[50];
        Unit& enemy_scout = e.units[90];
        me.pos = {51.0f, 23.f};
        enemy_fire.pos = {52.8f, 23.f}; enemy_fire.charge_ticks = 12;
        enemy_scout.pos = {50.5f, 22.0f}; enemy_scout.build_ticks = 20;
        e.step({{0, CmdType::PUSH, 1.f, 0.f}}, {});
        assert(!enemy_fire.alive && !enemy_scout.alive);
        assert(e.stats[0].cliff_kills == 2);
        assert(enemy_fire.charge_ticks == 0 && enemy_scout.build_ticks == 0);
        std::cout << "[PASS] Test 2: MELEE Directional PUSH -> Cliff Instant-Kill & Charge/Build Interrupt\n";
    }

    // Test 3: All 4 Elemental Reactions (Vaporize 1.5x, Melt 2.0x, Reverse Melt 1.5x, Freeze 1.0s + 2.0x Shatter!)
    {
        Engine e;
        Roster r{{0, 10, 20, 10, 10}};
        e.init(0, 3, r, r);
        Unit& target = e.units[50];
        target.hp = target.max_hp = 500.f;
        e.deal_damage(target, 10.f, Element::WATER, 0);
        assert(target.aura == Element::WATER);
        float hp0 = target.hp;
        e.deal_damage(target, 20.f, Element::FIRE, 0);
        assert(std::abs((hp0 - target.hp) - 30.f) < 0.01f && target.aura == Element::NONE);
        e.deal_damage(target, 10.f, Element::ICE, 0);
        hp0 = target.hp;
        e.deal_damage(target, 40.f, Element::FIRE, 0);
        assert(std::abs((hp0 - target.hp) - 80.f) < 0.01f);
        e.deal_damage(target, 10.f, Element::WATER, 0);
        e.deal_damage(target, 10.f, Element::ICE, 0);
        assert(target.freeze_timer == 10);
        hp0 = target.hp;
        e.deal_damage(target, 40.f, Element::FIRE, 0);
        assert(std::abs((hp0 - target.hp) - 80.f) < 0.01f && target.freeze_timer == 0);
        std::cout << "[PASS] Test 3: Elemental Reactions (1.5x Vap, 2.0x Melt, Freeze & Shatter)\n";
    }

    // Test 4: Communication Tower Relay Network BFS & Instant Blackout on Tower Destroy!
    {
        Engine e;
        Roster r{{50, 0, 0, 0, 0}};
        e.init(0, 4, r, r);
        e.units[0].pos = {14.f, 60.f};
        e.units[1].pos = {34.f, 60.f};
        for (int t = 0; t < 30; ++t) {
            e.step({{0, CmdType::BUILD_TOWER}, {1, CmdType::BUILD_TOWER}}, {});
        }
        assert(e.stats[0].towers_built == 2);
        assert(e.active_links[0].size() >= 1);
        e.units[50].pos = {44.f, 60.f};
        e.rebuild_networks_and_vision();
        for (int t = 0; t < OBS_DELAY_TICKS; ++t) e.step({}, {});
        auto obs0 = e.build_obs(0);
        bool u0_sees_e50 = false;
        for (const auto& s : obs0.my_units[0].visible_enemies) if (s.unit_id == 50) u0_sees_e50 = true;
        assert(u0_sees_e50);
        for (Tower& tw : e.towers) if (!tw.is_watchtower && tw.pos.x > 30.f) e.damage_tower(tw, 200.f, 50);
        e.rebuild_networks_and_vision();
        assert(e.active_links[0].empty());
        assert(e.stats[1].net_breaks_caused >= 1);
        std::cout << "[PASS] Test 4: Tower Network BFS Vision Sharing & Instant Blackout on Destruction\n";
    }

    // Test 5: Exact Alternating Snake Draft (1-2-2-...-2-1 = 51 turns -> 50 picks each) & Counter-Draft!
    {
        Engine e;
        auto cd = make_counter_draft_bot();
        auto am = make_all_melee_bot();
        Roster rb{}, rr{};
        e.run_snake_draft(cd, am, 0, false, 0, rb, rr);
        assert((int)e.draft_log.size() == 51);
        assert(e.draft_log[0].team == 0 && e.draft_log[0].picks.size() == 1);
        assert(e.draft_log[1].team == 1 && e.draft_log[1].picks.size() == 2);
        assert(e.draft_log[2].team == 0 && e.draft_log[2].picks.size() == 2);
        assert(e.draft_log[49].team == 1 && e.draft_log[49].picks.size() == 2);
        assert(e.draft_log[50].team == 0 && e.draft_log[50].picks.size() == 1);
        int sb = 0, sr = 0;
        for (int c = 0; c < 5; ++c) { sb += rb.counts[c]; sr += rr.counts[c]; }
        assert(sb == 50 && sr == 50);
        assert(rr.counts[(int)UnitClass::MELEE] == 50);
        // CounterDraft should have reacted to AllMelee by loading up on Fire Melt + Ice + Water!
        assert(rb.counts[(int)UnitClass::FIRE] >= 14 && rb.counts[(int)UnitClass::ICE] >= 10 && rb.counts[(int)UnitClass::WATER] >= 9);
        std::cout << "[PASS] Test 5: Snake Draft 1-2-2-...-2-1 (51 turns, 50v50) & Dynamic Counter-Draft Verified\n";
    }

    // Test 6: Windows Job Object Hard Memory Limit Enforcement (64 MB cap blocks 128 MB allocation!)
#ifdef _WIN32
    {
        HANDLE hJob = CreateJobObjectA(nullptr, nullptr);
        assert(hJob != nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_JOB_MEMORY | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        jeli.ProcessMemoryLimit = 64ULL * 1024ULL * 1024ULL;
        jeli.JobMemoryLimit     = 64ULL * 1024ULL * 1024ULL;
        assert(SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli)));

        STARTUPINFOA si{}; si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::string cmd = std::string("\"") + self_exe_path + "\" --test-oom";
        BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
        assert(ok);
        assert(AssignProcessToJobObject(hJob, pi.hProcess));
        ResumeThread(pi.hThread);
        WaitForSingleObject(pi.hProcess, 5000);
        DWORD exit_code = 0;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        CloseHandle(hJob);
        assert(exit_code == 42); // 42 = std::bad_alloc cleanly caught because Job Object blocked >64MB!
        std::cout << "[PASS] Test 6: Windows Job Object Memory Cap Hard-Blocked 128MB Allocation under 64MB Limit\n";
    }
#endif

    // Test 7: Exact 0.3s (3-Tick) Opponent Observation Delay vs Real-Time Self State!
    {
        Engine e;
        Roster r{{50, 0, 0, 0, 0}};
        e.init(0, 7, r, r);
        e.units[0].pos  = {20.f, 60.f};
        e.units[50].pos = {28.f, 60.f};
        e.rebuild_networks_and_vision();
        std::vector<float> enemy_x_hist;
        enemy_x_hist.push_back(e.units[50].pos.x); // tick 0
        for (int t = 1; t <= 6; ++t) {
            e.step({}, {{50, CmdType::MOVE, 1.f, 0.f}});
            enemy_x_hist.push_back(e.units[50].pos.x);
            if (t >= 3) {
                auto obs_b = e.build_obs(0);
                assert(std::abs(obs_b.my_units[0].pos.x - 20.f) < 0.01f);
                float seen_x = -1.f;
                for (const auto& s : obs_b.my_units[0].visible_enemies)
                    if (s.unit_id == 50) seen_x = s.pos.x;
                assert(std::abs(seen_x - enemy_x_hist[t - 3]) < 0.02f);
                assert(std::abs(seen_x - enemy_x_hist[t]) > 1.0f);
            }
        }
        std::cout << "[PASS] Test 7: Exact 0.3s (3-Tick) Opponent Observation Delay vs Real-Time Own State\n";
    }

    // Test 8: Reworked WATER Skill (0.1s channel -> Hidden-Direction Sprayer -> 0.5s Delayed Blast -> Disappear & 3.0s CD!)
    {
        Engine e;
        Roster rb{{0, 0, 0, 0, 50}}, rr{{50, 0, 0, 0, 0}};
        e.init(0, 8, rb, rr);
        Unit& w = e.units[0];
        Unit& enemy = e.units[50];
        w.pos = {20.f, 60.f};
        enemy.pos = {26.f, 60.f}; // 6u directly east (+1, 0)
        float hp0 = enemy.hp;

        // Tick 1: WATER starts stationary 0.1s channel aiming EAST (+1, 0)
        e.step({{0, CmdType::ATTACK, 1.f, 0.f, 28.f, 60.f}}, {});
        assert(w.water_channel_ticks == 1 && e.sprayers.empty());

        // Tick 2: 0.1s channel finishes -> Sprayer spawns at (20,60), CD = 30 (3.0s), fuse = 5 remaining!
        e.step({}, {});
        assert(w.water_channel_ticks == 0 && e.sprayers.size() == 1);
        assert(std::abs(w.atk_cd - 30.f) < 0.01f);
        assert(e.sprayers[0].fuse_ticks == 5);
        // Own team sees sprayer immediately WITH direction (dir_known=true, dx≈1)!
        auto obs_own = e.build_obs(0);
        assert(obs_own.sprayers.size() == 1 && obs_own.sprayers[0].dir_known && obs_own.sprayers[0].dx > 0.9f);
        // Opponent does NOT see it yet at Tick 2 (0.3s delay!)
        auto obs_opp_early = e.build_obs(1);
        assert(obs_opp_early.sprayers.empty());

        // Advance 3 ticks (Ticks 3, 4, 5): Opponent now sees sprayer (0.3s after Tick 2), BUT direction is HIDDEN!
        e.step({}, {}); // Tick 3 (fuse 4)
        e.step({}, {}); // Tick 4 (fuse 3)
        e.step({}, {}); // Tick 5 (fuse 2)
        auto obs_opp = e.build_obs(1);
        assert(obs_opp.sprayers.size() == 1);
        assert(!obs_opp.sprayers[0].dir_known && obs_opp.sprayers[0].dx == 0.f && obs_opp.sprayers[0].dy == 0.f);
        assert(std::abs(enemy.hp - hp0) < 0.01f);

        // Advance 2 more ticks (Tick 6 fuse=1, Tick 7 fuse=0 -> ERUPTS exactly 0.5s after placement at Tick 2!)
        e.step({}, {}); // Tick 6 (fuse 1)
        assert(e.sprayers.size() == 1 && std::abs(enemy.hp - hp0) < 0.01f);
        e.step({}, {}); // Tick 7 -> FIRES & DISAPPEARS!
        assert(e.sprayers.empty());
        assert(std::abs((hp0 - enemy.hp) - 17.f) < 0.01f);
        assert(enemy.aura == Element::WATER && enemy.slow_timer == 25);
        assert(enemy.pos.x > 27.2f); // 1.4u hydro knockback!
        std::cout << "[PASS] Test 8: WATER 0.1s Channel -> Hidden-Direction Sprayer -> 0.5s Delayed Blast -> Disappear & 3.0s CD\n";
    }

    for (int n=0; n<=50; ++n) {
        Engine e;
        e.init(0, 9, Roster{{0,n,50-n,0,0}}, Roster{{0,50-n,0,n,0}});
        for (auto& u : e.units) {
            assert(u.hp == get_spec(u.cls).hp && u.hp == u.max_hp);
            e.deal_damage(u,20.f,Element::NONE,u.team==0?50:0);
            assert(u.hp == u.max_hp - 20.f);
        }
        auto& t=e.units[50]; t.pos={20.f,40.f};
        e.apply_knockback(t,{1.f,0.f},4.5f,0);
        assert(std::abs(t.pos.x-24.5f)<.05f);
    }
    std::cout << "[PASS] Test 9: Fixed stats across all 51 melee counts\n";
    std::cout << "=== ALL 9 SELF-TESTS PASSED! ===\n";
    return 0;
}

// ============================================================================
// Full 6-Archetype BO2 Balance Benchmark (Explicitly Testing AllMelee & AllRanged!)
// ============================================================================
int run_benchmark() {
    auto t0 = std::chrono::steady_clock::now();
    std::vector<std::unique_ptr<IBot>> bots;
    bots.push_back(std::make_unique<ArchetypeBot>(make_balanced_bot()));
    bots.push_back(std::make_unique<ArchetypeBot>(make_vanguard_bot()));
    bots.push_back(std::make_unique<ArchetypeBot>(make_melt_bot()));
    bots.push_back(std::make_unique<CounterDraftBot>(make_counter_draft_bot()));
    bots.push_back(std::make_unique<ArchetypeBot>(make_all_melee_bot()));
    bots.push_back(std::make_unique<ArchetypeBot>(make_all_ranged_bot()));

    const int N = (int)bots.size();
    std::vector<int> wins(N, 0), losses(N, 0), draws(N, 0);
    std::vector<std::vector<int>> h2h(N, std::vector<int>(N, 0));
    TeamStats agg{};
    int total_games = 0, total_ticks = 0;

    for (int m = 0; m < 3; ++m) {
        for (int a = 0; a < N; ++a) {
            for (int b = a + 1; b < N; ++b) {
                for (int rep = 0; rep < 2; ++rep) {
                    for (int swap = 0; swap < 2; ++swap) {
                        Engine eng;
                        uint32_t s = (uint32_t)(2000 + m * 100 + a * 17 + b * 7 + rep * 31);
                        MatchResult r = eng.run_match(*bots[a], *bots[b], m, s, swap == 1, false);
                        total_games++;
                        total_ticks += r.ticks;
                        if (r.winner == 0) { wins[a]++; losses[b]++; h2h[a][b]++; }
                        else if (r.winner == 1) { wins[b]++; losses[a]++; h2h[b][a]++; }
                        else { draws[a]++; draws[b]++; }
                        for (int k = 0; k < 2; ++k) {
                            agg.total_damage += r.stats[k].total_damage;
                            agg.kills += r.stats[k].kills;
                            agg.cliff_kills += r.stats[k].cliff_kills;
                            agg.melt_procs += r.stats[k].melt_procs;
                            agg.vap_procs += r.stats[k].vap_procs;
                            agg.freeze_procs += r.stats[k].freeze_procs;
                            agg.dashes_used += r.stats[k].dashes_used;
                            agg.free_second_dashes += r.stats[k].free_second_dashes;
                            agg.pushes_used += r.stats[k].pushes_used;
                            agg.push_hits += r.stats[k].push_hits;
                            agg.towers_built += r.stats[k].towers_built;
                            agg.towers_destroyed += r.stats[k].towers_destroyed;
                            agg.net_breaks_caused += r.stats[k].net_breaks_caused;
                            agg.sprayers_placed += r.stats[k].sprayers_placed;
                            agg.sprayer_hits += r.stats[k].sprayer_hits;
                            for (int c = 0; c < 5; ++c) {
                                agg.dmg_by_class[c] += r.stats[k].dmg_by_class[c];
                                agg.kills_by_class[c] += r.stats[k].kills_by_class[c];
                            }
                        }
                    }
                }
            }
        }
    }
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::cout << "\n================ C++20 SNAKE-DRAFT BALANCE BENCHMARK (" << total_games
              << " full 50v50 games in " << std::fixed << std::setprecision(1) << ms << " ms!) ================\n";
    std::vector<double> wrs(N, 0.0);
    for (int i = 0; i < N; ++i) {
        wrs[i] = 100.0 * (wins[i] + 0.5 * draws[i]) / std::max(1, wins[i] + losses[i] + draws[i]);
        std::cout << "  " << std::left << std::setw(24) << bots[i]->name()
                  << " | " << std::right << std::setw(2) << wins[i] << "W-"
                  << std::setw(2) << draws[i] << "D-" << std::setw(2) << losses[i] << "L"
                  << " | WR=" << std::setw(5) << wrs[i] << "%\n";
    }
    std::cout << "\nHead-to-head wins (row beats column, 12 games per pair)\n";
    for (int i=0; i<N; ++i) {
        std::cout << "  " << std::left << std::setw(26) << bots[i]->name() << std::right;
        for (int j=0; j<N; ++j) std::cout << std::setw(4) << h2h[i][j];
        std::cout << "\n";
    }
    for (int i=4; i<N; ++i) {
        int mixedWins = 0;
        for (int j=0; j<4; ++j) mixedWins+=h2h[i][j];
        std::cout << "  " << bots[i]->name() << " vs mixed/counter: " << mixedWins << "/48 (" << (100.0*mixedWins/48) << "%)\n";
    }
    double min_mixed = std::min({wrs[0], wrs[1], wrs[2], wrs[3]});
    double max_extreme = std::max(wrs[4], wrs[5]);
    std::cout << "\n--- Extreme-Comp Balance Gate ---\n"
              << "  Lowest Mixed/Counter WR : " << min_mixed << "%\n"
              << "  AllMelee (50M) WR       : " << wrs[4] << "%\n"
              << "  AllRanged (0M/0S) WR    : " << wrs[5] << "%\n"
              << "  GATE STATUS             : " << (max_extreme < min_mixed ? "Both overall scores are below the lowest mixed score." : "NEEDS TUNING!") << "\n";

    std::cout << "\n--- Mechanics Per-Game Averages ---\n";
    double g = (double)total_games;
    std::cout << "  Avg Duration       : " << (total_ticks / g / 10.0) << " s (" << (total_ticks / g) << " ticks)\n"
              << "  Avg Kills/Game     : " << (agg.kills / g) << " | Cliff Kills: " << (agg.cliff_kills / g) << "\n"
              << "  Avg Reactions/Game : Melt=" << (agg.melt_procs / g) << ", Vap=" << (agg.vap_procs / g) << ", Freeze=" << (agg.freeze_procs / g) << "\n"
              << "  Avg Melee Skills   : Dashes=" << (agg.dashes_used / g) << " (2nd Free=" << (agg.free_second_dashes / g)
              << "), Pushes=" << (agg.pushes_used / g) << " (Hits=" << (agg.push_hits / g) << ")\n"
              << "  Avg Towers/Game    : Built=" << (agg.towers_built / g) << ", Destroyed=" << (agg.towers_destroyed / g)
              << ", NetBreaks=" << (agg.net_breaks_caused / g) << "\n"
              << "  Avg Water Sprayers : Placed=" << (agg.sprayers_placed / g) << ", Hits=" << (agg.sprayer_hits / g) << "\n";
    std::cout << "\n--- Total Damage & Kills by Class (across all " << total_games << " games) ---\n";
    for (int c = 0; c < 5; ++c) {
        std::cout << "  " << std::left << std::setw(8) << class_name((UnitClass)c)
                  << ": dmg=" << std::setw(10) << (int)agg.dmg_by_class[c]
                  << " kills=" << agg.kills_by_class[c] << "\n";
    }
    return 0;
}

std::unique_ptr<IBot> make_bot(const std::string& spec, int map_id, bool swap_sides, int first_pick, size_t mem_mb) {
    if (spec == "balanced")  return std::make_unique<ArchetypeBot>(make_balanced_bot());
    if (spec == "vanguard")  return std::make_unique<ArchetypeBot>(make_vanguard_bot());
    if (spec == "melt")      return std::make_unique<ArchetypeBot>(make_melt_bot());
    if (spec == "counter")   return std::make_unique<CounterDraftBot>(make_counter_draft_bot());
    if (spec == "allmelee")  return std::make_unique<ArchetypeBot>(make_all_melee_bot());
    if (spec == "allranged") return std::make_unique<ArchetypeBot>(make_all_ranged_bot());
#ifdef _WIN32
    if (std::filesystem::exists(spec)) return std::make_unique<ProcessBot>(spec, map_id, swap_sides, first_pick, mem_mb, MAX_BOT_THREADS);
#endif
    throw std::runtime_error("Unknown bot spec or missing exe: " + spec);
}

int main(int argc, char** argv) {
    std::string mode = (argc > 1) ? argv[1] : "--self-test";
    if (mode == "--test-oom") {
        // Internal helper for Test 6: try to commit 128 MB under a 64 MB Windows Job Object!
        try {
            std::vector<uint8_t> big(128ULL * 1024ULL * 1024ULL, 1);
            return big[0] == 1 ? 0 : 1; // Should NEVER succeed under 64MB Job Object!
        } catch (const std::bad_alloc&) {
            return 42; // Expected clean OS memory-limit block!
        }
    }
    if (mode == "--self-test") return run_self_tests(argv[0]);
    if (mode == "--bench")     return run_benchmark();
    if (mode == "--match") {
        std::string bspec = (argc > 2) ? argv[2] : "vanguard";
        std::string rspec = (argc > 3) ? argv[3] : "melt";
        int map_id = 0; uint32_t seed = 42; bool swap = false;
        int first_pick = -1;
        size_t mem_mb = BOT_MEMORY_LIMIT_MB;
        std::string replay_out, bname, rname, bchar, rchar;
        for (int i = 4; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--map" && i + 1 < argc) map_id = std::stoi(argv[++i]);
            else if (a == "--seed" && i + 1 < argc) seed = (uint32_t)std::stoul(argv[++i]);
            else if (a == "--swap") swap = true;
            else if (a == "--first" && i + 1 < argc) first_pick = std::stoi(argv[++i]);
            else if (a == "--mem-mb" && i + 1 < argc) mem_mb = (size_t)std::stoull(argv[++i]);
            else if (a == "--replay" && i + 1 < argc) replay_out = argv[++i];
            else if (a == "--blue-name" && i + 1 < argc) bname = argv[++i];
            else if (a == "--red-name" && i + 1 < argc) rname = argv[++i];
            else if (a == "--blue-char" && i + 1 < argc) bchar = argv[++i];
            else if (a == "--red-char" && i + 1 < argc) rchar = argv[++i];
        }
        int fp = (first_pick >= 0) ? first_pick : (swap ? 1 : 0);
        auto b = make_bot(bspec, map_id, swap, fp, mem_mb);
        auto r = make_bot(rspec, map_id, swap, fp, mem_mb);
        Engine eng;
        eng.blue_char = bchar;
        eng.red_char  = rchar;
        auto t0 = std::chrono::steady_clock::now();
        MatchResult res = eng.run_match(*b, *r, map_id, seed, swap, !replay_out.empty(), fp, bname, rname);
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "Match [" << eng.map.name << " seed=" << seed << " first=" << (fp == 0 ? "Blue" : "Red") << "] "
                  << eng.blue_name << " (Blue) vs " << eng.red_name << " (Red)\n"
                  << "  Draft  : Blue[" << eng.rosters[0].counts[0] << "," << eng.rosters[0].counts[1] << ","
                  << eng.rosters[0].counts[2] << "," << eng.rosters[0].counts[3] << "," << eng.rosters[0].counts[4]
                  << "] vs Red[" << eng.rosters[1].counts[0] << "," << eng.rosters[1].counts[1] << ","
                  << eng.rosters[1].counts[2] << "," << eng.rosters[1].counts[3] << "," << eng.rosters[1].counts[4] << "]\n"
                  << "  Winner : " << (res.winner == 0 ? eng.blue_name : (res.winner == 1 ? eng.red_name : "DRAW"))
                  << " (" << res.reason << ") in " << res.ticks << " ticks (" << (res.ticks / 10.0) << "s) | sim=" << ms << "ms\n"
                  << "  Alive  : Blue " << res.alive_blue << " vs Red " << res.alive_red
                  << " | CliffKills: " << res.stats[0].cliff_kills << "-" << res.stats[1].cliff_kills
                  << " | Melts: " << res.stats[0].melt_procs << "-" << res.stats[1].melt_procs
                  << " | Dashes: " << res.stats[0].dashes_used << "-" << res.stats[1].dashes_used
                  << " | Pushes: " << res.stats[0].pushes_used << "-" << res.stats[1].pushes_used << "\n";
#ifdef _WIN32
        if (auto* pb = dynamic_cast<ProcessBot*>(b.get())) {
            std::cout << "  Blue Sandbox: peak_threads=" << pb->peak_threads << "/" << MAX_BOT_THREADS
                      << ", peak_mem=" << std::fixed << std::setprecision(1) << pb->peak_mem_mb << "/" << mem_mb << " MB\n";
        }
        if (auto* pr = dynamic_cast<ProcessBot*>(r.get())) {
            std::cout << "  Red  Sandbox: peak_threads=" << pr->peak_threads << "/" << MAX_BOT_THREADS
                      << ", peak_mem=" << std::fixed << std::setprecision(1) << pr->peak_mem_mb << "/" << mem_mb << " MB\n";
        }
#endif
        if (!replay_out.empty()) {
            eng.save_replay_json(replay_out);
            std::cout << "  Saved replay -> " << replay_out << "\n";
        }
        return 0;
    }
    std::cout << "Usage:\n"
              << "  elemwar_engine --self-test\n"
              << "  elemwar_engine --bench\n"
              << "  elemwar_engine --match <blue|bot.exe> <red|bot.exe> [--map 0..2] [--seed 42] [--swap] [--first 0|1] [--mem-mb 512] [--blue-name N] [--red-name N] [--blue-char C] [--red-char C] [--replay out.json]\n";
    return 0;
}
