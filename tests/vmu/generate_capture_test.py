# Portions Copyright 2026 The Hollycast Authors
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[2]
sdl = (root / 'core/sdl/sdl.cpp').read_text(encoding='utf-8')
gui = (root / 'core/ui/gui.cpp').read_text(encoding='utf-8')
native = (root / 'core/windows/vmu_window.cpp').read_text(encoding='utf-8')
mouse = (root / 'core/input/mouse.cpp').read_text(encoding='utf-8')
raw = (root / 'core/windows/rawinput.cpp').read_text(encoding='utf-8')
utility = (root / 'core/sdl/vmu_window.cpp').read_text(encoding='utf-8')

def between(text, start, end):
    begin = text.index(start)
    return text[begin:text.index(end, begin)]

capture = between(sdl, 'static bool captureMouse(bool capture)', 'static void emuEventCallback(')
cursor = between(sdl, 'static bool keepVmuCursorVisible()', 'static void updateFullscreenCursorVisibility(')
start_pending = between(sdl, 'void sdl_start_pending_game()', 'void input_sdl_handle()')
transition = between(sdl, 'void input_sdl_handle()', '\tSDL_Event event;')
keyboard = between(sdl, '\t\t\tcase SDL_KEYDOWN:', '\t\t\tcase SDL_TEXTINPUT:')
active = between(native, 'bool detachedActive()', 'void publishScreen(')
reset = between(gui, 'void reset_vmus()', 'void gui_error(')
events = between(sdl[sdl.index('void input_sdl_handle()'):], '\tSDL_Event event;', '\t\tswitch (event.type)')
motion = between(sdl, '\t\t\tcase SDL_MOUSEMOTION:', '\t\t\tcase SDL_MOUSEBUTTONDOWN:')
position = between(mouse, 'static void screenToNative(', 'void SetRelativeMousePosition(')
relative_position = mouse[mouse.index('void SetRelativeMousePosition('):]
raw_input = between(raw, 'void RawMouse::buttonInput(', 'static LRESULT CALLBACK rawWindowProc(')
focus = between(utility, 'bool focusGameWindow()', 'bool consumeMousePositionReset()')

