/*
    Created on: Oct 18, 2019

	Copyright 2019 flyinghead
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
#include "egl.h"

#ifdef USE_EGL
#include "types.h"
#include "cfg/option.h"
#include "ui/mainui.h"
#include "ui/performance_overlay.h"

#ifndef EGL_OPENGL_ES3_BIT
#define EGL_OPENGL_ES3_BIT 0x00000040
#endif

#ifdef __ANDROID__
#include <android/native_window.h> // requires ndk r5 or newer
#endif

#ifndef SWAPPY
void EGLGraphicsContext::Create(void *window, void *display)
{
	new EGLGraphicsContext(window, display);
}
#endif

EGLGraphicsContext::EGLGraphicsContext(void *window, void *display)
	: GLGraphicsContext(window, display)
{
	try {
		if (!init())
			throw FlycastException("OpenGL initialization failed");
	} catch (...) {
		// A failed constructor skips our destructor. Release the window before Vulkan tries it.
		releaseEgl();
		throw;
	}
}

bool EGLGraphicsContext::makeCurrent()
{
	if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT)
		return false;
	return eglMakeCurrent(display, surface, surface, context);
}

bool EGLGraphicsContext::init()
{
#ifdef USE_HIKARU
	const bool forHikaru = settings.platform.isHikaru();
#endif
	int version = gladLoaderLoadEGL(EGL_NO_DISPLAY);
	if (version == 0 || eglGetDisplay == nullptr || eglInitialize == nullptr) {
		ERROR_LOG(RENDERER, "Failed to load libEGL.so");
		return false;
	}
	NOTICE_LOG(RENDERER, "EGL version %d.%d", GLAD_VERSION_MAJOR(version), GLAD_VERSION_MINOR(version));

	//try to get a display
	display = eglGetDisplay((EGLNativeDisplayType)display);

	//if failed, get the default display (this will not happen in win32)
	if (display == EGL_NO_DISPLAY)
		display = eglGetDisplay(EGL_DEFAULT_DISPLAY);

	// Initialise EGL
	EGLint maj, min;
	if (!eglInitialize(display, &maj, &min))
	{
		ERROR_LOG(RENDERER, "EGL Error: eglInitialize failed");
		display = EGL_NO_DISPLAY;
		return false;
	}

	gladLoaderLoadEGL(display);

	if (surface == EGL_NO_SURFACE)
	{
		EGLint pi32ConfigAttribs[]  = {
				EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
#ifdef USE_HIKARU
				EGL_RENDERABLE_TYPE, forHikaru ? (EGL_OPENGL_ES3_BIT | EGL_OPENGL_ES2_BIT) : EGL_OPENGL_ES2_BIT,
#else
				EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
#endif
				EGL_RED_SIZE, 8,
				EGL_GREEN_SIZE, 8,
				EGL_BLUE_SIZE, 8,
				EGL_NONE
		};

		int num_config;

		EGLConfig config;
		EGLBoolean configChosen = EGL_FALSE;
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_REMOTE_PLAY)
		// Keep the display context compatible with a MediaCodec input surface.
		constexpr EGLint recordableAndroid = 0x3142;
		const EGLint recordableAttribs[] = {
			EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
			EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
			EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
			recordableAndroid, EGL_TRUE, EGL_NONE
		};
		configChosen = eglChooseConfig(display, recordableAttribs, &config, 1, &num_config);
#endif
		if (!configChosen || num_config != 1)
			configChosen = eglChooseConfig(display, pi32ConfigAttribs, &config, 1, &num_config);
#ifdef USE_HIKARU
		if ((!configChosen || num_config != 1) && forHikaru)
		{
			// Config masks require every requested bit, so ES2-only drivers
			// need a separate selection before the context fallback can work.
			pi32ConfigAttribs[3] = EGL_OPENGL_ES2_BIT;
			configChosen = eglChooseConfig(display, pi32ConfigAttribs, &config, 1, &num_config);
		}
#endif
		if (!configChosen || num_config != 1)
		{
			ERROR_LOG(RENDERER, "EGL Error: eglChooseConfig failed");
			return false;
		}
#ifdef __ANDROID__
		EGLint format;
		if (!eglGetConfigAttrib(display, config, EGL_NATIVE_VISUAL_ID, &format))
		{
			ERROR_LOG(RENDERER, "eglGetConfigAttrib() returned error %x", eglGetError());
			return false;
		}
		ANativeWindow_setBuffersGeometry((ANativeWindow *)window, 0, 0, format);
#endif
		surface = eglCreateWindowSurface(display, config, (EGLNativeWindowType)window, nullptr);

		if (surface == EGL_NO_SURFACE)
		{
			ERROR_LOG(RENDERER, "EGL Error: eglCreateWindowSurface failed: %x", eglGetError());
			return false;
		}

#ifndef GLES
		bool try_full_gl = true;
		if (!eglBindAPI(EGL_OPENGL_API))
		{
			INFO_LOG(RENDERER, "eglBindAPI(EGL_OPENGL_API) failed: %x", eglGetError());
			try_full_gl = false;
		}
		if (try_full_gl)
		{
			EGLint contextAttrs[] = { EGL_CONTEXT_MAJOR_VERSION, 3,
									  EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT,
									  EGL_NONE };
			context = eglCreateContext(display, config,  EGL_NO_CONTEXT, contextAttrs);
			if (context != EGL_NO_CONTEXT)
			{
				makeCurrent();
				if (!gladLoadGL((GLADloadfunc) eglGetProcAddress))
					ERROR_LOG(RENDERER, "gladLoadGL() failed");
			}
		}
#endif
		if (context == EGL_NO_CONTEXT)
		{
			if (!eglBindAPI(EGL_OPENGL_ES_API))
			{
				ERROR_LOG(RENDERER, "eglBindAPI() failed: %x", eglGetError());
				return false;
			}

			// Prefer ES 3.0 (required by Hikaru); ES2-only hardware keeps
			// the existing Dreamcast path and Hikaru rejects it at load.
#ifdef USE_HIKARU
			EGLint contextAttrs[] = { EGL_CONTEXT_CLIENT_VERSION, forHikaru ? 3 : 2, EGL_NONE };
#else
			EGLint contextAttrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
#endif

			context = eglCreateContext(display, config,  EGL_NO_CONTEXT, contextAttrs);
#ifdef USE_HIKARU
			if (context == EGL_NO_CONTEXT && forHikaru)
			{
				// Keep an ES2 context so Hikaru can report its unsupported backend clearly.
				contextAttrs[1] = 2;
				context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttrs);
			}
#endif

			if (context == EGL_NO_CONTEXT)
			{
				ERROR_LOG(RENDERER, "eglCreateContext() failed: %x", eglGetError());
				return false;
			}

			if (!makeCurrent())
			{
				ERROR_LOG(RENDERER, "eglMakeCurrent() failed: %x", eglGetError());
				return false;
			}
			if (!gladLoadGLES2((GLADloadfunc) eglGetProcAddress))
			{
				ERROR_LOG(RENDERER, "gladLoadGLES2() failed");
				return false;
			}
		}
		eglGetConfigAttrib(display, config, EGL_MAX_SWAP_INTERVAL, &maxSwapInterval);
	}

	if (!makeCurrent())
	{
		ERROR_LOG(RENDERER, "eglMakeCurrent() failed: %x", eglGetError());
		return false;
	}

	EGLint w, h;
	eglQuerySurface(display, surface, EGL_WIDTH, &w);
	eglQuerySurface(display, surface, EGL_HEIGHT, &h);
	NOTICE_LOG(RENDERER, "eglQuerySurface: %d - %d", w, h);

	settings.display.width = std::max(w, 1);
	settings.display.height = std::max(h, 1);

	changeSwapInterval();

	postInit();

	INFO_LOG(RENDERER, "EGL config: %p, %p, %p %dx%d", context, display, surface, w, h);
	return true;
}

void EGLGraphicsContext::term()
{
	preTerm();

	if (display != EGL_NO_DISPLAY)
	{
		glFlush();
		glFinish();
	}
	releaseEgl();
}

void EGLGraphicsContext::releaseEgl()
{
	if (display != EGL_NO_DISPLAY)
	{
		if (context != EGL_NO_CONTEXT)
		{
			eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
			eglDestroyContext(display, context);
		}

		if (surface != EGL_NO_SURFACE)
			eglDestroySurface(display, surface);

		eglTerminate(display);
	}

	context = EGL_NO_CONTEXT;
	surface = EGL_NO_SURFACE;
	display = EGL_NO_DISPLAY;
}

void EGLGraphicsContext::swap()
{
	do_swap_automation();
	changeSwapInterval();
	if (eglSwapBuffers(display, surface) == EGL_TRUE)
		performance_overlay::recordPresentedFrame();
}

void EGLGraphicsContext::changeSwapInterval()
{
	const bool useVariableRefresh = !settings.input.fastForwardMode && config::VariableRefreshRate;
	const bool onVSync = !settings.input.fastForwardMode && (config::VSync || useVariableRefresh);
	const bool useSingleRefresh = useVariableRefresh || (onVSync && mainui_frame_pacing_active());
	if (!gameSwapIntervalChanged && swapOnVSync == onVSync && singleRefresh == useSingleRefresh)
		return;
	swapOnVSync = onVSync;
	singleRefresh = useSingleRefresh;
	gameSwapIntervalChanged = false;
	currentSwapInterval = 0;
	if (singleRefresh)
		currentSwapInterval = 1;
	else if (swapOnVSync)
	{
		if (settings.display.refreshRate > 60.f)
			currentSwapInterval = settings.display.refreshRate / 60.f * gameSwapInterval;
		else
			currentSwapInterval = gameSwapInterval;
		INFO_LOG(RENDERER, "Swap interval changed to %d (max %d)", currentSwapInterval, maxSwapInterval);
	}
	eglSwapInterval(display, std::min(currentSwapInterval, maxSwapInterval));
}
#endif // USE_EGL
