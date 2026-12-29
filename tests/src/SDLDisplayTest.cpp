// Portions Copyright 2026 The Hollycast Authors
#if defined(USE_SDL) && !defined(LIBRETRO)
#include "gtest/gtest.h"
#include "sdl/sdl.h"
#include <string>

TEST(SDLDisplayTest, RefreshRateFollowsMonitor)
{
	if (SDL_GetCurrentVideoDriver() != nullptr)
		GTEST_SKIP() << "An active video driver owns the display";
	SDL_SetMainReady();
	// SDL2 also checks SDL_VIDEODRIVER before it makes the dummy backend available.
	const char *driver = SDL_getenv("SDL_VIDEODRIVER");
	const std::string previous = driver != nullptr ? driver : "";
	ASSERT_EQ(0, SDL_setenv("SDL_VIDEODRIVER", "dummy", 1));
	const int rc = SDL_VideoInit("dummy");
	SDL_setenv("SDL_VIDEODRIVER", previous.c_str(), 1);
	ASSERT_EQ(0, rc) << SDL_GetError();
	SDL_Window *window = SDL_CreateWindow("test", 0, 0, 640, 480, SDL_WINDOW_HIDDEN);
	EXPECT_NE(nullptr, window) << SDL_GetError();
	if (window != nullptr)
	{
		// Moving from 120 Hz to the dummy display (60 Hz or unknown) must reset VSync.
		const auto savedDisplay = settings.display;
		settings.display.refreshRate = 120.f;
		sdl_update_display_metrics(window, 0);
		EXPECT_EQ(60.f, settings.display.refreshRate);
		settings.display = savedDisplay;
		SDL_DestroyWindow(window);
	}
	SDL_VideoQuit();
}
#endif