prefix = r'''
#include <cstdint>
#include <iterator>
#include <iostream>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>
#include <string>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>
#if defined(VMU_TEST_OTHER) || defined(VMU_TEST_SDL)
#undef _WIN32
#elif !defined(_WIN32)
#define _WIN32
#endif
#if defined(_WIN32) && !defined(TARGET_UWP) && !defined(LIBRETRO)
#define HAVE_MOVABLE_VMUS
#endif
#ifdef VMU_TEST_SDL
#define HAVE_MOVABLE_VMUS
#define HAVE_SDL_VMUS
#endif
using u32 = std::uint32_t;
using s32 = std::int32_t;
using u16 = std::uint16_t;
using Uint64 = std::uint64_t;
Uint64 ticks = 0;
Uint64 SDL_GetTicks64() { return ticks; }
constexpr int SDL_FALSE=0, SDL_TRUE=1, SDL_DISABLE=0, SDL_ENABLE=1, SDL_QUERY=-1;
void* window = reinterpret_cast<void*>(1);
void* keyboardFocus = window;
void* SDL_GetKeyboardFocus() { return keyboardFocus; }
u32 SDL_GetWindowID(void* current) { return static_cast<u32>(reinterpret_cast<std::uintptr_t>(current)); }
bool focusImmediately = true;
int raises = 0;
void SDL_RaiseWindow(void* next) { ++raises; if (focusImmediately) keyboardFocus=next; }
bool gameRunning=true, mouseCaptured=false, relativeMouse=false, captureSucceeds=true;
bool window_fullscreen=false;
bool toggleRequested=false;
int cursorVisible=SDL_ENABLE, published=0, checks=0, captureAttempts=0;
bool vmu_lcd_status[8] {};
struct {
 struct { bool console=true; bool isConsole() const { return console; } } platform;
 struct { int width=640, height=480; } display;
 struct { bool slave=false; } naomi;
} settings;
namespace config {
 bool UseRawInput=false, MovableVMUs=false, VmuLayoutEnabled=false, FloatVMUs=true, Rotate90=false, StretchToFill=false;
 int MouseSensitivity=100, ScreenStretching=100;
}
int SDL_SetRelativeMouseMode(int enabled) {
 if (enabled) ++captureAttempts;
 if (enabled && !captureSucceeds) return -1;
 relativeMouse=enabled; return 0;
}
int SDL_ShowCursor(int state) { if (state!=SDL_QUERY) cursorVisible=state; return cursorVisible; }
void SDL_SetWindowTitle(void*,const char*) {}
constexpr int SDL_WINDOW_FULLSCREEN_DESKTOP=1;
void SDL_SetWindowFullscreen(void*,int) {}
void setWindowTitleGame() {}
struct SDLGamepad { static void UpdateRumble() {} };
constexpr u32 SDL_MOUSEMOTION=1, SDL_MOUSEBUTTONDOWN=2, SDL_MOUSEBUTTONUP=3, SDL_MOUSEWHEEL=4;
constexpr u32 SDL_KEYDOWN=5, SDL_KEYUP=6;
constexpr u32 SDL_TOUCH_MOUSEID=static_cast<u32>(-1);
constexpr int KMOD_LALT=1, KMOD_LCTRL=2, KMOD_ALT=1, KMOD_CTRL=2, KMOD_SHIFT=4, KMOD_GUI=8;
constexpr int SDLK_RETURN=13, SDLK_F11=122, SDL_SCANCODE_LALT=226, SDL_SCANCODE_LCTRL=224, EMU_BTN_NONE=0;
union SDL_Event {
 u32 type;
 struct { u32 type,which; int x,y,xrel,yrel; } motion;
 struct { u32 type,which; int x,y,button; } button;
 struct { u32 type; void* data1; } user;
 struct { u32 type,windowID; int repeat; struct { int sym,scancode,mod; } keysym; } key;
};
bool altMapped=false, ctrlMapped=false;
struct InputMapping {
 struct InputDef { static u32 from_button(u32 code) { return code; } };
 struct InputSet { u32 code; };
 int get_button_id(int,InputSet set) {
  return (set.code==SDL_SCANCODE_LALT && altMapped) || (set.code==SDL_SCANCODE_LCTRL && ctrlMapped);
 }
};
InputMapping mapping;
struct GamepadDevice {
 virtual ~GamepadDevice() = default;
 InputMapping* get_input_mapping() { return &mapping; }
 static int GetGamepadCount() { return 0; }
 static std::shared_ptr<GamepadDevice> GetGamepad(int) { return {}; }
};
namespace rawinput { struct RawKeyboard : GamepadDevice {}; }
int keyboardInputs=0, multiboardInputs=0;
struct Keyboard : GamepadDevice { void input(int,bool) { ++keyboardInputs; } } testKeyboard;
Keyboard* sdl_keyboard=&testKeyboard;
namespace Multiboard { void keyboardEvent(int,bool) { ++multiboardInputs; } }
namespace card_reader { bool barcodeAvailable() { return false; } }
bool handleBarcodeScanner(const SDL_Event&) { return false; }
bool blockVmuMouse=false, pendingMouseReset=false;
namespace test_harness { bool harnessInputOwned=false; bool controllerInputOwned() { return harnessInputOwned; } }
namespace vmu_window {
#ifdef HAVE_MOVABLE_VMUS
#ifdef HAVE_SDL_VMUS
void update(void*,bool) {}
void* owner=window;
bool isVmuWindow(void* current) { return current==reinterpret_cast<void*>(2); }
'''
prefix += focus
prefix += r'''
bool handleEvent(const SDL_Event& event) {
 return (event.type==SDL_KEYDOWN || event.type==SDL_KEYUP) && event.key.windowID!=1;
}
#else
void update(bool) {}
#endif
void publishScreen(int,const u32*,bool) { ++published; }
bool blocksMouseInput() {
 if (blockVmuMouse) pendingMouseReset=true;
 return blockVmuMouse;
}
bool consumeMousePositionReset() { bool pending=pendingMouseReset; pendingMouseReset=false; return pending; }
'''
prefix += active + '#endif\n}\n'
prefix += r'''
s32 mo_x_abs[4]{}, mo_y_abs[4]{};
s32 mo_x_prev[4]{-1,-1,-1,-1}, mo_y_prev[4]{-1,-1,-1,-1};
s32 mo_width=640, mo_height=480;
float mo_x_delta[4]{}, mo_y_delta[4]{};
std::mutex relPosMutex;
'''
prefix += position + relative_position
prefix += r'''
class Mouse {
public:
 enum Button { LEFT_BUTTON=2, RIGHT_BUTTON=1, MIDDLE_BUTTON=3, BUTTON_4=4, BUTTON_5=5 };
 bool buttons[6]{};
 void setAbsPos(int x,int y,int width,int height) { SetMousePosition(x,y,width,height,0); }
 void setRelPos(float x,float y) { mo_x_delta[0]+=x; mo_y_delta[0]+=y; }
 void setButton(Button button,bool down) { buttons[button]=down; }
 void setWheel(int) {}
};
class SDLMouse : public Mouse {
public:
 void setAbsPos(int x,int y) { Mouse::setAbsPos(x,y,640,480); }
};
SDLMouse testMouse;
SDLMouse* getMouse(u32) { return &testMouse; }
std::deque<SDL_Event> eventQueue;
int SDL_PollEvent(SDL_Event* event) {
 if(eventQueue.empty()) return 0;
 *event=eventQueue.front(); eventQueue.pop_front(); return 1;
}
u32 openFileEventType() { return 1000; }
std::optional<std::string> pendingGamePath;
bool showExitSaveDialog=false;
std::string openedFile;
void gui_start_game(const std::string& path) { openedFile=path; }
void SDL_free(void* pointer) { std::free(pointer); }
void gui_set_mouse_button(int,bool,bool) {}
void gui_set_mouse_position(int,int,bool) {}
void gui_cancel_mouse_input() {}
void updateFullscreenCursorVisibility(int) {}
void checkRawInput() {}
void SDL_GetWindowSize(void*,int* width,int* height) { *width=640; *height=480; }
void SDL_WarpMouseInWindow(void*,int,int) {}
#if defined(_WIN32) && !defined(TARGET_UWP) && !defined(LIBRETRO)
using HWND=void*;
struct POINT { long x,y; };
struct RAWMOUSE { u16 usFlags=0,usButtonFlags=0,usButtonData=0; long lLastX=0,lLastY=0; };
constexpr int MOUSE_MOVE_ABSOLUTE=1, MOUSE_VIRTUAL_DESKTOP=2;
constexpr int SM_CXVIRTUALSCREEN=0,SM_CYVIRTUALSCREEN=1,SM_CXSCREEN=2,SM_CYSCREEN=3;
constexpr u16 RI_MOUSE_LEFT_BUTTON_DOWN=1,RI_MOUSE_LEFT_BUTTON_UP=2,RI_MOUSE_RIGHT_BUTTON_DOWN=4,RI_MOUSE_RIGHT_BUTTON_UP=8;
constexpr u16 RI_MOUSE_MIDDLE_BUTTON_DOWN=16,RI_MOUSE_MIDDLE_BUTTON_UP=32,RI_MOUSE_BUTTON_4_DOWN=64,RI_MOUSE_BUTTON_4_UP=128;
constexpr u16 RI_MOUSE_BUTTON_5_DOWN=256,RI_MOUSE_BUTTON_5_UP=512,RI_MOUSE_WHEEL=1024;
constexpr int WHEEL_DELTA=120;
int GetSystemMetrics(int metric) { return metric%2==0 ? 640 : 480; }
HWND getNativeHwnd() { return window; }
void ScreenToClient(HWND,POINT*) {}
class RawMouse : public Mouse {
public:
 void buttonInput(Button button,u16 flags,u16 downFlag,u16 upFlag);
 void updateState(RAWMOUSE* state);
};
'''
prefix += raw_input + '#endif\n' + capture + cursor + start_pending + transition
prefix += r'''
 if (toggleRequested) {
  SDL_Event event{}; event.key.type=SDL_KEYDOWN; event.key.windowID=1;
  event.key.keysym.mod=KMOD_LALT|KMOD_LCTRL;
  eventQueue.push_back(event); toggleRequested=false;
 }
'''
# Include the real filtering, keyboard shortcuts and motion dispatch together.
prefix += events + '\t\tswitch (event.type) {\n' + keyboard + motion + '\t\tdefault: break;\n\t\t}\n\t}\n}\n' + reset

