/*
	Portions Copyright 2026 The Hollycast Authors
*/
#include "Renderer_if.h"
#include "spg.h"
#include "rend/CustomTexture.h"
#include "rend/texconv.h"
#include "rend/transform_matrix.h"
#include "rend/frame_pacer.h"
#include "pvr_mem.h"
#include "cfg/option.h"
#include "emulator.h"
#include "serialize.h"
#include "hw/holly/holly_intc.h"
#include "hw/sh4/sh4_if.h"
#include "hw/sh4/sh4_core.h"
#include "hw/sh4/sh4_sched.h"
#include "profiler/fc_profiler.h"
#include "network/ggpo.h"
#ifndef LIBRETRO
#include "ui/performance_overlay.h"
#include "ui/graphics_compare.h"
#include "ui/input_timing.h"
#endif

#include <cstdint>
#include <cassert>
#include <mutex>
#include <deque>
#include <utility>

#ifdef LIBRETRO
void retro_rend_present();
void retro_resize_renderer(int w, int h, float aspectRatio);
#endif

u32 FrameCount=1;

Renderer* renderer;

static cResetEvent renderEnd;
u32 fb_w_cur = 1;
static cResetEvent vramRollback;

// direct framebuffer write detection
static bool render_called = false;

static bool pend_rend;
static bool rendererEnabled = true;

static bool presented;
#ifndef LIBRETRO
static PvrFrameTiming presentedTiming;

PvrFrameTiming rend_take_frame_timing()
{
	return std::exchange(presentedTiming, {});
}
#endif
static u32 fbAddrHistory[2] { 1, 1 };

class PvrMessageQueue
{
	using lock_guard = std::lock_guard<std::mutex>;

public:
	enum MessageType { NoMessage = -1, Render, RenderFramebuffer, Present, Stop, VBlank };
	struct Message
	{
		Message() = default;
		Message(MessageType type, FramebufferInfo config)
			: type(type), config(config) {}

		MessageType type = NoMessage;
		FramebufferInfo config;
#ifndef LIBRETRO
		PvrFrameTiming timing;
		input_timing::Sample input;
#endif
	};

	void enqueue(MessageType type, FramebufferInfo config = FramebufferInfo())
	{
		Message msg { type, config };
#ifndef LIBRETRO
		// A delayed render can present inline when its buffer is already selected.
		if (type == Present || (type == Render && config::DelayFrameSwapping && fb_w_cur == FB_R_SOF1))
		{
			msg.timing = { sh4_sched_now64(), spg_getFrameCycles() };
			msg.input = std::exchange(input_timing::pending, input_timing::Sample{});
		}
#endif
		if (config::ThreadedRendering && !emu.steppingFrame())
		{
			// FIXME need some synchronization to avoid blinking in densha de go
			// or use !threaded rendering for emufb?
			// or read framebuffer vram on emu thread
			bool dupe;
			do {
				dupe = false;
				{
					const lock_guard lock(mutex);
					// Allow four work items plus one vblank marker. The marker
					// must not displace the frame it terminates.
					size_t maxQueueDepth = 4;
					for (const auto& m : queue)
					{
						if (m.type == VBlank)
							++maxQueueDepth;
						if (m.type == type && type != Present) {
							dupe = true;
							break;
						}
					}
					if (!dupe) {
						// Present can repeat. Drop the oldest pending presentation
						// to bound latency when the frontend stalls.
						if (type != VBlank && queue.size() >= maxQueueDepth)
						{
							for (auto it = queue.begin(); it != queue.end(); ++it)
							{
								if (it->type == Present)
								{
#ifndef LIBRETRO
									// Preserve the sample on a later message when a queued present is dropped.
									auto next = it;
									++next;
									auto& carried = next == queue.end() ? msg.input : next->input;
									if (carried.press < it->input.press)
										carried = it->input;
#endif
									queue.erase(it);
									break;
								}
							}
						}
						queue.push_back(msg);
					}
				}
				if (dupe)
				{
					if (type == Stop)
						return;
					dequeueEvent.Wait();
				}
			} while (dupe);
			enqueueEvent.Set();
		}
		else
		{
			setDefaultRoundingMode();
			drain();
			execute(msg);
			Sh4cntx.restoreHostRoundingMode();
		}
	}

