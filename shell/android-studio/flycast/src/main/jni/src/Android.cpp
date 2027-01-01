// Portions Copyright 2026 The Hollycast Authors
#include "types.h"
#include "hw/naomi/naomi_cart.h"
#include "audio/audiostream.h"
#include "imgread/common.h"
#include "ui/gui.h"
#include "rend/osd.h"
#include "rend/vulkan/android_power.h"
#include "cfg/cfg.h"
#include "log/LogManager.h"
#include "wsi/context.h"
#include "emulator.h"
#include "ui/mainui.h"
#include "cfg/option.h"
#include "stdclass.h"
#include "oslib/oslib.h"
#include "frontend_input_queue.h"
#ifdef USE_BREAKPAD
#include "client/linux/handler/exception_handler.h"
#endif
#include "jni_util.h"
#include "android_storage.h"
#include "http_client.h"
#include "achievements/achievements.h"
#include "android_locale.h"
#include "swappy_display_mode.h"
#include "imgui.h"

#ifdef HOLLYCAST_APK_ASSETS
#include "oslib/resources.h"
#include <android/asset_manager_jni.h>
#endif
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <jni.h>
#include <limits>
#include <mutex>
#include <unistd.h>
#include <exception>
#include <stdexcept>
#include <atomic>
#include <utility>

JavaVM* g_jvm;
namespace jni
{
	thread_local JVMAttacher jvm_attacher;
}

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_screenCharacteristics(JNIEnv *env, jobject obj, jfloat screenDpi, jfloat refreshRate)
{
	settings.display.dpi = screenDpi;
	settings.display.refreshRate = std::max(std::round(refreshRate), 60.f);
}

static std::atomic<bool> game_started{false};
static std::atomic<bool> hikaruGuestLoaded{false};
static std::atomic<int> adaptivePressure{0};

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_AdaptivePowerMonitor_setPressure(JNIEnv *, jclass, jint pressure)
{
	adaptivePressure.store(pressure, std::memory_order_relaxed);
}

int adaptive_resolution::androidAdaptivePressure()
{
	return adaptivePressure.load(std::memory_order_relaxed);
}

//stuff for saving prefs
jobject g_emulator;
jmethodID saveAndroidSettingsMid;
static ANativeWindow *g_window = nullptr;

// Activity
jobject g_activity;
extern jmethodID showScreenKeyboardMid;
static jmethodID onGameStateChangeMid;
static jmethodID setVmuDisplayModeMid;
extern jmethodID setVGamepadEditModeMid;
static jmethodID showAlertDialogMid;
static jmethodID copySensitiveTextToClipboardMid;
static jmethodID getClipboardTextMid;
static jmethodID setClipboardTextMid;
static jmethodID pasteNetplayCodeMid;
static jmethodID setSwappyDisplayModeActiveMid;
static std::mutex activityRegistrationMutex;

static void emuEventCallback(Event event, void *)
{
	switch (event)
	{
	case Event::Start:
		hikaruGuestLoaded = settings.platform.isHikaru();
		break;
	case Event::Terminate:
		hikaruGuestLoaded = false;
		break;
	case Event::Pause:
	case Event::Resume:
		game_started = event == Event::Resume;
		break;
	default:
		return;
	}

	// The activity can be unregistered while a guest event is in flight.
	JNIEnv *env = jni::env();
	jobject activity;
	jmethodID stateChanged, setVmuMode;
	{
		std::lock_guard lock(activityRegistrationMutex);
		if (g_activity == nullptr)
			return;
		activity = env->NewLocalRef(g_activity);
		stateChanged = onGameStateChangeMid;
		setVmuMode = setVmuDisplayModeMid;
	}
	const jni::Object activityRef(activity);
	if (activity == nullptr)
		return;
	if (event == Event::Pause || event == Event::Resume)
		env->CallVoidMethod(activity, stateChanged, event == Event::Resume);
	if (event != Event::Pause && !env->ExceptionCheck())
	{
		// Keep the LCD visible in the pause menu and pick up changed settings on resume.
		const bool show = event != Event::Terminate && settings.platform.isConsole() && config::VmuSecondaryScreen;
		env->CallVoidMethod(activity, setVmuMode, show ? config::VmuSecondaryScreenScaling.get() : -1);
	}
}

