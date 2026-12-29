// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
#include "frontend.h"
#include "state_io.h"
#include "serialize.h"
#include "emulator.h"
#include "input_bindings.h"
#include "cabinet_settings.h"
#include "roms.h"
#include "nvram.h"
#ifdef HOLLYCAST_TEST_HARNESS
#include "ui/test_harness_telemetry.h"
#endif
#include "mie.h"
#include "protection.h"
#include "sound.h"
#include "audio_pacer.h"
#include "frame_worker.h"
#include "graphics/device.h"
#include "shader_presentation_gl.h"
#include "valkyrie/engine.h"
#include "audio/audiostream.h"
#include "archive/archive.h"
#include "cfg/option.h"
#include "oslib/oslib.h"
#include "oslib/storage.h"
#include "input/gamepad_device.h"
#include "input/haptic.h"
#include "input/mouse.h"
#include "hw/maple/maple_devs.h"
#include "hw/naomi/naomi_cart.h"
#include "card_reader.h"
#include "rend/gles/glcache.h"
#include "rend/osd.h"
#include "rend/postprocess/shader_chain.h"
#include "rend/transform_matrix.h"
#include "ui/imgui_driver.h"
#include "ui/gui.h"
#include "ui/performance_overlay.h"
#include "ui/settings_new.h"
#include "ui/shader_preview_layout.h"
#include "types.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <exception>
#include <functional>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