	// Only the render thread may drain, after the threaded producer has stopped.
	void drain()
	{
		while (!queue.empty())
			waitAndExecute();
	}

	bool waitAndExecute(int timeoutMs = -1)
	{
		return execute(dequeue(timeoutMs));
	}

	void reset() {
		const lock_guard lock(mutex);
		queue.clear();
	}

	void cancelEnqueue()
	{
		const lock_guard lock(mutex);
		for (auto it = queue.begin(); it != queue.end(); )
		{
			if (it->type != Render)
				it = queue.erase(it);
			else
				++it;
		}
		dequeueEvent.Set();
	}
private:
	Message dequeue(int timeoutMs = -1)
	{
		FC_PROFILE_SCOPE;

		Message msg;
		while (true)
		{
			{
				const lock_guard lock(mutex);
				if (!queue.empty())
				{
					msg = queue.front();
					queue.pop_front();
				}
			}
			if (msg.type != NoMessage) {
				dequeueEvent.Set();
				break;
			}
			if (timeoutMs == -1)
				enqueueEvent.Wait();
			else if (!enqueueEvent.Wait(timeoutMs))
				break;
		}
		return msg;
	}

	bool execute(Message msg)
	{
	#ifndef LIBRETRO
		// A Render message may not actually present; retain its sample until one does.
		if (msg.input.press > inputForPresent.press)
			inputForPresent = msg.input;
		const bool measurePvrWork = performance_overlay::isPvrWorkRequested()
			&& (msg.type == Render || msg.type == RenderFramebuffer || msg.type == Present);
		std::uint64_t performanceStart = 0;
		// A failed thread-time read must not produce a sample: recording a 0
		// delta would print 0.0% instead of unavailable.
		const bool performanceStartValid = measurePvrWork
			&& performance_overlay::currentThreadCpuTimeMicroseconds(performanceStart);
	#endif
		bool executed = true;
		switch (msg.type)
		{
		case Render:
			render(msg);
			break;
		case RenderFramebuffer:
			renderFramebuffer(msg.config);
			break;
		case Present:
			present(msg);
			break;
		case VBlank:
			// Ignore an outstanding marker if pacing has just been disabled.
			executed = !config::VblankPacing;
			break;
		case Stop:
		case NoMessage:
		default:
			executed = false;
			break;
		}
	#ifndef LIBRETRO
		if (performanceStartValid)
		{
			std::uint64_t performanceEnd = 0;
			if (performance_overlay::currentThreadCpuTimeMicroseconds(performanceEnd))
				performance_overlay::recordPvrWork(performanceEnd >= performanceStart ? performanceEnd - performanceStart : 0);
		}
	#endif
		return executed;
	}