suffix = r'''
void require(bool value, const char* label) {
 if (!value) { std::cerr << "FAIL " << label << '\n'; std::exit(1); }
 ++checks; std::cout << "PASS " << label << '\n';
}
void prepare(bool captured) {
 config::MovableVMUs=false; config::FloatVMUs=true; settings.platform.console=true;
 gameRunning=true; captureSucceeds=true; config::UseRawInput=false;
 keyboardFocus=window; focusImmediately=true;
 ticks += 1000;
 input_sdl_handle(); mouseCaptured=captured; relativeMouse=captured;
}
int main() {
 SDL_Event file{}; file.user.type=openFileEventType();
 file.user.data1=std::malloc(9); std::memcpy(file.user.data1,"test.gdi",9);
 eventQueue.push_back(file); input_sdl_handle();
 require(openedFile.empty() && pendingGamePath=="test.gdi","VMU input polling defers file opens to the UI loop");
 sdl_start_pending_game();
 require(openedFile=="test.gdi" && !pendingGamePath,"the UI loop consumes the queued file once");
 showExitSaveDialog=true;
 pendingGamePath="blocked.gdi";
 sdl_start_pending_game();
 require(openedFile=="test.gdi" && !pendingGamePath,"a quit prompt discards the pending file");
 showExitSaveDialog=false;
 auto moveMouse=[](int x,int y) {
  SDL_Event event{}; event.motion.type=SDL_MOUSEMOTION; event.motion.x=x; event.motion.y=y;
  eventQueue.push_back(event); input_sdl_handle();
 };
 test_harness::harnessInputOwned = false;
 for (unsigned port = 0; port < 4; ++port) {
  mo_x_delta[port] = mo_y_delta[port] = 0;
  mo_x_prev[port] = mo_y_prev[port] = -1;
  mo_x_abs[port] = mo_y_abs[port] = 0;
 }
 SetMousePosition(100,100,640,480,0);
 require(mo_x_abs[0]==100 && mo_y_abs[0]==100 && mo_x_prev[0]==100 && mo_y_prev[0]==100,
  "unowned absolute mouse input updates guest position and baseline");
 SetRelativeMousePosition(10,4,0);
 require(mo_x_abs[0]==110 && mo_y_abs[0]==104 && mo_x_delta[0]==10 && mo_y_delta[0]==4
  && mo_x_prev[0]==-1 && mo_y_prev[0]==-1,
  "unowned relative mouse input updates guest position and deltas");
 SetMousePosition(120,110,640,480,0);
 require(mo_x_prev[0]==120 && mo_y_prev[0]==110,"absolute mouse input establishes a fresh baseline");
 const s32 ownedX=mo_x_abs[0], ownedY=mo_y_abs[0], ownedPrevX=mo_x_prev[0], ownedPrevY=mo_y_prev[0];
 const float ownedDeltaX=mo_x_delta[0], ownedDeltaY=mo_y_delta[0];
 const s32 ownedWidth=mo_width, ownedHeight=mo_height;
 test_harness::harnessInputOwned = true;
 pendingMouseReset = true;
 SetMousePosition(300,200,800,600,0);
 SetRelativeMousePosition(40,-20,0);
 require(mo_x_abs[0]==ownedX && mo_y_abs[0]==ownedY && mo_x_prev[0]==ownedPrevX && mo_y_prev[0]==ownedPrevY
  && mo_x_delta[0]==ownedDeltaX && mo_y_delta[0]==ownedDeltaY && mo_width==ownedWidth && mo_height==ownedHeight,
  "owned mouse input leaves guest position, deltas, dimensions and baselines unchanged");
#ifdef HAVE_MOVABLE_VMUS
 require(pendingMouseReset,"owned absolute input preserves a pending VMU motion reset");
#endif
 pendingMouseReset=false;
 test_harness::harnessInputOwned = false;
 mo_x_delta[0]=mo_y_delta[0]=0;
 SetMousePosition(130,115,640,480,0);
 SetRelativeMousePosition(5,-3,0);
 require(mo_x_abs[0]==135 && mo_y_abs[0]==112 && mo_x_delta[0]==15 && mo_y_delta[0]==2,
  "unowned mouse input resumes normal absolute and relative updates");
 mo_x_delta[0]=mo_y_delta[0]=0;
 reset_vmus();
#ifdef HAVE_MOVABLE_VMUS
 require(published==8,"supported standalone reset publishes all slots");
 prepare(true); config::MovableVMUs=true; input_sdl_handle();
 require(!mouseCaptured && !relativeMouse && keepVmuCursorVisible(),"enable releases capture and exposes the free pointer");
 input_sdl_handle(); require(!mouseCaptured,"stable active VMUs leave capture unchanged");
 config::MovableVMUs=false; input_sdl_handle();
 require(mouseCaptured && relativeMouse,"disable restores previously captured gameplay");
 prepare(false); config::MovableVMUs=true; input_sdl_handle();
 config::MovableVMUs=false; input_sdl_handle();
 require(!mouseCaptured,"disable preserves an originally free pointer");
 prepare(true); gameRunning=false; config::MovableVMUs=true; input_sdl_handle();
 require(!mouseCaptured,"enable while paused clears the resume capture preference");
 config::MovableVMUs=false; input_sdl_handle();
 require(mouseCaptured,"disable while paused restores the resume preference");
 gameRunning=true; captureMouse(mouseCaptured); require(relativeMouse,"resume applies restored capture");
 prepare(true); config::MovableVMUs=true; input_sdl_handle(); gameRunning=false;
 toggleRequested=true; input_sdl_handle(); config::MovableVMUs=false; input_sdl_handle();
 require(mouseCaptured,"ineffective paused CtrlAlt preserves restoration");
 prepare(true); config::MovableVMUs=true; input_sdl_handle();
 toggleRequested=true; input_sdl_handle(); require(mouseCaptured,"explicit CtrlAlt captures while VMUs are active");
 toggleRequested=true; input_sdl_handle(); config::MovableVMUs=false; input_sdl_handle();
 require(!mouseCaptured,"explicit capture then release wins over automatic restoration");
 prepare(true); config::MovableVMUs=true; input_sdl_handle(); captureSucceeds=false;
 toggleRequested=true; input_sdl_handle(); require(!mouseCaptured,"failed SDL capture does not change capture state");
 captureSucceeds=true; config::MovableVMUs=false; input_sdl_handle();
 require(mouseCaptured,"failed CtrlAlt preserves automatic restoration");
 prepare(true); config::MovableVMUs=true; input_sdl_handle();
 captureSucceeds=false; config::MovableVMUs=false; input_sdl_handle();
 require(!mouseCaptured && !relativeMouse,"failed recapture when disabling leaves capture pending");
 int attempts=captureAttempts;
 for (int i=0; i<100; ++i) input_sdl_handle();
 require(captureAttempts==attempts,"failed automatic capture is throttled");
 ticks+=1000; input_sdl_handle();
 require(!mouseCaptured && captureAttempts==attempts+1,"automatic capture retries after its deadline");
 captureSucceeds=true; ticks+=1000; input_sdl_handle();
 require(mouseCaptured && relativeMouse,"later successful recapture restores the saved preference");
 attempts=captureAttempts; ticks+=1000; input_sdl_handle();
 require(captureAttempts==attempts,"successful recapture clears pending restoration");
 prepare(true); config::MovableVMUs=true; input_sdl_handle();
 gameRunning=false; config::MovableVMUs=false; input_sdl_handle();
 require(mouseCaptured,"paused disable retains the resume preference");
 gameRunning=true; captureSucceeds=false; captureMouse(mouseCaptured); input_sdl_handle();
 require(!mouseCaptured,"failed resume is not mistaken for a restored capture");
 captureSucceeds=true; ticks+=1000; input_sdl_handle();
 require(mouseCaptured && relativeMouse,"paused restoration survives a failed resume");
 prepare(true); config::MovableVMUs=true; input_sdl_handle();
 captureSucceeds=false; config::MovableVMUs=false; input_sdl_handle();
 gameRunning=false; input_sdl_handle();
 gameRunning=true; captureMouse(mouseCaptured); input_sdl_handle();
 require(!mouseCaptured && !relativeMouse,"pause and failed resume clear stale capture state before the retry deadline");
 captureSucceeds=true; ticks+=1000; input_sdl_handle();
 require(mouseCaptured,"capture still recovers after failure then pause and resume");
 prepare(true); config::MovableVMUs=true; input_sdl_handle();
 captureSucceeds=false; config::MovableVMUs=false; input_sdl_handle();
 config::MovableVMUs=true; input_sdl_handle();
 captureSucceeds=true; config::MovableVMUs=false; input_sdl_handle();
 require(mouseCaptured,"re-enabling VMUs preserves an outstanding restore preference");
 prepare(true); config::MovableVMUs=true; input_sdl_handle();
 captureSucceeds=false; config::MovableVMUs=false; input_sdl_handle();
 config::MovableVMUs=true; input_sdl_handle(); gameRunning=false;
 config::MovableVMUs=false; input_sdl_handle();
 gameRunning=true; captureMouse(mouseCaptured); input_sdl_handle();
 require(!mouseCaptured && !relativeMouse,"re-enable then paused disable does not retain a stale retry deadline on failed resume");
 captureSucceeds=true; ticks+=1000; input_sdl_handle();
 require(mouseCaptured,"re-enable and pause cycle retains restoration until success");
 prepare(true); config::MovableVMUs=true; input_sdl_handle();
 captureSucceeds=false; config::MovableVMUs=false; input_sdl_handle();
 captureSucceeds=true; toggleRequested=true; input_sdl_handle();
 toggleRequested=true; input_sdl_handle(); ticks+=1000; input_sdl_handle();
 require(!mouseCaptured,"effective manual capture and release cancel a pending retry");
 prepare(true); config::MovableVMUs=true; input_sdl_handle(); settings.platform.console=false; input_sdl_handle();
 require(mouseCaptured && !keepVmuCursorVisible(),"arcade transition restores normal capture behavior");
 prepare(true); config::MovableVMUs=true; input_sdl_handle(); config::FloatVMUs=false; input_sdl_handle();
 require(mouseCaptured,"hiding VMUs restores prior capture");
 prepare(true); config::UseRawInput=true; config::MovableVMUs=true; input_sdl_handle();
 require(!mouseCaptured && cursorVisible==SDL_ENABLE,"raw-input enable releases capture");
 config::MovableVMUs=false; input_sdl_handle();
 require(mouseCaptured && cursorVisible==SDL_DISABLE,"raw-input disable restores capture and cursor state");
 prepare(false); config::MovableVMUs=true; input_sdl_handle();
 moveMouse(100,100); moveMouse(110,105);
 require(mo_x_delta[0]==10 && mo_y_delta[0]==5,"normal SDL absolute motion retains its deltas");
 mo_x_delta[0]=mo_y_delta[0]=0;
 // Native completion publishes a pending reset even if no SDL events were queued.
 pendingMouseReset=true;
 moveMouse(400,300);
 require(mo_x_delta[0]==0 && mo_y_delta[0]==0,"first SDL event after a native-only drag rebases without a jump");
 moveMouse(405,303);
 require(mo_x_delta[0]==5 && mo_y_delta[0]==3,"SDL motion resumes after the first rebased event");
 mo_x_delta[0]=mo_y_delta[0]=0;
#ifdef _WIN32
 testMouse.buttons[Mouse::LEFT_BUTTON]=true; blockVmuMouse=true;
 moveMouse(500,350);
 require(mo_x_delta[0]==0 && !testMouse.buttons[Mouse::LEFT_BUTTON],"suppressed SDL motion clears buttons without reaching the game");
 blockVmuMouse=false; moveMouse(550,370);
 require(mo_x_delta[0]==0 && mo_y_delta[0]==0,"resuming after suppressed SDL motion does not accumulate a jump");
 moveMouse(555,375);
 require(mo_x_delta[0]==5 && mo_y_delta[0]==5,"subsequent SDL motion is preserved after suppression");
 config::UseRawInput=true;
 RawMouse rawMouse; RAWMOUSE raw{}; raw.usFlags=MOUSE_MOVE_ABSOLUTE; raw.lLastX=raw.lLastY=10000;
 pendingMouseReset=true; rawMouse.updateState(&raw); mo_x_delta[0]=mo_y_delta[0]=0;
 blockVmuMouse=true; raw.lLastX=raw.lLastY=40000; rawMouse.updateState(&raw);
 blockVmuMouse=false; raw.lLastX=raw.lLastY=50000; rawMouse.updateState(&raw);
 require(mo_x_delta[0]==0 && mo_y_delta[0]==0,"absolute raw input resumes without replaying suppressed movement");
 raw.lLastX=raw.lLastY=51000; rawMouse.updateState(&raw);
 require(mo_x_delta[0]>0 && mo_y_delta[0]>0,"absolute raw input resumes normal deltas after rebasing");
 mo_x_delta[0]=mo_y_delta[0]=0; pendingMouseReset=true;
 raw.lLastX=raw.lLastY=60000; rawMouse.updateState(&raw);
 require(mo_x_delta[0]==0 && mo_y_delta[0]==0,"native-only drag also rebases the first absolute raw packet");
 raw.usFlags=0; raw.lLastX=7; raw.lLastY=-4; rawMouse.updateState(&raw);
 require(mo_x_delta[0]==7 && mo_y_delta[0]==-4,"ordinary relative raw packets retain their motion");
#endif
#ifdef HAVE_SDL_VMUS
 auto keyEvent=[](u32 id,int modifiers,int symbol=0,u32 type=SDL_KEYDOWN,int repeat=0) {
  SDL_Event event{}; event.key.type=type; event.key.windowID=id; event.key.repeat=repeat;
  event.key.keysym.mod=modifiers; event.key.keysym.sym=symbol;
  eventQueue.push_back(event); input_sdl_handle();
 };
 const int chord=KMOD_LALT|KMOD_LCTRL;
 void* utility=reinterpret_cast<void*>(2);
 prepare(false); config::MovableVMUs=true; input_sdl_handle(); keyboardFocus=utility;
 int keysBefore=keyboardInputs, raisesBefore=raises;
 keyEvent(2,chord);
 require(mouseCaptured && relativeMouse && keyboardFocus==window && raises==raisesBefore+1,
  "VMU CtrlAlt returns focus to the game before enabling capture");
 require(keyboardInputs==keysBefore,"VMU capture shortcut never reaches the game keyboard");
 keyEvent(1,chord);
 require(!mouseCaptured && !relativeMouse,"CtrlAlt in the game releases capture after VMU focus transfer");
 keyboardFocus=utility;
 keyEvent(2,0); keyEvent(2,0,0,SDL_KEYUP); keyEvent(2,chord,0,SDL_KEYDOWN,1);
 require(!mouseCaptured && keyboardInputs==keysBefore,"VMU ordinary keys, releases and repeats stay out of game input");
 altMapped=true; keyEvent(2,chord); altMapped=false;
 ctrlMapped=true; keyEvent(2,chord); ctrlMapped=false;
 require(!mouseCaptured && raises==raisesBefore+1,"mapped Alt or Ctrl prevents the VMU capture shortcut");
 keyEvent(99,chord);
 require(!mouseCaptured && raises==raisesBefore+1,"stale utility keyboard events cannot trigger shortcuts");
 keyEvent(2,0,SDLK_F11);
 require(window_fullscreen,"F11 still toggles the game fullscreen while a VMU has focus");
 keyEvent(2,KMOD_ALT,SDLK_RETURN);
 require(!window_fullscreen,"AltReturn exits fullscreen while a VMU has focus");
 settings.naomi.slave=true; int routedBefore=multiboardInputs; keyEvent(2,0);
 require(multiboardInputs==routedBefore,"VMU keyboard events cannot reach the multiboard master");
 settings.naomi.slave=false; keyboardFocus=window; keyEvent(1,0);
 require(keyboardInputs==keysBefore+1,"ordinary game-window keyboard input remains available");

 prepare(false); config::MovableVMUs=true; input_sdl_handle(); keyboardFocus=utility; focusImmediately=false;
 attempts=captureAttempts; keyEvent(2,chord);
 require(!mouseCaptured && !relativeMouse && captureAttempts==attempts,
  "asynchronous focus transfer never enables relative mode on the VMU");
 keyboardFocus=window; input_sdl_handle();
 require(mouseCaptured && relativeMouse && captureAttempts==attempts+1,"deferred VMU shortcut captures when game focus arrives");
 toggleRequested=true; input_sdl_handle(); config::MovableVMUs=false; input_sdl_handle();
 require(!mouseCaptured,"deferred manual capture and release supersede automatic restoration");

 prepare(true); config::MovableVMUs=true; input_sdl_handle(); keyboardFocus=utility; focusImmediately=false;
 keyEvent(2,chord); keyboardFocus=window; captureSucceeds=false; input_sdl_handle();
 require(!mouseCaptured,"failed deferred capture leaves the mouse free");
 captureSucceeds=true; config::MovableVMUs=false; input_sdl_handle();
 require(mouseCaptured,"failed deferred capture preserves the original restoration preference");

 prepare(true); config::MovableVMUs=true; input_sdl_handle(); keyboardFocus=utility; focusImmediately=false;
 config::VmuLayoutEnabled=true; config::MovableVMUs=false; attempts=captureAttempts;
 input_sdl_handle();
 require(!mouseCaptured && captureAttempts==attempts,"locking with VMU focus defers automatic capture until the game has focus");
 keyboardFocus=window; ticks+=1000; input_sdl_handle();
 require(mouseCaptured,"locking restores previous capture after the game receives focus");
 config::VmuLayoutEnabled=false;

 prepare(true); config::MovableVMUs=true; input_sdl_handle(); gameRunning=false;
 keyboardFocus=utility; focusImmediately=false; config::VmuLayoutEnabled=true; config::MovableVMUs=false;
 input_sdl_handle();
 require(!mouseCaptured,"locking while paused does not arm resume capture on the utility window");
 gameRunning=true; captureMouse(mouseCaptured); attempts=captureAttempts; input_sdl_handle();
 require(!mouseCaptured && captureAttempts==attempts,"resuming with VMU focus leaves restoration pending");
 keyboardFocus=window; ticks+=1000; input_sdl_handle();
 require(mouseCaptured,"paused lock restores capture after resume and game focus");
 config::VmuLayoutEnabled=false;

 prepare(false); config::VmuLayoutEnabled=true; keyboardFocus=utility; focusImmediately=false;
 keyEvent(2,chord); keyboardFocus=window; input_sdl_handle();
 require(mouseCaptured,"locked VMU shortcut also waits for asynchronous game focus");
 config::VmuLayoutEnabled=false;

 prepare(true); config::MovableVMUs=true; input_sdl_handle(); keyboardFocus=reinterpret_cast<void*>(3);
 raisesBefore=raises; config::MovableVMUs=false; input_sdl_handle();
 require(raises==raisesBefore && !mouseCaptured,"automatic restoration never steals focus from another application");
 keyboardFocus=window; ticks+=1000; input_sdl_handle();
 require(mouseCaptured,"automatic restoration remains pending while another application has focus");

 for (int cancel=0; cancel<3; ++cancel) {
  prepare(false); config::MovableVMUs=true; input_sdl_handle(); keyboardFocus=utility; focusImmediately=false;
  keyEvent(2,chord);
  if (cancel==0) ticks+=1000;
  else if (cancel==1) gameRunning=false;
  else config::MovableVMUs=false;
  input_sdl_handle(); gameRunning=true; keyboardFocus=window; input_sdl_handle();
  require(!mouseCaptured && !relativeMouse,"expired, paused or disabled focus request cannot capture later");
 }
#endif
#else
 require(published==0,"unsupported native VMU reset is excluded");
 prepare(true); config::MovableVMUs=true; input_sdl_handle();
 require(mouseCaptured && !keepVmuCursorVisible(),"unsupported platforms retain normal capture behavior");
#endif
 std::cout << "Capture/guard checks complete: " << checks << '\n';
}
'''
# Compile the actual production functions against deterministic SDL stubs. Missing
# source boundaries intentionally fail generation rather than testing stale copies.
Path(sys.argv[1]).write_text(
    '// Portions Copyright 2026 The Hollycast Authors\n' + prefix + suffix,
    encoding='utf-8',
)
