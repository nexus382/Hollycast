/*
	Copyright 2021 flyinghead
	Copyright (c) 2014 Karen Tsai (angelXwind). All rights reserved.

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
#import "FlycastViewController.h"
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <AVFoundation/AVFoundation.h>

#ifndef USE_METAL
#import <OpenGLES/EAGL.h>
#else
#include "ui/imgui_driver.h"
#endif

#import "PadViewController.h"
#import "EditPadViewController.h"
#import "EmulatorView.h"

#include "types.h"
#include "wsi/context.h"
#include "ui/gui.h"
#include "ui/mainui.h"
#include "ui/vgamepad.h"
#include "emulator.h"
#include "log/LogManager.h"
#include "stdclass.h"
#include "cfg/option.h"
#include "ios_gamepad.h"
#include "ios_keyboard.h"
#include "ios_mouse.h"
#include "oslib/oslib.h"
#include "oslib/i18n.h"

static __weak FlycastViewController *flycastViewController;

std::map<GCController *, std::shared_ptr<IOSGamepad>> IOSGamepad::controllers;
std::map<GCKeyboard *, std::shared_ptr<IOSKeyboard>> IOSKeyboard::keyboards;
std::map<GCMouse *, std::shared_ptr<IOSMouse>> IOSMouse::mice;

static bool lockedPointer;
static void updatePointerLock(Event event, void *)
{
    if (@available(iOS 14.0, *)) {
        bool hasChanged = NO;
        switch (event) {
            case Event::Resume:
                lockedPointer = YES;
                hasChanged = YES;
                break;
            case Event::Pause:
            case Event::Terminate:
                lockedPointer = NO;
                hasChanged = YES;
                break;
            default:
                break;
        }
        
        if (hasChanged) {
            [flycastViewController setNeedsUpdateOfPrefersPointerLocked];
        }
    }
}

static void updateAudioSession(Event event, void *)
{
	if (event == Event::Resume)
	{
		AVAudioSession *session = [AVAudioSession sharedInstance];
		NSError *error = nil;
		bool hasMicrophone = false;
		for (int bus = 0; bus < 4 && !hasMicrophone; bus++)
		{
			switch (config::MapleMainDevices[bus])
			{
				case MDT_SegaController:
				case MDT_SegaControllerXL:
					for (int port = 0; port < 2; port++)
						if (config::MapleExpansionDevices[bus][port] == MDT_Microphone)
							hasMicrophone = true;
					break;
				case MDT_LightGun:
				case MDT_AsciiStick:
				case MDT_TwinStick:
				case MDT_RacingController:
					if (config::MapleExpansionDevices[bus][0] == MDT_Microphone)
						hasMicrophone = true;
					break;
				default:
					break;
			}
		}
		AVAudioSessionCategory category = hasMicrophone
			? AVAudioSessionCategoryPlayAndRecord : AVAudioSessionCategoryAmbient;
		if (![session.category isEqualToString:category])
		{
			AVAudioSessionCategoryOptions options = hasMicrophone
				? AVAudioSessionCategoryOptionMixWithOthers | AVAudioSessionCategoryOptionDefaultToSpeaker
				| AVAudioSessionCategoryOptionAllowBluetooth | AVAudioSessionCategoryOptionAllowBluetoothA2DP
				| AVAudioSessionCategoryOptionAllowAirPlay : 0;
			if (![session setCategory:category withOptions:options error:&error])
			{
				NSLog(@"AVAudioSession.setCategory:  %@", error);
				return;
			}
		}
		if (![session setActive:YES error:&error])
			NSLog(@"AVAudioSession.setActive:  %@", error);
	}
}

@interface FlycastViewController () <UIDocumentPickerDelegate, UITextFieldDelegate>

#ifndef USE_METAL
@property (strong, nonatomic) EAGLContext *context;
#endif
@property (strong, nonatomic) PadViewController *padController;
@property (strong, nonatomic) EditPadViewController *editPadController;

@property (nonatomic) iCadeReaderView* iCadeReader;
@property (nonatomic, strong) id gamePadConnectObserver;
@property (nonatomic, strong) id gamePadDisconnectObserver;
@property (nonatomic, strong) id keyboardConnectObserver;
@property (nonatomic, strong) id keyboardDisconnectObserver;
@property (nonatomic, strong) id mouseConnectObserver;
@property (nonatomic, strong) id mouseDisconnectObserver;

@property (nonatomic, assign, getter=isKeyboardVisible) BOOL keyboardVisible;
@property (nonatomic, assign) CGRect textInputRect;
@property (nonatomic, assign) int keyboardHeight;

@end

@implementation FlycastViewController {
	UITextField *textField;
	BOOL showingKeyboard;
	NSString *changeText;
	NSString *obligateForBackspace;
	NSString *startupError;
	bool mainUiInitialized;
	CGFloat keyboardOffset;
}

- (id)initWithCoder:(NSCoder *)coder
{
	self = [super initWithCoder:coder];
	if (self) {
		flycastViewController = self;
		[self initKeyboard];
		showingKeyboard = NO;
	}
	return self;

}

- (void)viewDidLoad
{
    [super viewDidLoad];
	EmulatorView *emuView = (EmulatorView *)self.view;
#ifdef USE_METAL
	emuView.paused = YES;
#else
	self.resumeOnDidBecomeActive = NO;
	self.paused = YES;
#endif

	LogManager::Init();
	i18n::init();

	std::string homedir = [[[[[NSFileManager defaultManager] URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask] objectAtIndex:0] path] UTF8String];
	homedir += "/";
	set_user_config_dir(homedir);
	set_user_data_dir(homedir);

	os_InstallFaultHandler();

	if (flycast_init(0, nullptr) != 0)
	{
		startupError = @"Hollycast could not initialize the emulator.";
		return;
	}
	if (config::ContentPath.get().empty())
	{
		// Closing a game reloads the configuration. Keep the current container's
		// Documents directory available for the next library scan.
		config::setTransient("config", "Dreamcast.ContentPath", homedir);
		config::ContentPath.load();
	}

#if !TARGET_OS_TV
	self.padController = [[PadViewController alloc] initWithNibName:@"PadViewController" bundle:nil];
	self.editPadController = [[EditPadViewController alloc] initWithNibName:@"EditPadViewController" bundle:nil];
#endif
	
#ifdef USE_METAL
	emuView.device = MTLCreateSystemDefaultDevice();
	if (emuView.device == nil)
	{
		startupError = @"Metal is unavailable on this device or Simulator runtime.";
		return;
	}
	emuView.preferredFramesPerSecond = 60;
	emuView.delegate = self;
#else
	self.context = [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES3];
	if (!self.context)
		self.context = [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES2];
	if (!self.context || ![EAGLContext setCurrentContext:self.context])
	{
		startupError = @"OpenGL ES is unavailable on this device or Simulator runtime.";
		return;
	}
    
    emuView.context = self.context;

	// Set preferred refresh rate
	[self setPreferredFramesPerSecond:60];
#endif

    if (@available(iOS 14.0, *)) {
        self.keyboardConnectObserver = [[NSNotificationCenter defaultCenter]
            addObserverForName:GCKeyboardDidConnectNotification object:nil queue:[NSOperationQueue mainQueue]
            usingBlock:^(NSNotification *note) {
            GCKeyboard *keyboard = note.object;
            IOSKeyboard::addKeyboard(keyboard);
        }];
        
        self.keyboardDisconnectObserver = [[NSNotificationCenter defaultCenter]
            addObserverForName:GCKeyboardDidDisconnectNotification object:nil queue:[NSOperationQueue mainQueue]
            usingBlock:^(NSNotification *note) {
            GCKeyboard *keyboard = note.object;
            IOSKeyboard::removeKeyboard(keyboard);
        }];
        
        self.mouseConnectObserver = [[NSNotificationCenter defaultCenter]
            addObserverForName:GCMouseDidConnectNotification object:nil queue:[NSOperationQueue mainQueue]
            usingBlock:^(NSNotification *note) {
            GCMouse *mouse = note.object;
            IOSMouse::addMouse(mouse);
        }];
        
        self.mouseDisconnectObserver = [[NSNotificationCenter defaultCenter]
            addObserverForName:GCMouseDidDisconnectNotification object:nil queue:[NSOperationQueue mainQueue]
            usingBlock:^(NSNotification *note) {
            GCMouse *mouse = note.object;
            IOSMouse::removeMouse(mouse);
        }];

        EventManager::listen(Event::Resume, updatePointerLock);
        EventManager::listen(Event::Pause, updatePointerLock);
        EventManager::listen(Event::Terminate, updatePointerLock);
    }

    self.gamePadConnectObserver = [[NSNotificationCenter defaultCenter] addObserverForName:GCControllerDidConnectNotification object:nil queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification *note) {
		GCController *controller = note.object;
		IOSGamepad::addController(controller);
    }];
    self.gamePadDisconnectObserver = [[NSNotificationCenter defaultCenter] addObserverForName:GCControllerDidDisconnectNotification object:nil queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification *note) {
		GCController *controller = note.object;
		IOSGamepad::removeController(controller);
    }];

	for (GCController *controller in [GCController controllers])
		IOSGamepad::addController(controller);

#if !TARGET_OS_TV
	[self addChildViewController:self.padController];
	[self.padController loadViewIfNeeded];
	__weak FlycastViewController *weakController = self;
	IOSGamepad::setTouchRouting(^int {
		PadViewController *pad = weakController.padController;
		return pad != nil && emu.running() && !gui_is_open() && config::VirtualGamepadEnabled
				? [pad maplePort] : -1;
	}, ^{
		[weakController.padController hideController];
	});

	[self addChildViewController:self.editPadController];
	[self.editPadController hideController];
#endif

    self.iCadeReader = [[iCadeReaderView alloc] init];
    [self.view addSubview:self.iCadeReader];
    self.iCadeReader.delegate = self;
    self.iCadeReader.active = YES;
	// TODO iCade handlers
	EventManager::listen(Event::Resume, updateAudioSession);

	// The drawable may not be allocated until the first draw on this scene.
	const CGSize size = emuView.bounds.size;
	const CGFloat scale = emuView.contentScaleFactor;
	settings.display.width = std::max(1, (int)std::lround(size.width * scale));
	settings.display.height = std::max(1, (int)std::lround(size.height * scale));
	settings.display.dpi = 160.f * scale;
	try {
#ifdef USE_METAL
		initRenderApi((__bridge void *)emuView.layer);
#else
		initRenderApi();
#endif
	} catch (const std::exception& e) {
		startupError = [NSString stringWithUTF8String:e.what()];
		return;
	}
	mainui_init();
	mainUiInitialized = true;
#ifndef USE_METAL
	self.resumeOnDidBecomeActive = YES;
#endif

#if TARGET_OS_SIMULATOR
	// Hosted Simulator CI stages this original guest in the app's Documents
	// directory. Use the normal async game loader after graphics initialization.
	if ([[[NSProcessInfo processInfo] environment][@"HOLLYCAST_IOS_SMOKE"] isEqualToString:@"1"])
		gui_start_game(homedir + "Hollycast Color Test/Hollycast Color Test.gdi");
#endif
}

- (void)viewDidAppear:(BOOL)animated
{
	[super viewDidAppear:animated];
#ifdef USE_METAL
	[self setMetalSceneActive:self.view.window.windowScene.activationState == UISceneActivationStateForegroundActive];
#else
	self.paused = !mainUiInitialized;
#endif
	if (startupError == nil)
		return;

	NSLog(@"Hollycast startup failed: %@", startupError);
	UIAlertController *alert = [UIAlertController
		alertControllerWithTitle:@"Hollycast could not start"
		message:startupError
		preferredStyle:UIAlertControllerStyleAlert];
	[alert addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
	startupError = nil;
	[self presentViewController:alert animated:YES completion:nil];
}

- (BOOL)readyForContent
{
	return mainUiInitialized;
}

- (BOOL)prefersStatusBarHidden
{
	return YES;
}

- (BOOL)prefersPointerLocked
{
    return lockedPointer;
}

- (UIStatusBarStyle)preferredStatusBarStyle
{
	return UIStatusBarStyleLightContent;
}

-(UIRectEdge)preferredScreenEdgesDeferringSystemGestures
{
	return UIRectEdgeAll;
}

- (void)dealloc
{
	IOSGamepad::setTouchRouting(nil, nil);
#if !TARGET_OS_TV
	if (self.padController.viewIfLoaded.superview != nil)
		[self.padController hideController];
#endif
	// The renderer belongs to this controller. A covering view can disappear
	// while the same emulator session and graphics context are still active.
#ifdef USE_METAL
	((EmulatorView *)self.viewIfLoaded).delegate = nil;
	if (mainUiInitialized)
	{
		mainui_term();
		termRenderApi();
	}
#else
	EAGLContext *previousContext = [EAGLContext currentContext];
	if (mainUiInitialized)
	{
		[EAGLContext setCurrentContext:self.context];
		mainui_term();
	}
	[EAGLContext setCurrentContext:previousContext == self.context ? nil : previousContext];
#endif

	NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
	id observers[] = {
		self.gamePadConnectObserver, self.gamePadDisconnectObserver,
		self.keyboardConnectObserver, self.keyboardDisconnectObserver,
		self.mouseConnectObserver, self.mouseDisconnectObserver
	};
	for (id observer : observers)
		if (observer != nil)
			[center removeObserver:observer];
	[self deinitKeyboard];
	IOSGamepad::removeAll();
	EventManager::unlisten(Event::Resume, updatePointerLock);
	EventManager::unlisten(Event::Pause, updatePointerLock);
	EventManager::unlisten(Event::Terminate, updatePointerLock);
	EventManager::unlisten(Event::Resume, updateAudioSession);
}

- (void)updateDisplayInsets
{
	UIView *view = self.view;
	const CGFloat scale = view.contentScaleFactor;
	const UIEdgeInsets insets = view.safeAreaInsets;
	gui_set_insets(std::lround(insets.left * scale), std::lround(insets.right * scale),
				   std::lround(insets.top * scale), std::lround(insets.bottom * scale));
}

- (void)viewSafeAreaInsetsDidChange
{
	[super viewSafeAreaInsetsDidChange];
	[self updateDisplayInsets];
}

#pragma mark On-screen keyboard
// borrowed from SDL uikit view controller code

@synthesize textInputRect;
@synthesize keyboardHeight;
@synthesize keyboardVisible;

// Set ourselves up as a UITextFieldDelegate
- (void)initKeyboard
{
	changeText = nil;
	obligateForBackspace = @"                                                                "; // 64 spaces
	textField = [[UITextField alloc] initWithFrame:CGRectZero];
	textField.delegate = self;
	// placeholder so there is something to delete!
	textField.text = obligateForBackspace;

	// set UITextInputTrait properties, mostly to defaults
	textField.autocapitalizationType = UITextAutocapitalizationTypeNone;
	textField.autocorrectionType = UITextAutocorrectionTypeNo;
	textField.enablesReturnKeyAutomatically = NO;
	textField.keyboardAppearance = UIKeyboardAppearanceDefault;
	textField.keyboardType = UIKeyboardTypeDefault;
	textField.returnKeyType = UIReturnKeyDefault;
	textField.secureTextEntry = NO;

	textField.hidden = YES;
	keyboardVisible = NO;

	NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
#if !TARGET_OS_TV
	[center addObserver:self selector:@selector(keyboardWillShow:) name:UIKeyboardWillShowNotification object:nil];
	[center addObserver:self selector:@selector(keyboardWillHide:) name:UIKeyboardWillHideNotification object:nil];
#endif
	[center addObserver:self selector:@selector(textFieldTextDidChange:) name:UITextFieldTextDidChangeNotification object:nil];
	gui_setOnScreenKeyboardCallback([](bool show) {
		if (show != flycastViewController.keyboardVisible)
		{
			if (show)
				[flycastViewController showKeyboard];
			else
				[flycastViewController hideKeyboard];
		}
	});
}

- (void)deinitKeyboard
{
	gui_setOnScreenKeyboardCallback(nullptr);
	NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
#if !TARGET_OS_TV
	[center removeObserver:self name:UIKeyboardWillShowNotification object:nil];
	[center removeObserver:self name:UIKeyboardWillHideNotification object:nil];
#endif
	[center removeObserver:self name:UITextFieldTextDidChangeNotification object:nil];
}

- (void)setView:(UIView *)view
{
	[super setView:view];

	[view addSubview:textField];

	if (keyboardVisible) {
		[self showKeyboard];
	}
}

// reveal onscreen virtual keyboard
- (void)showKeyboard
{
	keyboardVisible = YES;
	if (textField.window) {
		showingKeyboard = YES;
		[textField becomeFirstResponder];
		showingKeyboard = NO;
	}
}

// hide onscreen virtual keyboard
- (void)hideKeyboard
{
	keyboardVisible = NO;
	[textField resignFirstResponder];
}

- (void)keyboardWillShow:(NSNotification *)notification
{
#if !TARGET_OS_TV
	CGRect kbrect = [[notification userInfo][UIKeyboardFrameEndUserInfoKey] CGRectValue];

	// The keyboard rect is in the coordinate space of the screen/window, but we
	// want its height in the coordinate space of the view.
	kbrect = [self.view convertRect:kbrect fromView:nil];

	[self setKeyboardHeight:(int)kbrect.size.height];
#endif
}

- (void)keyboardWillHide:(NSNotification *)notification
{
	[self setKeyboardHeight:0];
}

- (void)textFieldTextDidChange:(NSNotification *)notification
{
	if (changeText!=nil && textField.markedTextRange == nil)
	{
		NSUInteger len = changeText.length;
		if (len > 0)
			gui_keyboard_inputUTF8([changeText UTF8String]);
		changeText = nil;
	}
}

- (void)updateKeyboard
{
	CGFloat offset = 0;
	if (self.keyboardHeight > 0)
		offset = std::min<CGFloat>(0, CGRectGetHeight(self.view.bounds) - self.keyboardHeight
				- CGRectGetMaxY(self.textInputRect));
	if (offset != keyboardOffset)
	{
		// Change only the keyboard's translation in view coordinates. Preserve
		// UIKit's rotation, scale and any translation it already supplied.
		UIView *view = self.view;
		view.transform = CGAffineTransformTranslate(view.transform, 0, offset - keyboardOffset);
		keyboardOffset = offset;
	}
}

- (void)setKeyboardHeight:(int)height
{
	keyboardVisible = height > 0;
	keyboardHeight = height;
	[self updateKeyboard];
}

// UITextFieldDelegate method.  Invoked when user types something.
- (BOOL)textField:(UITextField *)_textField shouldChangeCharactersInRange:(NSRange)range replacementString:(NSString *)string
{
	NSUInteger len = string.length;
	if (len == 0) {
		changeText = nil;
		if (textField.markedTextRange == nil) {
			// it wants to replace text with nothing, ie a delete
			gui_keyboard_key(0x2A, true); // backspace
			gui_keyboard_key(0x2A, false);
		}
		if (textField.text.length < 16) {
			textField.text = obligateForBackspace;
		}
	} else {
		changeText = string;
	}
	return YES;
}

// Terminates the editing session
- (BOOL)textFieldShouldReturn:(UITextField*)_textField
{
	gui_keyboard_key(0x28, true); // Return
	gui_keyboard_key(0x28, false);
	return YES;
}

#pragma mark - Frame delivery

#ifdef USE_METAL
- (void)setMetalSceneActive:(BOOL)active
{
	((EmulatorView *)self.viewIfLoaded).paused = !active || !mainUiInitialized;
}

- (void)mtkView:(MTKView *)view drawableSizeWillChange:(CGSize)size
{
	// The draw callback applies drawable changes once layout has settled.
}

- (void)drawInMTKView:(MTKView *)view
{
	const int width = (int)view.drawableSize.width;
	const int height = (int)view.drawableSize.height;
#else
- (void)glkView:(GLKView *)view drawInRect:(CGRect)rect
{
	const int width = (int)view.drawableWidth;
	const int height = (int)view.drawableHeight;
#endif
	if (!mainUiInitialized)
		return;
	if (width <= 0 || height <= 0)
		return;
	if (width != settings.display.width || height != settings.display.height)
	{
		const float dpi = 160.f * view.contentScaleFactor;
		const bool wasSmall = settings.display.width <= 640 || settings.display.height <= 480;
		const bool isSmall = width <= 640 || height <= 480;
		if (dpi != settings.display.dpi || wasSmall != isSmall)
			gui_requestStyleReload();
#ifdef USE_METAL
		GraphicsContext::Instance()->resize();
#endif
		settings.display.width = width;
		settings.display.height = height;
		settings.display.dpi = dpi;
		vgamepad::applyUiScale();
		[self updateDisplayInsets];
	}

#if !TARGET_OS_TV
	const bool playWithTouch = emu.running() && !gui_is_open() && config::VirtualGamepadEnabled
			&& !IOSGamepad::physicalOwnsTouchPort([self.padController maplePort]);
	if (playWithTouch != [self.padController isControllerVisible])
	{
		if (playWithTouch)
			[self.padController showController:self.view];
		else
			[self.padController hideController];
	}
#endif
#ifdef USE_METAL
	if (mainui_rend_frame() && imguiDriver)
		imguiDriver->present();
#else
	mainui_rend_frame();
#endif
}

- (void)setVGamepadEditMode:(BOOL)editing
{
#if !TARGET_OS_TV
	if (editing != [self.editPadController isControllerVisible])
	{
		if (editing)
			[self.editPadController showController:self.view];
		else
			[self.editPadController hideController];
	}
#endif
}

/*
- (void)pickIosFile
{
	UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc] initWithDocumentTypes:@[@"com.flyinghead.flycast.disk-image", @"com.pkware.zip-archive"] inMode:UIDocumentPickerModeOpen];
	picker.delegate = self;
	picker.allowsMultipleSelection = true;
	
	[self presentViewController:picker animated:YES completion:nil];
}

- (void)pickIosFolder
{
	if (@available(iOS 14.0, *)) {
		UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeFolder]];
		picker.delegate = self;
		
		[self presentViewController:picker animated:YES completion:nil];
	}
}

- (void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls
{
	for (NSURL *url in urls) {
		if (url.fileURL)
		{
			[url startAccessingSecurityScopedResource];
			gui_add_content_path(url.fileSystemRepresentation);
		}
	}
}
*/

@end

void pickIosFolder()
{
//	[flycastViewController pickIosFolder];
}

void pickIosFile()
{
//	[flycastViewController pickIosFile];
}

namespace vgamepad
{

void setEditMode(bool editing) {
	[flycastViewController setVGamepadEditMode:editing];
}

}