static FrontendInputQueue inputActions;
static thread_local bool isRenderThread = false;

bool os_IsRenderThread()
{
	return isRenderThread;
}

static bool usesFrontendThread()
{
	return emu.usesSharedRendering() || hikaruGuestLoaded.load();
}

void os_DispatchInputAction(void (*action)())
{
	if (usesFrontendThread())
		inputActions.post(action);
	else
		action();
}

void os_DoEvents()
{
	// Java input callbacks can arrive while this thread is running the guest CPU.
	inputActions.drain();
}

void common_linux_setup();

#if defined(USE_BREAKPAD)
static bool dumpCallback(const google_breakpad::MinidumpDescriptor& descriptor, void* context, bool succeeded)
{
    if (succeeded)
    {
        __android_log_print(ANDROID_LOG_ERROR, "Flycast", "Minidump saved to '%s'\n", descriptor.path());
        registerCrash(descriptor.path());
    }
	return succeeded;
}

static google_breakpad::ExceptionHandler *exceptionHandler;

#endif

#ifndef LIBRETRO
#include "ui/remoteplay/cloudflare_tunnel.h"
#endif

extern "C" JNIEXPORT jstring JNICALL Java_com_hollycast_emulator_emu_JNIdc_initEnvironment(JNIEnv *env, jobject obj, jobject emulator, jstring filesDirectory, jstring homeDirectory, jstring jlocale, jstring nativeLibraryDirectory)
{
    bool first_init = false;

    // Keep reference to global JVM and Emulator objects
    if (g_jvm == NULL)
        env->GetJavaVM(&g_jvm);
    if (g_emulator == NULL)
    {
#ifdef HOLLYCAST_APK_ASSETS
        // Keep the Java manager alive for the lifetime of the native process,
        // independently of activity recreation and UI configuration changes.
        jmethodID getAssets = env->GetMethodID(env->GetObjectClass(emulator), "getAssets", "()Landroid/content/res/AssetManager;");
        if (getAssets == nullptr)
            return nullptr; // Pending JNI exception.
        jobject assets = env->CallObjectMethod(emulator, getAssets);
        if (env->ExceptionCheck())
            return nullptr;
        static jobject assetRef = env->NewGlobalRef(assets);
        if (assetRef == nullptr)
            return env->ExceptionCheck() ? nullptr : env->NewStringUTF("Cannot access Android assets.");
        AAssetManager *manager = AAssetManager_fromJava(env, assetRef);
        if (manager == nullptr)
            return env->ExceptionCheck() ? nullptr : env->NewStringUTF("Cannot open Android assets.");
        resource::setAssetManager(manager);
#endif
        first_init = true;
        g_emulator = env->NewGlobalRef(emulator);
        saveAndroidSettingsMid = env->GetMethodID(env->GetObjectClass(emulator), "SaveAndroidSettings", "(Ljava/lang/String;)V");
    }
    if (first_init)
    {
    	LogManager::Init();
    	i18n::init(env);
#ifndef LIBRETRO
        remoteplay::setAndroidCloudflaredDirectory(jni::String(nativeLibraryDirectory, false).to_string());
#endif
    }

#if defined(USE_BREAKPAD)
    if (exceptionHandler == nullptr)
    {
    	jni::String directory(homeDirectory, false);
    	if (directory.empty())
    		directory = jni::String(filesDirectory, false);

        google_breakpad::MinidumpDescriptor descriptor(directory.to_string());
        exceptionHandler = new google_breakpad::ExceptionHandler(descriptor, nullptr, dumpCallback, nullptr, true, -1);
    }
#endif
    // Initialize platform-specific stuff
    common_linux_setup();

    // Set home directory based on User config
	jni::String home(homeDirectory, false);
    if (!home.empty())
    {
    	std::string path = home.to_string();
		if (path.back() != '/')
			path += '/';
		set_user_config_dir(path);
		add_system_data_dir(path);
		std::string data_path = path + "data/";
		set_user_data_dir(data_path);
		if (!file_exists(data_path))
		{
			if (!make_directory(data_path))
			{
				WARN_LOG(BOOT, "Cannot create 'data' directory");
				set_user_data_dir(path);
			}
		}
    }
    INFO_LOG(BOOT, "Config dir is: %s", get_writable_config_path("").c_str());
    INFO_LOG(BOOT, "Data dir is:   %s", get_writable_data_path("").c_str());

    if (first_init)
    {
        // Do one-time initialization
		EventManager::listen(Event::Start, emuEventCallback);
		EventManager::listen(Event::Terminate, emuEventCallback);
    	EventManager::listen(Event::Pause, emuEventCallback);
    	EventManager::listen(Event::Resume, emuEventCallback);
        jstring msg = nullptr;
        int rc = flycast_init(0, nullptr);
        if (rc == -1)
            msg = env->NewStringUTF(i18n::T("Memory initialization failed"));
        return msg;
    }
    else {
		return nullptr;
	}
}

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_setExternalStorageDirectories(JNIEnv *env, jobject obj, jobjectArray jpathList, jboolean refreshArtwork)
{
	jni::ObjectArray<jni::String> pathList(jpathList, false);
    std::string paths;
    int obj_len = pathList.size();
    for (int i = 0; i < obj_len; ++i)
    {
        if (!paths.empty())
            paths += ":";
        paths += pathList[i].to_string();
    }
    setenv("FLYCAST_HOME", paths.c_str(), 1);
    // onCreate supplies storage roots before the first library fetch. A forced
    // refresh here would bypass the user's cached-library startup preference.
    if (refreshArtwork == JNI_TRUE || config::LibraryScanOnStartup)
        gui_refresh_files(refreshArtwork == JNI_TRUE);
}