	void render(const Message& msg)
	{
		FC_PROFILE_SCOPE;

		TA_context *taContext = GetRender();
		if (taContext == nullptr)
			return;
		renderer->processGpuCleanupOperations();

		// tile clipping is used to calculate framebuffer size in RTT below
		setTileClipping(taContext->rend);
		int width, height;
		getScaledFramebufferSize(taContext->rend, width, height);
		taContext->rend.framebufferWidth = width;
		taContext->rend.framebufferHeight = height;
		#ifndef LIBRETRO
		// Keep both values so the OSD can distinguish Dreamcast source timing
		// from the actual scaled framebuffer allocated by the active renderer.
		if (!taContext->rend.isRTT && performance_overlay::isResolutionRequested())
		{
			int rawWidth, rawHeight;
			getPvrFramebufferSize(taContext->rend, rawWidth, rawHeight);
			performance_overlay::recordRenderedResolution(rawWidth, rawHeight, width, height);
		}
		#endif
		bool renderToScreen = !taContext->rend.isRTT && !config::EmulateFramebuffer;
#ifndef LIBRETRO
		if (renderToScreen)
			graphics_compare::record(*taContext);
#endif
#ifdef LIBRETRO
		if (renderToScreen)
			retro_resize_renderer(taContext->rend.framebufferWidth, taContext->rend.framebufferHeight,
					getOutputFramebufferAspectRatio());
#endif
		{
			FC_PROFILE_SCOPE_NAMED("Renderer::Process");
			try {
				renderer->Process(taContext);
			} catch (...) {
				renderEnd.Set();
				rend_allow_rollback();
				FinishRender(true);
				throw;
			}
		}
		#ifndef LIBRETRO
		// These are Dreamcast PVR scene counters produced by ta_parse(), not
		// host GPU-driver counters. Keep them separate from the backend draw
		// count so the OSD does not imply that the two workloads are equivalent.
		if (performance_overlay::isCollectionEnabled())
		{
			const rend_context& context = taContext->rend;
			if (performance_overlay::isRendererStatsRequested())
			{
				const std::uint32_t primitiveCount = static_cast<std::uint32_t>(
					context.global_param_op.size() + context.global_param_pt.size() + context.global_param_tr.size()
					+ context.global_param_mvo.size() + context.global_param_mvo_tr.size());
				performance_overlay::recordPvrScene(!context.isRTT, primitiveCount, static_cast<std::uint32_t>(context.verts.size()));
				performance_overlay::recordRendererPass(static_cast<std::uint32_t>(context.render_passes.size()));
			}
			else
				performance_overlay::recordPvrScene(!context.isRTT, 0, 0);
		}
		#endif

		if (renderToScreen)
			// If rendering to texture or in full framebuffer emulation, continue locking until the frame is rendered
			renderEnd.Set();
		rend_allow_rollback();
		{
			FC_PROFILE_SCOPE_NAMED("Renderer::Render");
			try {
				renderer->Render();
			} catch (...) {
				if (!renderToScreen)
					renderEnd.Set();
				FinishRender(true);
				throw;
			}
		}

		if (!renderToScreen)
			renderEnd.Set();
		else if (config::DelayFrameSwapping && fb_w_cur == FB_R_SOF1
#ifndef LIBRETRO
				// A buffer selected during rendering has its own timestamped Present.
				&& msg.timing.fieldCycles != 0
#endif
				)
			present(msg);

		//clear up & free data ..
		FinishRender(true);
	}

	void renderFramebuffer(const FramebufferInfo& config)
	{
		FC_PROFILE_SCOPE;
		renderer->processGpuCleanupOperations();

#ifdef LIBRETRO
		int w, h;
		getDCFramebufferReadSize(config, w, h);
		retro_resize_renderer(w, h, getDCFramebufferAspectRatio());
#endif
		renderer->RenderFramebuffer(config);
	}

	void present([[maybe_unused]] const Message& msg)
	{
		FC_PROFILE_SCOPE;

#ifndef LIBRETRO
		if (inputForPresent.press)
		{
			input_timing::latest = inputForPresent;
			input_timing::present = input_timing::now();
			inputForPresent = {};
		}
#endif
		if (renderer->Present())
		{
			presented = true;
#ifndef LIBRETRO
			presentedTiming = msg.timing;
			graphics_compare::presented(msg.timing.cycles, msg.timing.fieldCycles);
#endif
			if (!config::ThreadedRendering && !config::VblankPacing && !ggpo::active() && !emu.steppingFrame())
				emu.getSh4Executor()->Stop();
#ifdef LIBRETRO
			retro_rend_present();
#endif
		}
	}

#ifndef LIBRETRO
	// Owned by the graphics thread, including when rendering is single-threaded.
	input_timing::Sample inputForPresent;
#endif
	std::mutex mutex;
	cResetEvent enqueueEvent;
	cResetEvent dequeueEvent;
	std::deque<Message> queue;
};

