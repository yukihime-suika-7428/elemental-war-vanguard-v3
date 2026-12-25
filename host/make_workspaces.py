"""
Generate clean, spoiler-free 90-minute contestant workspaces under players/<name>/.
NEVER copies host/hidden_maps.hpp, host/elemwar_host_engine.exe, or sparring source code!
Usage:
  python host/make_workspaces.py                 # build all 12 default contestants
  python host/make_workspaces.py extra1 extra2   # build specific contestant workspace(s)
"""
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TPL = ROOT / "workspace_template"
PLAYERS_DIR = ROOT / "players"

DEFAULT_PLAYERS = [
    "astra",
    "CLM5_4",
    "deepseekv4_1flash",
    "doubao",
    "gptsol",
    "grok4_7",
    "helium",
    "hy4flash",
    "hydrogen",
    "kimi3_1pro",
    "miniMaxM4",
    "neon",
]


def make_workspace(player: str):
    dst = PLAYERS_DIR / player
    if not player or Path(player).name != player or player in (".",".."):
        raise ValueError("Expected a single player name")
    if dst.exists():
        print(f"  [KEEP] Existing workspace -> {dst}")
        return
    (dst / "include").mkdir(parents=True, exist_ok=True)
    (dst / "engine").mkdir(parents=True, exist_ok=True)
    (dst / "sparring").mkdir(parents=True, exist_ok=True)

    # 1. Core contestant docs, clock, notes & starter code
    for f in ("PROMPT.md", "notes.md", "clock.py", "bot.cpp", "build_bot.bat"):
        shutil.copy2(TPL / f, dst / f)
    shutil.copy2(ROOT / "RULES.md", dst / "RULES.md")
    shutil.copy2(ROOT / "config.json", dst / "config.json")

    # 2. Public C++20 headers ONLY (no hidden maps!)
    shutil.copy2(ROOT / "src" / "common.hpp", dst / "include" / "common.hpp")
    shutil.copy2(ROOT / "src" / "bot_sdk.hpp", dst / "include" / "bot_sdk.hpp")

    # 3. Public judge binary + 3-tier compiled sparring binaries (NO hidden judge, NO sparring source!)
    shutil.copy2(ROOT / "build" / "elemwar_engine.exe", dst / "engine" / "elemwar_engine.exe")
    for tier in ("sparring_weak.exe", "sparring_medium.exe", "sparring_strong.exe"):
        shutil.copy2(ROOT / "build" / tier, dst / "sparring" / tier)

    # 4. Player identity marker for clock.py
    (dst / ".player").write_text(player + "\n", encoding="utf-8")
    print(f"  [OK] Created workspace -> {dst}")


def main():
    targets = sys.argv[1:] if len(sys.argv) > 1 else DEFAULT_PLAYERS
    PLAYERS_DIR.mkdir(parents=True, exist_ok=True)
    print(f"Generating {len(targets)} spoiler-free contestant workspaces (90m limit, >=30m min)...")
    for p in targets:
        make_workspace(p)
    print(f"[DONE] All {len(targets)} workspaces ready under {PLAYERS_DIR}")


if __name__ == "__main__":
    main()