namespace hikaru::frontend {
namespace {
// Render and snapshot requests may arrive on different host threads (Android).
// One frame owns the machine; no state operation observes an in-progress frame.
std::recursive_mutex stateMutex;
std::mutex frameWorkerMutex;
std::unique_ptr<detail::FrameWorker> frameWorker;
std::atomic<uint64_t> frameGeneration{1};
constexpr size_t MaxFrameAudioSamples = 32768;
struct FrameAudioSample { s16 first, second; };
struct FrameSlot {
    std::unique_ptr<HikaruFrame, void(*)(HikaruFrame*)> packet{nullptr, hikaru_frame_destroy};
    std::array<FrameAudioSample, MaxFrameAudioSamples> audio{};
    size_t audioCount = 0;
    uint64_t generation = 0;
    HikaruEngineInputs input{};
    unsigned internalWidth = 0, internalHeight = 0, cpuClockMhz = 0;
    bool clearAudio = false, audioOverflow = false;
    bool fastForward = false, muted = false, fastForwardAudio = false, pacing = false, vsync = false;
    unsigned queuedFrames = 2600;
    double blockedSeconds = 0;
    bool traceTiming = false;
    std::chrono::steady_clock::time_point buildStart{}, buildEnd{};
};
std::array<FrameSlot, 2> frameSlots;
int pendingFrameSlot = -1, readyFrameSlot = -1;
unsigned nextFrameSlot = 0;
bool haveConsumerDrawSpan = false;
std::chrono::steady_clock::time_point previousDrawStart{}, previousDrawEnd{};
std::atomic<uint64_t> presentedGeneration{0};
std::atomic<uint64_t> loadStateEventGeneration{0};
FrameSlot* activeAudioCapture = nullptr;

void captureFrameAudio(void*, s16 left, s16 right) {
    if (!activeAudioCapture) return;
    if (activeAudioCapture->audioCount == activeAudioCapture->audio.size()) {
        activeAudioCapture->audioOverflow = true;
        return;
    }
    activeAudioCapture->audio[activeAudioCapture->audioCount++] = {right, left};
}

std::exception_ptr waitFrameWorker() {
    std::lock_guard<std::mutex> lock(frameWorkerMutex);
    return frameWorker ? frameWorker->wait() : std::exception_ptr{};
}

void recordHikaruOutputViewport(int width, int height) {
    float aspectRatio = getOutputFramebufferAspectRatio();
    if (!std::isfinite(aspectRatio) || aspectRatio <= 0.0f)
        aspectRatio = 4.0f / 3.0f;
    int viewportWidth, viewportHeight;
    if (double(width) > double(height) * aspectRatio) {
        viewportHeight = height;
        viewportWidth = int(double(viewportHeight) * aspectRatio + 0.5);
    } else {
        viewportWidth = width;
        viewportHeight = int(double(viewportWidth) / aspectRatio + 0.5);
    }
    viewportWidth = std::clamp(viewportWidth, 0, width);
    viewportHeight = std::clamp(viewportHeight, 0, height);
    performance_overlay::recordOutputViewport(viewportWidth, viewportHeight);
}
void drainFrameWorker() {
    std::lock_guard<std::mutex> lock(frameWorkerMutex);
    if (frameWorker) frameWorker->drain();
}
void stopFrameWorker() {
    std::lock_guard<std::mutex> lock(frameWorkerMutex);
    if (frameWorker) {
        frameWorker->shutdown();
        frameWorker.reset();
    }
}
void shutdownFrameWorker() {
    std::lock_guard<std::mutex> lock(frameWorkerMutex);
    if (frameWorker) {
        frameWorker->shutdown();
        frameWorker.reset();
    }
    pendingFrameSlot = readyFrameSlot = -1;
    for (auto& slot : frameSlots) slot.packet.reset();
}
void enqueueFrameWorker(std::function<void()> task) {
    std::lock_guard<std::mutex> lock(frameWorkerMutex);
    if (!frameWorker) frameWorker = std::make_unique<detail::FrameWorker>();
    frameWorker->enqueue(std::move(task));
}
std::vector<uint8_t> pendingState;
uint32_t pendingStateEncoding = HIKARU_STATE_ENCODING_CURRENT;
std::array<uint32_t, 3> stateRomHashes{};
bool stateRomHashesKnown = false;
std::unique_ptr<RomImages> images;
std::atomic<const GameDescriptor*> activeGame{nullptr};
std::unique_ptr<Mie> mie;
std::unique_ptr<CardReader> cardReader;
bool cardButtonDown = false;
std::unique_ptr<Protection> protection;
std::unique_ptr<Sound> sound;
std::unique_ptr<AudioPacer> audioPacer;
bool audioModeKnown = false, previousFastForward = false, previousMuted = false, previousPacing = false;
HikaruEngine* engine = nullptr;
std::unique_ptr<graphics::Device> nativeGraphics;
GlShaderPresentation glShaderPresentation;
// GPU objects remain owned by the render thread and its context.
std::thread::id lastOutputThread;
GraphicsContext* lastOutputContext = nullptr;
int lastOutputWidth = 0;
int lastOutputHeight = 0;
unsigned internalWidth = 0, internalHeight = 0;
float internalAspectRatio = 0;
uint64_t clocks = 0;
std::string ioError;
std::atomic<bool> resetRequested{false};
std::atomic<bool> regionRequested{false};
std::array<CoinPulseQueue, 2> credits;
std::atomic<bool> freshAudioOutput{false};
std::array<uint8_t, HIKARU_ENGINE_BRAM_SIZE> savedBram{};
bool hasSavedBram = false;
bool bramSaveAllowed = true, mieSaveAllowed = true;
std::string bramPath;
std::string mieEepromPath;
std::array<uint8_t, 4> cabinetId{};
CabinetRegion pendingRegion = CabinetRegion::Saved;
bool initializeCabinet = false;

// Bump on any payload-encoding change. The engine layout tag also rejects
// incompatible native CPU/GPU structures before state is applied.
constexpr uint32_t StateMagic = 0x534b4948, StateVersion = HIKARU_STATE_ENCODING_CURRENT;

const std::array<uint32_t, 3>& romIdentity() {
    if (!stateRomHashesKnown) {
        stateRomHashes = {romCrc32(images->boot), romCrc32(images->program), romCrc32(images->data)};
        stateRomHashesKnown = true;
    }
    return stateRomHashes;
}
std::array<char, 8> stateGameId() {
    std::array<char, 8> id{};
    const auto* game = activeGame.load();
    if (!game || !images) throw std::runtime_error("No Hikaru game is loaded");
    std::copy_n(game->identifier, std::min(std::strlen(game->identifier), id.size()), id.begin());
    return id;
}
void writeSnapshot(StateWriter& state) {
    if (!engine || !sound || !mie || !protection)
        throw std::runtime_error("Hikaru save states are available after the first game frame");
    const size_t bytes = hikaru_engine_state_size(engine, StateVersion);
    if (!bytes || bytes > StateWriter::MaxSize - 2 * 1024 * 1024)
        throw std::runtime_error("Cannot measure Hikaru machine state");
    state.reserve(bytes + 2 * 1024 * 1024);
    state.value(uint32_t(bytes));
    uint8_t* destination = state.append(bytes);
    if (!state.measuring() && hikaru_engine_save_state(engine, destination, bytes))
        throw std::runtime_error("Cannot save Hikaru machine state");
    state.value(clocks);
    mie->saveState(state);
    protection->saveState(state);
    sound->saveState(state);
    state.value(bool(cardReader));
    if (cardReader) cardReader->saveState(state);
    for (const auto& credit : credits) credit.saveState(state);
}
void readSnapshot(const std::vector<uint8_t>& bytes, uint32_t encoding) {
    StateReader state(bytes);
    uint32_t engineBytes;
    state.value(engineBytes);
    StateReader::require(engineBytes == hikaru_engine_state_size(engine, encoding), "Incompatible Hikaru machine state");
    const auto* engineData = state.view(engineBytes);
    if (hikaru_engine_load_state(engine, engineData, engineBytes, encoding))
        throw std::runtime_error("Invalid Hikaru CPU or GPU state");
    uint64_t savedClocks;
    state.value(savedClocks);
    StateReader::require(savedClocks < 200, "Invalid Hikaru I/O clock phase");
    mie->loadState(state);
    protection->loadState(state);
    sound->loadState(state);
    bool hasReader;
    state.value(hasReader);
    StateReader::require(hasReader == bool(cardReader), "Incompatible Hikaru card reader");
    if (cardReader) cardReader->loadState(state);
    for (auto& credit : credits) credit.loadState(state);
    state.finish();
    clocks = savedClocks;
}
bool applyPendingState() {
    if (pendingState.empty()) return false;
    auto restore = std::move(pendingState);
    const uint32_t encoding = pendingStateEncoding;
    pendingStateEncoding = StateVersion;
    // A rejected component must not leave a partially restored machine. Keep
    // the prior frame until every device has accepted the same snapshot.
    StateWriter backup;
    bool applying = false;
    try {
        writeSnapshot(backup);
        applying = true;
        readSnapshot(restore, encoding);
    } catch (const std::exception& error) {
        if (applying) readSnapshot(backup.data(), StateVersion);
        os_notify((std::string("Could not restore Hikaru state: ") + error.what()).c_str(), 10000);
        glcache.Reset();
        return false;
    }
    pendingRegion = CabinetRegion::Saved;
    initializeCabinet = false;
    regionRequested = resetRequested = false;
    ioError.clear();
    audioPacer->reset();
    audioModeKnown = false;
    ClearAudioOutput();
    freshAudioOutput = true;
    glcache.Reset();
    return true;
}

CabinetRegion configuredRegion(const GameDescriptor* game) {
    const int value = game == &StarWarsRacerGame ? config::HikaruStarWarsRacerRegion.get()
        : game == &SegaNascarGame ? config::HikaruNascarRegion.get()
        : game == &AirTrixGame ? config::HikaruAirTrixRegion.get()
        : game == &BraveFirefightersGame ? config::HikaruBraveRegion.get()
        : game == &VirtualOn4Game ? config::HikaruVirtualOn4Region.get() : config::HikaruPlanetRegion.get();
    return value >= -1 && value <= 2 ? static_cast<CabinetRegion>(value) : CabinetRegion::Saved;
}

bool backupCabinetSettings(const std::array<uint8_t, 128>& eeprom) {
    if (!bramSaveAllowed || !mieSaveAllowed) return false;
    auto bram = savedBram;
    if (engine && hikaru_engine_get_bram(engine, bram.data(), bram.size()) != 0) return false;
    // Capture live records too: the game may hold newer scores than the disk.
    // The first backup of either file is never overwritten by later changes.
    return backupNvram(mieEepromPath + ".before-region", eeprom)
        && (!(engine || hasSavedBram) || backupNvram(bramPath + ".before-region", bram));
}
InputDescriptors airTrixInputs = {{
    {NAOMI_START_KEY, "Start"}, {NAOMI_COIN_KEY, "Coin"},
    {NAOMI_BTN0_KEY, "Tail kick"}, {NAOMI_BTN1_KEY, "Nose kick"},
    {NAOMI_BTN2_KEY, "Cabinet left"}, {NAOMI_BTN3_KEY, "Cabinet right"},
    {NAOMI_BTN4_KEY, "Coin"},
    {NAOMI_TEST_KEY, "Test"}, {NAOMI_SERVICE_KEY, "Service"},
    {NAOMI_LEFT_KEY, "Left"}, {NAOMI_RIGHT_KEY, "Right"},
    {NAOMI_UP_KEY, "Up"}, {NAOMI_DOWN_KEY, "Down"},
}, {
    {"Yaw", Full, 0, false}, {"Roll", Full, 1, false},
}};
InputDescriptors braveFirefightersInputs = {{
    {NAOMI_START_KEY, "Start"}, {NAOMI_COIN_KEY, "Coin"},
    {NAOMI_BTN0_KEY, "Spray"}, {NAOMI_BTN1_KEY, "Fog"},
    {NAOMI_TEST_KEY, "Test"}, {NAOMI_SERVICE_KEY, "Service"},
}, {
    {"Horizontal aim", Full, 0, false}, {"Vertical aim", Full, 1, false},
}};

InputDescriptors planetHarriersInputs = {{
    {NAOMI_START_KEY, "Start"}, {NAOMI_COIN_KEY, "Coin"},
    {NAOMI_BTN0_KEY, "Bullet"}, {NAOMI_BTN1_KEY, "Missile"},
    {NAOMI_BTN2_KEY, "Bomb"}, {NAOMI_BTN3_KEY, "View left"},
    {NAOMI_BTN4_KEY, "View right"},
    {NAOMI_TEST_KEY, "Test"}, {NAOMI_SERVICE_KEY, "Service"},
}, {
    {"Stick horizontal", Full, 0, false}, {"Stick vertical", Full, 1, false},
}};

InputDescriptors virtualOn4Inputs = {{
    {NAOMI_START_KEY, "Start"}, {NAOMI_COIN_KEY, "Coin"},
    {NAOMI_BTN0_KEY, "Left trigger"}, {NAOMI_BTN1_KEY, "Right trigger"},
    {NAOMI_BTN2_KEY, "Left turbo"}, {NAOMI_BTN3_KEY, "Right turbo"},
    {NAOMI_BTN4_KEY, "Personal information"}, {NAOMI_BTN5_KEY, "Left turbo (alternate)"},
    {NAOMI_LEFT_KEY, "Lever left"}, {NAOMI_RIGHT_KEY, "Lever right"},
    {NAOMI_UP_KEY, "Lever up"}, {NAOMI_DOWN_KEY, "Lever down"},
    {NAOMI_TEST_KEY, "Test"}, {NAOMI_SERVICE_KEY, "Service"},
}, {
    {"Left lever horizontal", Full, 0, false}, {"Left lever vertical", Full, 1, false},
    {"Right lever horizontal", Full, 2, false}, {"Right lever vertical", Full, 3, false},
    {"Right trigger", Half, 4, false}, {"Left trigger", Half, 5, false},
}};

InputDescriptors starWarsRacerInputs = {{
    {NAOMI_START_KEY, "Start"}, {NAOMI_COIN_KEY, "Coin"},
    {NAOMI_BTN0_KEY, "Boost"}, {NAOMI_BTN1_KEY, "Brake"},
    {NAOMI_BTN2_KEY, "Left button"}, {NAOMI_BTN3_KEY, "Right button"},
    {NAOMI_BTN4_KEY, "Right button (gamepad)"}, {NAOMI_BTN5_KEY, "Left button (gamepad)"},
    {NAOMI_LEFT_KEY, "Left button (gamepad)"}, {NAOMI_RIGHT_KEY, "Right button (gamepad)"},
    {NAOMI_TEST_KEY, "Test"}, {NAOMI_SERVICE_KEY, "Service"},
}, {
    {"Left pod lever", Full, 1, false}, {"Right pod lever", Full, 3, false},
    {"Brake (gamepad)", Half, 4, false}, {"Boost (gamepad)", Half, 5, false},
}};

InputDescriptors segaNascarInputs = {{
    {NAOMI_START_KEY, "Start"}, {NAOMI_COIN_KEY, "Coin"},
    {NAOMI_BTN0_KEY, "Gear 1"}, {NAOMI_BTN1_KEY, "Gear 2"},
    {NAOMI_BTN2_KEY, "Gear 3"}, {NAOMI_BTN3_KEY, "Gear 4"},
    {NAOMI_BTN4_KEY, "View change"}, {NAOMI_BTN5_KEY, "Neutral"},
    {NAOMI_LEFT_KEY, "Steer left"}, {NAOMI_RIGHT_KEY, "Steer right"},
    {NAOMI_TEST_KEY, "Test"}, {NAOMI_SERVICE_KEY, "Service"},
}, {
    {"Steering wheel", Full, 0, false},
    {"Gas pedal", Half, 4, false}, {"Brake pedal", Half, 5, false},
}};

std::unique_ptr<Archive> findArchive(const std::string& game, const char* name) {
    for (const char* ext : {".zip", ".7z"}) {
        std::string filename = std::string(name) + ext;
        try {
            auto sibling = hostfs::storage().getSubPath(hostfs::storage().getParentPath(game), filename);
            if (hostfs::storage().exists(sibling)) {
                std::unique_ptr<Archive> result(OpenArchive(sibling));
                if (result) return result;
            }
        } catch (const hostfs::StorageException&) {}
        auto path = hostfs::findNaomiBios(filename);
        if (!path.empty()) {
            std::unique_ptr<Archive> result(OpenArchive(path));
            if (result) return result;
        }
    }
    throw std::runtime_error(std::string("Missing ") + name + ".zip or .7z in the game or BIOS folders");
}
std::vector<uint8_t> readRom(Archive& archive, const RomFile& rom) {
    std::unique_ptr<ArchiveFile> file(archive.OpenFile(rom.name));
    if (!file) file.reset(archive.OpenFileByCrc(rom.crc32));
    if (!file) throw std::runtime_error(std::string("Missing ROM: ") + rom.name);
    if (file->length() != rom.size) throw std::runtime_error(std::string("Incorrect ROM size: ") + rom.name);
    std::vector<uint8_t> data(rom.size);
    if (file->Read(data.data(), rom.size) != rom.size) throw std::runtime_error(std::string("Cannot read ROM: ") + rom.name);
    validateRom(rom, data);
    return data;
}
HikaruEngineMie callbacks() {
    return {nullptr,
        [](void*) { try { mie->reset(); clocks = 0; } catch (const std::exception& e) { ioError = e.what(); } },
        [](void*, unsigned size, uint32_t addr, uint64_t* value) -> int {
            try { *value = mie->readHost(addr, size); return 0; }
            catch (const std::exception& e) { ioError = e.what(); return -1; }
        },
        [](void*, unsigned size, uint32_t addr, uint64_t value) -> int {
            try { mie->writeHost(addr, uint32_t(value), size); return 0; }
            catch (const std::exception& e) { ioError = e.what(); return -1; }
        },
        [](void*, uint32_t cycles) -> int {
            try { clocks += uint64_t(cycles) * 16; mie->advanceTicks(uint32_t(clocks / 200)); clocks %= 200; return 0; }
            catch (const std::exception& e) { ioError = e.what(); return -1; }
        },
        [](void*, const HikaruEngineInputs* input) {
            try {
                JvsNode::Inputs value;
                value.test = input->test; value.service = input->service;
                for (unsigned i = 0; i < 2; ++i) { value.players[i] = input->players[i]; value.coin[i] = input->coin[i]; }
                for (unsigned i = 0; i < 8; ++i) value.analog[i] = input->analog[i];
                mie->setInputs(value);
            } catch (const std::exception& e) { ioError = e.what(); }
        },
        [](void*, int asserted) -> int {
            try { return mie->setSoundIrq(asserted != 0) ? 1 : 0; }
            catch (const std::exception& e) { ioError = e.what(); return -1; }
        }};
}
HikaruEngineProtection protectionCallbacks() {
    return {nullptr,
        [](void*) { try { protection->reset(); } catch (const std::exception& e) { ioError = e.what(); } },
        [](void*, unsigned size, uint32_t addr, uint64_t* value) -> int {
            try { *value = protection->read(addr, size); return 0; }
            catch (const std::exception& e) { ioError = e.what(); return -1; }
        },
        [](void*, unsigned size, uint32_t addr, uint64_t value) -> int {
            try { protection->write(addr, value, size); return 0; }
            catch (const std::exception& e) { ioError = e.what(); return -1; }
        }};
}
}
void load(const std::string& path) {
    shutdownFrameWorker();
    frameGeneration.fetch_add(1, std::memory_order_release);
    loadStateEventGeneration.store(0, std::memory_order_release);
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    pendingState.clear();
    pendingStateEncoding = StateVersion;
    stateRomHashesKnown = false;
    const auto filename = hostfs::storage().getFileInfo(path).name;
    const auto* selectedGame = findGame(get_file_basename(filename));
    if (!selectedGame) throw std::runtime_error("Unsupported Hikaru game archive");
    std::unique_ptr<Archive> game(OpenArchive(path));
    if (!game) throw std::runtime_error("Cannot open Hikaru game archive");
    auto bios = findArchive(path, "hikaru");
    auto mieArchive = findArchive(path, "mie");
    const RomFile* selected = nullptr;
    // The 0.92 BIOS has been exercised with Air Trix. Other known revisions
    // remain valid ROM inputs but have not received equivalent game testing.
    for (unsigned index : {1u, 0u, 2u}) {
        const auto& candidate = BootRoms[index];
        std::unique_ptr<ArchiveFile> file(bios->OpenFile(candidate.name));
        if (!file) file.reset(bios->OpenFileByCrc(candidate.crc32));
        if (file) { selected = &candidate; break; }
    }
    if (!selected) throw std::runtime_error("No supported Hikaru BIOS found in hikaru archive");
    const auto reader = [&](const RomFile& file) {
        return readRom(std::string(file.name) == selected->name ? *bios : *game, file);
    };
    RomImages loadedRoms;
    if (selectedGame == &StarWarsRacerGame)
        loadedRoms = loadStarWarsRacer(reader, selected->name);
    else if (selectedGame == &SegaNascarGame)
        loadedRoms = loadSegaNascar(reader, selected->name);
    else if (selectedGame == &VirtualOn4Game)
        loadedRoms = loadVirtualOn4(reader, selected->name);
    else if (selectedGame == &PlanetHarriersGame)
        loadedRoms = loadPlanetHarriers(reader, selected->name);
    else if (selectedGame == &BraveFirefightersGame)
        loadedRoms = loadBraveFirefighters(reader, selected->name);
    else
        loadedRoms = loadAirTrix(reader, selected->name);
    auto loadedImages = std::make_unique<RomImages>(std::move(loadedRoms));
    auto loadedMie = std::make_unique<Mie>(readRom(*mieArchive, MieBootRom));
    if (selectedGame == &SegaNascarGame)
        loadedMie->setJvsBoardProfile(JvsNode::BoardProfile::Sega83713844);
    if (selectedGame->cardReader != CardReaderModel::None) {
        // Card-capable cabinets communicate through the real MIE serial adapter.
        // The reader starts empty; selecting a saved card does not insert it.
        loadedMie->setSerialDevice([](uint8_t value) { if (cardReader) cardReader->write(value); },
            [] { return cardReader ? cardReader->read() : uint8_t(0); },
            [] { return cardReader && cardReader->available() != 0; });
    }
    auto loadedProtection = std::make_unique<Protection>(selectedGame->securityKey);
    const std::string savePrefix = selectedGame->identifier;
    auto loadedBramPath = hostfs::getFlashSavePath("", savePrefix + ".hikaru.nvmem");
    std::array<uint8_t, HIKARU_ENGINE_BRAM_SIZE> loadedBram{};
    const auto bramResult = loadNvram(loadedBramPath, loadedBram);
    auto loadedMiePath = hostfs::getFlashSavePath("", savePrefix + ".mie.eeprom");
    std::array<uint8_t, 128> loadedEeprom{};
    const auto mieResult = loadNvram(loadedMiePath, loadedEeprom);
    if (mieResult == NvramLoadResult::Loaded)
        loadedMie->restoreEeprom(std::vector<uint8_t>(loadedEeprom.begin(), loadedEeprom.end()));
    images = std::move(loadedImages); mie = std::move(loadedMie); protection = std::move(loadedProtection); clocks = 0; ioError.clear(); resetRequested = false;
    bramPath = std::move(loadedBramPath); mieEepromPath = std::move(loadedMiePath); savedBram = loadedBram; hasSavedBram = bramResult == NvramLoadResult::Loaded;
    // Preserve unreadable files for recovery; do not overwrite them on exit.
    bramSaveAllowed = bramResult != NvramLoadResult::Invalid;
    mieSaveAllowed = mieResult != NvramLoadResult::Invalid;
    if (!bramSaveAllowed || !mieSaveAllowed)
        os_notify("Hikaru save data could not be loaded. Using defaults; the original files will be preserved.", 10000);
    for (auto& queue : credits) queue.reset();
    NaomiGameInputs = selectedGame == &StarWarsRacerGame ? &starWarsRacerInputs
        : selectedGame == &SegaNascarGame ? &segaNascarInputs
        : selectedGame == &VirtualOn4Game ? &virtualOn4Inputs
        : selectedGame == &PlanetHarriersGame ? &planetHarriersInputs
        : selectedGame == &BraveFirefightersGame ? &braveFirefightersInputs : &airTrixInputs;
    // The cartridge header supplies the BIOS's four-byte cabinet identifier.
    std::copy_n(images->program.begin() + 0x136, cabinetId.size(), cabinetId.begin());
    pendingRegion = configuredRegion(selectedGame);
    // NASCAR requires a one-player cabinet; the BIOS defaults to two. Only a
    // new cabinet may adopt this default, so saved calibration is never reset.
    initializeCabinet = selectedGame == &SegaNascarGame && mieResult == NvramLoadResult::Missing;
    regionRequested = false;
    if (selectedGame->cardReader != CardReaderModel::None)
        cardReader = std::make_unique<CardReader>(hostfs::getFlashSavePath("hikaru/", std::string(selectedGame->identifier) + ".cards"),
            hostfs::getArcadeFlashPath() + ".card");
    cardButtonDown = false;
    activeGame = selectedGame;
}
namespace {
void stopForceFeedback() {
    // Clear Naomi's retained native effects too, so Resume cannot reapply a
    // prior title's torque before the restored Hikaru command is sampled.
    haptic::stopAll(0);
    GamepadDevice::ApplyForceFeedback(0, 0.f);
}
void releaseGraphicsLocked() {
    stopForceFeedback();
    graphics::Device::Scope graphicsScope(nativeGraphics.get());
    if (audioPacer) { audioPacer->reset(); audioPacer.reset(); audioModeKnown = false; }
    if (engine) {
        if (hikaru_engine_get_bram(engine, savedBram.data(), savedBram.size()) == 0) {
            hasSavedBram = true;
            if (bramSaveAllowed && !saveNvram(bramPath, savedBram)) os_notify("Could not save Hikaru battery-backed RAM", 10000);
        } else os_notify("Could not read Hikaru battery-backed RAM", 10000);
        hikaru_engine_destroy(engine); engine = nullptr; sound.reset(); internalHeight = 0; glcache.Reset();
        if (mieSaveAllowed && !saveNvram(mieEepromPath, mie->eepromContents())) os_notify("Could not save Hikaru I/O EEPROM", 10000);
    }
    nativeGraphics.reset();
    glShaderPresentation.reset();
    lastOutputContext = nullptr;
}
}
void releaseGraphics() {
    // The producer captures PCM only, but it must finish before its engine and packet storage are released.
    drainFrameWorker();
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    frameGeneration.fetch_add(1, std::memory_order_release);
    readyFrameSlot = -1;
    loadStateEventGeneration.store(0, std::memory_order_release);
    releaseGraphicsLocked();
}
void suspendGraphics() {
    drainFrameWorker();
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    const uint64_t generation = frameGeneration.fetch_add(1, std::memory_order_release) + 1;
    readyFrameSlot = -1;
    if (loadStateEventGeneration.load(std::memory_order_acquire) != 0)
        loadStateEventGeneration.store(generation, std::memory_order_release);
    graphics::Device::Scope graphicsScope(nativeGraphics.get());
    glShaderPresentation.reset();
    lastOutputContext = nullptr;
    if (!engine) { nativeGraphics.reset(); return; }
    if (hikaru_engine_get_bram(engine, savedBram.data(), savedBram.size()) == 0) {
        hasSavedBram = true;
        if (bramSaveAllowed && !saveNvram(bramPath, savedBram)) os_notify("Could not save Hikaru battery-backed RAM", 10000);
    }
    if (mieSaveAllowed && !saveNvram(mieEepromPath, mie->eepromContents())) os_notify("Could not save Hikaru I/O EEPROM", 10000);
    hikaru_engine_discard_frames(engine);
    freshAudioOutput = true;
    ClearAudioOutput();
    if (hikaru_engine_release_graphics(engine) != 0)
        os_notify("Could not release Hikaru graphics", 10000);
    internalHeight = 0;
    glcache.Reset();
    nativeGraphics.reset();
}
const GameDescriptor* loadedGame() { return activeGame.load(); }
bool gamepadPresetEnabled() {
    const auto* game = loadedGame();
    if (game == &SegaNascarGame) return config::HikaruNascarGamepad;
    if (game == &StarWarsRacerGame) return config::HikaruStarWarsRacerGamepad;
    if (game == &VirtualOn4Game) return config::HikaruVirtualOn4TwinStick;
    if (game == &PlanetHarriersGame) return config::HikaruPlanetDpadStick;
    if (game == &AirTrixGame) return config::HikaruAirTrixDpadBoard;
    return game == &BraveFirefightersGame && config::HikaruBraveGamepad;
}
bool cardReaderAvailable() {
    const auto* game = loadedGame();
    return game && game->cardReader != CardReaderModel::None;
}
CardReaderInfo cardReaderInfo() {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    return cardReader ? cardReader->info() : CardReaderInfo{};
}
void cardAction() {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    if (cardReader && !cardReader->cardAction()) {
        const auto info = cardReader->info();
        if (!info.error.empty()) os_notify(info.error.c_str(), 6000);
    }
}
void selectCard(const std::string& filename) {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    if (cardReader && !cardReader->select(filename)) os_notify(cardReader->info().error.c_str(), 6000);
}
void unload() {
    shutdownFrameWorker();
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    activeGame = nullptr;
    GamepadDevice::RefreshGamepadPresets();
    stopForceFeedback();
    pendingRegion = CabinetRegion::Saved;
    initializeCabinet = false;
    pendingState.clear();
    pendingStateEncoding = StateVersion;
    stateRomHashesKnown = false;
    frameGeneration.fetch_add(1, std::memory_order_release);
    loadStateEventGeneration.store(0, std::memory_order_release);
    releaseGraphicsLocked();
    protection.reset(); mie.reset(); cardReader.reset(); images.reset();
    cardButtonDown = false;
    ioError.clear(); resetRequested = false; NaomiGameInputs = nullptr;
    hasSavedBram = false; bramPath.clear(); mieEepromPath.clear();
}
bool stateReady() {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    return engine && sound && images && pendingState.empty();
}
void serialize(Serializer& target) {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    try {
        if (target.rollback() || !pendingState.empty())
            throw std::runtime_error("Hikaru state operation is not ready");
        const auto id = stateGameId();
        StateWriter state(target.dryrun());
        writeSnapshot(state);
        const auto& hashes = romIdentity();
        const uint64_t layout = hikaru_engine_state_layout(StateVersion);
        const uint32_t length = uint32_t(state.size());
        const uint32_t checksum = target.dryrun() ? 0 : romCrc32(state.data());
        target << StateMagic << StateVersion << layout;
        target.serialize(id.data(), id.size());
        target.serialize(hashes.data(), hashes.size());
        target << length << checksum;
        if (target.dryrun()) target.skip(length);
        else target.serialize(state.data().data(), state.size());
    } catch (const std::exception& error) {
        throw Serializer::Exception(error.what());
    }
}
void deserialize(Deserializer& source) {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    try {
        if (source.rollback()) throw std::runtime_error("Hikaru rollback states are unsupported");
        uint32_t magic, version, length, checksum;
        uint64_t layout;
        std::array<char, 8> id{};
        std::array<uint32_t, 3> hashes{};
        source >> magic >> version >> layout;
        source.deserialize(id.data(), id.size());
        source.deserialize(hashes.data(), hashes.size());
        source >> length >> checksum;
        StateReader::require(magic == StateMagic, "Incompatible Hikaru state format or platform");
        validateStateEncoding(version, layout, hikaru_engine_state_layout(HIKARU_STATE_ENCODING_LEGACY),
            hikaru_engine_state_layout(StateVersion));
        StateReader::require(id == stateGameId() && hashes == romIdentity(), "Hikaru state belongs to different ROMs or BIOS");
        StateReader::require(length && length <= StateWriter::MaxSize && length == source.remaining(),
            "Invalid Hikaru state length");
        std::vector<uint8_t> bytes(length);
        source.deserialize(bytes.data(), bytes.size());
        StateReader::require(romCrc32(bytes) == checksum, "Hikaru state checksum mismatch");
        pendingState = std::move(bytes);
        pendingStateEncoding = version;
        frameGeneration.fetch_add(1, std::memory_order_release);
        if (engine) hikaru_engine_discard_frames(engine);
        loadStateEventGeneration.store(0, std::memory_order_release);
        resetRequested = regionRequested = false;
        pendingRegion = CabinetRegion::Saved;
        initializeCabinet = false;
    } catch (const std::exception& error) {
        throw Deserializer::Exception(error.what());
    }
}
void requestReset() { resetRequested = true; }
void requestCabinetRegion() { regionRequested = true; }
void insertCredit(unsigned player) {
    if (player < credits.size()) credits[player].enqueue();
}
// A backend write can wait indefinitely for consumer progress. Drain the CPU producer before audio teardown,
// without holding stateMutex, so a worker can finish machine state and publish its bounded PCM packet.
void pauseAudio() {
    stopForceFeedback();
    // Never wait for a producer while holding stateMutex: the producer needs
    // it to finish a machine boundary, and audio backend writes stay on render.
    drainFrameWorker();
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        const uint64_t generation = frameGeneration.fetch_add(1, std::memory_order_release) + 1;
        readyFrameSlot = -1;
        if (engine) hikaru_engine_discard_frames(engine);
        if (loadStateEventGeneration.load(std::memory_order_acquire) != 0)
            loadStateEventGeneration.store(generation, std::memory_order_release);
        freshAudioOutput = true;
    }
#ifndef LIBRETRO
    performance_overlay::clearSh4ThreadSample();
#endif
}// InitAudio has already supplied an empty backend. Defer DSP work to its
// producer thread and avoid reopening non-queue backends to clear it again.
void resumeAudio() { freshAudioOutput = true; }
namespace {
#ifndef LIBRETRO
struct HikaruSh4SampleRegistration {
    HikaruSh4SampleRegistration() { performance_overlay::resetSh4ThreadSample(); }
    ~HikaruSh4SampleRegistration() { performance_overlay::clearSh4ThreadSample(); }
};
#endif
struct AudioCaptureScope {
    explicit AudioCaptureScope(FrameSlot* slot) { activeAudioCapture = slot; }
    ~AudioCaptureScope() { activeAudioCapture = nullptr; }
};
void beginAudioFrame(FrameSlot& frame) {
    const bool freshOutput = freshAudioOutput.exchange(false);
    if (freshOutput) audioModeKnown = false;
    if (!audioModeKnown || frame.fastForward != previousFastForward
            || frame.muted != previousMuted || frame.pacing != previousPacing) {
        audioPacer->reset();
        if (!freshOutput) frame.clearAudio = true;
        audioModeKnown = true;
        previousFastForward = frame.fastForward;
        previousMuted = frame.muted;
        previousPacing = frame.pacing;
    }
    if (audioPacer->beginFrame(frame.pacing && !frame.fastForward && !frame.muted,
                               frame.queuedFrames, frame.blockedSeconds))
        frame.clearAudio = true;
}
void buildFrame(FrameSlot& frame, bool workerThread) {
#ifndef LIBRETRO
    if (workerThread) {
        static thread_local HikaruSh4SampleRegistration registration;
        performance_overlay::resetSh4ThreadSample();
    } else {
        performance_overlay::resetSh4ThreadSample();
    }
#endif
    std::unique_lock<std::recursive_mutex> stateLock(stateMutex);
    if (frame.generation != frameGeneration.load(std::memory_order_acquire))
        return;
    frame.buildStart = frame.traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    frame.audioCount = 0;
    frame.audioOverflow = false;
    frame.clearAudio = false;
    {
        AudioCaptureScope capture(&frame);
        beginAudioFrame(frame);
        for (unsigned i = 0; i < credits.size(); ++i)
            frame.input.coin[i] = credits[i].sample(frame.input.coin[i]);
        ioError.clear();
        int result;
        {
            Sound::FrameScope audioFrame(*sound);
            if (!audioFrame.acquired())
                throw std::runtime_error("Hikaru sound context is already active");
            result = hikaru_engine_build_frame(engine, &frame.input, frame.packet.get());
        }
        std::string error;
        if (!ioError.empty()) error = ioError;
        else if (result != 0) error = hikaru_engine_last_error(engine);
        if (frame.audioOverflow) error = "Hikaru frame exceeded its bounded audio buffer";
        frame.buildEnd = frame.traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        stateLock.unlock();
        if (!error.empty()) throw std::runtime_error(error);
    }
#ifndef LIBRETRO
    performance_overlay::recordSh4Vblank();
#endif
}
}
static bool renderFrame() {
    static const bool traceTiming = [] {
        const char* value = std::getenv("HIKARU_TRACE_TIMING");
        return value && value[0] && (value[0] != '0' || value[1] != '\0');
    }();
    const auto renderStart = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    // A paused step must produce and display the same frame, with no next frame in flight.
    const bool stepping = emu.steppingFrame();
    const bool threaded = config::ThreadedRendering.get() && !stepping;
    const auto workerWaitStart = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    int completedSlot = -1;
    if (pendingFrameSlot >= 0) {
        completedSlot = pendingFrameSlot;
        const auto workerError = waitFrameWorker();
        pendingFrameSlot = -1;
        if (workerError) {
            readyFrameSlot = -1;
            std::rethrow_exception(workerError);
        }
    }
    if (!threaded) stopFrameWorker();
    const auto workerWaitEnd = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const double workerWaitMs = traceTiming
        ? std::chrono::duration<double, std::milli>(workerWaitEnd - workerWaitStart).count() : 0;
    double buildOverlapMs = 0;
    if (traceTiming && completedSlot >= 0 && haveConsumerDrawSpan) {
        const auto& completed = frameSlots[completedSlot];
        const auto overlapStart = std::max(completed.buildStart, previousDrawStart);
        const auto overlapEnd = std::min(completed.buildEnd, previousDrawEnd);
        if (overlapEnd > overlapStart)
            buildOverlapMs = std::chrono::duration<double, std::milli>(overlapEnd - overlapStart).count();
    }
    std::unique_lock<std::recursive_mutex> stateLock(stateMutex);
    if (completedSlot >= 0) {
        if (frameSlots[completedSlot].generation == frameGeneration.load(std::memory_order_acquire))
            readyFrameSlot = completedSlot;
        else
            readyFrameSlot = -1;
    }
    if (!images || !mie || !protection || !activeGame) throw FlycastException("Hikaru ROMs are not loaded");
    // A requested API takes effect after the current UI frame has completed.
    // Never use a new backend with the context that is being replaced.
    auto* graphicsContext = GraphicsContext::Instance();
    if (!graphicsContext) return false;
    const auto requested = config::RendererType.get();
    const auto current = graphicsContext->renderType();
    const bool gl = isOpenGL(requested);
    const bool dx11 = requested == RenderType::DirectX11 || requested == RenderType::DirectX11_OIT;
    const bool currentDx11 = current == RenderType::DirectX11 || current == RenderType::DirectX11_OIT;
    if (isOpenGL(current) != gl || isVulkan(current) != isVulkan(requested)
            || isMetal(current) != isMetal(requested) || currentDx11 != dx11) return false;
    if (!gl && !isMetal(requested) && !isVulkan(requested) && !dx11)
        throw FlycastException("The selected graphics API has no Hikaru renderer");
    if (gl) {
        auto* context = dynamic_cast<GLGraphicsContext*>(graphicsContext);
        if (!context || context->getMajorVersion() < 3 ||
            (!context->isGLES() && context->getMajorVersion() == 3 && context->getMinorVersion() < 2) || !glGetString(GL_VERSION))
            throw FlycastException("Hikaru OpenGL requires OpenGL 3.2 or OpenGL ES 3.0");
    }
    const int topInset = std::max(0, getScaledTopInset());
    const bool shaderPreview = SettingsNew::shaderLiveTuneActive();
    int outputWidth = settings.display.width;
    // GL draws from the bottom of the window; native presenters place this same
    // canvas below the menu. Fit the game once inside the usable area on every API.
    const int drawableHeight = settings.display.height - topInset;
    int outputHeight = drawableHeight;
    if (outputWidth <= 0 || outputHeight <= 0) return false;
    if (shaderPreview) {
        const auto pane = SettingsNew::shaderPreviewLayout(outputWidth, settings.display.height, topInset);
        outputWidth = std::max(1, pane.gameWidth);
        outputHeight = std::max(1, pane.gameHeight);
    }
    if (resetRequested.exchange(false)) {
        if (cardReader) cardReader->reset();
        frameGeneration.fetch_add(1, std::memory_order_release);
        readyFrameSlot = -1;
        loadStateEventGeneration.store(0, std::memory_order_release);
        releaseGraphicsLocked();
        ClearAudioOutput();
        freshAudioOutput = true;
        pendingRegion = configuredRegion(loadedGame());
    }
    if (regionRequested.exchange(false)) {
        const uint64_t generation = frameGeneration.fetch_add(1, std::memory_order_release) + 1;
        readyFrameSlot = -1;
        if (engine) hikaru_engine_discard_frames(engine);
        if (loadStateEventGeneration.load(std::memory_order_acquire) != 0)
            loadStateEventGeneration.store(generation, std::memory_order_release);
        pendingRegion = configuredRegion(loadedGame());
    }
    if (pendingState.empty() && (pendingRegion != CabinetRegion::Saved || initializeCabinet)
            && !mie->eepromWritePending()) {
        const auto original = mie->eepromContents();
        auto updated = original;
        const bool erased = std::all_of(original.begin(), original.end(), [](uint8_t value) { return value == 0xff; });
        auto regionResult = initializeCabinet && erased ? CabinetRegionResult::PendingInitialization
            : applyCabinetRegion(updated, cabinetId, pendingRegion);
        if (regionResult == CabinetRegionResult::PendingInitialization && engine && erased) {
            std::array<uint8_t, 128> biosDefaults{};
            if (hikaru_engine_get_cabinet_defaults(engine, biosDefaults.data(), biosDefaults.size()) == 0)
                regionResult = initializeErasedCabinetRegion(updated, biosDefaults, cabinetId, pendingRegion,
                    initializeCabinet ? 1u : 0u);
        }
        if (regionResult == CabinetRegionResult::Changed) {
            if (!backupCabinetSettings(original)) {
                os_notify("Could not back up cabinet settings. Original settings retained.", 10000);
            } else {
                // The BIOS caches country in RAM. Preserve BRAM and teardown
                // before replacing the EEPROM; never interrupt its serial I/O.
                // For an erased chip, adopt only validated working records
                // generated by the BIOS itself, then boot with the new country.
                if (engine) {
                    frameGeneration.fetch_add(1, std::memory_order_release);
                    readyFrameSlot = -1;
                    loadStateEventGeneration.store(0, std::memory_order_release);
                    releaseGraphicsLocked();
                    ClearAudioOutput();
                    freshAudioOutput = true;
                }
                if (saveNvram(mieEepromPath, updated)) {
                    mie->restoreEeprom(std::vector<uint8_t>(updated.begin(), updated.end()));
                    os_notify("Cabinet settings applied. Calibration and saved records retained.", 5000);
                } else {
                    os_notify("Could not save cabinet settings. Original settings retained.", 10000);
                }
            }
            pendingRegion = CabinetRegion::Saved;
            initializeCabinet = false;
        } else if (regionResult != CabinetRegionResult::PendingInitialization) {
            pendingRegion = CabinetRegion::Saved;
            initializeCabinet = false;
            if (regionResult == CabinetRegionResult::Invalid)
                os_notify("Cabinet settings do not match this game. Region was not changed.", 10000);
        }
    }
    if (!gl && !nativeGraphics) {
        std::unique_ptr<graphics::Backend> backend;
#ifdef USE_METAL
        if (isMetal(requested)) backend = graphics::makeMetalBackend();
#endif
#ifdef USE_VULKAN
        if (isVulkan(requested)) backend = graphics::makeVulkanBackend();
#endif
#if defined(HAVE_D3D11) && !defined(LIBRETRO)
        if (dx11) backend = graphics::makeDx11Backend();
#endif
        if (!backend) throw FlycastException("The selected Hikaru renderer is unavailable in this build");
        nativeGraphics = std::make_unique<graphics::Device>(std::move(backend));
    }
    if (nativeGraphics) nativeGraphics->begin(unsigned(outputWidth), unsigned(outputHeight));
    std::optional<graphics::Device::Scope> graphicsScope;
    graphicsScope.emplace(nativeGraphics.get());
    if (!engine) {
        HikaruEngineRoms roms{images->boot.data(), images->boot.size(), images->program.data(), images->program.size(), images->data.data(), images->data.size(), 1};
        auto io = callbacks(); std::array<char, 512> error{};
        auto security = protectionCallbacks();
        const auto game = activeGame == &StarWarsRacerGame ? HIKARU_ENGINE_GAME_SWRACER
            : activeGame == &SegaNascarGame ? HIKARU_ENGINE_GAME_SGNASCAR
            : activeGame == &VirtualOn4Game ? HIKARU_ENGINE_GAME_VON4
            : activeGame == &PlanetHarriersGame ? HIKARU_ENGINE_GAME_PHARRIER
            : activeGame == &BraveFirefightersGame ? HIKARU_ENGINE_GAME_BRAVEFF : HIKARU_ENGINE_GAME_AIRTRIX;
        engine = hikaru_engine_create_game(game, &roms, &io, &security, 0, unsigned(outputWidth), unsigned(outputHeight), 1, error.data(), error.size());
        glcache.Reset();
        if (nativeGraphics) nativeGraphics->checkError();
        if (!engine) throw FlycastException(std::string("Hikaru renderer: ") + error.data());
        if (hasSavedBram && hikaru_engine_set_bram(engine, savedBram.data(), savedBram.size()) != 0)
            throw FlycastException("Cannot restore Hikaru battery-backed RAM");
        audioPacer = std::make_unique<AudioPacer>(captureFrameAudio, nullptr);
        audioModeKnown = false;
        sound = std::make_unique<Sound>([](void*, s16 left, s16 right) {
            const auto* frame = activeAudioCapture;
            // Opt-in diagnostics report signal levels only; no audio is saved.
            static const bool trace = std::getenv("HIKARU_TRACE_AUDIO") != nullptr;
            static uint64_t energy = 0;
            static unsigned samples = 0, peak = 0;
            static auto started = std::chrono::steady_clock::now();
            if (trace) {
                const int l = left, r = right;
                energy += uint64_t(l * l) + uint64_t(r * r);
                peak = std::max(peak, unsigned(std::max(std::abs(l), std::abs(r))));
                if (++samples == 44100) {
                    hikaru::Sound::BoardDiagnostics boardDiag[2]{};
                    const bool boardOk0 = sound && sound->diagnostics(0, boardDiag[0]);
                    const bool boardOk1 = sound && sound->diagnostics(1, boardDiag[1]);
                    std::fprintf(stderr, "Hikaru boards: b0 arm=%d pc=%08x keys=%u peak=%u mv=%u status=%08x bank=%08x/%08x cmds=%u bytes=%u | b1 arm=%d pc=%08x keys=%u peak=%u mv=%u status=%08x bank=%08x/%08x cmds=%u bytes=%u\n",
                                 boardOk0 ? int(boardDiag[0].armEnabled) : -1, boardOk0 ? boardDiag[0].armPc : 0,
                                 boardOk0 ? boardDiag[0].keys : 0, boardOk0 ? boardDiag[0].peak : 0, boardOk0 ? boardDiag[0].masterVolume : 0, boardOk0 ? boardDiag[0].status : 0,
                                 boardOk0 ? boardDiag[0].bankReady : 0, boardOk0 ? boardDiag[0].bankRequest : 0,
                                 boardOk0 ? boardDiag[0].queuedCommands : 0, boardOk0 ? boardDiag[0].bankBytes : 0,
                                 boardOk1 ? int(boardDiag[1].armEnabled) : -1, boardOk1 ? boardDiag[1].armPc : 0,
                                 boardOk1 ? boardDiag[1].keys : 0, boardOk1 ? boardDiag[1].peak : 0, boardOk1 ? boardDiag[1].masterVolume : 0, boardOk1 ? boardDiag[1].status : 0,
                                 boardOk1 ? boardDiag[1].bankReady : 0, boardOk1 ? boardDiag[1].bankRequest : 0,
                                 boardOk1 ? boardDiag[1].queuedCommands : 0, boardOk1 ? boardDiag[1].bankBytes : 0);
                    if (boardOk0) std::fprintf(stderr, "Hikaru b0 channels: %s\n", boardDiag[0].channels);
                    if (boardOk1) std::fprintf(stderr, "Hikaru b1 channels: %s\n", boardDiag[1].channels);
                    const auto output = audioOutputDiagnostics();
                    const auto now = std::chrono::steady_clock::now();
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - started).count();
                    started = now;
                    std::fprintf(stderr, "Hikaru audio: frames=%u elapsed_ms=%lld peak=%u mean_square=%llu backend=%s requested=%llu silent=%llu underruns=%llu dropped=%llu mixed=%llu clipped=%llu board_saturated=%llu tempo=%.3f paced=%llu pending=%u max_pending=%u pace_dropped=%llu queued=%u blocked_s=%.3f input_buffered=%u fast_forward=%d muted=%d pacing=%d vsync=%d\n",
                                 samples, static_cast<long long>(elapsed), peak, static_cast<unsigned long long>(energy / (2 * samples)), audioOutputBackend(),
                                 static_cast<unsigned long long>(output.requestedFrames), static_cast<unsigned long long>(output.silentFrames),
                                 static_cast<unsigned long long>(output.underruns), static_cast<unsigned long long>(output.droppedFrames),
                                 static_cast<unsigned long long>(sound->mixedSamples()), static_cast<unsigned long long>(sound->mixedClippedSamples()),
                                 static_cast<unsigned long long>(sound->boardSaturatedSamples()), audioPacer->tempo(),
                                 static_cast<unsigned long long>(audioPacer->outputFrames()), audioPacer->pendingFrames(),
                                 audioPacer->maxPendingFrames(), static_cast<unsigned long long>(audioPacer->discardedFrames()),
                                 (frame ? frame->queuedFrames : 0), (frame ? frame->blockedSeconds : 0), audioPacer->bufferedInputFrames(),
                                 int(frame && frame->fastForward), int(frame && frame->muted),
                                 int(frame && frame->pacing), int(frame && frame->vsync));
                    energy = 0; samples = peak = 0;
                }
            }
            submitOutputSample(*audioPacer, left, right, frame && frame->muted,
                               frame && frame->fastForward, frame && frame->fastForwardAudio);
        }, nullptr);
        auto audio = sound->callbacks();
        if (hikaru_engine_set_sound(engine, &audio) != 0)
            throw FlycastException(std::string("Hikaru sound: ") + hikaru_engine_last_error(engine));
    }
    if (hikaru_engine_restore_graphics(engine, 0, unsigned(outputWidth), unsigned(outputHeight)) != 0)
        throw FlycastException(std::string("Hikaru renderer: ") + hikaru_engine_last_error(engine));
    const bool restoredState = applyPendingState();
    if (restoredState)
        loadStateEventGeneration.store(frameGeneration.load(std::memory_order_acquire), std::memory_order_release);
    const unsigned cpuClockMhz = unsigned(std::clamp(config::Sh4Clock.get(), 100, 300));
    if (int(cpuClockMhz) != config::Sh4Clock.get())
        config::Sh4Clock.set(int(cpuClockMhz));
    if (hikaru_engine_set_cpu_clock_mhz(engine, cpuClockMhz) != 0)
        throw FlycastException(std::string("Hikaru CPU clock: ") + hikaru_engine_last_error(engine));
    const auto sorting = config::HikaruSorting.get() == config::HikaruSortingMode::PerPixel
        ? HIKARU_TRANSPARENCY_PER_PIXEL
        : config::HikaruSorting.get() == config::HikaruSortingMode::PerStrip
            ? HIKARU_TRANSPARENCY_PER_STRIP : HIKARU_TRANSPARENCY_PER_TRIANGLE;
    if (hikaru_engine_set_transparency_sorting(engine, sorting) != 0)
        throw FlycastException(std::string("Hikaru sorting: ") + hikaru_engine_last_error(engine));
    if (hikaru_engine_set_transparency_peel_capacity(engine, unsigned(std::clamp(config::HikaruMaxLayers.get(), 1, int(HIKARU_MAX_TRANSPARENCY_LAYERS)))) != 0)
        throw FlycastException("Invalid Hikaru per-pixel layer capacity");
    const auto transparencyBudget = config::PixelBufferSize.get();
    if (transparencyBudget <= 0 || hikaru_engine_set_transparency_memory_budget(engine, uint64_t(transparencyBudget)) != 0)
        throw FlycastException("Invalid Hikaru per-pixel memory budget");
    const int requestedHeight = config::RenderResolution.get();
    float requestedAspectRatio = 4.0f / 3.0f;
    if (config::Widescreen && !config::Rotate90 && !config::EmulateFramebuffer) {
        requestedAspectRatio = config::SuperWidescreen && settings.display.height > 0
            ? float(settings.display.width) / settings.display.height : 16.0f / 9.0f;
        requestedAspectRatio = std::max(requestedAspectRatio, 4.0f / 3.0f);
    }
    if (unsigned(requestedHeight) != internalHeight || requestedAspectRatio != internalAspectRatio) {
        if (hikaru_engine_set_internal_resolution(engine, unsigned(requestedHeight), requestedAspectRatio) != 0)
            throw FlycastException(std::string("Hikaru renderer: ") + hikaru_engine_last_error(engine));
        internalHeight = unsigned(requestedHeight);
        internalWidth = unsigned(std::round(double(internalHeight) * requestedAspectRatio / 2.0) * 2.0);
        internalAspectRatio = requestedAspectRatio;
        // The producer has completed before taking stateMutex. Discard the
        // previous shape instead of stretching its queued picture for one frame;
        // the replacement must replay any texture invalidations in that packet.
        if (readyFrameSlot >= 0) {
            readyFrameSlot = -1;
            hikaru_engine_discard_frames(engine);
        }
    }
    // The preceding CPU frame has completed under stateMutex. Host device
    // calls stay on the render/input thread, outside the emulation worker.
    // A paused wheel must stay idle until continuous play resumes.
    if (!stepping && loadedGame() == &SegaNascarGame)
        GamepadDevice::ApplyForceFeedback(0, mie->nascarSteeringForce());
    std::array<ControllerInputs, 2> controllers{};
    if (!shaderPreview)
        for (unsigned i = 0; i < controllers.size(); ++i)
            controllers[i] = {kcode[i], joyx[i], joyy[i], lt[i], rt[i], joyrx[i], joyry[i]};
    if (cardReader) {
        // Hikaru does not execute Maple DMA, where other systems consume this
        // action. Use its host edge here, once, across all assigned controllers.
        bool pressed = false;
        for (unsigned port = 0; port < 4; ++port)
            pressed |= (kcode[port] & DC_BTN_INSERT_CARD) == 0;
        if (pressed && !cardButtonDown && !gui_is_open() && !shaderPreview) cardAction();
        cardButtonDown = pressed;
    }
    const auto* game = loadedGame();
    auto input = bindCabinetInputs(game, controllers, config::HikaruAirTrixDpadBoard, config::HikaruPlanetDpadStick,
        config::HikaruVirtualOn4TwinStick, config::HikaruNascarGamepad, mie->inputs().players[1],
        config::HikaruStarWarsRacerGamepad);

    if (game == &BraveFirefightersGame) {
        if (config::HikaruBraveMouseAim && !gui_is_open()) {
            // Absolute pointer aim, like touch: position inside the
            // picture becomes the full analog range. The last pointer
            // position is held every frame; falling back to the pad
            // value while the pointer rests snapped the hose to the
            // pad's centered axes. Pad/keyboard aim still applies on
            // frames before the pointer first moves.
            static float aimFx = 0.5f, aimFy = 0.5f;
            static s32 lastMouseX = -1, lastMouseY = -1;
            static float wheelAccum = 0.0f;
            const s32 mx = mo_x_abs[0], my = mo_y_abs[0];
            if (!shaderPreview && (mx != lastMouseX || my != lastMouseY)) {
                // mo_x_abs/mo_y_abs are native 640x480 picture coords;
                // letterbox offsets were removed when they were stored.
                aimFx = std::clamp(float(mx) / 640.0f, 0.0f, 1.0f);
                aimFy = std::clamp(float(my) / 480.0f, 0.0f, 1.0f);
            }
            lastMouseX = mx; lastMouseY = my;
            // While the pointer is captured for play, SDL delivers
            // relative motion instead of absolute positions, so the
            // absolute values freeze. Integrate the relative deltas
            // (native units) into the held aim; Hikaru has no other
            // consumer for them, so consuming them here is safe.
            {
                std::lock_guard<std::mutex> lock(relPosMutex);
                if (!shaderPreview) {
                    aimFx = std::clamp(aimFx + mo_x_delta[0] / 640.0f, 0.0f, 1.0f);
                    aimFy = std::clamp(aimFy + mo_y_delta[0] / 480.0f, 0.0f, 1.0f);
                }
                mo_x_delta[0] = 0.0f;
                mo_y_delta[0] = 0.0f;
            }
            input.analog[0] = uint16_t(aimFx * 65535.0f);
            input.analog[1] = uint16_t(aimFy * 65535.0f);
            // Buttons, active-low in mo_buttons: left sprays, right is
            // the fog hold (hold right, then spray with left), middle
            // is Start. OR them in so they work regardless of which
            // device is assigned to the port; other bindings unchanged.
            u8 buttons = 0xff;
            if (!shaderPreview)
                for (unsigned port = 0; port < 4; ++port) buttons &= mo_buttons[port];
            if (!(buttons & (1 << 2))) input.players[0] |= 0x0200;
            // Fog hold: set both JVS push-2 positions. The cabinet's
            // second switch byte is unassigned in the Brave mapping,
            // so the extra bit cannot collide with a bound control.
            if (!(buttons & (1 << 1))) input.players[0] |= 0x0100 | 0x0080;
            if (!(buttons & (1 << 3))) input.players[0] |= 0x8000;
            if (traceTiming) {
                static u8 lastButtons = 0xff;
                if (buttons != lastButtons) {
                    std::fprintf(stderr, "Hikaru mouse buttons: raw=%02x players=%04x\n",
                                 unsigned(buttons), unsigned(input.players[0]));
                    lastButtons = buttons;
                }
            }
            wheelAccum = shaderPreview ? 0.0f : wheelAccum + mo_wheel_delta[0];
            mo_wheel_delta[0] = 0.0f;
            while (wheelAccum >= 1.0f) { wheelAccum -= 1.0f; insertCredit(0); }
            while (wheelAccum <= -1.0f) { wheelAccum += 1.0f; }
        }
    }
    GLint target = 0;
    if (!nativeGraphics) {
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
        const auto capture = glShaderPresentation.begin(uint32_t(target), outputWidth, outputHeight);
        if (capture == uint32_t(target) && shaderPreview) {
            // A failed capture must leave the game visible in the normal viewport.
            SettingsNew::closeShaderLiveTune();
            outputWidth = settings.display.width;
            outputHeight = drawableHeight;
        }
        target = GLint(capture);
    }
    // The chain discovers depth bindings when it activates. Subsequent frames
    // export the matching depth canvas only while that chain asks for it.
    const bool exportDepth = postprocess::hasConfiguredShaderSelection()
            && (nativeGraphics ? nativeGraphics->needsSceneDepth() : glShaderPresentation.needsSceneDepth());
    hikaru_engine_set_depth_output(engine, exportDepth);
    const auto present = [&](uint32_t depthTexture) {
        {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            lastOutputThread = std::this_thread::get_id();
            lastOutputContext = graphicsContext;
            lastOutputWidth = outputWidth;
            lastOutputHeight = outputHeight;
        }
        if (nativeGraphics)
            nativeGraphics->present(depthTexture);
        else
            glShaderPresentation.present(drawableHeight - outputHeight, depthTexture);
    };
    hikaru_engine_set_output_aspect_ratio(engine, getOutputFramebufferAspectRatio());
    hikaru_engine_resize(engine, uint32_t(target), unsigned(outputWidth), unsigned(outputHeight));
    if (!threaded && readyFrameSlot >= 0
            && frameSlots[readyFrameSlot].generation == frameGeneration.load(std::memory_order_acquire)) {
        // A mode switch drains the accepted packet and presents it once before returning to direct run_frame.
        FrameSlot& completed = frameSlots[readyFrameSlot];
        readyFrameSlot = -1;
        std::array<char, 512> drawError{};
        stateLock.unlock();
        const int drawResult = hikaru_engine_draw_frame(engine, completed.packet.get(), drawError.data(), drawError.size());
        glcache.Reset();
        if (nativeGraphics) nativeGraphics->checkError();
        if (drawResult != 0) throw FlycastException(std::string("Hikaru renderer: ") + drawError.data());
        const uint32_t depthTexture = exportDepth ? hikaru_engine_depth_texture(engine) : 0;
        performance_overlay::recordGuestFrame();
        performance_overlay::recordRenderedResolution(640, 480,
            completed.internalWidth, completed.internalHeight);
        recordHikaruOutputViewport(outputWidth, outputHeight);
        if (completed.clearAudio) ClearAudioOutput();
        for (size_t i = 0; i < completed.audioCount; ++i)
            WriteSample(completed.audio[i].first, completed.audio[i].second);
        graphicsScope.reset();
        present(depthTexture);
        if (imguiDriver) {
            imguiDriver->setFrameRendered();
            if (!nativeGraphics) gui_display_osd();
            glcache.Reset();
        }
        presentedGeneration.store(completed.generation, std::memory_order_release);
        haveConsumerDrawSpan = false;
        return true;
    }
    if (!threaded) {
        // Preserve the original single-thread path: run_frame builds and draws directly, with no packet copies.
        readyFrameSlot = -1;
        FrameSlot& audioFrame = frameSlots[0];
        audioFrame.generation = frameGeneration.load(std::memory_order_acquire);
        audioFrame.input = input;
        audioFrame.internalWidth = internalWidth;
        audioFrame.internalHeight = internalHeight;
        audioFrame.cpuClockMhz = cpuClockMhz;
        audioFrame.fastForward = settings.input.fastForwardMode;
        audioFrame.muted = settings.aica.muteAudio;
        audioFrame.fastForwardAudio = config::FastForwardAudio;
        audioFrame.pacing = config::HikaruAudioPacing;
        audioFrame.vsync = config::VSync;
        audioFrame.queuedFrames = AudioOutputQueuedFrames();
        audioFrame.blockedSeconds = audioOutputBlockedSeconds();
        audioFrame.traceTiming = traceTiming;
        audioFrame.audioCount = 0;
        audioFrame.audioOverflow = false;
        audioFrame.clearAudio = false;
        const auto engineStart = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        int result;
        {
            AudioCaptureScope capture(&audioFrame);
            beginAudioFrame(audioFrame);
            for (unsigned i = 0; i < credits.size(); ++i)
                input.coin[i] = credits[i].sample(input.coin[i]);
            ioError.clear();
            Sound::FrameScope audioScope(*sound);
            if (!audioScope.acquired())
                throw FlycastException("Hikaru sound context is already active");
#ifndef LIBRETRO
            performance_overlay::resetSh4ThreadSample();
#endif
            result = hikaru_engine_run_frame(engine, &input);
        }
        const auto engineEnd = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        glcache.Reset();
        if (nativeGraphics) nativeGraphics->checkError();
        if (result || !ioError.empty() || audioFrame.audioOverflow) {
            const std::string error = audioFrame.audioOverflow ? "Hikaru frame exceeded its bounded audio buffer"
                : !ioError.empty() ? ioError : hikaru_engine_last_error(engine);
            stateLock.unlock();
            throw FlycastException(error);
        }
#ifndef LIBRETRO
        performance_overlay::recordSh4Vblank();
#endif
        const uint32_t depthTexture = exportDepth ? hikaru_engine_depth_texture(engine) : 0;
        performance_overlay::recordGuestFrame();
        performance_overlay::recordRenderedResolution(640, 480,
            internalWidth, internalHeight);
        recordHikaruOutputViewport(outputWidth, outputHeight);
        stateLock.unlock();
        if (audioFrame.clearAudio) ClearAudioOutput();
        const double audioBlockedStart = traceTiming ? audioOutputBlockedSeconds() : 0;
        for (size_t i = 0; i < audioFrame.audioCount; ++i)
            WriteSample(audioFrame.audio[i].first, audioFrame.audio[i].second);
        const double audioWaitMs = traceTiming
            ? std::max(0.0, audioOutputBlockedSeconds() - audioBlockedStart) * 1000 : 0;
        graphicsScope.reset();
        const auto presentStart = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        present(depthTexture);
        const auto presentEnd = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        if (imguiDriver) {
            imguiDriver->setFrameRendered();
            if (!nativeGraphics) gui_display_osd();
            glcache.Reset();
        }
        presentedGeneration.store(audioFrame.generation, std::memory_order_release);
        haveConsumerDrawSpan = false;
        if (traceTiming) {
            static unsigned frames;
            static double runMs, waitMs, totalMs, maxMs, presentMs, outputWaitMs;
            const auto end = std::chrono::steady_clock::now();
            const double frameRunMs = std::chrono::duration<double, std::milli>(engineEnd - engineStart).count();
            const double frameTotalMs = std::chrono::duration<double, std::milli>(end - renderStart).count();
            runMs += frameRunMs;
            waitMs += workerWaitMs;
            totalMs += frameTotalMs;
            maxMs = std::max(maxMs, frameTotalMs);
            presentMs += std::chrono::duration<double, std::milli>(presentEnd - presentStart).count();
            outputWaitMs += audioWaitMs;
            if (++frames == 60) {
                std::fprintf(stderr, "Hikaru frontend timing: frames=%u serial_run_ms=%.3f worker_wait_ms=%.3f total_ms=%.3f max_ms=%.3f native_present_ms=%.3f audio_wait_ms=%.3f cpu_mhz=%u api=%s sorting=%s height=%u threaded=0\n",
                    frames, runMs / frames, waitMs / frames, totalMs / frames, maxMs, presentMs / frames, outputWaitMs / frames, cpuClockMhz, gl ? "opengl" : isMetal(requested) ? "metal" : dx11 ? "dx11" : "vulkan", sorting == HIKARU_TRANSPARENCY_PER_PIXEL ? "pixel" : sorting == HIKARU_TRANSPARENCY_PER_STRIP ? "strip" : "triangle", internalHeight);
                frames = 0;
                runMs = waitMs = totalMs = maxMs = presentMs = outputWaitMs = 0;
            }
        }
#ifdef HOLLYCAST_TEST_HARNESS
        test_harness::telemetry::hikaruFrame(input);
#endif
        return true;
    }
    const uint64_t currentGeneration = frameGeneration.load(std::memory_order_acquire);
    int displayIndex = readyFrameSlot;
    if (displayIndex >= 0 && frameSlots[displayIndex].generation != currentGeneration) {
        readyFrameSlot = -1;
        displayIndex = -1;
    }
    const bool bootstrap = displayIndex < 0;
    unsigned buildIndex = bootstrap ? (nextFrameSlot++ % frameSlots.size()) : unsigned(1 - displayIndex);
    FrameSlot* displaySlot = bootstrap ? &frameSlots[buildIndex] : &frameSlots[displayIndex];
    FrameSlot* buildSlot = nullptr;
    auto configureFrameSlot = [&](FrameSlot& slot) {
        if (!slot.packet) {
            slot.packet.reset(hikaru_frame_create());
            if (!slot.packet) throw std::bad_alloc();
        }
        slot.generation = currentGeneration;
        slot.input = input;
        slot.internalWidth = internalWidth;
        slot.internalHeight = internalHeight;
        slot.cpuClockMhz = cpuClockMhz;
        slot.fastForward = settings.input.fastForwardMode;
        slot.muted = settings.aica.muteAudio;
        slot.fastForwardAudio = config::FastForwardAudio;
        slot.pacing = config::HikaruAudioPacing;
        slot.vsync = config::VSync;
        slot.queuedFrames = AudioOutputQueuedFrames();
        slot.blockedSeconds = audioOutputBlockedSeconds();
        slot.traceTiming = traceTiming;
        slot.audioCount = 0;
        slot.audioOverflow = false;
        slot.clearAudio = false;
    };
    if (bootstrap) {
        configureFrameSlot(*displaySlot);
        // Prime one packet before the first consumer draw. The next request can
        // then run while this packet is drawn, including after load/reset.
        stateLock.unlock();
        buildFrame(*displaySlot, false);
        if (displaySlot->generation != frameGeneration.load(std::memory_order_acquire))
            return false;
        buildIndex = unsigned(1 - int(buildIndex));
        buildSlot = &frameSlots[buildIndex];
        configureFrameSlot(*buildSlot);
    } else {
        buildSlot = &frameSlots[buildIndex];
        configureFrameSlot(*buildSlot);
        stateLock.unlock();
    }
    if (displaySlot->generation != frameGeneration.load(std::memory_order_acquire))
        return false;
    enqueueFrameWorker([index = buildIndex] { buildFrame(frameSlots[index], true); });
    pendingFrameSlot = int(buildIndex);
    readyFrameSlot = -1;
    std::array<char, 512> drawError{};
    double drawMs = 0, nativePresentMs = 0, audioWaitMs = 0;
    const auto drawStart = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const int drawResult = hikaru_engine_draw_frame(engine, displaySlot->packet.get(), drawError.data(), drawError.size());
    const auto drawEnd = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    drawMs = traceTiming ? std::chrono::duration<double, std::milli>(drawEnd - drawStart).count() : 0;
    glcache.Reset();
    if (nativeGraphics) nativeGraphics->checkError();
    graphicsScope.reset();
    if (drawResult != 0) throw FlycastException(std::string("Hikaru renderer: ") + drawError.data());
    const uint32_t depthTexture = exportDepth ? hikaru_engine_depth_texture(engine) : 0;
    performance_overlay::recordGuestFrame();
    const unsigned renderedHeight = displaySlot->internalHeight;
    performance_overlay::recordRenderedResolution(640, 480, displaySlot->internalWidth, renderedHeight);
    recordHikaruOutputViewport(outputWidth, outputHeight);
    if (displaySlot->clearAudio) ClearAudioOutput();
    const double blockedStart = traceTiming ? audioOutputBlockedSeconds() : 0;
    for (size_t i = 0; i < displaySlot->audioCount; ++i)
        WriteSample(displaySlot->audio[i].first, displaySlot->audio[i].second);
    if (traceTiming)
        audioWaitMs = std::max(0.0, audioOutputBlockedSeconds() - blockedStart) * 1000;
    const auto presentStart = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    present(depthTexture);
    const auto presentEnd = traceTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    nativePresentMs = traceTiming ? std::chrono::duration<double, std::milli>(presentEnd - presentStart).count() : 0;
    if (imguiDriver) {
        imguiDriver->setFrameRendered();
        if (!nativeGraphics) gui_display_osd();
        glcache.Reset();
    }
    presentedGeneration.store(displaySlot->generation, std::memory_order_release);
    previousDrawStart = drawStart;
    previousDrawEnd = drawEnd;
    haveConsumerDrawSpan = true;
    if (traceTiming) {
        static unsigned frames;
        static uint64_t frameNumber;
        static double buildMs, consumerDrawMs, workerWaitTotalMs, overlapMs, totalMs, maximumMs, presentMs, audioBlockedMs;
        const auto end = std::chrono::steady_clock::now();
        const double frameBuildMs = displaySlot->buildEnd > displaySlot->buildStart
            ? std::chrono::duration<double, std::milli>(displaySlot->buildEnd - displaySlot->buildStart).count() : 0;
        const double frameTotalMs = std::chrono::duration<double, std::milli>(end - renderStart).count();
        ++frameNumber;
        if (frameTotalMs >= 100)
            std::fprintf(stderr, "Hikaru slow frame: game=%s frame=%llu total_ms=%.3f build_ms=%.3f worker_wait_ms=%.3f draw_ms=%.3f audio_wait_ms=%.3f\n",
                         game->identifier, static_cast<unsigned long long>(frameNumber),
                         frameTotalMs, frameBuildMs, workerWaitMs, drawMs, audioWaitMs);
        buildMs += frameBuildMs;
        consumerDrawMs += drawMs;
        workerWaitTotalMs += workerWaitMs;
        overlapMs += buildOverlapMs;
        totalMs += frameTotalMs;
        maximumMs = std::max(maximumMs, frameTotalMs);
        presentMs += nativePresentMs;
        audioBlockedMs += audioWaitMs;
        if (++frames == 60) {
            std::fprintf(stderr, "Hikaru frontend timing: frames=%u producer_ms=%.3f draw_ms=%.3f worker_wait_ms=%.3f build_overlap_ms=%.3f consumer_ms=%.3f max_ms=%.3f native_present_ms=%.3f audio_wait_ms=%.3f cpu_mhz=%u api=%s sorting=%s height=%u threaded=%d\n",
                         frames, buildMs / frames, consumerDrawMs / frames, workerWaitTotalMs / frames, overlapMs / frames,
                         totalMs / frames, maximumMs, presentMs / frames, audioBlockedMs / frames, displaySlot->cpuClockMhz,
                         gl ? "opengl" : isMetal(requested) ? "metal" : dx11 ? "dx11" : "vulkan",
                         sorting == HIKARU_TRANSPARENCY_PER_PIXEL ? "pixel" : sorting == HIKARU_TRANSPARENCY_PER_STRIP ? "strip" : "triangle",
                         renderedHeight, int(threaded));
            frames = 0;
            buildMs = consumerDrawMs = workerWaitTotalMs = overlapMs = totalMs = maximumMs = presentMs = audioBlockedMs = 0;
        }
    }