static PvrMessageQueue pvrQueue;

#ifndef LIBRETRO
void rend_drain_queue()
{
	// A pause can leave a Render ahead of Stop. Finish it before the next
	// SetRender tries to acquire that same TA slot on this thread.
	pvrQueue.drain();
}
#endif

bool rend_single_frame(const bool& enabled)
{
	FC_PROFILE_SCOPE;

	const int timeout = SPG_CONTROL.isPAL() ? 23 : 20;
	presented = false;
	// A paced frontend consumes a whole vblank, even if the game drew nothing.
	while (enabled && (config::VblankPacing || !presented))
		if (!pvrQueue.waitAndExecute(timeout))
			break;
	return presented;
}

class SwapIntervalDetector
{
public:
	SwapIntervalDetector() {
		EventManager::listen(Event::LoadState, eventHandler, this);
		reset();
	}
	~SwapIntervalDetector() {
		EventManager::unlisten(Event::LoadState, eventHandler, this);
	}

	void render()
	{
		u64 now = sh4_sched_now64();
		if (lastRender != 0)
			renderInterval = now - lastRender;
		lastRender = now;
		renders++;
	}

	void vblank()
	{
		avgRenderInterval = 0.1f * renderInterval + 0.9f * avgRenderInterval;

		// Force transition to 60 FPS if the game swap interval is 1 for 3 consecutive frames.
		// Displaying a 60 FPS game at 30 FPS makes the game run in slo-mo and breaks audio.
		if (renders != 0)
		{
			renders = 0;
			rendersFullSpeed++;
			if (rendersFullSpeed >= 3)
			{
				// force 60/50 FPS now
				lastInterval = 1;
				currentInterval = 1;
				return;
			}
		}
		else {
			rendersFullSpeed = 0;
		}

		const float vblankPerRender = avgRenderInterval / (SPG_CONTROL.isPAL() ? 20_sh4ms : 16667_sh4us);
		int interval = std::round(vblankPerRender);
		float frac = std::abs(vblankPerRender - interval);

		if ((interval == 2 && frac <= .05f)
				|| (interval == 1 && frac <= .2f))
		{
			if (lastInterval == (int)interval)
			{
				if (++stable >= 10)
					currentInterval = std::min(lastInterval, 2);
				unstable = 0;
			}
			else
			{
				stable = 0;
				lastInterval = interval;
				unstable++;
			}
		}
		else {
			stable = 0;
			unstable++;
		}
		if (unstable >= 30 && vblankPerRender < 2.f)
			// Force swap interval to 1 if the frame rate is off over 30 frames
			// Helps with games that render slightly above 30 FPS (ECCO 33 FPS, Armada ~40 FPS)
			currentInterval = 1;
	}

	int swapInterval() const {
		return currentInterval;
	}

	float averageRenderCycles() const {
		return avgRenderInterval;
	}

	void reset()
	{
		lastInterval = 1;
		stable = 0;
		unstable = 0;
		currentInterval = 1;

		lastRender = 0;
		renderInterval = 0;
		avgRenderInterval = 0.f;
		renders = 0;
		rendersFullSpeed = 0;
	}

private:
	static void eventHandler(Event event, void *arg) {
		SwapIntervalDetector *self = (SwapIntervalDetector *)arg;
		self->lastRender = 0;
		self->lastInterval = 1;
	}

	int lastInterval;
	int stable;
	int unstable;
	int currentInterval;

	u64 lastRender;
	u64 renderInterval;
	float avgRenderInterval;
	int renders;
	int rendersFullSpeed;
};
static SwapIntervalDetector swapIntervalDetector;


