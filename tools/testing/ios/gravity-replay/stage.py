# SPDX-License-Identifier: GPL-2.0-or-later
"""Apply only to a clean, explicitly designated disposable checkout."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
from textwrap import dedent

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("checkout", type=Path)
parser.add_argument("manifest", type=Path)
parser.add_argument("--apply-disposable-checkout", action="store_true")
parser.add_argument("--vision-source", type=Path)
parser.add_argument("--revision", required=True, help="Exact checked-out commit from the workflow")
args = parser.parse_args()
root = args.checkout.resolve()
pack = Path(__file__).resolve().parent
def git(*arguments):
    return subprocess.check_output(["git", *arguments], cwd=root, text=True).strip()

def once(text, old, new, name):
    if text.count(old) != 1:
        raise ValueError(f"{name}: expected one exact production anchor; found {text.count(old)}.")
    return text.replace(old,new)

edits = {
 "core/nullDC.cpp": [
  ("\t\temu.loadstate(deser);\n",
   "\t\temu.loadstate(deser);\n\t\tfps_parity::stateLoaded(filename, statePath.empty() && index == dc_getAutoSaveSlot(),\n"
   "\t\t\t\tsettings.content.path, Emulator::usesSh4Recompiler(), (int)config::RendererType.get(),\n"
   "\t\t\t\t(bool)config::ThreadedRendering, (bool)config::DSPEnabled, config::AudioBackend.get(),\n"
   "\t\t\t\t(int)config::RenderResolution, (int)config::SkipFrame, (int)config::AutoSkipFrame,\n"
   "\t\t\t\t(bool)config::VSync, (int)config::TextureFiltering, (int)config::Sh4Clock);\n")],
 "core/emulator.cpp": [
  ("\trewind_state::invalidate();\n\trewind_state::releaseRequests();\n\tinit();",
   "\tfps_parity::contentLoadStarted();\n\trewind_state::invalidate();\n\trewind_state::releaseRequests();\n\tinit();"),
  ("\t\t\t\t\t\t\tnvmem::loadHle();\n\t\t\t\t\t\t\tNOTICE_LOG(BOOT, \"Did not load BIOS, using reios\");",
   "\t\t\t\t\t\t\tnvmem::loadHle();\n\t\t\t\t\t\t\tfps_parity::reiosDiscOpened(settings.content.path);\n"
   "\t\t\t\t\t\t\tNOTICE_LOG(BOOT, \"Did not load BIOS, using reios\");"),
  ("\tEventManager::event(Event::VBlank);\n",
   "\tfps_parity::vblank(sh4_sched_now64(), kcode[0], DC_DPAD_RIGHT, DC_BTN_A, DC_BTN_B, DC_BTN_X);\n"
   "\tEventManager::event(Event::VBlank);\n")],
 "core/hw/pvr/Renderer_if.cpp": [
  ("\t\t\t\trenderer->Process(taContext);\n",
   "\t\t\t\trenderer->Process(taContext);\n"
   "\t\t\t\tfps_parity::processed(taContext, !taContext->rend.isRTT);\n"),
  ("\t\trenderer->RenderFramebuffer(config);\n",
   "\t\trenderer->RenderFramebuffer(config);\n\t\tfps_parity::directFramebuffer();\n"),
  ("\tif (SetRender(ctx))\n\t{\n\t\tpalette_update();\n",
   "\tif (SetRender(ctx))\n\t{\n\t\tfps_parity::submitted(ctx, !ctx->rend.isRTT);\n\t\tpalette_update();\n")],
 "core/hw/sh4/interpr/sh4_interpreter.cpp": [
  ("void Sh4Interpreter::Run()\n{\n",
   "void Sh4Interpreter::Run()\n{\n\tfps_parity::interpreterRatio(instructionCostScale());\n")],
 "core/rend/metal/metal_context.mm": [
  ("\t\tid<MTLRenderCommandEncoder> enc = nil;\n\t\tif (showFrame)",
   "\t\tid<MTLRenderCommandEncoder> enc = nil;\n\t\tint benchViewportW = 0, benchViewportH = 0;\n\t\tif (showFrame)"),
  ("\t\t\tperformance_overlay::recordOutputViewport(vw, vh);",
   "\t\t\tperformance_overlay::recordOutputViewport(vw, vh);\n\t\t\tbenchViewportW = vw;\n\t\t\tbenchViewportH = vh;"),
  ("\t\t\tif (collectPresentation)\n\t\t\t\t[drawable addPresentedHandler:",
   """			const bool collectBenchmark = gameFrame && fps_parity::enabled();
			if (collectBenchmark)
			{
				const auto steadyReference = fps_parity::nowNs();
				const double mediaReference = CACurrentMediaTime();
				[drawable addPresentedHandler:^(id<MTLDrawable> presented) {
					const double delta = presented.presentedTime - mediaReference;
					if (std::isfinite(delta) && std::abs(delta) <= 2.0 && presented.presentedTime > 0)
						fps_parity::hostPresented(steadyReference + static_cast<std::int64_t>(delta * 1e9));
				}];
			}
			if (collectPresentation)
				[drawable addPresentedHandler:"""),
  ("\t\t[cmd commit];\n#if TARGET_OS_OSX\n\t\tif (!recordsDisplayTime)",
   """		[cmd commit];
		if (gameFrame)
			fps_parity::hostSubmitted();
		if (gameFrame && impl->lastFrame && fps_parity::wantsCapture())
		{
			std::vector<u8> pixels;
			int width = 0, height = 0;
			const std::string path = fps_parity::captureDirectory() + "/guest-frame-native.png";
			const bool saved = readFrame(pixels, width, height, false)
					&& stbi_write_png(path.c_str(), width, height, 3, pixels.data(), width * 3);
			fps_parity::finishScreenshot(saved, width, height, audioOutputBackend(),
					settings.display.width, settings.display.height, benchViewportW, benchViewportH);
		}
#if TARGET_OS_OSX
		if (!recordsDisplayTime)""")],
}
edits["shell/apple/emulator-osx/emulator-osx/osx-main.mm"] = [
        ("    char *home = getenv(\"HOME\");\n    if (home != NULL)",
         """    char *home = getenv("HOME");
    if (const char *privateBench = getenv("HOLLYCAST_FPS_PARITY_ROOT"))
    {
        const std::string configDir = std::string(privateBench) + "/";
        set_user_config_dir(configDir);
        add_system_data_dir(configDir);
        set_user_data_dir(configDir + "data/");
    }
    else if (home != NULL)""")
    ]

controller = "shell/apple/emulator-ios/emulator/FlycastViewController.mm"
key = "#if TARGET_OS_SIMULATOR\n"
location = "\tself.resumeOnDidBecomeActive = YES;\n#endif\n\n" + key
bootstrap = (pack / "ios-gravity-bootstrap.txt").read_text()
edits[controller] = [(location, "\tself.resumeOnDidBecomeActive = YES;\n#endif\n\n" + bootstrap + "\n" + key)]
suite = "tools/testing/ios/NativeChecks.swift"
anchor = "    @MainActor\n    func testGravityWaveFlight() throws {"
edits[suite] = [(anchor, (pack / "save-flight.swift.txt").read_text() + "\n" + anchor)]

def digest(data):
    return hashlib.sha256(data).hexdigest()

def read_commit(path):
    return subprocess.check_output(["git", "show", f"HEAD:{path}"], cwd=root)

revision = git("rev-parse", "HEAD")
assert revision == git("rev-parse", args.revision)
if args.apply_disposable_checkout:
    assert not git("status", "--porcelain", "--untracked-files=no"), "Expected clean tracked files"
    dependencies = ("SDL", "Syphon", "asio", "basis_universal", "freetype", "glslang",
                    "harfbuzz", "libchdr", "libjuice", "rcheevos", "tinygettext", "websocketpp")
    statuses = subprocess.check_output(["git", "submodule", "status", "--recursive", "--",
                                        *(f"core/deps/{name}" for name in dependencies)], cwd=root, text=True)
    assert len(statuses.splitlines()) >= len(dependencies)
    assert all(line.startswith(" ") for line in statuses.splitlines()), "Required submodules must match the source tree"
manifest = {"revision": revision, "source_tree": git("rev-parse", "HEAD^{tree}"), "sources": {}}
hook = (pack / "bench-hook.h").read_bytes()
manifest["hook_sha256"] = digest(hook)
pending = {}
for path, substitutions in edits.items():
    original = read_commit(path)
    modified = original.decode()
    for before, after in substitutions:
        modified = once(modified, before, after, path)
    if path not in {controller, suite}:
        modified = '#include "fps-parity-observer.h"\n' + modified
    if path == "core/emulator.cpp":
        modified = '#include "input/gamepad_device.h"\n' + modified
    if path == "core/rend/metal/metal_context.mm":
        modified = '#include "audio/audiostream.h"\n#include "stb/stb_image_write.h"\n' + modified
    pending[path] = modified.encode()
    manifest["sources"][path] = {"before": digest(original), "after": digest(pending[path])}
if args.vision_source:
    suite_source = read_commit(suite).decode()
    parser_start = "    private struct FlightFrame {"
    parser_end = "    @MainActor\n    private func waitForFlightFrame"
    assert suite_source.count(parser_start) == suite_source.count(parser_end) == 1
    flight_parser = suite_source.split(parser_start, 1)[1].split(parser_end, 1)[0]
    inspector = (pack / "inspect-flight.swift.txt").read_text()
    swift_source = inspector + "\n" + dedent("    struct FlightFrame {" + flight_parser)
    args.vision_source.write_text(swift_source)
    manifest["vision_source_sha256"] = digest(swift_source.encode())
manifest["sources"]["core/fps-parity-observer.h"] = {"before": None, "after": digest(hook)}
if args.apply_disposable_checkout:
    assert not args.manifest.resolve().is_relative_to(root), "Keep the manifest outside the disposable checkout"
    assert not (root / "core/fps-parity-observer.h").exists()
    for path, content in {**pending, "core/fps-parity-observer.h": hook}.items():
        (root / path).write_bytes(content)
    assert all(digest((root/path).read_bytes()) == entry["after"] for path, entry in manifest["sources"].items())
args.manifest.write_text(json.dumps(manifest, indent=2) + "\n")
