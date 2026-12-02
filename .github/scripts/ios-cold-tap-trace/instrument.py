# SPDX-License-Identifier: GPL-2.0-or-later
"""Trace the actual UIKit and ImGui routing of the existing one-tap checklist test."""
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
        ("\t[super touchesBegan:touches withEvent:event];",
         '\tNSLog(@"HCTAP UIKit began timestamp=%f", touch.timestamp);\n\t[super touchesBegan:touches withEvent:event];'),
        ("\t[super touchesEnded:touches withEvent:event];",
         '\tNSLog(@"HCTAP UIKit ended timestamp=%f", touch.timestamp);\n\t[super touchesEnded:touches withEvent:event];'),
        ("\t[super touchesCancelled:touches withEvent:event];",
         '\tNSLog(@"HCTAP UIKit cancelled");\n\t[super touchesCancelled:touches withEvent:event];'),
    ],
    "shell/apple/emulator-ios/emulator/PadViewController.mm": [
        ("\tvgamepad::ControlId control = vgamepad::hitTest(point.x, point.y);\n\t\tif (joyTouch == nil",
         "\tvgamepad::ControlId control = vgamepad::hitTest(point.x, point.y);\n"
         '\tNSLog(@"HCTAP Pad hit control=%d x=%.1f y=%.1f", (int)control, point.x, point.y);\n\t\tif (joyTouch == nil'),
        *[
            (f"\tif (forwardEvent)\n\t\t[super touches{phase}:touches withEvent:event];",
             f'\tNSLog(@"HCTAP Pad {phase} forward=%d", (int)forwardEvent);\n'
             f"\tif (forwardEvent)\n\t\t[super touches{phase}:touches withEvent:event];")
            for phase in ("Began", "Ended", "Cancelled")
        ],
    ],
    "core/ui/ios_ui_touch_edges.h": [
        ("#include <cfloat>", "#include <cfloat>\n#include <os/log.h>"),
        ("\t\tif (active)\n\t\t\tedges.push_back({position, pressed});",
         '''        os_log(OS_LOG_DEFAULT, "HCTAP queue record active=%{public}d pressed=%{public}d x=%{public}.1f y=%{public}.1f",
               (int)active, (int)pressed, position.x, position.y);
        if (active)
            edges.push_back({position, pressed});'''),
        ("\t\t\tio.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);",
         '''            os_log(OS_LOG_DEFAULT, "HCTAP queue submit pressed=%{public}d inside=%{public}d x=%{public}.1f y=%{public}.1f w=%{public}.1f h=%{public}.1f",
                   (int)edge.pressed, (int)inDisplay, position.x, position.y, displaySize.x, displaySize.y);
            io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);'''),
    ],
    "core/ui/gui.cpp": [
        ("\tconst bool changed = ((mouseButtons & (1 << button)) != 0) != pressed;",
         "\tconst bool changed = ((mouseButtons & (1 << button)) != 0) != pressed;\n"
         '\tos_log(OS_LOG_DEFAULT, "HCTAP frontend button=%{public}d pressed=%{public}d touch=%{public}d changed=%{public}d",'
         " button, (int)pressed, (int)touchscreen, (int)changed);"),
        ('\t\tif (ImGui::Button(T("Done"), ImVec2(-FLT_MIN, uiScaled(42.f))))',
         '''#ifdef TARGET_IPHONE
        const bool doneClicked = ImGui::Button(T("Done"), ImVec2(-FLT_MIN, uiScaled(42.f)));
        const bool hovered = ImGui::IsItemHovered();
        const bool active = ImGui::IsItemActive();
        const bool down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        const unsigned observed = (unsigned)hovered | ((unsigned)active << 1) | ((unsigned)down << 2);
        static unsigned previous = 0;
        if (observed != previous || doneClicked)
        {
            const ImVec2 mouse = ImGui::GetMousePos();
            const ImVec2 topLeft = ImGui::GetItemRectMin();
            const ImVec2 bottomRight = ImGui::GetItemRectMax();
            os_log(OS_LOG_DEFAULT,
                   "HCTAP Done frame=%{public}d clicked=%{public}d hovered=%{public}d active=%{public}d down=%{public}d mouse=%{public}.1f,%{public}.1f rect=%{public}.1f,%{public}.1f-%{public}.1f,%{public}.1f",
                   ImGui::GetFrameCount(), (int)doneClicked, (int)hovered, (int)active, (int)down,
                   mouse.x, mouse.y, topLeft.x, topLeft.y, bottomRight.x, bottomRight.y);
        }
        previous = observed;
        if (doneClicked)
#else
        if (ImGui::Button(T("Done"), ImVec2(-FLT_MIN, uiScaled(42.f))))
#endif'''),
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
if args.apply_disposable_checkout:
    for path, content in rewrites.items():
        (root / path).write_bytes(content)
args.receipt.write_text(json.dumps(receipt, indent=2) + "\n")