#ifdef USE_METAL
#include "rend/metal/metal_api.h"
#endif
Renderer* rend_GLES2();
Renderer* rend_GL4();
Renderer* rend_norend();
Renderer* rend_Vulkan();
Renderer* rend_OITVulkan();
Renderer* rend_DirectX9();
Renderer* rend_DirectX11();
Renderer* rend_OITDirectX11();

static void rend_create_renderer()
{
#ifdef NO_REND
	renderer	 = rend_norend();
#else
	auto hostRenderer = config::RendererType.get();
#ifdef USE_HIKARU
	hostRenderer = hostRendererType(hostRenderer, settings.platform.isHikaru());
#endif
	switch (hostRenderer)
	{
	default:
#ifdef USE_OPENGL
	case RenderType::OpenGL:
		renderer = rend_GLES2();
		break;
#if !defined(GLES2) && !defined(__APPLE__)
	case RenderType::OpenGL_OIT:
		renderer = rend_GL4();
		break;
#endif
#endif
#ifdef USE_VULKAN
	case RenderType::Vulkan:
		renderer = rend_Vulkan();
		break;
	case RenderType::Vulkan_OIT:
		renderer = rend_OITVulkan();
		break;
#endif
#ifdef USE_METAL
	case RenderType::Metal:
		renderer = rend_Metal();
		break;
	case RenderType::Metal_OIT:
		renderer = rend_Metal_OIT();
		break;
#endif
#ifdef USE_DX9
	case RenderType::DirectX9:
		renderer = rend_DirectX9();
		break;
#endif
#ifdef USE_DX11
	case RenderType::DirectX11:
		renderer = rend_DirectX11();
		break;
	case RenderType::DirectX11_OIT:
		renderer = rend_OITDirectX11();
		break;
#endif
	}
#endif
}

bool rend_init_renderer()
{
	rendererEnabled = true;
	if (renderer == nullptr)
		rend_create_renderer();
	bool success = renderer != nullptr && renderer->Init();
	if (!success) {
		delete renderer;
		renderer = rend_norend();
		renderer->Init();
	}
	return success;
}

void rend_term_renderer()
{
	// Drain and stop the queue first so that any in-flight Render/Present
	// messages cannot be dispatched against a renderer that is about to be
	// destroyed. This is called from many libretro entry points (context
	// reset/destroy, deinit, content load, renderer switch) where the emu
	// thread may still be holding queued work; without cancelling first
	// we can race the consumer thread into a null renderer dereference and
	// also leave the producer side wedged, which manifests as audio/video
	// drift after a renderer switch.
	rend_cancel_emu_wait();

	if (renderer != nullptr)
	{
		custom_texture.invalidateGpuPreloads();
		renderer->Term();
		delete renderer;
		renderer = nullptr;
	}
}

void rend_process_custom_texture_preloads()
{
	if (renderer != nullptr)
	{
		renderer->processGpuCleanupOperations();
		renderer->processCustomTexturePreloads();
	}
}

bool rend_supports_gpu_texture_preload()
{
	return renderer != nullptr && renderer->supportsGpuTexturePreload();
}

std::shared_ptr<GpuPreloadedTexture> Renderer::findGpuPreloadedTexture(
		u32 currentHash, u32 oldVqHash, u32 oldHash) const
{
	const auto find = [this](u32 hash) -> std::shared_ptr<GpuPreloadedTexture> {
		const auto found = gpuPreloadedTextures.find(hash);
		return found == gpuPreloadedTextures.end() ? nullptr : found->second;
	};
	if (auto texture = find(currentHash))
		return texture;
	if (oldVqHash != 0)
		if (auto texture = find(oldVqHash))
			return texture;
	if (oldHash != 0)
		return find(oldHash);
	return nullptr;
}

void Renderer::addGpuPreloadedTexture(u32 hash, std::shared_ptr<GpuPreloadedTexture> texture)
{
	assert(texture);
	gpuPreloadedTextures.emplace(hash, std::move(texture));
}