#ifdef HOLLYCAST_TEST_HARNESS
    test_harness::telemetry::hikaruFrame(displaySlot->input);
#endif
    return true;
}
void framePresented() {
    const uint64_t displayed = presentedGeneration.exchange(0, std::memory_order_acq_rel);
    const uint64_t current = frameGeneration.load(std::memory_order_acquire);
    uint64_t restored = loadStateEventGeneration.load(std::memory_order_acquire);
    if (displayed != 0 && displayed == current && displayed == restored
            && loadStateEventGeneration.compare_exchange_strong(restored, 0, std::memory_order_acq_rel)) {
        EventManager::event(Event::LoadState);
    } else if (restored != 0 && restored != current) {
        loadStateEventGeneration.compare_exchange_strong(restored, 0, std::memory_order_acq_rel);
    }
}
bool getLastFrame(std::vector<uint8_t>& rgb, int& width, int& height) {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    if (!lastOutputContext || lastOutputThread != std::this_thread::get_id()
            || GraphicsContext::Instance() != lastOutputContext)
        return false;
    if (!nativeGraphics && !glGetString(GL_VERSION))
        return false;
    try {
        std::vector<uint8_t> rgba(size_t(lastOutputWidth) * lastOutputHeight * 4);
        const bool captured = nativeGraphics
            ? nativeGraphics->readOutput(rgba.data(), lastOutputWidth, lastOutputHeight)
            : hikaru_engine_read_gl_output(engine, lastOutputWidth, lastOutputHeight, rgba.data());
        if (!captured)
            return false;

        width = width > 0 ? std::min(width, lastOutputWidth) : lastOutputWidth;
        height = std::max(1, width * lastOutputHeight / lastOutputWidth);
        rgb.resize(size_t(width) * height * 3);
        for (int y = 0; y < height; ++y) {
            const int sourceY = lastOutputHeight - 1 - y * lastOutputHeight / height;
            for (int x = 0; x < width; ++x) {
                const int sourceX = x * lastOutputWidth / width;
                const auto* pixel = rgba.data() + (size_t(sourceY) * lastOutputWidth + sourceX) * 4;
                std::copy_n(pixel, 3, rgb.data() + (size_t(y) * width + x) * 3);
            }
        }
        return true;
    } catch (const std::exception& error) {
        WARN_LOG(RENDERER, "Hikaru screenshot readback failed: %s", error.what());
        return false;
    }
}

bool render() {
    try { return renderFrame(); }
    catch (const FlycastException&) { throw; }
    catch (const std::exception& e) { throw FlycastException(std::string("Hikaru graphics: ") + e.what()); }
}

#ifdef HOLLYCAST_TEST_HARNESS
bool harnessState(HikaruHarnessState& state, std::array<uint32_t, 3>& romCrc32) {
    // These callbacks run on the render owner. Drain before stateMutex because
    // the frame producer also takes stateMutex while executing the machine.
    drainFrameWorker();
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    if (!engine || !images || hikaru_engine_harness_state(engine, &state) != 0) return false;
    romCrc32 = romIdentity();
    return true;
}

bool harnessRead(unsigned region, uint32_t offset, uint8_t *data, size_t size) {
    // Keep the same producer-before-state lock order as the other snapshots.
    drainFrameWorker();
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    return engine && hikaru_engine_harness_read(engine, region, offset, data, size) == 0;
}
#endif

}
