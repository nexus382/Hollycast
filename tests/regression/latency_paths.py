# Portions Copyright 2026 The Hollycast Authors
# Compile the production input-sampling and render-queue functions with small
# adapters so timing behavior can be checked without a running emulator.
from pathlib import Path
import argparse

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument('output_directory', type=Path)
output = parser.parse_args().output_directory
output.mkdir(parents=True, exist_ok=True)

def function(source, signature):
    start = source.index(signature)
    brace = source.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]

gamepad = (root / 'core/input/gamepad_device.cpp').read_text()
network = (root / 'core/network/ggpo.cpp').read_text()
renderer = (root / 'core/hw/pvr/Renderer_if.cpp').read_text()
shim = r'''
#include "ui/input_timing.h"
#include <cassert>
#include <cmath>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <utility>
using u32 = unsigned;
enum DreamcastKey { DC_BTN_A = 4, DC_BTN_B = 8 };
u32 kcode[4] = {~0u, ~0u, ~0u, ~0u};
int lt[4]{}, rt[4]{}, lt2[4]{}, rt2[4]{};
int joyx[4]{}, joyy[4]{}, joyrx[4]{}, joyry[4]{}, joy3x[4]{}, joy3y[4]{};
int mo_buttons[4]{}, mo_x_abs[4]{}, mo_y_abs[4]{}, kb_shift[4]{};
unsigned char kb_key[4][6]{};
double mo_x_delta[4]{}, mo_y_delta[4]{}, mo_wheel_delta[4]{};
std::mutex relPosMutex;
enum { PJTI_L, PJTI_R, PJTI_L2, PJTI_R2 };
enum { PJAI_X1, PJAI_Y1, PJAI_X2, PJAI_Y2, PJAI_X3, PJAI_Y3 };
struct MapleInputState {
    u32 kcode = ~0u;
    int halfAxes[4]{}, fullAxes[6]{}, mouseButtons{};
    struct { int x{}, y{}; } absPos;
    struct { int shift{}; unsigned char key[6]{}; } keyboard;
    struct { int x{}, y{}, wheel{}; } relPos;
};
namespace config { bool ThreadedRendering = true, DelayFrameSwapping = false, VblankPacing = false; }
namespace SettingsNew { bool capture = false; bool liveTuneActive() { return capture; } }
void os_UpdateInputState() {}
void gui_gamepad_button(DreamcastKey, bool) {}
class GamepadDevice {
    u32 pressedButtons[4]{};
public:
    void setButtonState(int port, DreamcastKey key, bool pressed);
};
'''
queue_shim = r'''
#define FC_PROFILE_SCOPE ((void)0)
struct FramebufferInfo {};
struct PvrFrameTiming { long long cycles = 0; unsigned fieldCycles = 0; };
PvrFrameTiming presentedTiming;
bool presented = false;
int fb_w_cur = 1, FB_R_SOF1 = 1;
long long sh4_sched_now64() { return 1; }
unsigned spg_getFrameCycles() { return 1; }
void setDefaultRoundingMode() {}
struct { void restoreHostRoundingMode() {} } Sh4cntx;
struct Executor { void Stop() {} } executor;
struct Emulator { bool steppingFrame() { return false; } Executor* getSh4Executor() { return &executor; } } emu;
struct Event { void Set() {} void Wait() {} bool Wait(int) { return false; } };
namespace ggpo { bool active() { return false; } }
namespace graphics_compare { void presented(long long, unsigned) {} }
namespace performance_overlay {
bool isPvrWorkRequested() { return false; }
bool currentThreadCpuTimeMicroseconds(std::uint64_t&) { return false; }
void recordPvrWork(std::uint64_t) {}
}
struct Renderer { bool Present() { return true; } } rendererValue, *renderer = &rendererValue;
class Queue {
    using lock_guard = std::lock_guard<std::mutex>;
public:
    enum MessageType { NoMessage = -1, Render, RenderFramebuffer, Present, Stop, VBlank };
    struct Message {
        Message() = default;
        Message(MessageType t, FramebufferInfo c) : type(t), config(c) {}
        MessageType type = NoMessage;
        FramebufferInfo config;
        PvrFrameTiming timing;
        input_timing::Sample input;
    };
'''
queue_tail = r'''
    void runOne() { execute(dequeue(0)); }
private:
    void drain() {}
    void render(const Message&) {} // Simulates a render that does not present.
    void renderFramebuffer(const FramebufferInfo&) {}
    input_timing::Sample inputForPresent;
    std::mutex mutex;
    Event enqueueEvent, dequeueEvent;
    std::deque<Message> queue;
};
int main() {
    GamepadDevice pad;
    MapleInputState state[4]{};
    input_timing::enabledSince = input_timing::now() - 100;

    pad.setButtonState(0, DC_BTN_A, true);
    const auto first = input_timing::pressed;
    getLocalInput(state, false);
    assert(input_timing::pending.press == 0 && input_timing::pressed == first);
    getLocalInput(state, true);
    assert(!(state[0].kcode & DC_BTN_A));
    assert(input_timing::pending.press == first && input_timing::pending.poll >= first);

    input_timing::pending = {};
    pad.setButtonState(0, DC_BTN_A, false);
    pad.setButtonState(0, DC_BTN_A, true);
    pad.setButtonState(0, DC_BTN_A, false);
    getLocalInput(state, true);
    assert(input_timing::pending.press == 0);

    SettingsNew::capture = true;
    pad.setButtonState(0, DC_BTN_A, true);
    getLocalInput(state, true);
    assert(input_timing::pressed == 0 && input_timing::pending.press == 0);
    SettingsNew::capture = false;
    getLocalInput(state, true);
    assert(input_timing::pending.press == 0);

    input_timing::latest = {};
    input_timing::pending = {};
    Queue ordered;
    ordered.enqueue(Queue::Present);
    input_timing::pending = {100, 120};
    ordered.enqueue(Queue::Present);
    ordered.runOne();
    assert(input_timing::latest.press == 0);
    ordered.runOne();
    assert(input_timing::latest.press == 100);

    input_timing::latest = {};
    config::DelayFrameSwapping = true;
    Queue skipped;
    input_timing::pending = {200, 220};
    skipped.enqueue(Queue::Render);
    skipped.runOne();
    assert(input_timing::latest.press == 0);
    skipped.enqueue(Queue::Present);
    skipped.runOne();
    assert(input_timing::latest.press == 200);

    input_timing::latest = {};
    config::DelayFrameSwapping = false;
    Queue dropped;
    input_timing::pending = {300, 320};
    for (int i = 0; i < 5; ++i) dropped.enqueue(Queue::Present);
    dropped.runOne();
    assert(input_timing::latest.press == 300);
    std::cout << "PASS local input sampling and queued presentation timing\n";
}
'''
parts = [shim, function(gamepad, 'void GamepadDevice::setButtonState('),
         function(network, 'static void getLocalInput('), queue_shim,
         function(renderer, 'void enqueue('), function(renderer, 'Message dequeue('),
         function(renderer, 'bool execute('), function(renderer, 'void present('), queue_tail]
(output / 'latency_paths.cpp').write_text('\n'.join(parts), encoding='utf-8')