static bool stopEmu(bool* wasRunning = nullptr, std::vector<u8>* thumbnail = nullptr)
{
	const bool frontendGuest = usesFrontendThread();
	if (frontendGuest || thumbnail != nullptr)
	{
		try {
			// A queued save/load can temporarily leave the emulator in Loaded.
			// Check whether to resume only after those actions have completed.
			auto paused = inputActions.postPause([thumbnail] {
				const bool running = emu.running();
				emu.stop();
				emu.finishPendingPause();
				if (running && thumbnail != nullptr && dc_savestateAllowed())
				{
					try {
						gui_captureStateThumbnail(*thumbnail);
					} catch (const std::exception& e) {
						thumbnail->clear();
						WARN_LOG(SAVESTATE, "Could not capture Android autosave thumbnail: %s", e.what());
					}
				}
				return running;
			});
			if (paused.valid() || frontendGuest)
			{
				if (!paused.valid() && emu.running())
					return false;
				const bool running = paused.valid() && paused.get();
				game_started = false;
				if (wasRunning != nullptr)
					*wasRunning = running;
				return true;
			}
		} catch (const std::exception& e) {
			WARN_LOG(COMMON, "Could not acknowledge Android pause: %s", e.what());
			return false;
		}
	}
	if (!emu.running())
	{
		game_started = false;
	}
	else
	{
		try {
			emu.stop();
		} catch (const FlycastException& e) {
			game_started = false;
			return false;
		}
	}
	return true;
}

static std::vector<u8> autosaveThumbnail;
static bool lifecycleStateSaved = false;

static void *savestateThreadFunc(void *)
{
	lifecycleStateSaved = dc_savestate(dc_getAutoSaveSlot(), autosaveThumbnail.data(), autosaveThumbnail.size());
	autosaveThumbnail.clear();
	return nullptr;
}

static cThread savestateThread(savestateThreadFunc, nullptr, "Flycast-save");

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_setGameUri(JNIEnv *env, jobject obj, jstring jfileName)
{
    std::string fileName = jni::String(jfileName, false).to_string();
	if (!fileName.empty())
	{
		NOTICE_LOG(BOOT, "Game Disk URI: '%s'", fileName.c_str());
		savestateThread.WaitToEnd();
		const bool saveOnUnload = !std::exchange(lifecycleStateSaved, false);
		const bool frontendGuest = usesFrontendThread();
		if (game_started || frontendGuest)
		{
			if (!stopEmu() && frontendGuest)
				return;
			gui_stop_game({}, saveOnUnload);
		}
		std::string path = fileName.substr(0, 7) == "file://" ? fileName.substr(7) : fileName;
		gui_start_game(fileName);
	}
}

//stuff for microphone
jobject sipemu;
jmethodID getmicdata;
jmethodID startRecordingMid;
jmethodID stopRecordingMid;