void Renderer::clearGpuPreloadedTextures()
{
	gpuPreloadedTextures.clear();
}

void Renderer::processGpuCleanupOperations()
{
	if (custom_texture.consumeGpuCleanupOperations())
	{
		clearTextureCache();
		clearGpuPreloadedTextures();
		resetTextureCache = false;
	}
}

void rend_reset()
{
	FinishRender(true);
	render_called = false;
	pend_rend = false;
	FrameCount = 1;
	fb_w_cur = 1;
	pvrQueue.reset();
	rendererEnabled = true;
	fbAddrHistory[0] = 1;
	fbAddrHistory[1] = 1;
	swapIntervalDetector.reset();
}

void rend_start_render()
{
	render_called = true;
	pend_rend = false;

	TA_context *ctx = nullptr;
	u32 addresses[MAX_PASSES];
	int count = getTAContextAddresses(addresses);
	if (count > 0)
	{
		ctx = tactx_Pop(addresses[0]);
		if (ctx != nullptr)
		{
			TA_context *linkedCtx = ctx;
			for (int i = 1; i < count; i++)
			{
				linkedCtx->nextContext = tactx_Pop(addresses[i]);
				if (linkedCtx->nextContext != nullptr)
					linkedCtx = linkedCtx->nextContext;
				else
					INFO_LOG(PVR, "rend_start_render: Context%d @ %x not found", i, addresses[i]);
			}
		}
		else
			INFO_LOG(PVR, "rend_start_render: Context0 @ %x not found", addresses[0]);
	}
	else
		INFO_LOG(PVR, "rend_start_render: No context not found");

	scheduleRenderDone(ctx);

	if (ctx == nullptr)
		return;

	FillBGP(ctx);

	ctx->rend.isRTT = (FB_W_SOF1 & 0x1000000) != 0;
	ctx->rend.fb_W_SOF1 = FB_W_SOF1;
	ctx->rend.fb_W_CTRL.full = FB_W_CTRL.full;

	ctx->rend.globClip.x = (TA_GLOB_TILE_CLIP.tile_x_num + 1) * 32;
	ctx->rend.globClip.y = (TA_GLOB_TILE_CLIP.tile_y_num + 1) * 32;
	ctx->rend.scaler_ctl = SCALER_CTL;
	ctx->rend.fbClip.origin.x = FB_X_CLIP.min;
	ctx->rend.fbClip.origin.y = FB_Y_CLIP.min;
	ctx->rend.fbClip.size.x = FB_X_CLIP.max - FB_X_CLIP.min + 1;
	ctx->rend.fbClip.size.y = FB_Y_CLIP.max - FB_Y_CLIP.min + 1;
	ctx->rend.fb_W_LINESTRIDE = FB_W_LINESTRIDE.stride;

	ctx->rend.fog_clamp_min = FOG_CLAMP_MIN;
	ctx->rend.fog_clamp_max = FOG_CLAMP_MAX;

	if (!ctx->rend.isRTT)
	{
		if (FB_W_SOF1 != fbAddrHistory[0] && FB_W_SOF1 != fbAddrHistory[1])
		{
			ctx->rend.clearFramebuffer = true;
			fbAddrHistory[0] = fbAddrHistory[1];
			fbAddrHistory[1] = FB_W_SOF1;
		}
		else {
			ctx->rend.clearFramebuffer = false;
		}
		ggpo::endOfFrame();
		ctx->rend.palVideoMode = SPG_CONTROL.isPAL();
		swapIntervalDetector.render();
		if (!config::EmulateFramebuffer)
			ctx->rend.swapInterval = swapIntervalDetector.swapInterval();
		else
			ctx->rend.swapInterval = 1;
#if defined(USE_VULKAN) && !defined(LIBRETRO)
		// Snapshot guest timing before the render thread consumes this scene.
		ctx->rend.frameGenIntervalMs = FramePacer::stableFrameTimeMs(spg_getFrameCycles(),
				ctx->rend.swapInterval, swapIntervalDetector.averageRenderCycles(), SH4_MAIN_CLOCK);
#endif
	}

	if (SetRender(ctx))
	{
		palette_update();
		pend_rend = true;
		pvrQueue.enqueue(PvrMessageQueue::Render);
		if (!config::DelayFrameSwapping && !ctx->rend.isRTT && !config::EmulateFramebuffer)
			pvrQueue.enqueue(PvrMessageQueue::Present);
	}
}

