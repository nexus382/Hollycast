/*
	Copyright 2026 flyinghead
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
#include "types.h"
#include "wsi/egl.h"
#include "cfg/option.h"
#include "jni_util.h"
#include "swappy_display_mode.h"
#include "ui/mainui.h"
#include "ui/performance_overlay.h"
#ifdef SWAPPY

#define __eglext_h_ 1	// avoid multiply defined errors
#include <swappy/swappyGL.h>
#include <swappy/swappyGL_extra.h>

class SwappyGLGC : public EGLGraphicsContext
{
public:
	SwappyGLGC(void *window, void *display);
	~SwappyGLGC();
	void swap() override;

private:
	bool swappyInitAttempted = false;
	bool swappyAvailable = false;
	bool swappyActive = false;
};

extern jobject g_activity;

void EGLGraphicsContext::Create(void *window, void *display) {
	new SwappyGLGC(window, display);
}

SwappyGLGC::SwappyGLGC(void *window, void *display)
	: EGLGraphicsContext(window, display)
{
}

SwappyGLGC::~SwappyGLGC()
{
	if (swappyAvailable)
	{
		updateSwappyDisplayMode(swappyActive ? static_cast<ANativeWindow *>(window) : nullptr, SwappyDisplayMode::Released);
		SwappyGL_setWindow(nullptr);
		SwappyGL_destroy();
	}
}

void SwappyGLGC::swap()
{
	const bool nativePacing = config::FramePacing && config::VSync && !config::VariableRefreshRate
			&& !settings.input.fastForwardMode && !mainui_frame_pacing_active();
	if (nativePacing && !swappyInitAttempted && g_activity != nullptr)
	{
		swappyInitAttempted = true;
		swappyAvailable = SwappyGL_init(jni::env(), g_activity);
		if (swappyAvailable)
		{
			SwappyGL_setAutoSwapInterval(false);
			SwappyGL_setAutoPipelineMode(false);
		}
		else
			SwappyGL_destroy();
	}

	const bool useSwappy = nativePacing && swappyAvailable;
	if (swappyActive != useSwappy)
	{
		swappyActive = useSwappy;
		// Reapply the interval when EGL and Swappy hand presentation back and forth.
		gameSwapIntervalChanged = true;
		if (useSwappy)
		{
			SwappyGL_setWindow(static_cast<ANativeWindow *>(window));
			updateSwappyDisplayMode(nullptr, SwappyDisplayMode::Active);
			eglSwapInterval(display, 1);
		}
		else
		{
			updateSwappyDisplayMode(static_cast<ANativeWindow *>(window), SwappyDisplayMode::Suspended);
			SwappyGL_setWindow(nullptr);
			SwappyGL_resetFramePacing();
		}
	}

	if (!useSwappy)
	{
		EGLGraphicsContext::swap();
		return;
	}

	do_swap_automation();
	if (gameSwapIntervalChanged)
	{
		gameSwapIntervalChanged = false;
		currentSwapInterval = gameSwapInterval;
		SwappyGL_setSwapIntervalNS(SWAPPY_SWAP_60FPS * currentSwapInterval);
		NOTICE_LOG(RENDERER, "Swap interval changed to %d (EGL max %d)", currentSwapInterval, maxSwapInterval);
	}
	if (SwappyGL_swap(display, surface))
		performance_overlay::recordPresentedFrame();
}

#endif	// SWAPPY