jni::ShortArray jsamples;
jmethodID writeBufferMid;
jmethodID audioInitMid;
jmethodID audioTermMid;
static jobject g_audioBackend;

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_setupMic(JNIEnv *env,jobject obj,jobject sip)
{
    sipemu = env->NewGlobalRef(sip);
    getmicdata = env->GetMethodID(env->GetObjectClass(sipemu),"getData","(I)[B");
    startRecordingMid = env->GetMethodID(env->GetObjectClass(sipemu),"startRecording","(I)V");
    stopRecordingMid = env->GetMethodID(env->GetObjectClass(sipemu),"stopRecording","()V");
}

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_pause(JNIEnv *env,jobject obj)
{
	// A confirmed menu restart must not resume the guest during activity suspension.
	gui_set_restart_suspended(true);
	bool wasRunning = true;
	std::vector<u8> thumbnail;
	const bool autosave = config::AutoSaveState;
	if (config::GGPOEnable)
	{
		if (stopEmu())
			gui_stop_game();
	}
	else if ((game_started || usesFrontendThread())
			&& stopEmu(&wasRunning, autosave ? &thumbnail : nullptr) && wasRunning)
	{
		game_started = true; // restart when resumed
		if (autosave) {
			savestateThread.WaitToEnd();
			lifecycleStateSaved = false;
			autosaveThumbnail = std::move(thumbnail);
			savestateThread.Start();
		}
	}
}

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_resume(JNIEnv *env,jobject obj)
{
	// Keep Restart suspended until the background state writer releases the guest.
	savestateThread.WaitToEnd();
	lifecycleStateSaved = false;
	if (!game_started)
	{
		gui_set_restart_suspended(false);
		return;
	}
	if (usesFrontendThread())
	{
		inputActions.post([] {
			// Keep the resume marker until the render thread can consume it.
			if (!emu.running() && game_started.exchange(false))
				emu.start();
		});
		gui_set_restart_suspended(false);
		return;
	}
	game_started = false;
	emu.start();
	gui_set_restart_suspended(false);
}

void input_term();

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_stop(JNIEnv *env,jobject obj)
{
	const bool frontendGuest = usesFrontendThread();
	if (!stopEmu() && frontendGuest)
		return;
	savestateThread.WaitToEnd();
	gui_stop_game({}, !std::exchange(lifecycleStateSaved, false));
	input_term();
}

static void *render_thread_func(void *)
{
	isRenderThread = true;
	try {
		initRenderApi(g_window);

		mainui_loop(false);
	} catch (const std::exception& e) {
		inputActions.setActive(false);
		ANativeWindow_release(g_window);
	    g_window = nullptr;
	    jni::String message(e.what());
	    jni::env()->CallVoidMethod(g_activity, showAlertDialogMid, (jstring)message);
	    return nullptr;
	} catch (...) {
		inputActions.setActive(false);
		throw;
	}

	inputActions.setActive(false);
	termRenderApi();
	ANativeWindow_release(g_window);
    g_window = nullptr;

    return nullptr;
}

