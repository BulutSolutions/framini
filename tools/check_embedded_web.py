"""Fail firmware builds that would ship a stale or incomplete web interface."""
import subprocess
from pathlib import Path

Import("env")

project = Path(env.subst("$PROJECT_DIR"))
try:
    subprocess.run(
        ["node", str(project / "local-web/scripts/build-embedded.mjs"), "--check"],
        cwd=project,
        check=True,
    )
except (OSError, subprocess.CalledProcessError):
    print("Framini web bundle validation failed. Install Node.js 18+ and run:")
    print("  node local-web/scripts/build-embedded.mjs")
    env.Exit(1)
