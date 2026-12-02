# SPDX-License-Identifier: GPL-2.0-or-later
"""Read only the known app-container breadcrumb; never query a live simulator."""
import json
import os
from pathlib import Path
import re
import stat
import sys

source, evidence = map(Path, sys.argv[1:])
evidence.mkdir(parents=True, exist_ok=True)
report = {"status": "missing", "bytes": 0, "records": 0}
limit = 128 * 256
try:
    fd = os.open(source, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as stream:
        if not stat.S_ISREG(os.fstat(stream.fileno()).st_mode):
            raise ValueError("trace is not a regular file")
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise ValueError("trace exceeds byte cap")
    (evidence / "tap-events.txt").write_bytes(data)
    lines = data.splitlines()
    matches = [re.fullmatch(rb"([0-9]{3}) pid=([1-9][0-9]*) .+", line) for line in lines]
    complete = data.endswith(b"\n") and len(lines) <= 128 and all(matches)
    if complete:
        complete = ([int(match[1]) for match in matches] == list(range(1, len(lines) + 1))
                    and len({match[2] for match in matches}) == 1)
    report.update(status="complete" if complete else "partial", bytes=len(data), records=len(lines))
    if complete:
        pid = int(matches[0][2])
        report["pid"] = pid
        launch = evidence / "launch.txt"
        if launch.is_file():
            expected = re.search(r": ([0-9]+)\s*$", launch.read_text())
            report["launch_pid_matches"] = expected is not None and pid == int(expected[1])
except FileNotFoundError:
    pass
except (OSError, ValueError) as error:
    report.update(status="unreadable", error=str(error))
(evidence / "tap-events-status.json").write_text(json.dumps(report, indent=2) + "\n")