static cThread render_thread(render_thread_func, nullptr, "Flycast-rend");

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_rendinitNative(JNIEnv * env, jobject obj, jobject surface, jint width, jint height)
{
	if (render_thread.thread.joinable())
	{
		if (surface == nullptr)
		{
			mainui_stop();
	        render_thread.WaitToEnd();
		}
		else
		{
			settings.display.width = std::max(width, 1);
			settings.display.height = std::max(height, 1);
		    mainui_reinit();
		}
	}
	else if (surface != nullptr)
	{
        g_window = ANativeWindow_fromSurface(env, surface);
        mainui_start();
		inputActions.setActive(true);
		try {
			render_thread.Start();
		} catch (...) {
			inputActions.setActive(false);
			throw;
		}
	}
}

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_guiOpenSettings(JNIEnv *env, jobject obj)
{
	os_DispatchInputAction(gui_open_settings);
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_hollycast_emulator_emu_JNIdc_guiIsOpen(JNIEnv *env, jobject obj)
{
    return gui_is_open();
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_hollycast_emulator_emu_JNIdc_guiShouldCaptureMenuTouch(JNIEnv *env, jobject obj,
		jfloat x, jfloat y)
{
	return gui_is_menu_touch_target(x, y);
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_hollycast_emulator_emu_JNIdc_guiIsContentBrowser(JNIEnv *env,jobject obj)
{
    return gui_is_content_browser();
}

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_guiSetInsets(JNIEnv *env, jobject obj, jint left, jint right, jint top, jint bottom)
{
	gui_set_insets(left, right, top, bottom);
}

extern "C" JNIEXPORT jlong JNICALL Java_com_hollycast_emulator_emu_JNIdc_getVmuScreen(JNIEnv *env, jclass,
		jint vmuId, jlong lastRevision, jintArray dst)
{
	constexpr int PixelCount = std::size(vmu_lcd_data[0]);
	if (dst == nullptr || env->GetArrayLength(dst) < PixelCount)
		return lastRevision;
	jint pixels[PixelCount];
	const u64 revision = vmu_window::copyScreenIfChanged(vmuId, lastRevision, pixels);
	if (revision != static_cast<u64>(lastRevision))
		env->SetIntArrayRegion(dst, 0, PixelCount, pixels);
	return static_cast<jlong>(revision);
}

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_JNIdc_postRestore(JNIEnv *env, jobject obj, jobject jfilesPath)
{
    if (g_jvm == NULL)
        env->GetJavaVM(&g_jvm);

	std::string filesPath = jni::String(jfilesPath, false).to_string();
	if (get_readonly_config_path("emu.cfg") == "emu.cfg") {
		std::string filesPath = jni::String(jfilesPath, false).to_string();
		set_user_config_dir(filesPath);
	}
	if (config::open())
	{
		// Remove all cheats not pointing to a file in /data
		std::string base = filesPath + "/data/";
		config::setAutoSave(false);
		for (const std::string& cheat : config::getEntries("cheats"))
		{
			std::string path = config::loadStr("cheats", cheat, "");
			if (path.substr(0, base.size()) != base)
				config::deleteEntry("cheats", cheat);
		}
		config::setAutoSave(true);
		config::Settings::instance().reset();
		config::Settings::instance().load(false);
		// Clear all paths since we need to ask permission again
		config::ContentPath.get().clear();
		config::BiosPath.get().clear();
		config::TexturePath.get().clear();
		config::Settings::instance().save();
	}
}

class AndroidAudioBackend : AudioBackend
{
public:
	AndroidAudioBackend()
		: AudioBackend("android", "Android Audio") {}

	u32 push(const void* frame, u32 amt, bool wait) override
	{
		jsamples.setData((short *)frame, 0, amt * 2);
		return jni::env()->CallIntMethod(g_audioBackend, writeBufferMid, (jshortArray)jsamples, wait);
	}

	bool init() override
	{
		jint bufferSize = config::AutoLatency ? 0 : config::AudioBufferSize;
		return jni::env()->CallBooleanMethod(g_audioBackend, audioInitMid, bufferSize, audio::OutputSampleRate);
	}

	void term() override
	{
		jni::env()->CallVoidMethod(g_audioBackend, audioTermMid);
	}

	bool initRecord(u32 sampling_freq) override
	{
		if (sipemu == nullptr)
			return false;
		jni::env()->CallVoidMethod(sipemu, startRecordingMid, sampling_freq);
		return true;
	}

	void termRecord() override
	{
		jni::env()->CallVoidMethod(sipemu, stopRecordingMid);
	}

	u32 record(void *buffer, u32 samples) override
	{
		jni::ByteArray jdata = jni::env()->CallObjectMethod(sipemu, getmicdata, samples);
		if (jdata.size() == 0)
			return 0;
		samples = std::min(samples, (u32)jdata.size() / 2);
		jdata.getData((u8 *)buffer, 0, samples * 2);

		return samples;
	}
};
static AndroidAudioBackend androidAudioBackend;

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_emu_AudioBackend_setInstance(JNIEnv *env, jobject obj, jobject instance)
{
    if (g_audioBackend != nullptr)
        env->DeleteGlobalRef(g_audioBackend);
    if (instance == nullptr) {
        g_audioBackend = nullptr;
        jsamples = {};
    }
    else {
        g_audioBackend = env->NewGlobalRef(instance);
        writeBufferMid = env->GetMethodID(env->GetObjectClass(g_audioBackend), "writeBuffer", "([SZ)I");
        audioInitMid = env->GetMethodID(env->GetObjectClass(g_audioBackend), "init", "(II)Z");
        audioTermMid = env->GetMethodID(env->GetObjectClass(g_audioBackend), "term", "()V");
        if (jsamples.isNull())
            jsamples = jni::ShortArray(SAMPLE_COUNT * 2).globalRef<jni::ShortArray>();
    }
}

[[noreturn]] void os_DebugBreak()
{
    // TODO: notify the parent thread about it ...

	raise(SIGABRT);
    //pthread_exit(NULL);

    // Attach debugger here to figure out what went wrong
    for(;;) ;
}

static std::atomic<bool> appUpdateSnapshotDirty{true};

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_BaseGLActivity_appUpdateSnapshotChanged(JNIEnv *, jclass)
{
    appUpdateSnapshotDirty.store(true, std::memory_order_release);
}

bool androidAppUpdatesChanged()
{
    return appUpdateSnapshotDirty.load(std::memory_order_acquire)
        && appUpdateSnapshotDirty.exchange(false, std::memory_order_acquire);
}

// Java publishes the snapshot before signalling. Consume the signal before reading
// so a concurrent publication remains pending for the next frame.
std::string androidAppUpdates(const std::string& action)
{
    if (g_activity == nullptr) throw std::runtime_error("The Android activity is not available.");
    JNIEnv* env = jni::env();
    jclass cls = env->GetObjectClass(g_activity);
    if (cls == nullptr) { env->ExceptionClear(); throw std::runtime_error("Cannot access Android updates."); }
    jmethodID method = env->GetMethodID(cls, "appUpdates", "(Ljava/lang/String;)Ljava/lang/String;");
    env->DeleteLocalRef(cls);
    if (method == nullptr) { env->ExceptionClear(); throw std::runtime_error("Android update support is unavailable."); }
    jni::String command(action);
    jstring result = static_cast<jstring>(env->CallObjectMethod(g_activity, method, (jstring)command));
    if (env->ExceptionCheck()) { env->ExceptionClear(); throw std::runtime_error("Cannot query Android updates."); }
    if (result == nullptr) throw std::runtime_error("Android returned no update information.");
    const char* bytes = env->GetStringUTFChars(result, nullptr);
    if (bytes == nullptr) { env->DeleteLocalRef(result); env->ExceptionClear(); throw std::runtime_error("Cannot read Android update information."); }
    std::string snapshot(bytes);
    env->ReleaseStringUTFChars(result, bytes);
    env->DeleteLocalRef(result);
    return snapshot;
}

void installAndroidUpdate(const std::string& url, const std::string& checksum,
        const std::string& directory, uint64_t size)
{
    if (g_activity == nullptr) throw std::runtime_error("The Android activity is not available.");
    JNIEnv* env = jni::env();
    jclass activityClass = env->GetObjectClass(g_activity);
    if (activityClass == nullptr) {
        env->ExceptionClear();
        throw std::runtime_error("Cannot access the Android update installer.");
    }
    const auto method = env->GetMethodID(activityClass, "installUpdate", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;J)V");
    env->DeleteLocalRef(activityClass);
    if (method == nullptr) {
        env->ExceptionClear();
        throw std::runtime_error("The Android update installer is not available in this build.");
    }
    jni::String jurl(url), jchecksum(checksum), jdirectory(directory);
    env->CallVoidMethod(g_activity, method, (jstring)jurl, (jstring)jchecksum, (jstring)jdirectory, static_cast<jlong>(size));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        throw std::runtime_error("Android could not start the update installer.");
    }
}

void SaveAndroidSettings()
{
    jni::String homeDirectory(get_writable_config_path(""));

    jni::env()->CallVoidMethod(g_emulator, saveAndroidSettingsMid, (jstring)homeDirectory);
}

void os_CopySensitiveTextToClipboard(const char *text)
{
    JNIEnv *env = jni::env();
    jobject activity;
    jmethodID copyMethod;
    {
        // Hold a local reference so unregistering the activity cannot invalidate this call.
        std::lock_guard lock(activityRegistrationMutex);
        if (g_activity == nullptr || copySensitiveTextToClipboardMid == nullptr)
            return;
        activity = env->NewLocalRef(g_activity);
        copyMethod = copySensitiveTextToClipboardMid;
    }
    const jni::Object activityRef(activity);
    if (activity == nullptr)
        return;
    jni::String value(text);
    if (jstring clipboardText = static_cast<jstring>(value))
        env->CallVoidMethod(activity, copyMethod, clipboardText);
}

static jni::Object getClipboardActivity(JNIEnv *env, const jmethodID& registeredMethod, jmethodID& method)
{
    // Keep the activity alive across the call without holding the registration lock.
    std::lock_guard lock(activityRegistrationMutex);
    method = registeredMethod;
    if (g_activity == nullptr || method == nullptr)
        return {};
    jobject activity = env->NewLocalRef(g_activity);
    if (env->ExceptionCheck())
        env->ExceptionClear();
    return jni::Object(activity);
}

static const char *getClipboardText(ImGuiContext *)
{
    // ImGui consumes the returned text after this callback returns.
    static thread_local std::string text;
    text.clear();
    JNIEnv *env = jni::env();
    jmethodID method;
    const jni::Object activity = getClipboardActivity(env, getClipboardTextMid, method);
    if (activity.isNull())
        return nullptr;

    const jni::Object result(env->CallObjectMethod(activity, method));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return nullptr;
    }
    if (result.isNull())
        return nullptr;

    // Transfer standard UTF-8 so supplementary Unicode characters survive JNI.
    const auto bytes = static_cast<jbyteArray>(static_cast<jobject>(result));
    const jsize size = env->GetArrayLength(bytes);
    text.resize(size);
    if (size != 0)
        env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte *>(text.data()));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return nullptr;
    }
    return text.c_str();
}

