"""Run syntax and dispatch regression checks against the built Windows tool under Wine."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
PROFILE = sys.argv[1] if len(sys.argv) > 1 else "release"
if PROFILE not in ("release", "debug", "noopt") or len(sys.argv) > 2:
    raise SystemExit("usage: test-windows-cli.py [release|debug|noopt]")
EXE = ROOT / "out/windows" / PROFILE / "console/EfiDSEFix.exe"
if not EXE.is_file() or not shutil.which("wine"):
    raise SystemExit("build the Windows image and install Wine before running this test")

(ROOT / ".local").mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(prefix="windows-cli-", dir=ROOT / ".local") as prefix:
    env = dict(os.environ, WINEPREFIX=prefix, WINEDEBUG="-all",
               WINEDLLOVERRIDES="winemenubuilder.exe=d")
    try:
        for args, expected in (([], 0), (["-h"], 0), (["--help"], 0),
                               (["-vfoo"], 13), (["-hfoo"], 13),
                               (["-c", "1"], 13), (["-e", "123xyz"], 13),
                               (["-e", "100000000"], 13), (["-v", "extra"], 13)):
            result = subprocess.run(["wine", str(EXE), *args], cwd=prefix, env=env,
                                    capture_output=True, timeout=90)
            if result.returncode != expected:
                raise AssertionError(f"{args}: expected {expected}, got {result.returncode}; "
                                     f"stderr: {result.stderr.decode(errors='replace')}")
    finally:
        subprocess.run(["wineserver", "-k"], cwd=prefix, env=env,
                       capture_output=True, timeout=15, check=False)
print("Windows CLI dispatch passed")
