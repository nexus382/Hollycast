# SPDX-License-Identifier: GPL-2.0-or-later
"""Collect at most two app-process breadcrumbs from the known disposable container."""
from pathlib import Path
import json
import os
import re
import stat
import sys

container_tmp, evidence = map(Path, sys.argv[1:])
reports = []
limit = 128 * 256
for source in sorted(container_tmp.glob("hollycast-color-file-*.trace")):
    match = re.fullmatch(r"hollycast-color-file-([1-9][0-9]*)\.trace", source.name)
    if not match:
        continue
    if len(reports) == 2:
        raise ValueError("Expected no more than the two XCTest app launches")
    pid = int(match[1])
    fd = os.open(source, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as stream:
        if not stat.S_ISREG(os.fstat(stream.fileno()).st_mode):
            raise ValueError("Trace is not a regular file")
        raw = stream.read(limit + 1)
    if len(raw) > limit:
        raise ValueError("Trace exceeds byte cap")
    records = raw.splitlines()
    match_lines = [re.fullmatch(rb"([0-9]{3}) pid=([1-9][0-9]*) .+", line) for line in records]
    complete = raw.endswith(b"\n") and 0 < len(records) <= 128 and all(match_lines)
    if complete:
        complete = all(int(found[1]) == number and int(found[2]) == pid
                       for number, found in enumerate(match_lines, start=1))
    reports.append({"pid": pid, "records": len(records), "framing_complete": bool(complete),
                    "record_cap_reached": len(records) == 128})
    (evidence / source.name).write_bytes(raw)
(evidence / "color-file-traces.json").write_text(json.dumps(reports, indent=2) + "\n")
if not reports:
    raise SystemExit("No Color Test trace was written")