static void setClipboardText(ImGuiContext *, const char *text)
{
    JNIEnv *env = jni::env();
    jmethodID method;
    const jni::Object activity = getClipboardActivity(env, setClipboardTextMid, method);
    if (activity.isNull())
        return;

    const size_t length = std::strlen(text);
    if (length > std::numeric_limits<jsize>::max())
        return;
    const jsize size = static_cast<jsize>(length);
    jbyteArray bytes = env->NewByteArray(size);
    const jni::Object bytesRef(bytes);
    if (bytes != nullptr) {
        if (size != 0)
            env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte *>(text));
        if (!env->ExceptionCheck())
            env->CallVoidMethod(activity, method, bytes);
    }
    if (env->ExceptionCheck())
        env->ExceptionClear();
}

void androidInstallImGuiClipboard()
{
    ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    platform.Platform_GetClipboardTextFn = getClipboardText;
    platform.Platform_SetClipboardTextFn = setClipboardText;
}

std::string os_PasteNetplayCode()
{
    JNIEnv *env = jni::env();
    jmethodID pasteMethod;
    jobject activity;
    {
        std::lock_guard lock(activityRegistrationMutex);
        if (g_activity == nullptr || pasteNetplayCodeMid == nullptr)
            return {};
        activity = env->NewLocalRef(g_activity);
        pasteMethod = pasteNetplayCodeMid;
    }
    const jni::Object activityRef(activity);
    if (activity == nullptr) {
        env->ExceptionClear();
        return {};
    }
    const jni::ByteArray text(env->CallObjectMethod(activity, pasteMethod));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return {};
    }
    if (static_cast<jbyteArray>(text) == nullptr)
        return {};
    const size_t size = text.size();
    if (size == 0 || size > 16416)
        return {};
    std::string result(size, '\0');
    text.getData(reinterpret_cast<u8 *>(result.data()), 0, size);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return {};
    }
    return result;
}

