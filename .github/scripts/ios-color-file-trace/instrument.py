# SPDX-License-Identifier: GPL-2.0-or-later
"""Trace UIKit and ImGui routing of the unchanged Color Test save and cold-relaunch checks."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("checkout", type=Path)
parser.add_argument("expected_revision")
parser.add_argument("receipt", type=Path)
parser.add_argument("--apply-disposable-checkout", action="store_true")
args = parser.parse_args()
root = args.checkout.resolve()
assert subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip() == args.expected_revision
if args.apply_disposable_checkout:
    assert not subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=no"], cwd=root, text=True).strip()

edits = {
    "shell/apple/emulator-ios/emulator/EmulatorView.mm": [
        ('#import "EmulatorView.h"', '#import "EmulatorView.h"\n#include "ui/ios_cold_tap_file.h"'),
        ("\t[super touchesBegan:touches withEvent:event];",
         '\tColdTapTrace::record("UIKit began timestamp=%f", touch.timestamp);\n\t[super touchesBegan:touches withEvent:event];'),
        ("\t[super touchesEnded:touches withEvent:event];",
         '\tColdTapTrace::record("UIKit ended timestamp=%f", touch.timestamp);\n\t[super touchesEnded:touches withEvent:event];'),
        ("\t[super touchesCancelled:touches withEvent:event];",
         '\tColdTapTrace::record("UIKit cancelled");\n\t[super touchesCancelled:touches withEvent:event];'),
    ],
    "shell/apple/emulator-ios/emulator/PadViewController.mm": [
        ('#import "PadViewController.h"', '#import "PadViewController.h"\n#include "ui/ios_cold_tap_file.h"'),
        ("\tvgamepad::ControlId control = vgamepad::hitTest(point.x, point.y);\n\t\tif (joyTouch == nil",
         "\tvgamepad::ControlId control = vgamepad::hitTest(point.x, point.y);\n"
         '\t\tColdTapTrace::record("Pad hit control=%d x=%.1f y=%.1f", (int)control, point.x, point.y);\n\t\tif (joyTouch == nil'),
        *[
            (f"\tif (forwardEvent)\n\t\t[super touches{phase}:touches withEvent:event];",
             f'\tColdTapTrace::record("Pad {phase} forward=%d", (int)forwardEvent);\n'
             f"\tif (forwardEvent)\n\t\t[super touches{phase}:touches withEvent:event];")
            for phase in ("Began", "Ended", "Cancelled")
        ],
    ],
    "core/ui/ios_ui_touch_edges.h": [
        ("#include <cfloat>", '#include <cfloat>\n#include "ios_cold_tap_file.h"'),
        ("\t\tif (active)\n\t\t\tedges.push_back({position, pressed});",
         '''		ColdTapTrace::record("queue record active=%d pressed=%d x=%.1f y=%.1f",
			   (int)active, (int)pressed, position.x, position.y);
		if (active)
			edges.push_back({position, pressed});'''),
        ("\t\t\tio.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);",
         '''			ColdTapTrace::record("queue submit pressed=%d inside=%d x=%.1f y=%.1f w=%.1f h=%.1f",
				   (int)edge.pressed, (int)inDisplay, position.x, position.y, displaySize.x, displaySize.y);
			io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);'''),
    ],
    "core/ui/gui.cpp": [
        ("\tconst bool changed = ((mouseButtons & (1 << button)) != 0) != pressed;",
         "\tconst bool changed = ((mouseButtons & (1 << button)) != 0) != pressed;\n"
         '\tColdTapTrace::record("frontend button=%d pressed=%d touch=%d changed=%d",'
         " button, (int)pressed, (int)touchscreen, (int)changed);"),
        ('\t\tiosUiTouchEdges.submit(io, io.DisplaySize);',
         '        static ImVec2 previousPosition(-FLT_MAX, -FLT_MAX);\n        static bool previousPressed = false;\n        if (previousPressed != pointerPressed || previousPosition.x != pointerPosition.x\n                || previousPosition.y != pointerPosition.y)\n        {\n            ColdTapTrace::record("frame=%d gui=%d snapshot pressed=%d x=%.1f y=%.1f display=%.1f,%.1f",\n                ImGui::GetFrameCount(), (int)gui_state, (int)pointerPressed,\n                pointerPosition.x, pointerPosition.y, io.DisplaySize.x, io.DisplaySize.y);\n            previousPosition = pointerPosition;\n            previousPressed = pointerPressed;\n        }\n        iosUiTouchEdges.submit(io, io.DisplaySize);'),
    ],
    "core/ui/gui_menu.cpp": [
        ('#include "gui_menu.h"',
         '#include "gui_menu.h"\n#include "ios_cold_tap_file.h"'),
        ('\tif (ImGui::BeginMenu(T("File")))',
         '    const bool fileOpen = ImGui::BeginMenu(T("File"));\n    static int previous = -1;\n    const int state = (int)fileOpen | ((int)ImGui::IsMouseDown(ImGuiMouseButton_Left) << 1);\n    if (state != previous)\n    {\n        const ImVec2 pointer = ImGui::GetMousePos();\n        ColdTapTrace::record("File frame=%d gui=%d open=%d down=%d x=%.1f y=%.1f",\n            ImGui::GetFrameCount(), (int)gui_state, (int)fileOpen, state >> 1, pointer.x, pointer.y);\n        previous = state;\n    }\n    if (fileOpen)'),
    ],
}
receipt = {"source_revision": args.expected_revision, "sources": {}}
rewrites = {}
for name, replacements in edits.items():
    original = subprocess.check_output(["git", "show", "HEAD:" + name], cwd=root)
    text = original.decode()
    for anchor, change in replacements:
        assert text.count(anchor) == 1, name
        text = text.replace(anchor, change)
    encoded = text.encode()
    receipt["sources"][name] = {"original": hashlib.sha256(original).hexdigest(),
                                "traced": hashlib.sha256(encoded).hexdigest()}
    rewrites[name] = encoded
header_path = "core/ui/ios_cold_tap_file.h"
assert not (root / header_path).exists()
header = Path(__file__).with_name("trace-file.h").read_bytes()
receipt["sources"][header_path] = {"original": None, "traced": hashlib.sha256(header).hexdigest()}
rewrites[header_path] = header
if args.apply_disposable_checkout:
    for path, content in rewrites.items():
        (root / path).write_bytes(content)
args.receipt.write_text(json.dumps(receipt, indent=2) + "\n")
