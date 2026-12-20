"""Start an isolated firmware-only fixture and run fresh-browser regressions."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import time
from urllib.error import URLError
from urllib.request import urlopen

root = Path(__file__).resolve().parents[1]
with socket.socket() as listener:
    listener.bind(("127.0.0.1", 0))
    port = listener.getsockname()[1]
url = f"http://127.0.0.1:{port}"
environment = {**os.environ, "PORT": str(port), "FRAMINI_TEST_URL": url}
server = subprocess.Popen(["node", "tests/ui-server.mjs"], cwd=root, env=environment)
try:
    deadline = time.monotonic() + 10
    while True:
        if server.poll() is not None:
            raise RuntimeError("Web fixture exited before becoming ready")
        try:
            with urlopen(url, timeout=0.5) as response:
                if response.status == 200:
                    break
        except (URLError, TimeoutError):
            pass
        if time.monotonic() > deadline:
            raise RuntimeError("Web fixture did not become ready")
        time.sleep(0.1)
    result = subprocess.run([sys.executable, "tests/web-ui.test.py", *sys.argv[1:]], cwd=root, env=environment)
finally:
    server.terminate()
    try:
        server.wait(timeout=5)
    except subprocess.TimeoutExpired:
        server.kill()
        server.wait()
sys.exit(result.returncode)
