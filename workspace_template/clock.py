"""Local contest clock (90-minute hard limit, >= 30-minute minimum before submit!),
auto-builder, 3-tier sparring checker (relative-path + ASCII sandbox fallback),
and entry.zip packager for 《元素战争·锋刃》."""
import argparse
import hashlib
import json
import math
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
OPEN, CLOSE = 1800, 5400  # Minimum 30 minutes (1800s) before submit; hard deadline 90 minutes (5400s)!
RESULT = "entry.zip"


def stamp(t):
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(t))


def duration(s):
    m, sec = divmod(math.ceil(max(0, s)), 60)
    return f"{m:02d}:{sec:02d}"


def player_name(root):
    seat = root / ".player"
    return seat.read_text("utf8").strip() if seat.is_file() else "standalone"


def start(root, record):
    if (root / RESULT).exists():
        raise ValueError("已有交卷 entry.zip，不能重新开赛")
    with (root / "clock.json").open("x", encoding="utf8") as f:
        json.dump(record, f, ensure_ascii=False, indent=2)


def read(root):
    data = json.loads((root / "clock.json").read_text(encoding="utf-8-sig"))
    if not math.isfinite(data["start"]):
        raise ValueError("计时记录无效")
    return data


def state(t0, now):
    if now < t0:
        return "等待开始"
    if now < t0 + OPEN:
        return f"迭代开发中（未满最低 30 分钟，还需 {duration(t0 + OPEN - now)} 后可交卷）"
    if now < t0 + CLOSE:
        return "可以交卷"
    return "已截止"


def status(root, data, now):
    t = data["start"]
    submitted = (root / RESULT).is_file()
    phase = "已交卷" if submitted else state(t, now)
    elapsed = math.floor(max(0, now - t))
    rem = max(0, t + CLOSE - now)
    return "\n".join([
        f"{data['player']} | {phase}",
        f"开始 {stamp(t)} | 最早交卷 {stamp(t + OPEN)} | 截止 {stamp(t + CLOSE)}",
        f"已用 {duration(elapsed)} | 剩余 {duration(rem)} | 要求：满 30 分钟可交卷，90 分钟硬截止",
    ])


def allowed(t, now):
    if now < t + OPEN:
        raise ValueError(f"当前仅用时 {duration(now - t)}，未满最低 30 分钟开发要求（还需 {duration(t + OPEN - now)}），请继续打磨算法，拒绝交卷！")
    if now >= t + CLOSE:
        raise ValueError("已超过 90 分钟截止时间，拒绝交卷")


def _run_cmd(cmd, cwd=None, timeout=90):
    try:
        p = subprocess.run(
            cmd, cwd=cwd or ROOT, capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=timeout,
        )
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired:
        return -1, "", f"TIMEOUT after {timeout}s"


def build_bot(root):
    # Use relative batch filename so Chinese parent directories never break cmd.exe parsing!
    rc, out, err = _run_cmd(["cmd", "/c", "build_bot.bat"], cwd=root, timeout=90)
    if rc != 0 or not (root / "bot.exe").is_file():
        raise ValueError("编译 bot.cpp 失败:\n" + (out + "\n" + err).strip()[-800:])
    return True


def _resolve_exec_root(root):
    """Run directly inside workspace using relative paths; if a restricted sandbox rejects
    spawning child processes from a non-ASCII directory (e.g. rc=5), transparently mirror
    binaries to a per-player pure-ASCII temp directory."""
    rc, _, _ = _run_cmd(["engine/elemwar_engine.exe", "--self-test"], cwd=root, timeout=15)
    if rc == 0:
        return root
    safe_name = "".join(ch if ch.isalnum() or ch in ("_", "-") else "_" for ch in player_name(root))
    tmp = Path(tempfile.gettempdir()) / f"elemwar_run_{safe_name}"
    (tmp / "engine").mkdir(parents=True, exist_ok=True)
    (tmp / "sparring").mkdir(parents=True, exist_ok=True)
    shutil.copy2(root / "engine" / "elemwar_engine.exe", tmp / "engine" / "elemwar_engine.exe")
    if (root / "bot.exe").is_file():
        shutil.copy2(root / "bot.exe", tmp / "bot.exe")
    for tier in ("sparring_weak.exe", "sparring_medium.exe", "sparring_strong.exe"):
        shutil.copy2(root / "sparring" / tier, tmp / "sparring" / tier)
    return tmp


