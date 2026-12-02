# SPDX-License-Identifier: GPL-2.0-or-later
"""Extend an already verified disposable replay overlay for only the seed build."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys

repo, overlay, destination = map(Path, sys.argv[1:])
record = json.loads(overlay.read_text())
assert subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=repo, text=True).strip() == record["revision"]
guard = '#if defined(__APPLE__) && !defined(TARGET_IPHONE)\n'
header_path = "core/fps-parity-native-seed.h"
header = Path(__file__).with_name("native-seed-hook.h").read_bytes()
edits = {
    "core/emulator.cpp": (
        "\tfps_parity::vblank(sh4_sched_now64(),",
        guard + "\tnative_gravity_seed::vblank(kcode[0], DC_BTN_A, DC_BTN_START);\n#endif\n",
    ),
    "core/nullDC.cpp": (
        "\t\tfps_parity::stateLoaded(filename,",
        guard + "\t\tnative_gravity_seed::loaded(filename);\n#endif\n",
    ),
    "core/ui/mainui.cpp": (
        "\t\tconst bool rendered = mainui_rend_frame();",
        guard + """        if (native_gravity_seed::directory() != nullptr)
        {
            const char *disc = std::getenv("HOLLYCAST_NATIVE_GRAVITY_SEED_DISC");
            const bool ready = disc != nullptr && settings.content.path == disc && !gui_is_open()
                && config::Sh4Clock == 200 && config::DSPEnabled && config::ThreadedRendering
                && config::RendererType == RenderType::Metal && Emulator::usesSh4Recompiler();
            if (native_gravity_seed::command(settings.content.gameId, ready,
                    [] { gui_saveState(0, true); }, [] { gui_loadState(0); }))
                break;
        }
#endif
""",
    ),
    "core/rend/metal/metal_context.mm": (
        "\t\tif (gameFrame && impl->lastFrame && fps_parity::wantsCapture())",
        """#if TARGET_OS_OSX
        if (gameFrame && impl->lastFrame && native_gravity_seed::directory() != nullptr)
            native_gravity_seed::capture(audioOutputBackend(), [&](const std::string& file) {
                std::vector<u8> pixels;
                int width = 0, height = 0;
                return readFrame(pixels, width, height, false)
                    && stbi_write_png(file.c_str(), width, height, 3, pixels.data(), width * 3);
            });
#endif
""",
    ),
}

def sha(data):
    return hashlib.sha256(data).hexdigest()

changes = {}
for name, (anchor, inject) in edits.items():
    original = (repo / name).read_bytes()
    expected = record["sources"].get(name)
    if expected:
        assert sha(original) == expected["after"], name
    else:
        assert original == subprocess.check_output(["git", "show", f"HEAD:{name}"], cwd=repo)
    original_text = original.decode()
    assert original_text.count(anchor) == 1, name
    added = original_text.replace(anchor, inject + anchor)
    result = (guard + '#include "fps-parity-native-seed.h"\n#endif\n' + added).encode()
    changes[name] = (original, result)
assert not (repo / header_path).exists()
changes[header_path] = (None, header)
backups = destination / "seed-originals"
backups.mkdir()
for name, (original, result) in changes.items():
    if original is not None:
        backup = backups / name
        backup.parent.mkdir(parents=True, exist_ok=True)
        backup.write_bytes(original)
    (repo / name).write_bytes(result)
receipt = {"build_source_tree": record["source_tree"], "base_hook": record["hook_sha256"],
           "source_revision": record["revision"], "sources": {
               name: {"before": sha(original) if original is not None else None, "after": sha(result)}
               for name, (original, result) in changes.items()}}
(destination / "native-seed-overlay.json").write_text(json.dumps(receipt, indent=2) + "\n")
