/*
	Copyright 2021 flyinghead
	Copyright (c) 2014 Lounge Katt. All rights reserved.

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
//
//  Created by Lounge Katt on 2/6/14.
//
#import "AppDelegate.h"
#import "FlycastViewController.h"
#import <AVFoundation/AVFoundation.h>

#include "emulator.h"
#include "log/LogManager.h"
#include "cfg/option.h"
#include "ui/gui.h"

@implementation AppDelegate

- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)launchOptions
{
	// Ambient playback mixes with other audio. The controller enables input
	// separately when a guest microphone is connected.
	AVAudioSession *session = [AVAudioSession sharedInstance];
	NSError *error = nil;
	if (![session setCategory:AVAudioSessionCategoryAmbient error:&error])
		NSLog(@"AVAudioSession.setCategory:  %@", error);
	if (![session setActive:YES error:&error])
		NSLog(@"AVAudioSession.setActive:  %@", error);

    return YES;
}

- (void)applicationWillTerminate:(UIApplication *)application
{
	flycast_term();
	LogManager::Shutdown();
}

@end

@interface HollycastSceneDelegate : UIResponder <UIWindowSceneDelegate>

@property (strong, nonatomic) UIWindow *window;

@end

@implementation HollycastSceneDelegate {
	NSURL *openedURL;
	bool resumeEmulator;
}

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
	options:(UISceneConnectionOptions *)connectionOptions
{
	[self scene:scene openURLContexts:connectionOptions.URLContexts];
}

- (void)sceneWillResignActive:(UIScene *)scene
{
#ifdef USE_METAL
	[(FlycastViewController *)self.window.rootViewController setMetalSceneActive:NO];
#endif
	if (emu.running())
	{
		try {
			emu.stop();
			resumeEmulator = true;
		} catch (const FlycastException& e) {
			resumeEmulator = false;
			NSLog(@"Hollycast could not pause the game: %s", e.what());
			emu.unloadGame();
		}
	}
}

- (void)sceneDidEnterBackground:(UIScene *)scene
{
	// The asynchronous loader can set the content path before it has finished
	// initializing the machine. The UI leaves Loading after the worker completes.
	if (gui_state != GuiState::Loading && config::AutoSaveState)
		dc_savestate(config::SavestateSlot);
}

- (void)sceneDidBecomeActive:(UIScene *)scene
{
#ifdef USE_METAL
	[(FlycastViewController *)self.window.rootViewController setMetalSceneActive:YES];
#endif
	if (resumeEmulator)
	{
		resumeEmulator = false;
		emu.start();
	}
}

- (void)scene:(UIScene *)scene openURLContexts:(NSSet<UIOpenURLContext *> *)URLContexts
{
	for (UIOpenURLContext *context in URLContexts)
	{
		NSURL *url = context.URL;
		if (!url.fileURL)
			continue;

		// Cold opens can arrive before the storyboard controller's view is loaded.
		FlycastViewController *controller = (FlycastViewController *)self.window.rootViewController;
		[controller loadViewIfNeeded];
		if (!controller.readyForContent)
			return;

		const char *path = url.fileSystemRepresentation;
		if (path == nullptr)
			return;
		NSURL *newScope = [url startAccessingSecurityScopedResource] ? url : nil;
		if (gui_try_start_game(path))
		{
			[openedURL stopAccessingSecurityScopedResource];
			openedURL = newScope;
			resumeEmulator = false;
		}
		else
			[newScope stopAccessingSecurityScopedResource];
		return;
	}
}

- (void)dealloc
{
	[openedURL stopAccessingSecurityScopedResource];
}

@end