int rend_end_render(int tag, int cycles, int jitter, void *arg)
{
	if (settings.platform.isNaomi2())
	{
		asic_RaiseInterruptBothCLX(holly_RENDER_DONE);
		asic_RaiseInterruptBothCLX(holly_RENDER_DONE_isp);
		asic_RaiseInterruptBothCLX(holly_RENDER_DONE_vd);
	}
	else
	{
		asic_RaiseInterrupt(holly_RENDER_DONE);
		asic_RaiseInterrupt(holly_RENDER_DONE_isp);
		asic_RaiseInterrupt(holly_RENDER_DONE_vd);
	}
	if (pend_rend && config::ThreadedRendering && !emu.steppingFrame())
		renderEnd.Wait();

	return 0;
}

void rend_vblank()
{
	if (config::EmulateFramebuffer
			|| (!render_called && FB_R_CTRL.fb_enable && FramebufferWatcher::Instance().isDirty()))
	{
		if (rend_is_enabled())
		{
			FramebufferInfo fbInfo;
			fbInfo.update();
			pvrQueue.enqueue(PvrMessageQueue::RenderFramebuffer, fbInfo);
			pvrQueue.enqueue(PvrMessageQueue::Present);
			if (!config::EmulateFramebuffer)
				DEBUG_LOG(PVR, "Direct framebuffer write detected");
		}
	}

	render_called = false;
	emu.vblank();
	swapIntervalDetector.vblank();
	if (config::VblankPacing && config::ThreadedRendering)
		pvrQueue.enqueue(PvrMessageQueue::VBlank);
}

void rend_cancel_emu_wait()
{
	if (config::ThreadedRendering)
	{
		FinishRender(false);
		renderEnd.Set();
		rend_allow_rollback();
		pvrQueue.cancelEnqueue();
		// Needed for android where this function may be called
		// from a thread different from the UI one
		pvrQueue.enqueue(PvrMessageQueue::Stop);
	}
}

void rend_set_fb_write_addr(u32 fb_w_sof1)
{
	if (fb_w_sof1 & 0x1000000)
		// render to texture
		return;
	fb_w_cur = fb_w_sof1;
}

void rend_swap_frame(u32 fb_r_sof)
{
	if (!config::EmulateFramebuffer && fb_r_sof == fb_w_cur && rend_is_enabled())
		pvrQueue.enqueue(PvrMessageQueue::Present);
}

void rend_disable_rollback()
{
	vramRollback.Reset();
}

void rend_allow_rollback()
{
	vramRollback.Set();
}

void rend_start_rollback()
{
	if (config::ThreadedRendering)
		vramRollback.Wait();
}

void rend_enable_renderer(bool enabled) {
	rendererEnabled = enabled;
}

bool rend_is_enabled() {
	return rendererEnabled;
}

void rend_serialize(Serializer& ser)
{
	ser << fb_w_cur;
	ser << render_called;
	FramebufferWatcher::Instance().serialize(ser);
}
void rend_deserialize(Deserializer& deser)
{
	deser >> fb_w_cur;
	deser >> render_called;
	FramebufferWatcher::Instance().deserialize(deser);
	pend_rend = false;
	fbAddrHistory[0] = 1;
	fbAddrHistory[1] = 1;
}
