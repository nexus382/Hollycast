# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the single XCTest or an optional capture with a private deadline."""
import os
from pathlib import Path
import signal
import subprocess
import sys

seconds, status_path, *command = sys.argv[1:]
process = subprocess.Popen(command, start_new_session=True)
try:
    status = process.wait(timeout=int(seconds))
except subprocess.TimeoutExpired:
    try:
        os.killpg(process.pid, signal.SIGTERM)
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGKILL)
        process.wait(timeout=5)
    except ProcessLookupError:
        process.wait(timeout=5)
    status = 124
Path(status_path).write_text(f"{status}\n")
sys.exit(status)