void updateSwappyDisplayMode(ANativeWindow *window, SwappyDisplayMode mode)
{
    if (mode != SwappyDisplayMode::Active && window != nullptr) {
        // A zero rate removes Swappy's Surface vote. Resolve the API 30 symbol
        // at runtime so the same build can still load on older Android versions.
        using SetFrameRate = int32_t (*)(ANativeWindow *, float, int8_t);
        static const auto setFrameRate = reinterpret_cast<SetFrameRate>(dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate"));
        if (setFrameRate != nullptr)
            setFrameRate(window, 0.f, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT);
    }

    JNIEnv *env = jni::env();
    jobject activity;
    jmethodID method;
    {
        std::lock_guard lock(activityRegistrationMutex);
        if (g_activity == nullptr)
            return;
        activity = env->NewLocalRef(g_activity);
        method = setSwappyDisplayModeActiveMid;
    }
    const jni::Object activityRef(activity);
    if (activity != nullptr)
        env->CallVoidMethod(activity, method, mode == SwappyDisplayMode::Active, mode == SwappyDisplayMode::Suspended);
}

extern "C" JNIEXPORT void JNICALL Java_com_hollycast_emulator_BaseGLActivity_register(JNIEnv *env, jobject obj, jobject activity)
{
    std::lock_guard lock(activityRegistrationMutex);
    if (g_activity != nullptr) {
        env->DeleteGlobalRef(g_activity);
        g_activity = nullptr;
    }
    if (activity != nullptr)
    {
        g_activity = env->NewGlobalRef(activity);
        jclass actClass = env->GetObjectClass(activity);
        showScreenKeyboardMid = env->GetMethodID(actClass, "showScreenKeyboard", "(Z)V");
        onGameStateChangeMid = env->GetMethodID(actClass, "onGameStateChange", "(Z)V");
        setVmuDisplayModeMid = env->GetMethodID(actClass, "setVmuDisplayMode", "(I)V");
        setVGamepadEditModeMid = env->GetMethodID(actClass, "setVGamepadEditMode", "(Z)V");
        showAlertDialogMid = env->GetMethodID(actClass, "showAlertDialog", "(Ljava/lang/String;)V");
        copySensitiveTextToClipboardMid = env->GetMethodID(actClass, "copySensitiveTextToClipboard", "(Ljava/lang/String;)V");
        getClipboardTextMid = env->GetMethodID(actClass, "getClipboardText", "()[B");
        setClipboardTextMid = env->GetMethodID(actClass, "setClipboardText", "([B)V");
        pasteNetplayCodeMid = env->GetMethodID(actClass, "pasteNetplayCode", "()[B");
        setSwappyDisplayModeActiveMid = env->GetMethodID(actClass, "setSwappyDisplayModeActive", "(ZZ)V");
    }
}

void enableNetworkBroadcast(bool enable)
{
    JNIEnv *env = jni::env();
    jmethodID enableNetworkBroadcastMID = env->GetMethodID(env->GetObjectClass(g_emulator), "enableNetworkBroadcast", "(Z)V");
    env->CallVoidMethod(g_emulator, enableNetworkBroadcastMID, enable);
}

// Useful for armv7 since exceptions cannot traverse dynarec blocks and terminate the process
// The abort message will be stored in the minidump and logged to logcat
extern "C" void abort_message(const char* format, ...)
{
	va_list list;
	va_start(list, format);
	char *buffer;
	vasprintf(&buffer, format, list);
	va_end(list);

	ERROR_LOG(BOOT, "%s", buffer);
	abort();
}

std::string getNativeLibraryPath()
{
	JNIEnv *env = jni::env();
	jmethodID getNativeLibDir = env->GetMethodID(env->GetObjectClass(g_activity), "getNativeLibDir", "()Ljava/lang/String;");
	jni::String nativeLibDir(jni::env()->CallObjectMethod(g_activity, getNativeLibDir));
	return nativeLibDir;
}

std::string getFilesPath()
{
	JNIEnv *env = jni::env();
	jmethodID getInternalFilesDir = env->GetMethodID(env->GetObjectClass(g_activity), "getInternalFilesDir", "()Ljava/lang/String;");
	jni::String filesDir(jni::env()->CallObjectMethod(g_activity, getInternalFilesDir));
	return filesDir;
}

void dc_exit()
{
	settings.content.path.clear();
	if (g_activity != nullptr)
	{
		JNIEnv *env = jni::env();
		jmethodID finishAffinity = env->GetMethodID(env->GetObjectClass(g_activity), "finishAffinity", "()V");
		jni::env()->CallVoidMethod(g_activity, finishAffinity);
	}
}

extern "C" JNIEXPORT void JNICALL
Java_com_hollycast_emulator_RetroAchievementsHostOverrideReceiver_nativeSetHostOverride(JNIEnv* env, jclass, jstring jhost)
{
	const char* host = jhost ? env->GetStringUTFChars(jhost, nullptr) : nullptr;
	achievements::setHostOverride(host ? std::string(host) : std::string());
	if (host)
		env->ReleaseStringUTFChars(jhost, host);
}
