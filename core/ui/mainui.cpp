/*
	Copyright 2020 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/

#include "audio/ui_sound.h"
#include "mainui.h"
#ifdef USE_SDL
#include "sdl/sdl.h"
#endif
#include "rend/frame_pacer.h"
#include "rewind.h"
#include "test_harness.h"
#include "debug/assembly_debugger.h"
#include "hw/pvr/Renderer_if.h"
#include "hw/sh4/sh4_core.h"
#include "gui.h"
#include "settings.h"
#include "gui_debugger.h"
#include "gui_menu.h"
#include "settings_new.h"
#include "graphics_compare.h"
#include "oslib/oslib.h"
#include "wsi/context.h"
#include "cfg/option.h"
#include "emulator.h"
#include "network/ggpo.h"
#include "rend/CustomTexture.h"
#include "imgui_driver.h"
#include "rend/vmu_window.h"
#include "profiler/fc_profiler.h"
#include "oslib/i18n.h"
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
#include "remoteplay/remote_play.h"
#endif
#ifdef USE_HIKARU
#include "hw/hikaru/frontend.h"
#ifdef __APPLE__
#include "wsi/gl_context.h"
#endif
#endif

#if defined(_WIN32) && !defined(TARGET_UWP)
#include <windows.h>
#endif
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

static std::atomic<bool> mainui_enabled{false};
u32 MainFrameCount;
static bool forceReinit;

static FramePacer framePacer;
static bool frameWaitProcessed;

bool mainui_frame_pacing_active()
{
	return config::SmoothFramePacing && emu.running() && !gui_is_open()
			&& !settings.platform.isHikaru() && !settings.input.fastForwardMode && !settings.network.online;
}

void mainui_wait_for_frame()
{
	if (frameWaitProcessed)
		return;
	frameWaitProcessed = true;
	const PvrFrameTiming timing = rend_take_frame_timing();
	if (!mainui_frame_pacing_active() || timing.fieldCycles == 0)
	{
		framePacer.reset();
		return;
	}

	const auto now = FramePacer::Clock::now();
	const auto deadline = framePacer.schedule(now, timing.cycles, timing.fieldCycles, SH4_MAIN_CLOCK);
	if (deadline > now)
		FramePacer::waitUntil(deadline);
}

void FramePacer::waitUntil(Clock::time_point deadline)
{
#if defined(_WIN32) && !defined(TARGET_UWP)
	// Windows' ordinary sleep can overshoot a short frame deadline. Reuse a
	// high-resolution timer when available, falling back on older systems.
	struct FrameTimer
	{
		HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
				TIMER_MODIFY_STATE | SYNCHRONIZE);
		~FrameTimer() { if (handle != nullptr) CloseHandle(handle); }
	};
	static FrameTimer timer;
	const auto remaining = deadline - FramePacer::Clock::now();
	if (remaining <= FramePacer::Clock::duration::zero())
		return;
	using TimerTick = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
	LARGE_INTEGER dueTime;
	dueTime.QuadPart = -std::chrono::ceil<TimerTick>(remaining).count();
	const auto timeout = std::chrono::ceil<std::chrono::milliseconds>(remaining).count() + 2;
	if (timer.handle != nullptr && SetWaitableTimer(timer.handle, &dueTime, 0, nullptr, nullptr, FALSE)
			&& WaitForSingleObject(timer.handle, static_cast<DWORD>(timeout)) == WAIT_OBJECT_0)
		return;
#endif
	std::this_thread::sleep_until(deadline);
}

static int renderApi(RenderType type)
{
	if (isOpenGL(type)) return 0;
	if (isVulkan(type)) return 1;
	if (type == RenderType::DirectX9) return 2;
	if (isMetal(type)) return 4;
	return 3;
}

bool mainui_rend_frame()
{
	FC_PROFILE_SCOPE;
	frameWaitProcessed = false;
	// Discard an accepted image if its backend skipped the last swap (e.g. while minimized).
	rend_take_frame_timing();
	if (!mainui_frame_pacing_active())
		framePacer.reset();

	// Apply the confirmed choice before the next poll of Android lifecycle events.
	gui_apply_pending_restart();
	SettingsNew::processShaderLoading();
	os_DoEvents();
	os_UpdateInputState();
	gui_processUiTasks();
#ifdef USE_SDL
	// Processing a quit event must not let a pending load race shutdown.
	if (mainui_enabled)
		sdl_start_pending_game();
#endif
	rewind_state::poll(gui_state == GuiState::Loading && !game_started);
	test_harness::poll();
	graphics_compare::poll();
	gui_poll_debugger();
#ifdef USE_HIKARU
	// Recreate before the first frame when entering or leaving Hikaru. In
	// particular, an ES2 context (including an EGL desktop fallback) cannot
	// be reused by Hikaru, which requires ES3.
	const auto* context = GraphicsContext::Instance();
	if (context != nullptr && isOpenGL(context->renderType())
			&& context->isHikaruContext() != settings.platform.isHikaru())
	{
		forceReinit = true;
		return false;
	}
#endif
#if defined(__ANDROID__) && defined(HAVE_MOVABLE_VMUS)
	vmu_window::update(!gui_is_open());
#endif

	try {
		if (gui_poll_frame_step())
		{
			// The renderer already drew the paused overlay for this step.
			MainFrameCount++;
			return true;
		}
	} catch (const RendererException& e) {
		// A failed inline render can leave the guest partway through a frame.
		forceReinit = true;
		gui_stop_game(e.what(), false);
		return false;
	} catch (const FlycastException& e) {
		gui_stop_game(e.what(), false);
		return false;
	}
	if (gui_is_open())
	{
		if (gui_has_held_netplay_session())
		{
			try {
				emu.pollHeldNetplay();
			} catch (const FlycastException& e) {
				gui_stop_game(e.what());
				return false;
			}
		}
		try {
#ifdef __ANDROID__
			// A menu hotkey can open Commands before the lifecycle pause is acknowledged.
			emu.finishPendingPause();
#endif
			if (graphics_compare::renderPending())
				return true;
			gui_display_ui();
			tickUiSound();
		} catch (const FlycastException& e) {
			// Assume this is a graphics API issue
			forceReinit = true;
			return false;
		}
	}
	else
	{
		try {
			tickUiSound();
			const int uiFrame = ImGui::GetFrameCount();
			const bool frameRendered = emu.render();
			if (frameRendered && settings.platform.isHikaru())
				graphics_compare::presented();
			// Shared-thread execution leaves the guest's rounding mode active,
			// including when a breakpoint or no-video program ends the slice.
			if (!config::ThreadedRendering)
				setDefaultRoundingMode();
			// A render wait can expire between normal 30 Hz game frames. Do not
			// turn that timeout into an extra swap of an incomplete backbuffer.
			// Hikaru presents its completed image and OSD together, so a wait
			// without a frame must not request the shared PVR fallback below.
			// The debugger and GGPO recovery need UI updates even while the
			// guest is stopped at a frame boundary and produces no new image.
			const bool redrawOverlay = !settings.platform.isHikaru()
					&& (assembly_debugger::active()
						|| ggpo::reconnectSecondsRemaining() >= 0
						|| ggpo::reconnectUnpauseSecondsRemaining() >= 0);
			if (!frameRendered && (!emu.running() || !redrawOverlay))
				return false;
			// Fresh game frames already draw their overlay. Reuse the last
			// completed game image when no overlay was drawn this frame.
			if (ImGui::GetFrameCount() == uiFrame && redrawOverlay)
			{
				gui_display_osd(true);
				// DX/OpenGL drivers normally receive this signal from a game
				// frame. An overlay drawn on its own must also be presented.
				imguiDriver->setFrameRendered();
			}
			if (config::ProfilerEnabled && config::ProfilerDrawToGUI)
				gui_display_profiler();
		} catch (const RendererException& e) {
			gui_error(i18n::Ts("Renderer error:") + "\n" + e.what() + "\n\n"
					+ i18n::Ts("The game has been paused but it is recommended to restart Hollycast"));
			rend_term_renderer();
			if (!rend_init_renderer())
				ERROR_LOG(RENDERER, "Renderer re-initialization failed");
			gui_open_settings();
			return false;
		} catch (const FlycastException& e) {
			gui_stop_game(e.what());
			return false;
		}
	}
	MainFrameCount++;

	return true;
}

void mainui_init()
{
#ifdef TARGET_IPHONE
	// The iOS display link calls mainui_rend_frame() directly.
	mainui_start();
#endif
	framePacer.reset();
	if (!rend_init_renderer()) {
		ERROR_LOG(RENDERER, "Renderer initialization failed");
		gui_error(i18n::T("Renderer initialization failed.\nPlease select a different graphics API"));
	}
}

void mainui_term()
{
	test_harness::releaseInputs();
#ifdef USE_HIKARU
	if (settings.platform.isHikaru()
			|| (GraphicsContext::Instance() != nullptr && GraphicsContext::Instance()->isHikaruContext()))
		hikaru::frontend::suspendGraphics();
#endif
#if defined(__ANDROID__) && defined(HAVE_MOVABLE_VMUS)
	vmu_window::shutdown();
#endif
	rend_term_renderer();
}

void mainui_loop(bool forceStart)
{
	ThreadName _("Flycast-rend");
	if (forceStart)
		mainui_enabled = true;
	mainui_init();
	RenderType currentRenderer = config::RendererType;
	RenderType currentHostRenderer = hostRendererType(currentRenderer, settings.platform.isHikaru());

	while (mainui_enabled)
	{
		fc_profiler::startThread("main");
#ifdef USE_HIKARU
		static const bool traceHikaru = std::getenv("HIKARU_TRACE_TIMING") != nullptr;
		const bool measure = traceHikaru && settings.platform.isHikaru() && !gui_is_open();
		const auto frameStart = measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
#endif
		// Only the standalone loop needs a timer. iOS already uses a 60 Hz display link.
		using Clock = std::chrono::steady_clock;
		constexpr auto menuPeriod = std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(1)) / 60;
		const auto menuDeadline = gui_is_open() ? Clock::now() + menuPeriod : Clock::time_point{};
		const bool rendered = mainui_rend_frame();
#ifdef USE_HIKARU
		const auto renderEnd = measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
#endif
		if (rendered && imguiDriver != nullptr)
		{
			try {
				test_harness::beforePresent();
#if defined(USE_HIKARU) && defined(__APPLE__)
				// Submit the game and overlay before the macOS SDL display wait,
				// so the GPU can work while presentation is synchronized.
				if (settings.platform.isHikaru() && isOpenGL(config::RendererType) && !gui_is_open()
					&& (config::VSync || config::VariableRefreshRate) && !settings.input.fastForwardMode)
					glFlush();
#endif
				imguiDriver->present();
#ifdef USE_HIKARU
				if (settings.platform.isHikaru()) hikaru::frontend::framePresented();
#endif
				test_harness::presented();
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
				if (!isVulkan(currentHostRenderer))
					remoteplay::capturePresentedFrame();
#endif
			} catch (const FlycastException& e) {
				forceReinit = true;
			}
		}
#ifdef USE_HIKARU
		if (measure && rendered && !gui_is_open())
		{
			static unsigned frames;
			static double renderMs, presentMs;
			const auto end = std::chrono::steady_clock::now();
			renderMs += std::chrono::duration<double, std::milli>(renderEnd - frameStart).count();
			presentMs += std::chrono::duration<double, std::milli>(end - renderEnd).count();
			if (++frames == 60)
			{
				std::fprintf(stderr, "Hikaru host timing: frames=%u render_ms=%.3f present_ms=%.3f total_ms=%.3f vsync=%d fast_forward=%d\n",
					frames, renderMs / frames, presentMs / frames, (renderMs + presentMs) / frames,
					int(bool(config::VSync)), int(settings.input.fastForwardMode));
				frames = 0; renderMs = presentMs = 0;
			}
		}
#endif
		if (imguiDriver == nullptr)
			forceReinit = true;

		const auto desiredHostRenderer = hostRendererType(config::RendererType, settings.platform.isHikaru());
		if (config::RendererType != currentRenderer || desiredHostRenderer != currentHostRenderer || forceReinit)
		{
			mainui_term();
			int prevApi = renderApi(currentRenderer);
			int newApi = renderApi(config::RendererType);
			if (newApi != prevApi || forceReinit)
			{
#if defined(__ANDROID__) && defined(USE_VULKAN) && defined(USE_OPENGL)
				// initRenderApi already tries both APIs while it still has the native window.
				switchRenderApi();
#else
				try {
					switchRenderApi();
				} catch (const FlycastException& e) {
					ERROR_LOG(RENDERER, "switchRenderApi failed: %s", e.what());
					if (prevApi == newApi)
						// fatal
						throw;
					// try to go back to the previous API
					config::RendererType = currentRenderer;
					try {
						switchRenderApi();
					} catch (const FlycastException& e) {
						ERROR_LOG(RENDERER, "Falling back to previous renderer also failed: %s", e.what());
						// fatal
						throw;
					}
				}
#endif
			}
			mainui_init();
			if (!gui_is_open() && custom_texture.needsRefresh())
			{
				try {
					emu.stop();
					gui_setState(GuiState::Loading);
				} catch (const FlycastException& e) {
					gui_stop_game(e.what());
				}
			}
			forceReinit = false;
			currentRenderer = config::RendererType;
			currentHostRenderer = hostRendererType(currentRenderer, settings.platform.isHikaru());
		}

		fc_profiler::endThread(config::ProfilerFrameWarningTime);
		// Presentation can already have waited for VSync. Only idle for the unused budget.
		if (rendered && mainui_enabled && gui_is_open() && Clock::now() < menuDeadline)
			gui_wait_for_menu_input(menuDeadline);
	}

	mainui_term();
}

bool mainui_is_running()
{
	return mainui_enabled;
}

void mainui_start()
{
	mainui_enabled = true;
}

void mainui_stop()
{
	mainui_enabled = false;
}

void mainui_reinit()
{
	forceReinit = true;
}