def run_sparring_check(root):
    if not (root / "bot.exe").is_file():
        build_bot(root)
    exec_root = _resolve_exec_root(root)
    tiers = [
        ("weak",   "sparring/sparring_weak.exe",   0),
        ("medium", "sparring/sparring_medium.exe", 1),
        ("strong", "sparring/sparring_strong.exe", 2),
    ]
    summary = {}
    print("\n================ 三档陪练快速验证 (Maps 0/1/2) ================")
    for label, opp_rel, mid in tiers:
        rc, out, err = _run_cmd(
            ["engine/elemwar_engine.exe", "--match", "bot.exe", opp_rel, "--map", str(mid), "--seed", "42"],
            cwd=exec_root, timeout=60,
        )
        win = "Winner : bot " in out
        summary[label] = {"rc": rc, "win": win, "map": mid}
        tag = "WIN " if (rc == 0 and win) else ("LOSS" if rc == 0 else "ERR ")
        line = ""
        for ln in out.splitlines():
            if "Alive" in ln or "Sandbox" in ln:
                line += " | " + ln.strip()
        print(f"  [vs {label:6s} map={mid}] {tag}{line}")
        if rc != 0:
            print("    stderr:", err.strip()[:240])
    print("==============================================================\n")
    return summary


def check_notes_filled(root):
    p = root / "notes.md"
    if not p.is_file():
        return False, "缺少 notes.md（必须填写赛前宣言与含时间线的迭代过程）"
    txt = p.read_text(encoding="utf-8", errors="replace")
    if "<!-- 请在此写下一句你的赛前宣言" in txt:
        return False, "notes.md 中尚未填写「赛前宣言」，请补充后再交卷"
    if txt.count("<!-- 填写") >= 4:
        return False, "notes.md 中「开发迭代过程（含时间线）」尚未填写完整，请记录迭代时间线后再交卷"
    return True, "OK"


def submit(root, data):
    allowed(data["start"], time.time())
    if not (root / "bot.cpp").is_file():
        raise ValueError("缺少 bot.cpp，拒绝交卷")
    ok_notes, notes_msg = check_notes_filled(root)
    if not ok_notes:
        raise ValueError(notes_msg)
    build_bot(root)
    sp = run_sparring_check(root)
    if sp["weak"]["rc"] != 0:
        raise ValueError("bot.exe 运行冒烟测试失败（进程崩溃或超时），请修复后再交卷")

    files = {}
    for fname in ("bot.cpp", "bot.exe", "notes.md"):
        p = root / fname
        if p.is_file():
            files[fname] = p.read_bytes()

    submitted_ts = time.time()
    allowed(data["start"], submitted_ts)
    receipt = dict(
        data,
        submitted=submitted_ts,
        elapsed_sec=round(submitted_ts - data["start"], 2),
        sparring_check=sp,
        sha256={k: hashlib.sha256(v).hexdigest() for k, v in files.items()},
    )
    target = root / RESULT
    with target.open("xb") as stream:
        try:
            with zipfile.ZipFile(stream, "w", zipfile.ZIP_DEFLATED) as z:
                for k, v in files.items():
                    z.writestr(k, v)
                z.writestr("receipt.json", json.dumps(receipt, ensure_ascii=False, indent=2))
        except BaseException:
            stream.close()
            target.unlink(missing_ok=True)
            raise
    return receipt


def main():
    p = argparse.ArgumentParser()
    p.add_argument("command", choices=["start", "status", "check", "submit"], nargs="?", default="status")
    args = p.parse_args()

    if args.command == "start":
        start(ROOT, {"player": player_name(ROOT), "start": time.time(), "mode": "official_90m", "open_sec": OPEN, "close_sec": CLOSE})
    if args.command == "check":
        build_bot(ROOT)
        run_sparring_check(ROOT)
        ok_n, msg_n = check_notes_filled(ROOT)
        print(f"notes.md（赛前宣言+迭代时间线）状态: {msg_n}")
        if (ROOT / "clock.json").exists():
            print(status(ROOT, read(ROOT), time.time()))
        return
    if not (ROOT / "clock.json").exists():
        if args.command == "submit":
            raise ValueError("尚未开赛，请先执行 python clock.py start")
        print("尚未开赛。请先执行 python clock.py start 开始 90 分钟计时（满 30 分钟后才可交卷）。")
        return
    data = read(ROOT)
    if args.command == "submit":
        rec = submit(ROOT, data)
        print("交卷成功!", RESULT, stamp(rec["submitted"]))
    print(status(ROOT, data, time.time()))


if __name__ == "__main__":
    for stream in (sys.stdout, sys.stderr):
        if not stream.isatty():
            try:
                stream.reconfigure(encoding="utf8")
            except Exception:
                pass
    try:
        main()
    except Exception as e:
        print("ERROR:", e, file=sys.stderr)
        sys.exit(1)
