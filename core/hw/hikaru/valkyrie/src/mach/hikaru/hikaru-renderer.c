/* Modified for Hollycast on 2026-11-01; see valkyrie/PROVENANCE.md.
 * Portions Copyright 2026 The Hollycast Authors */
/* 
 * Valkyrie
 * Copyright (C) 2011-2013, Stefano Teso
 * 
 * Valkyrie is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Valkyrie is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Valkyrie.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "vk/input.h"
#include "vk/cpu.h"

#include "mach/hikaru/hikaru.h"
#include "mach/hikaru/hikaru-renderer.h"
#include "mach/hikaru/hikaru-renderer-private.h"
#include "graphics_dispatch.h"
#include "engine_internal.h"
#include <limits.h>

#ifdef _MSC_VER
#include <intrin.h>
#endif

#ifdef HIKARU_VENDOR_TESTING
static bool fail_renderer_init_once;
static bool force_depth_peeling;
static unsigned fragment_list_completions;
void hikaru_vendor_test_fail_renderer_init(void) { fail_renderer_init_once = true; }
static _Thread_local bool fail_packet_draw_once;
void hikaru_vendor_test_fail_next_packet_draw(void) { fail_packet_draw_once = true; }
#endif

#define VP0	VP.scratch
#define MAT0	MAT.scratch
#define TEX0	TEX.scratch
#define LS0	LIT.scratchset

#define INITIAL_STATE_CAPACITY 4096u
#define MAX_MESHES 16384u
/* Existing mesh lists bound the maximum possible snapshots in one frame. */
#define MAX_FRAME_STATES (8u * 8u * MAX_MESHES)

#define INV255	(1.0f / 255.0f)

#define isnonnegative(x_) \
	(isfinite(x_) && (x_) >= 0.0)

/****************************************************************************
 Debug
****************************************************************************/

static const struct {
	int32_t min, max;
	uint32_t key;
} debug_controls[] = {
	[HR_DEBUG_LOG]			= {  0, 1,     ~0 },
	[HR_DEBUG_NO_LAYER1]		= {  0, 1, '1' },
	[HR_DEBUG_NO_LAYER2]		= {  0, 1, '2' },
	[HR_DEBUG_NO_3D]		= {  0, 1, '3' },
	[HR_DEBUG_SELECT_VIEWPORT]	= { -1, 7, 'v' },
	[HR_DEBUG_NO_TEXTURES]		= {  0, 1, 't' },
	[HR_DEBUG_NO_MIPMAPS]		= {  0, 1, 'u' },
	[HR_DEBUG_SELECT_POLYTYPE]	= { -1, 7, 'p' },
	[HR_DEBUG_NO_INSTANCING]	= {  0, 1, 'i' },
	[HR_DEBUG_SELECT_INSTANCE]	= {  0, 3, 'j' }, 
	[HR_DEBUG_NO_LIGHTING]		= {  0, 1, 'l' },
	[HR_DEBUG_NO_AMBIENT]		= {  0, 1, 'a' },
	[HR_DEBUG_NO_DIFFUSE]		= {  0, 1, 'd' },
	[HR_DEBUG_NO_SPECULAR]		= {  0, 1, 's' },
	[HR_DEBUG_FOG]			= {  0, 1, 'g' },
};

static void
init_debug_flags (hikaru_renderer_t *hr)
{
	unsigned i;

	for (i = 0; i < NUMELEM (debug_controls); i++)
		hr->debug.flags[i] = debug_controls[i].min;

	hr->debug.flags[HR_DEBUG_LOG] =
		vk_util_get_bool_option ("HR_LOG", false) ? 1 : 0;
	/* Guest fog is normal rendering state; the debug key can disable it. */
	hr->debug.flags[HR_DEBUG_FOG] = 1;
}

static void
update_debug_flags (hikaru_renderer_t *hr)
{
	char *msg = hr->base.message;
	unsigned i;

	for (i = 0; i < NUMELEM (debug_controls); i++) {
		uint32_t key = debug_controls[i].key;
		if (key != ~0 && vk_input_get_key (key)) {
			hr->debug.flags[i] += 1;
			if (i == HR_DEBUG_NO_MIPMAPS)
				hikaru_renderer_invalidate_texcache (&hr->base, NULL);
			if (hr->debug.flags[i] > debug_controls[i].max)
				hr->debug.flags[i] = debug_controls[i].min;
		}
		msg += sprintf (msg, "%d|", hr->debug.flags[i]);
	}
}

/****************************************************************************
 Utils
****************************************************************************/

static GLuint
get_uniform_loc (GLuint prog, const char *id)
{
	GLuint loc;

	loc = glGetUniformLocation (prog, id);
	VK_ASSERT_NO_GL_ERROR ();
	if (loc == (GLuint) -1)
		VK_ABORT ("uniform '%s' has no location!", id);

	return loc;
}

/****************************************************************************
 Textures
****************************************************************************/

static bool
is_texhead_eq (const hikaru_texhead_t *a, const hikaru_texhead_t *b)
{
	return (a->format == b->format) &&
	       (a->logw == b->logw) &&
	       (a->logh == b->logh) &&
	       (a->bank == b->bank) &&
	       (a->slotx == b->slotx) &&
	       (a->sloty == b->sloty);
}

static void
destroy_texture (hikaru_texture_t *tex)
{
	if (tex->id) {
		glDeleteTextures (1, &tex->id);
		VK_ASSERT_NO_GL_ERROR ();
	}
	memset ((void *) tex, 0, sizeof (hikaru_texture_t));
}

static uint16_t
abgr1111_to_rgba4444 (uint32_t texel)
{
	/* Format 2 stores one 4-bit intensity. The same nibble fills all
	 * four RGBA4444 channels; treating the texel as four 1-bit
	 * channels garbled the loading screens and 1P art. */
	const uint16_t nibble = (uint16_t) (texel & 0xFu);
	return (uint16_t) (nibble | (nibble << 4) | (nibble << 8) | (nibble << 12));
}

/* Command 2C1 wrap selection, per axis: a set mirror bit selects
 * mirrored repeat, else a set repeat bit selects repeat, else the
 * edge clamps. In hikaru_texhead_t, wrapu/wrapv hold the mirror
 * bits and repeatu/repeatv the repeat bits. */
static GLenum
texture_wrap (bool repeat, bool mirror)
{
	if (mirror) return GL_MIRRORED_REPEAT;
	if (repeat) return GL_REPEAT;
	return GL_CLAMP_TO_EDGE;
}

static bool
texture_wrap_changed (const hikaru_texhead_t *a, const hikaru_texhead_t *b)
{
	return a->wrapu != b->wrapu || a->wrapv != b->wrapv ||
	       a->repeatu != b->repeatu || a->repeatv != b->repeatv;
}

#define PUT16(x, y, t) \
	*(uint16_t *) &(data[(y)*w*2 + (x)*2]) = (t)

static bool
valid_texture_span (const vk_buffer_t *texram, uint32_t format, uint32_t w, uint32_t h,
                    uint32_t basex, uint32_t basey)
{
    if (!texram || !texram->ptr || !w || !h) return false;
    uint64_t end;
    if (format == HIKARU_FORMAT_ABGR1111) {
        const uint64_t row_bytes = ((uint64_t)w * 2 + 3) & ~3ULL;
        end = ((uint64_t)basey + h - 1) * 4096 + (uint64_t)basex * 2 + row_bytes;
        return (uint64_t)basex * 2 + row_bytes <= 4096 && (uint64_t)basey + h <= 1024 && end <= texram->size;
    }
    end = ((uint64_t)basey + h - 1) * 4096 + ((uint64_t)basex + w) * 2;
    return (uint64_t)basex + w <= 2048 && (uint64_t)basey + h <= 1024 && end <= texram->size;
}

static bool
valid_layer_span (const vk_buffer_t *fb, uint32_t x, uint32_t y, unsigned row_bytes)
{
    if (!fb || !fb->ptr) return false;
    const uint64_t start = (uint64_t)y * 4096 + (uint64_t)x * 4;
    return start + 479ULL * 4096 + row_bytes <= fb->size;
}

static bool
layer_selected (const hikaru_gpu_t *gpu, unsigned slot)
{
    return gpu->state.layers.layer[0][slot].enabled ||
           gpu->fb_config.num_1 == slot + 2 || gpu->fb_config.num_2 == slot + 2;
}

/* Only a producer-owned/released slot may be refreshed. Rendering continues to
 * read that slot's private RAM, never the live texture buffers or generations. */
static unsigned
freeze_texture_ram (const hikaru_gpu_t *gpu, HikaruFrame *frame)
{
    const HikaruEngine *engine = gpu->base.mach ? gpu->base.mach->host : NULL;
    const uint64_t source = engine ? engine->texture_source : 0;
    const bool same_source = source && source == frame->texture_source;
    unsigned copied = 0;
    for (unsigned bank = 0; bank < 2; ++bank) {
        const uint64_t generation = engine ? engine->texture_generation[bank] : 0;
        if (!same_source || !generation || generation != frame->texture_generation[bank]) {
            memcpy(frame->texram[bank]->ptr, gpu->texram[bank]->ptr, frame->texram[bank]->size);
            copied |= 1u << bank;
        }
        frame->texture_generation[bank] = generation;
    }
    frame->texture_source = source;
    return copied;
}

static void
freeze_framebuffer (const hikaru_gpu_t *gpu, vk_buffer_t *destination)
{
    unsigned row_bytes[2] = {0};
    /* Only selected 640x480 unit-0 layers read framebuffer pixels. Retain
     * their original offsets so the draw-time uploader needs no remapping. */
    /* Freeze every game-selected layer even when a debug toggle hides it:
     * drawing may observe a later toggle, but must never read live RAM. */
    for (unsigned slot = 0; slot < 2; ++slot) {
        if (!layer_selected(gpu, slot)) continue;
        const hikaru_layer_t *layer = &gpu->state.layers.layer[0][slot];
        if (layer->format == HIKARU_FORMAT_ABGR1555) row_bytes[slot] = 640 * 2;
        else if (layer->format == HIKARU_FORMAT_A2BGR10) row_bytes[slot] = 640 * 4;
        /* Leave malformed metadata to the existing draw-time validation.
         * In particular, a debug-disabled layer must not abort the producer. */
        if (!row_bytes[slot] ||
            !valid_layer_span(gpu->fb, layer->x0, layer->y0, row_bytes[slot]) ||
            !valid_layer_span(destination, layer->x0, layer->y0, row_bytes[slot])) {
            memcpy(destination->ptr, gpu->fb->ptr, destination->size);
            return;
        }
    }
    for (unsigned slot = 0; slot < 2; ++slot) {
        if (!row_bytes[slot]) continue;
        const hikaru_layer_t *layer = &gpu->state.layers.layer[0][slot];
        const uint64_t start = (uint64_t)layer->y0 * 4096 + (uint64_t)layer->x0 * 4;
        for (unsigned row = 0; row < 480; ++row) {
            const uint64_t offset = start + (uint64_t)row * 4096;
            memcpy(destination->ptr + offset, gpu->fb->ptr + offset, row_bytes[slot]);
        }
    }
}

#ifdef HIKARU_VENDOR_TESTING
int hikaru_vendor_test_texture_snapshot(void *gpu_as_void, HikaruFrame *frame, unsigned expected)
{
    const hikaru_gpu_t *gpu = gpu_as_void;
    if (freeze_texture_ram(gpu, frame) != expected) return 0;
    for (unsigned bank = 0; bank < 2; ++bank)
        if (memcmp(frame->texram[bank]->ptr, gpu->texram[bank]->ptr, frame->texram[bank]->size))
            return 0;
    return 1;
}

int hikaru_vendor_test_texture_snapshots(void)
{
    HikaruEngine engine = {0};
    vk_machine_t machine = {0};
    hikaru_gpu_t *gpu = calloc(1, sizeof(*gpu));
    HikaruFrame *first = hikaru_frame_create(), *second = hikaru_frame_create();
    int ok = 1;
    if (!gpu || !first || !second) { ok = 0; goto cleanup_textures; }
    machine.host = &engine;
    gpu->base.mach = &machine;
    engine.texture_source = 7;
    engine.texture_generation[0] = engine.texture_generation[1] = 1;
    for (unsigned bank = 0; bank < 2; ++bank) {
        gpu->texram[bank] = vk_buffer_le32_new(4u * 1024 * 1024, 0);
        if (!gpu->texram[bank]) { ok = 0; goto cleanup_textures; }
        memset(gpu->texram[bank]->ptr, bank ? 0x22 : 0x11, gpu->texram[bank]->size);
    }
#define CHECK_TEXTURE_FREEZE(slot, mask) do { \
    if (!hikaru_vendor_test_texture_snapshot(gpu, (slot), (mask))) { \
        fprintf(stderr, "texture snapshot line %u: expected bank mask %u\n", __LINE__, (mask)); \
        ok = 0; \
    } \
} while (0)
    CHECK_TEXTURE_FREEZE(first, 3u);
    CHECK_TEXTURE_FREEZE(first, 0u);
    CHECK_TEXTURE_FREEZE(second, 3u);
    CHECK_TEXTURE_FREEZE(second, 0u);
    for (unsigned bank = 0; bank < 2; ++bank) {
        /* Touch opposite ends, including the last mip area. Both slots must
         * independently catch up; freezing one cannot clear the other's work. */
        gpu->texram[bank]->ptr[0] ^= 0x5a;
        gpu->texram[bank]->ptr[gpu->texram[bank]->size - 1] ^= 0xa5;
        hikaru_engine_note_texram_write(&engine, 1u << bank);
        CHECK_TEXTURE_FREEZE(first, 1u << bank);
        ok &= second->texram[bank]->ptr[0] == (bank ? 0x22 : 0x11);
        CHECK_TEXTURE_FREEZE(second, 1u << bank);
        CHECK_TEXTURE_FREEZE(first, 0u);
    }
    /* Reset/load replace both banks without going through CPU/GPU writers. */
    for (unsigned bank = 0; bank < 2; ++bank)
        memset(gpu->texram[bank]->ptr, 0x3c, gpu->texram[bank]->size);
    hikaru_engine_note_texram_write(&engine, 3u);
    CHECK_TEXTURE_FREEZE(second, 3u);
    ok &= first->texram[0]->ptr[0] != 0x3c && first->texram[1]->ptr[0] != 0x3c;
    CHECK_TEXTURE_FREEZE(first, 3u);
    /* Identical addresses and bank versions from a replacement machine must
     * still refresh both retained slots, even with allocator address reuse. */
    ++engine.texture_source;
    gpu->texram[0]->ptr[17] ^= 0xff;
    gpu->texram[1]->ptr[31] ^= 0xff;
    CHECK_TEXTURE_FREEZE(first, 3u);
    CHECK_TEXTURE_FREEZE(second, 3u);
    engine.texture_generation[0] = UINT64_MAX;
    CHECK_TEXTURE_FREEZE(first, 1u);
    CHECK_TEXTURE_FREEZE(second, 1u);
    hikaru_engine_note_texram_write(&engine, 1u);
    ok &= engine.texture_generation[0] == 0;
    gpu->texram[0]->ptr[17] ^= 0xff;
    CHECK_TEXTURE_FREEZE(second, 1u);
    CHECK_TEXTURE_FREEZE(first, 1u);
    CHECK_TEXTURE_FREEZE(first, 1u);
    hikaru_engine_note_texram_write(&engine, 1u);
    ok &= engine.texture_generation[0] == 0;
    engine.texture_source = 0;
    CHECK_TEXTURE_FREEZE(first, 3u);
    CHECK_TEXTURE_FREEZE(first, 3u);
    gpu->base.mach = NULL; /* Unknown provenance also falls back to full copies. */
    CHECK_TEXTURE_FREEZE(second, 3u);
#undef CHECK_TEXTURE_FREEZE
cleanup_textures:
    if (gpu) {
        vk_buffer_destroy(&gpu->texram[0]);
        vk_buffer_destroy(&gpu->texram[1]);
    }
    free(gpu);
    hikaru_frame_destroy(first);
    hikaru_frame_destroy(second);
    return ok;
}

void hikaru_vendor_test_freeze_framebuffer(const hikaru_gpu_t *gpu, vk_buffer_t *destination)
{ freeze_framebuffer(gpu, destination); }
#endif

/* The 16-bit framebuffer stores adjacent pixels in reversed halfword lanes.
 * Copy into a tightly packed image; the 32-bit layer format is unaffected. */
static bool
decode_layer_abgr1555_into (const vk_buffer_t *fb, uint32_t x, uint32_t y,
                            uint8_t *out)
{
	if (!out || !valid_layer_span (fb, x, y, 640 * 2)) return false;
	const uint64_t start = (uint64_t) y * 4096 + (uint64_t) x * 4;
	for (unsigned row = 0; row < 480; ++row) {
		const uint8_t *src = fb->ptr + start + (uint64_t) row * 4096;
		uint8_t *dst = out + row * 640 * 2;
		for (unsigned byte = 0; byte < 640 * 2; byte += 4) {
			dst[byte] = src[byte + 2]; dst[byte + 1] = src[byte + 3];
			dst[byte + 2] = src[byte]; dst[byte + 3] = src[byte + 1];
		}
	}
	return true;
}

#ifdef HIKARU_VENDOR_TESTING
static uint8_t *
decode_layer_abgr1555 (const vk_buffer_t *fb, uint32_t x, uint32_t y)
{
	uint8_t *out = malloc (640 * 480 * 2);
	if (!out || !decode_layer_abgr1555_into (fb, x, y, out)) {
		free (out);
		return NULL;
	}
	return out;
}
#endif

static void *
decode_texture_abgr1111 (vk_buffer_t *texram,
                         uint32_t w, uint32_t h,
                         uint32_t basex, uint32_t basey)
{
	uint32_t x, y;
	uint8_t *data;

	/* Each 16-bit storage texel contains a 2x2 group of 4-bit pixels. */
	w *= 2;
	basex *= 2;
	data = (uint8_t *) malloc (w * (h * 2) * 2);
	if (!data)
		return NULL;

	for (y = 0; y < h; y++) {
		for (x = 0; x < w; x += 4) {
			uint32_t offs = (basey + y) * 4096 + (basex + x);
			uint32_t texels = vk_buffer_get (texram, 4, offs);
			if (x + 2 < w) {
				PUT16 (x + 2, y*2 + 0, abgr1111_to_rgba4444 (texels >> 28));
				PUT16 (x + 2, y*2 + 1, abgr1111_to_rgba4444 (texels >> 20));
			}
			if (x + 3 < w) {
				PUT16 (x + 3, y*2 + 0, abgr1111_to_rgba4444 (texels >> 24));
				PUT16 (x + 3, y*2 + 1, abgr1111_to_rgba4444 (texels >> 16));
			}
	      		PUT16 (x + 0, y*2 + 0, abgr1111_to_rgba4444 (texels >> 12));
	      		PUT16 (x + 0, y*2 + 1, abgr1111_to_rgba4444 (texels >> 4));
			if (x + 1 < w) {
				PUT16 (x + 1, y*2 + 0, abgr1111_to_rgba4444 (texels >> 8));
				PUT16 (x + 1, y*2 + 1, abgr1111_to_rgba4444 (texels >> 0));
			}
		}
	}
	return (void *) data;
}

#ifdef HIKARU_VENDOR_TESTING
void *hikaru_vendor_test_decode_abgr1111(vk_buffer_t *buffer, uint32_t w, uint32_t h, uint32_t x, uint32_t y)
{ return valid_texture_span(buffer, HIKARU_FORMAT_ABGR1111, w, h, x, y) ? decode_texture_abgr1111(buffer, w, h, x, y) : NULL; }
int hikaru_vendor_test_texture_span(const vk_buffer_t *buffer, uint32_t format, uint32_t w, uint32_t h, uint32_t x, uint32_t y)
{ return valid_texture_span(buffer, format, w, h, x, y); }
int hikaru_vendor_test_layer_span(const vk_buffer_t *buffer, uint32_t x, uint32_t y, unsigned row_bytes)
{ return valid_layer_span(buffer, x, y, row_bytes); }
void *hikaru_vendor_test_decode_layer_abgr1555(const vk_buffer_t *buffer, uint32_t x, uint32_t y)
{ return decode_layer_abgr1555(buffer, x, y); }
uint32_t hikaru_vendor_test_texture_wrap(int wrap, int mirror)
{ return texture_wrap(wrap != 0, mirror != 0); }
int hikaru_vendor_test_same_texture_state(uint32_t left, uint32_t right)
{
    hikaru_texhead_t a = {0}, b = {0};
    a._2C1 = left; b._2C1 = right;
    return is_texhead_eq(&a, &b);
}
int hikaru_vendor_test_texture_wrap_changed(uint32_t left, uint32_t right)
{
    hikaru_texhead_t a = {0}, b = {0};
    a._2C1 = left; b._2C1 = right;
    return texture_wrap_changed(&a, &b);
}
#endif

#undef PUT16

/* ES 3 has no reversed 16-bit pixel types. Convert packed uploads to RGBA8
 * while retaining the caller's optional destination for recurring layers. */
static int
upload_abgr16(bool define, GLint level, GLenum internal_format,
              unsigned width, unsigned height, GLenum type, const void *data,
              uint8_t **rgba_staging, size_t *rgba_staging_size)
{
	if (!vk_renderer_is_gles()) {
		if (define)
			glTexImage2D(GL_TEXTURE_2D, level, internal_format, width, height, 0,
			             GL_RGBA, type, data);
		else
			glTexSubImage2D(GL_TEXTURE_2D, level, 0, 0, width, height, GL_RGBA, type, data);
		return 0;
	}
	if (!width || !height || width > SIZE_MAX / height / 4) return -1;
	if ((rgba_staging == NULL) != (rgba_staging_size == NULL)) return -1;
	GLint row_length, skip_rows, skip_pixels;
	glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
	glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skip_rows);
	glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skip_pixels);
	const size_t stride = (row_length ? (unsigned)row_length : width) * 2u;
	const size_t rgba_size = (size_t) width * height * 4;
	const bool retain_rgba = rgba_staging != NULL;
	uint8_t *rgba;
	if (retain_rgba) {
		if (!*rgba_staging || *rgba_staging_size < rgba_size) {
			uint8_t *resized = realloc (*rgba_staging, rgba_size);
			if (!resized) return -1;
			*rgba_staging = resized;
			*rgba_staging_size = rgba_size;
		}
		rgba = *rgba_staging;
	} else {
		rgba = malloc (rgba_size);
	}
	if (!rgba) return -1;
	for (unsigned y = 0; y < height; ++y) {
		const uint8_t *src = (const uint8_t *)data + ((size_t)skip_rows + y) * stride + (size_t)skip_pixels * 2;
		for (unsigned x = 0; x < width; ++x) {
			uint16_t pixel;
			memcpy(&pixel, src + x * 2, sizeof(pixel));
			uint8_t *dst = rgba + ((size_t)y * width + x) * 4;
			if (type == GL_UNSIGNED_SHORT_1_5_5_5_REV) {
				for (unsigned c = 0; c < 3; ++c) {
					const unsigned value = (pixel >> (c * 5)) & 31;
					dst[c] = (uint8_t)((value << 3) | (value >> 2));
				}
				dst[3] = pixel & 0x8000 ? 255 : 0;
			} else {
				for (unsigned c = 0; c < 4; ++c)
					dst[c] = (uint8_t)(((pixel >> (c * 4)) & 15) * 17);
			}
		}
	}
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
	glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
	if (define)
		glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, width, height, 0,
		             GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	else
		glTexSubImage2D(GL_TEXTURE_2D, level, 0, 0, width, height,
		                GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	if (!retain_rgba) free(rgba);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, skip_rows);
	glPixelStorei(GL_UNPACK_SKIP_PIXELS, skip_pixels);
	return 0;
}

#ifdef HIKARU_VENDOR_TESTING
/* Exercise the production packed-upload path, including nonzero source
 * row/skip state, on both desktop GL and ES contexts. */
int hikaru_vendor_test_abgr_upload(void)
{
    const GLenum types[2] = {GL_UNSIGNED_SHORT_1_5_5_5_REV, GL_UNSIGNED_SHORT_4_4_4_4_REV};
    const GLint formats[2] = {GL_RGB5_A1, GL_RGBA4};
    const uint16_t samples[2][12] = {
        {0,0,0,0, 0,0x801f,0x83e0,0, 0,0x7c00,0xffff,0},
        {0,0,0,0, 0,0xf00f,0xf0f0,0, 0,0x0f00,0xffff,0}
    };
    const uint8_t expected[16] = {255,0,0,255, 0,255,0,255, 0,0,255,0, 255,255,255,255};
    GLuint texture, fbo;
    int ok = 1;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 4);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 1);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 1);
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t actual[16] = {0};
        GLint row, skip_rows, skip_pixels;
        if (upload_abgr16(true, 0, formats[i], 2, 2, types[i], samples[i], NULL, NULL)) { ok = 0; break; }
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { ok = 0; break; }
        glReadPixels(0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, actual);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skip_rows);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skip_pixels);
        ok &= !memcmp(actual, expected, sizeof(expected)) && row == 4 && skip_rows == 1 && skip_pixels == 1;
        ok &= glGetError() == GL_NO_ERROR;
    }
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &texture);
    return ok;
}
#endif

static GLuint
upload_texture (hikaru_renderer_t *hr, hikaru_texhead_t *th)
{
	uint32_t w, h, num_levels, level, basex, basey, bank;
	GLuint id;

	w = 16 << th->logw;
	h = 16 << th->logh;
	num_levels = hr->debug.flags[HR_DEBUG_NO_MIPMAPS] ? 1 :
	             MIN2 (th->logw, th->logh) + 5;

	get_texhead_coords (&basex, &basey, th);
	bank = th->bank;

	/* Uploads bind unit zero even when they later fail. A replay binding from
	 * the preceding draw cannot remain authoritative across that operation. */
	hr->triangle_replay.texture_binding_valid = false;
	glGenTextures (1, &id);
	VK_ASSERT_NO_GL_ERROR ();

	glActiveTexture (GL_TEXTURE0 + 0);
	VK_ASSERT_NO_GL_ERROR ();

	glBindTexture (GL_TEXTURE_2D, id);
	VK_ASSERT_NO_GL_ERROR ();

	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, texture_wrap(th->wrapu, th->repeatu));
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, texture_wrap(th->wrapv, th->repeatv));
	VK_ASSERT_NO_GL_ERROR ();

	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	VK_ASSERT_NO_GL_ERROR ();

	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, num_levels - 1);
	VK_ASSERT_NO_GL_ERROR ();

	glPixelStorei (GL_UNPACK_ALIGNMENT, 1);
	VK_ASSERT_NO_GL_ERROR ();

	for (level = 0; level < num_levels; level++) {
		void *data;
		if (!w || !h || bank >= 2 || !hr->gpu->texram[bank] || !hr->gpu->texram[bank]->ptr) goto fail;
		data = (void *) hr->gpu->texram[bank]->ptr;
		if (!valid_texture_span(hr->gpu->texram[bank], th->format, w, h, basex, basey)) goto fail;

		switch (th->format) {
		case HIKARU_FORMAT_ABGR1555:
			glPixelStorei (GL_UNPACK_ROW_LENGTH, 2048);
			glPixelStorei (GL_UNPACK_SKIP_ROWS, basey);
			glPixelStorei (GL_UNPACK_SKIP_PIXELS, basex);
			VK_ASSERT_NO_GL_ERROR ();
	
			if (upload_abgr16(true, level, GL_RGB5_A1, w, h,
			                  GL_UNSIGNED_SHORT_1_5_5_5_REV, data, NULL, NULL)) goto fail;
			VK_ASSERT_NO_GL_ERROR ();
			break;
		case HIKARU_FORMAT_ABGR4444:
			glPixelStorei (GL_UNPACK_ROW_LENGTH, 2048);
			glPixelStorei (GL_UNPACK_SKIP_ROWS, basey);
			glPixelStorei (GL_UNPACK_SKIP_PIXELS, basex);
			VK_ASSERT_NO_GL_ERROR ();
	
			if (upload_abgr16(true, level, GL_RGBA4, w, h,
			                  GL_UNSIGNED_SHORT_4_4_4_4_REV, data, NULL, NULL)) goto fail;
			VK_ASSERT_NO_GL_ERROR ();
			break;
		case HIKARU_FORMAT_LA8:
			glPixelStorei (GL_UNPACK_ROW_LENGTH, 2048);
			glPixelStorei (GL_UNPACK_SKIP_ROWS, basey);
			glPixelStorei (GL_UNPACK_SKIP_PIXELS, basex);
			VK_ASSERT_NO_GL_ERROR ();
	
			glTexImage2D (GL_TEXTURE_2D, level,
			              GL_RG8,
			              w, h, 0,
			              GL_RG, GL_UNSIGNED_BYTE,
			              data);
			VK_ASSERT_NO_GL_ERROR ();

			glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
			glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_RED);
			glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
			glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_GREEN);
			VK_ASSERT_NO_GL_ERROR ();
			break;
		case HIKARU_FORMAT_ABGR1111:
			data = decode_texture_abgr1111 (hr->gpu->texram[bank],
			                                w, h, basex, basey);
			if (!data)
				goto fail;
			glPixelStorei (GL_UNPACK_ROW_LENGTH, 0);
			glPixelStorei (GL_UNPACK_SKIP_ROWS, 0);
			glPixelStorei (GL_UNPACK_SKIP_PIXELS, 0);

			const int uploaded = upload_abgr16(true, level, GL_RGBA4, w * 2, h * 2,
			                                   GL_UNSIGNED_SHORT_4_4_4_4_REV, data,
			                                   NULL, NULL);
			VK_ASSERT_NO_GL_ERROR ();

			free (data);
			if (uploaded) goto fail;
			break;
		default:
			goto fail;
		}

		w = MAX2 (w >> 1, 1);
		h = MAX2 (h >> 1, 1);

		basex += (2048 - basex) / 2;
		basey += (1024 - basey) / 2;
		bank ^= 1;
	}

	glPixelStorei (GL_UNPACK_ROW_LENGTH, 0);
	glPixelStorei (GL_UNPACK_SKIP_ROWS, 0);
	glPixelStorei (GL_UNPACK_SKIP_PIXELS, 0);
	VK_ASSERT_NO_GL_ERROR ();

	return id;

fail:
	glPixelStorei (GL_UNPACK_ROW_LENGTH, 0);
	glPixelStorei (GL_UNPACK_SKIP_ROWS, 0);
	glPixelStorei (GL_UNPACK_SKIP_PIXELS, 0);
	VK_ASSERT_NO_GL_ERROR ();

	glDeleteTextures (1, &id);
	VK_ASSERT_NO_GL_ERROR ();
	/* A bad texhead must not terminate the game. The draw selects its
	 * untextured variant when this upload cannot be represented safely. */
	LOG ("invalid or unsupported Hikaru texture upload");
	return 0;
}

hikaru_texture_t *
get_texture (hikaru_renderer_t *hr, hikaru_texhead_t *th)
{
	hikaru_texture_t *cached;
	uint32_t bank, slotx, sloty;
	GLuint id;
	if (hr->textures.cpu_dirty) {
		hikaru_renderer_invalidate_texcache (&hr->base, NULL);
		hr->textures.cpu_dirty = false;
	}

	bank  = th->bank;
	slotx = th->slotx;
	sloty = th->sloty;

	if (slotx < 0x80 || sloty < 0xC0)
		return NULL;

	slotx -= 0x80;
	sloty -= 0xC0;

	hikaru_texture_t *layouts = hr->textures.cache[bank][sloty][slotx];
	const unsigned num_layouts = NUMELEM(hr->textures.cache[bank][sloty][slotx]);
	unsigned empty = num_layouts;
	for (unsigned way = 0; way < num_layouts; ++way) {
		if (!layouts[way].id) {
			if (empty == num_layouts) empty = way;
		} else if (is_texhead_eq (th, &layouts[way].th)) {
			hr->textures.most_recent[bank][sloty][slotx] = way;
			return &layouts[way];
		}
	}
	const unsigned way = empty < num_layouts ? empty :
	                     1u - hr->textures.most_recent[bank][sloty][slotx];
	cached = &layouts[way];

	destroy_texture (cached);
	/* A failed replacement must preserve the other layout and its index. */
	if (!layouts[0].id && !layouts[1].id)
		hr->textures.occupied[bank][sloty][slotx >> 5] &= ~(UINT32_C(1) << (slotx & 31));

	id = upload_texture (hr, th);
	if (!id) {
		destroy_texture (cached);
		return NULL;
	}

	cached->th = *th;
	cached->id = id;
	hr->textures.most_recent[bank][sloty][slotx] = way;
	hr->textures.occupied[bank][sloty][slotx >> 5] |= UINT32_C(1) << (slotx & 31);
	hr->textures.uploads++;

	hr->textures.is_clear[bank] = false;
	return cached;
}

void
hikaru_renderer_note_cpu_texram_write (vk_renderer_t *renderer)
{
	if (renderer) {
		hikaru_renderer_t *hr = (hikaru_renderer_t *)renderer;
		if (hr->capture_target) hr = hr->capture_target;
		hr->textures.cpu_dirty = true;
	}
}

#ifdef HIKARU_VENDOR_TESTING
int hikaru_vendor_test_cpu_texram_dirty(void)
{
	hikaru_renderer_t *hr = calloc (1, sizeof(*hr));
	if (!hr) return 0;
	hr->textures.is_clear[0] = hr->textures.is_clear[1] = true;
	hikaru_renderer_note_cpu_texram_write (&hr->base);
	bool marked = hr->textures.cpu_dirty;
	hikaru_texhead_t invalid = {0};
	get_texture (hr, &invalid); /* Flushes before rejecting the invalid slot. */
	bool flushed = !hr->textures.cpu_dirty;
	free (hr);
	return marked && flushed;
}
#endif

static void
clear_texcache_bank (hikaru_renderer_t *hr, unsigned bank)
{
	unsigned x, y;

	if (hr->textures.is_clear[bank])
		return;
	hr->textures.is_clear[bank] = true;

	/* Free all allocated surfaces. */
	for (y = 0; y < 0x40; y++)
		for (x = 0; x < 0x80; x++)
			for (unsigned way = 0; way < NUMELEM(hr->textures.cache[bank][y][x]); ++way)
				destroy_texture (&hr->textures.cache[bank][y][x][way]);

	/* Zero out the cache itself, to avoid spurious hits. Note that
	 * texture RAM origin is (80,C0), so (slotx, sloty) will never match
	 * a zeroed out cache entries. */
	memset ((void *) &hr->textures.cache[bank], 0, sizeof (hr->textures.cache[bank]));
	memset (hr->textures.most_recent[bank], 0, sizeof (hr->textures.most_recent[bank]));
	memset (hr->textures.occupied[bank], 0, sizeof (hr->textures.occupied[bank]));
}

/* IDMA writes 16-bit texels with halfwords exchanged in each 32-bit word.
 * Texture uploads read all mip levels, alternating texture RAM banks. Use
 * conservative byte rectangles so a write to any sampled mip invalidates
 * the cached texture, regardless of the bank containing its base level. */
static bool
texture_overlaps_transfer (const hikaru_texhead_t *cached, const hikaru_texhead_t *transfer)
{
	uint32_t cx, cy, tx0, ty0;
	get_texhead_coords (&cx, &cy, (hikaru_texhead_t *) cached);
	get_texhead_coords (&tx0, &ty0, (hikaru_texhead_t *) transfer);
	uint32_t cw = 16u << cached->logw, ch = 16u << cached->logh;
	unsigned cb = cached->bank;
	unsigned levels = MIN2 (cached->logw, cached->logh) + 5;
	for (unsigned level = 0; level < levels; ++level) {
		uint32_t cstart = cx * 2;
		uint32_t cend = cstart + (cached->format == HIKARU_FORMAT_ABGR1111 ? ((cw * 2 + 3) & ~3u) : cw * 2);
		uint32_t tx = tx0, ty = ty0;
		uint32_t tw = 16u << transfer->logw, th = 16u << transfer->logh;
		unsigned tb = transfer->bank;
		const unsigned tlevels = MIN2 (transfer->logw, transfer->logh) + 5;
		for (unsigned tlevel = 0; tlevel < tlevels; ++tlevel) {
			uint32_t tstart = (tx * 2) & ~3u;
			uint32_t tend = (tx * 2 + tw * 2 + 3) & ~3u;
			if (cb == tb && cstart < tend && tstart < cend && cy < ty + th && ty < cy + ch)
				return true;
			tx += (2048 - tx) / 2; ty += (1024 - ty) / 2;
			tw = MAX2 (tw >> 1, 1); th = MAX2 (th >> 1, 1); tb ^= 1;
		}
		cx += (2048 - cx) / 2; cy += (1024 - cy) / 2;
		cw = MAX2 (cw >> 1, 1); ch = MAX2 (ch >> 1, 1); cb ^= 1;
	}
	return false;
}

#ifdef HIKARU_VENDOR_TESTING
static _Thread_local uint64_t texture_cache_visits;
uint64_t hikaru_vendor_test_texture_cache_visits(void) { return texture_cache_visits; }

int hikaru_vendor_test_texture_overlap(uint32_t c2, uint32_t c4, uint32_t t2, uint32_t t4)
{
	hikaru_texhead_t cached = {0}, transfer = {0};
	cached._2C1 = c2; cached._4C1 = c4;
	transfer._2C1 = t2; transfer._4C1 = t4;
	return texture_overlaps_transfer(&cached, &transfer);
}
#endif

/* Call only with a nonzero occupancy word. Use a 32-bit scan on every host. */
static unsigned
first_occupied_texture (uint32_t slots)
{
#ifdef _MSC_VER
	unsigned long bit;
	_BitScanForward (&bit, slots);
	return (unsigned) bit;
#else
	return (unsigned) __builtin_ctz (slots);
#endif
}

void
hikaru_renderer_invalidate_texcache (vk_renderer_t *rend, hikaru_texhead_t *th)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *) rend;

	VK_ASSERT (hr);

	if (hr->capture_only) {
		/* DMA runs on the producer. Cache handles belong to the consumer;
		 * retain bounded invalidations and conservatively flush on overflow. */
		if (!th || hr->num_invalidations == NUMELEM(hr->invalidations)) {
			hr->invalidate_all = true;
			hr->num_invalidations = 0;
		} else if (!hr->invalidate_all) {
			hr->invalidations[hr->num_invalidations++] = *th;
		}
		return;
	}

	if (th == NULL) {
		clear_texcache_bank (hr, 0);
		clear_texcache_bank (hr, 1);
	} else {
		for (unsigned bank = 0; bank < 2; ++bank) {
			if (hr->textures.is_clear[bank]) continue;
			bool any_left = false;
			for (unsigned y = 0; y < 0x40; ++y)
				for (unsigned word = 0; word < 4; ++word) {
					uint32_t slots = hr->textures.occupied[bank][y][word];
					while (slots) {
						const unsigned bit = first_occupied_texture (slots);
						const uint32_t mask = UINT32_C(1) << bit;
						bool slot_left = false;
						for (unsigned way = 0; way < NUMELEM(hr->textures.cache[bank][y][word * 32 + bit]); ++way) {
							hikaru_texture_t *cached = &hr->textures.cache[bank][y][word * 32 + bit][way];
							if (!cached->id) continue;
#ifdef HIKARU_VENDOR_TESTING
							++texture_cache_visits;
#endif
							/* Either layout can overlap a DMA write, including a mip
							 * in the opposite bank. Test each retained footprint. */
							if (texture_overlaps_transfer (&cached->th, th)) {
								destroy_texture (cached);
								hr->textures.invalidations++;
							} else {
								slot_left = true;
							}
						}
						if (!slot_left) hr->textures.occupied[bank][y][word] &= ~mask;
						any_left |= slot_left;
						slots &= slots - 1;
					}
				}
			hr->textures.is_clear[bank] = !any_left;
		}
	}
}

/****************************************************************************
 State
****************************************************************************/

static const char *mesh_vs_source =
"%s									\n \
										\n \
										\n \
%s										\n \
										\n \
uniform mat4 u_projection;							\n \
#if HAS_DRAW_PALETTE\n \
uniform mat4 u_modelview_palette[DRAW_PALETTE_SIZE];\n \
uniform mat4 u_modelview_alternate_palette[DRAW_PALETTE_SIZE];\n \
uniform mat3 u_normal_palette[DRAW_PALETTE_SIZE];\n \
uniform mat3 u_normal_alternate_palette[DRAW_PALETTE_SIZE];\n \
uniform vec2 u_draw_depth[DRAW_PALETTE_SIZE];\n \
in float i_draw_state; flat out vec2 p_draw_depth;\n #if HAS_TEXTURE_PALETTE\n uniform int u_texture_modes[DRAW_PALETTE_SIZE]; flat out int p_draw_index; flat out int p_texture_mode;\n #endif\n #if HAS_SHADING_PALETTE\n uniform int u_shading_modes[DRAW_PALETTE_SIZE]; flat out int p_shading_mode;\n #endif\n \
#define u_modelview u_modelview_palette[draw_index]\n \
#define u_modelview_alternate u_modelview_alternate_palette[draw_index]\n \
#define u_normal u_normal_palette[draw_index]\n \
#define u_normal_alternate u_normal_alternate_palette[draw_index]\n \
#else\n \
uniform mat4 u_modelview; uniform mat4 u_modelview_alternate;\n \
uniform mat3 u_normal; uniform mat3 u_normal_alternate;\n \
#endif								\n \
										\n \
in vec3 i_position;					\n \
in vec3 i_normal;						\n \
in vec3 i_diffuse;						\n \
in vec3 i_ambient;						\n \
in vec4 i_specular;					\n \
in vec3 i_unknown;						\n \
in vec2 i_texcoords;					\n \
in float i_alpha; in float i_matrix_select;						\n \
										\n \
out vec4 p_position;								\n \
out vec3 p_normal;								\n \
out vec3 p_diffuse;								\n \
out vec4 p_specular;								\n \
out vec3 p_ambient;								\n \
out vec3 p_unknown;								\n \
out vec2 p_texcoords;								\n \
out float p_alpha;								\n \
#if HAS_FRAGMENT_LIST\n \
flat out uint p_list_primitive;\n \
#endif\n \
										\n \
void main (void) {								\n \
#if HAS_FRAGMENT_LIST\n \
	p_list_primitive = uint(gl_VertexID) / 3u;\n \
#endif\n \
#if HAS_DRAW_PALETTE\n \
	int draw_index = int(i_draw_state + 0.5);\n \
	p_draw_depth = u_draw_depth[draw_index];\n #if HAS_TEXTURE_PALETTE\n 	p_draw_index = draw_index; p_texture_mode = u_texture_modes[draw_index];\n #endif\n #if HAS_SHADING_PALETTE\n 	p_shading_mode = u_shading_modes[draw_index];\n #endif\n \
#endif\n \
	int sel = int (i_matrix_select + 0.5);\n \
	if (sel == 1) p_position = u_modelview_alternate * vec4 (i_position, 1.0);\n \
	else if (sel == 0) p_position = u_modelview * vec4 (i_position, 1.0);\n \
	else if ((sel & 1) != 0) {\n \
		vec3 transformed = ((sel & 64) == 0) ? (mat3 (u_modelview_alternate) * i_position) : i_position;\n \
		if ((sel & 128) == 0) transformed += u_modelview_alternate[3].xyz;\n \
		p_position = vec4 (transformed, 1.0);\n \
	} else {\n \
		vec3 transformed = ((sel & 64) == 0) ? (mat3 (u_modelview) * i_position) : i_position;\n \
		if ((sel & 128) == 0) transformed += u_modelview[3].xyz;\n \
		p_position = vec4 (transformed, 1.0);\n \
	}			\n \
	gl_Position = u_projection * p_position;				\n \
										\n \
	if (sel == 1) p_normal = u_normal_alternate * i_normal;\n \
	else if (sel == 0) p_normal = u_normal * i_normal;\n \
	else if ((sel & 64) != 0) p_normal = i_normal;\n \
	else if ((sel & 1) != 0) p_normal = u_normal_alternate * i_normal;\n \
	else p_normal = u_normal * i_normal;						\n \
										\n \
	p_diffuse = i_diffuse;							\n \
	p_ambient = i_ambient;							\n \
	p_specular = i_specular;						\n \
	p_unknown = i_unknown;							\n \
	p_texcoords = i_texcoords;						\n \
	p_alpha = i_alpha;							\n \
}";

/* A spotlight's direction points out from the light. light_direction below
 * points from the shaded surface toward the light, so cone testing negates it. */
static const char *mesh_fs_source =
"%s									\n \
										\n \
%s\n \
%s\n \
struct light_t {								\n \
	vec3 position;								\n \
	vec3 direction;								\n \
	vec3 diffuse;								\n \
	vec3 specular;								\n \
	vec2 extents; float ambient;\n \
	vec3 spot;\n \
	float spot_table[16];\n \
};										\n \
										\n \
uniform light_t		u_lights[4];						\n \
uniform vec3		u_ambient;						\n \
uniform sampler2D	u_texture;						\n #if HAS_TEXTURE_PALETTE\n uniform sampler2D u_textures[DRAW_PALETTE_SIZE]; flat in int p_draw_index; flat in int p_texture_mode;\n #endif\n #if HAS_SHADING_PALETTE\n flat in int p_shading_mode;\n #endif\n \
uniform vec2		u_fog;							\n \
uniform float		u_alpha_ref;							\n \
uniform float		u_weigh_by_alpha; uniform float u_force_coverage; uniform float u_pattern; uniform float u_lod_bias; uniform float u_blend_mode;	\n \
uniform vec3		u_fog_color;						\n \
uniform int u_peel_enabled; uniform int u_peel_first; uniform vec2 u_peel_size;\n \
uniform sampler2D u_peel_depth; uniform sampler2D u_peel_opaque_depth;\n \
uniform vec2 u_depth; uniform float u_sort_scale;\n \
#if HAS_DRAW_PALETTE\n \
flat in vec2 p_draw_depth;\n \
#define DRAW_DEPTH_SCALE p_draw_depth.x\n \
#define DRAW_SORT_SCALE p_draw_depth.y\n \
#else\n \
#define DRAW_DEPTH_SCALE u_depth.y\n \
#define DRAW_SORT_SCALE u_sort_scale\n \
#endif\n \
uniform vec3 u_family; uniform usampler2D u_family_other;\n \
										\n \
in vec4 p_position;								\n \
in vec3 p_normal;								\n \
in vec3 p_diffuse;								\n \
in vec4 p_specular;								\n \
in vec3 p_ambient;								\n \
in vec3 p_unknown;								\n \
in vec2 p_texcoords;								\n \
in float p_alpha;								\n \
										\n \
void										\n \
apply_light (inout vec3 diffuse,						\n \
             inout vec3 specular,						\n \
             in light_t light,							\n \
             in int type,							\n \
             in int att_type,							\n \
             in int has_specular)						\n \
{										\n \
	vec3 light_direction;							\n \
	float distance, attenuation, intensity;					\n \
										\n \
	if (type == 0) {							\n \
		light_direction = normalize (light.direction);			\n \
		distance = 0.001;						\n \
	} else {								\n \
		vec3 delta = light.position - p_position.xyz;			\n \
		distance = length (delta);					\n \
		light_direction = normalize (delta);				\n \
	}									\n \
										\n \
	if (att_type == 1)							\n \
		distance = distance*distance;					\n \
	else if (att_type == 2)							\n \
		distance = 1.0 / distance;					\n \
	else if (att_type == 3)							\n \
		distance = 1.0 / (distance*distance);				\n \
	attenuation = light.extents.x * (light.extents.y + distance);		\n \
	attenuation = clamp (attenuation, 0.0, 1.0);				\n \
										\n \
	vec3 normal = normalize (p_normal);					\n \
										\n \
#if HAS_TWO_SIDED_LIGHTING							\n \
	intensity = abs (dot (normal, light_direction));			\n \
#else										\n \
	intensity = max (dot (normal, light_direction), 0.0);			\n \
#endif										\n \
	if (type == 2 && light.spot.z != 0.0) {\n \
		vec3 spot_direction = normalize (light.direction);\n \
		float u = clamp ((dot (spot_direction, -light_direction) - light.spot.x) * light.spot.y, 0.0, 1.0);\n \
		float t = u * 16.0;\n \
		int index = clamp (int (floor (t)), 0, 15);\n \
		float lo = index == 0 ? 0.0 : light.spot_table[max (index - 1, 0)];\n \
		float hi = light.spot_table[index];\n \
		attenuation *= mix (lo, hi, t - float (index));\n \
	}\n \
										\n \
	diffuse += attenuation * (intensity + light.ambient) * light.diffuse;		\n \
										\n \
	if (has_specular != 0) {								\n \
		vec3 view_direction = normalize (-p_position.xyz);				\n \
		vec3 reflect_direction = reflect (-light_direction, normal);			\n \
		float angle = max (dot (view_direction, reflect_direction), 0.0);		\n \
		specular += p_specular.rgb * light.specular * pow (angle, 255.0 * p_specular.a);	\n \
	}											\n \
}										\n \
										\n \
float window_depth(float z) {\n \
    float encoded = clamp(log2(1.0 + z) / log2(100001.0), 0.0, 1.0);\n \
    return roundEven(mix(gl_DepthRange.near, gl_DepthRange.far, encoded) * 16777215.0) / 16777215.0;\n \
}\n \
#if HAS_TEXTURE_PALETTE\n \
vec4 hikaru_palette_texture(int slot, vec2 uv) {\n \
 if (slot == 0) return texture(u_textures[0], uv);\n \
 else if (slot == 1) return texture(u_textures[1], uv);\n \
 else if (slot == 2) return texture(u_textures[2], uv);\n \
 else if (slot == 3) return texture(u_textures[3], uv);\n \
 else if (slot == 4) return texture(u_textures[4], uv);\n \
 else if (slot == 5) return texture(u_textures[5], uv);\n \
 else if (slot == 6) return texture(u_textures[6], uv);\n \
 else if (slot == 7) return texture(u_textures[7], uv);\n \
 else if (slot == 8) return texture(u_textures[8], uv);\n \
 else if (slot == 9) return texture(u_textures[9], uv);\n \
 else if (slot == 10) return texture(u_textures[10], uv);\n \
 else if (slot == 11) return texture(u_textures[11], uv);\n \
 else if (slot == 12) return texture(u_textures[12], uv);\n \
 else if (slot == 13) return texture(u_textures[13], uv);\n \
 else if (slot == 14) return texture(u_textures[14], uv);\n \
 return texture(u_textures[15], uv);\n \
}\n \
#endif\n \
void main(void)									\n \
{										\n \
    /* Clipping is unchanged; placement and translucent ordering are distinct. */\n \
    float eye_z = max(u_depth.x, -p_position.z);\n \
    float placement_depth = window_depth(max(u_depth.x, eye_z * DRAW_DEPTH_SCALE));\n \
    float placement_code = roundEven(placement_depth * 16777215.0);\n \
    float written_depth = placement_depth;\n \
    if (DRAW_SORT_SCALE > 0.0 && DRAW_SORT_SCALE != DRAW_DEPTH_SCALE)\n \
        written_depth = window_depth(max(u_depth.x, eye_z * DRAW_SORT_SCALE));\n \
    float depth_code = roundEven(written_depth * 16777215.0);\n \
    gl_FragDepth = written_depth;\n \
    uint raw_code = 0u;\n \
    if (u_family.y != 0.0 || u_family.x > 1.0)\n \
        raw_code = DRAW_DEPTH_SCALE == 1.0 ? uint(placement_code) : uint(roundEven(window_depth(eye_z) * 16777215.0));\n \
    vk_frag_metadata = uvec2(raw_code | (u_peel_enabled != 0 ? uint(u_blend_mode + 0.5) << 24 : 0u), uint(u_family.z + 0.5));\n \
    if (u_family.x != 0.0) {\n \
        vec2 coordinate = gl_FragCoord.xy / u_peel_size;\n \
        if (placement_code > roundEven(texture(u_peel_opaque_depth, coordinate).r * 16777215.0)) discard;\n \
        if (u_family.x > 1.0) {\n \
            uvec2 other = texelFetch(u_family_other, ivec2(gl_FragCoord.xy), 0).rg;\n \
            if (other.y != 0u && raw_code > other.x) discard;\n \
        }\n \
    }\n \
#if HAS_PATTERN\n \
	/* 501 is a screen-space mask, independent of material alpha. */\n \
	ivec2 dot = ivec2(gl_FragCoord.xy) & 3;\n \
	if (((uint(u_pattern) >> uint((3 - dot.y) * 4 + dot.x)) & 1u) == 0u) discard;\n \
#endif\n \
	if (u_peel_enabled != 0) {\n \
		vec2 peel_uv = gl_FragCoord.xy / u_peel_size;\n \
		float opaque_code = roundEven(texture(u_peel_opaque_depth, peel_uv).r * 16777215.0);\n \
		if (u_family.x == 0.0 && depth_code > opaque_code) discard;\n \
		if (u_peel_first == 0 && depth_code <= roundEven(texture(u_peel_depth, peel_uv).r * 16777215.0)) discard;\n \
	}\n \
	vec4 texel = vec4(1.0), color;\n \
	vec3 base;\n \
	float alpha;\n \
#if HAS_TEXTURE\n \
#if HAS_TEXTURE_PALETTE\n \
 texel = hikaru_palette_texture(p_draw_index, p_texcoords);\n \
#else\n \
#ifdef GL_ES\n \
	texel = texture(u_texture, p_texcoords, u_lod_bias);\n \
#else\n \
	texel = texture(u_texture, p_texcoords);\n \
#endif\n \
#endif\n \
#if HAS_TEXTURE_PALETTE\n \
 base = texel.rgb; alpha = texel.a * p_alpha;\n \
 if (p_texture_mode == 1) { base = mix(p_diffuse, texel.rgb, texel.a); alpha = p_alpha; }\n \
 if (p_texture_mode == 2) { base = texel.rgb * p_ambient; }\n \
 if (p_texture_mode == 3) { base = p_diffuse; }\n \
 if (p_texture_mode == 4) { base = mix(p_diffuse, p_ambient, texel.rgb); }\n \
#if ALPHA_MODE\n \
 base = mix(p_diffuse, texel.rgb, p_alpha); alpha = texel.a;\n \
#endif\n \
#elif ALPHA_MODE\n \
	base = mix(p_diffuse, texel.rgb, p_alpha);\n \
	alpha = texel.a;\n \
#elif TEXTURE_MODE == 1\n \
	base = mix(p_diffuse, texel.rgb, texel.a);\n \
	alpha = p_alpha;\n \
#elif TEXTURE_MODE == 2\n \
	base = texel.rgb * p_ambient;\n \
	alpha = texel.a * p_alpha;\n \
#elif TEXTURE_MODE == 3\n \
	base = p_diffuse;\n \
	alpha = texel.a * p_alpha;\n \
#elif TEXTURE_MODE == 4\n \
	base = mix(p_diffuse, p_ambient, texel.rgb);\n \
	alpha = texel.a * p_alpha;\n \
#else\n \
	base = texel.rgb;\n \
	alpha = texel.a * p_alpha;\n \
#endif\n \
#elif ALPHA_MODE\n \
	base = mix(p_diffuse, p_ambient, p_alpha);\n \
	alpha = 1.0;\n \
#else\n \
	base = p_diffuse;\n \
	alpha = p_alpha;\n \
#endif\n \
#if HAS_SHADING_PALETTE\n \
 int shading_mode_rt = p_shading_mode;\n \
#else\n \
 int shading_mode_rt = SHADING_MODE;\n \
#endif\n \
 if (shading_mode_rt != 0) {\n \
	vec3 diffuse = vec3(0.0), specular = vec3(0.0);\n \
	/* 691 is ambient/emission in units of 1/255, carried as UNORM16. */\n \
	vec3 ambient = shading_mode_rt == 1 ? u_ambient * p_unknown * 257.0 : vec3(0.0);\n \
	vec3 emission = shading_mode_rt == 2 ? p_unknown * 257.0 : vec3(0.0);\n \
#if HAS_LIGHT0									\n \
	apply_light (diffuse, specular, u_lights[0], LIGHT0_TYPE, LIGHT0_ATT_TYPE, HAS_LIGHT0_SPECULAR);		\n \
#endif										\n \
#if HAS_LIGHT1									\n \
	apply_light (diffuse, specular, u_lights[1], LIGHT1_TYPE, LIGHT1_ATT_TYPE, HAS_LIGHT1_SPECULAR);		\n \
#endif										\n \
#if HAS_LIGHT2									\n \
	apply_light (diffuse, specular, u_lights[2], LIGHT2_TYPE, LIGHT2_ATT_TYPE, HAS_LIGHT2_SPECULAR);		\n \
#endif										\n \
#if HAS_LIGHT3									\n \
	apply_light (diffuse, specular, u_lights[3], LIGHT3_TYPE, LIGHT3_ATT_TYPE, HAS_LIGHT3_SPECULAR);		\n \
#endif										\n \
										\n \
	color = vec4((ambient + diffuse + emission) * base, alpha);\n \
 if (shading_mode_rt != 3) color.rgb += specular;\n \
 } else {\n \
	color = vec4(base, alpha);\n \
 }\n \
#if HAS_FOG									\n \
	float z = -p_position.z;				\n \
	float a = clamp (u_fog.x * (z - u_fog.y), 0.0, 1.0);			\n \
	vk_frag_color = mix (color, vec4 (u_fog_color, color.a), a);			\n \
#else										\n \
	vk_frag_color = color;							\n \
#endif										\n \
	if (u_weigh_by_alpha != 0.0) vk_frag_color.rgb *= vk_frag_color.a;	\n \
	if (vk_frag_color.a <= u_alpha_ref) discard;\n \
	if (u_force_coverage != 0.0) vk_frag_color.a = 1.0;\n \
#if HAS_FRAGMENT_LIST\n \
	collectListFragment(vk_frag_color, depth_code, uint(u_blend_mode + 0.5));\n \
#endif\n \
}";

static hikaru_light_att_t
get_light_attenuation_type (hikaru_light_t *lit)
{
	if (lit->att_type == 0 &&
	    lit->attenuation[0] == 1.0f &&
	    lit->attenuation[1] == 1.0f)
		return HIKARU_LIGHT_ATT_INF;
	return lit->att_type;
}

static hikaru_light_type_t
get_light_type (hikaru_light_t *lit)
{
	/* Violated by BRAVEFF, in the intro sequence; it recalls a lightset
	 * at the wrong base, and poof. */
	if (!lit->has_direction && !lit->has_position)
		VK_ERROR ("recalling light with no direction nor position!");
	if (get_light_attenuation_type (lit) == HIKARU_LIGHT_ATT_INF)
		return HIKARU_LIGHT_TYPE_DIRECTIONAL;
	else if (lit->has_direction && lit->has_position)
		return HIKARU_LIGHT_TYPE_SPOT;
	else if (lit->has_position)
		return HIKARU_LIGHT_TYPE_POSITIONAL;
	return HIKARU_LIGHT_TYPE_DIRECTIONAL;
}

/* Disabled slots are not read by the shader. Their retained payload must not
 * split draws or invalidate the uniforms for otherwise identical active lights. */
static bool
same_lightset_draw_state(const hikaru_lightset_t *a, const hikaru_lightset_t *b)
{
	if (a->mask != b->mask) return false;
	for (unsigned i = 0; i < NUMELEM(a->lights); ++i)
		if (!(a->mask & (1u << i)) && memcmp(&a->lights[i], &b->lights[i], sizeof(a->lights[i])))
			return false;
	return true;
}

static hikaru_glsl_variant_t
get_glsl_variant (hikaru_renderer_t *hr, hikaru_mesh_t *mesh, bool texture_available)
{
	hikaru_material_t *mat;
	hikaru_lightset_t *ls;
	hikaru_glsl_variant_t variant;

	VK_ASSERT (mesh->vp_index != ~0);

	variant.full = 0;
	variant.has_fragment_list = hr->fragment_lists.collecting;
	variant.has_draw_palette = hr->triangle_replay.palette_enabled;
	variant.has_pattern = (mesh->pattern & 15) != 0;

	if (mesh->mat_index == ~0) {
		VK_ERROR ("no material.");
		return variant;
	}
	if (mesh->tex_index == ~0) {
		VK_ERROR ("no texhead.");
		return variant;
	}
	if (mesh->ls_index == ~0) {
		VK_ERROR ("no lightset.");
		return variant;
	}
	VK_ASSERT(mesh->mat_index < hr->num_mats && mesh->ls_index < hr->num_lss);
	mat = &hr->mat_list[mesh->mat_index];
	ls = &hr->ls_list[mesh->ls_index];

	variant.has_texture	= mat->has_texture && texture_available &&
	                          !hr->debug.flags[HR_DEBUG_NO_TEXTURES];

	variant.shading_mode = hr->debug.flags[HR_DEBUG_NO_LIGHTING] ? 0 : mat->shading_mode;
	variant.alpha_mode = mat->has_alpha;
	variant.has_lighting = ls->mask != 0xF && mat->shading_mode != 0 &&
	                       !hr->debug.flags[HR_DEBUG_NO_LIGHTING];
	/* 2C1 selects the texture/material combination independently of the
	 * polygon's blend mode. These modes also apply to unlit geometry. */
	if (variant.has_texture && mesh->tex_index < hr->num_texs) {
		static const unsigned modes[8] = {0, 1, 2, 0, 3, 4, 0, 0};
		variant.texture_mode = modes[hr->tex_list[mesh->tex_index]._2C1 >> 29];
	}
	/* Sorted replay can select each record's texture in the shader, so the
	 * mode moves from a compile-time variant to a per-record uniform. */
	variant.has_shading_palette = hr->triangle_replay.shading_palette_enabled;
	if (variant.has_shading_palette)
		variant.has_lighting = ls->mask != 0xF &&
		                       !hr->debug.flags[HR_DEBUG_NO_LIGHTING];
	variant.has_texture_palette = variant.has_texture &&
	                              hr->triangle_replay.texture_palette_enabled;
	if (variant.has_texture_palette) variant.texture_mode = 0;

	/* 881 bit 18 requests fog; 621 bit 17 disables its viewport colour.
	 * The guest supplies a start depth and inverse range in eye space. */
	variant.has_fog = mat->depth_blend && hr->debug.flags[HR_DEBUG_FOG] &&
	                  hr->vp_list[mesh->vp_index].depth.q_enabled;

	if (!variant.has_lighting)
		return variant;

	variant.has_phong		= mat->shading_mode == 2;

	variant.has_light0		= !(ls->mask & (1 << 0));
	if (variant.has_light0) {
		variant.light0_type = get_light_type(&ls->lights[0]);
		variant.light0_att_type = get_light_attenuation_type(&ls->lights[0]);
		variant.has_light0_specular = ls->lights[0].has_specular;
	}

	variant.has_light1		= !(ls->mask & (1 << 1));
	if (variant.has_light1) {
		variant.light1_type = get_light_type(&ls->lights[1]);
		variant.light1_att_type = get_light_attenuation_type(&ls->lights[1]);
		variant.has_light1_specular = ls->lights[1].has_specular;
	}

	variant.has_light2		= !(ls->mask & (1 << 2));
	if (variant.has_light2) {
		variant.light2_type = get_light_type(&ls->lights[2]);
		variant.light2_att_type = get_light_attenuation_type(&ls->lights[2]);
		variant.has_light2_specular = ls->lights[2].has_specular;
	}

	variant.has_light3		= !(ls->mask & (1 << 3));
	if (variant.has_light3) {
		variant.light3_type = get_light_type(&ls->lights[3]);
		variant.light3_att_type = get_light_attenuation_type(&ls->lights[3]);
		variant.has_light3_specular = ls->lights[3].has_specular;
	}

	if (mesh->has_two_sided_lighting)
		variant.has_two_sided_lighting = 1;

	return variant;
}

#ifdef HIKARU_VENDOR_TESTING
int hikaru_vendor_test_invalid_texture_fallback(void)
{
    hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
    hikaru_gpu_t *gpu = calloc(1, sizeof(*gpu));
    if (!hr || !gpu) { free(hr); free(gpu); return 0; }
    hikaru_material_t material = {0};
    hikaru_lightset_t lights = {0};
    hikaru_mesh_t mesh = {0};
    hikaru_texhead_t head = {0};
    material.has_texture = 1;
    lights.mask = 15;
    head.slotx = 0x80; head.sloty = 0xc0; head.format = 7;
    hr->gpu = gpu;
    hr->mat_list = &material; hr->num_mats = 1;
    hr->ls_list = &lights; hr->num_lss = 1;
    hr->tex_list = &head; hr->num_texs = 1;
    const bool available = get_texture(hr, &head) != NULL;
    const hikaru_glsl_variant_t variant = get_glsl_variant(hr, &mesh, available);
    const int ok = !available && !variant.has_texture && glGetError() == GL_NO_ERROR;
    free(hr); free(gpu);
    return ok;
}
#endif

#define MAX_PROGRAMS	256

typedef struct {
	bool params_valid, enabled, table_valid;
	uint8_t raw[4];
	uint32_t table[8];
} hikaru_spot_uniform_cache_t;

static struct {
	hikaru_glsl_variant_t variant;
	GLuint program;
	hikaru_uniform_locations_t locs;
	hikaru_mesh_uniform_cache_t uniforms;
	hikaru_spot_uniform_cache_t spot[4];
	unsigned lru_prev, lru_next;
} program_cache[MAX_PROGRAMS];
unsigned num_programs;
#ifdef HIKARU_VENDOR_TESTING
static unsigned program_cache_test_capacity;
#endif
static unsigned program_cache_mru = MAX_PROGRAMS, program_cache_lru = MAX_PROGRAMS;

/* Keep cache-hit updates constant-time and evict from the least-used tail. */
static void
program_cache_link_mru (unsigned slot)
{
	program_cache[slot].lru_prev = MAX_PROGRAMS;
	program_cache[slot].lru_next = program_cache_mru;
	if (program_cache_mru < MAX_PROGRAMS)
		program_cache[program_cache_mru].lru_prev = slot;
	else
		program_cache_lru = slot;
	program_cache_mru = slot;
}

static void
program_cache_unlink (unsigned slot)
{
	const unsigned previous = program_cache[slot].lru_prev;
	const unsigned next = program_cache[slot].lru_next;
	if (previous < MAX_PROGRAMS)
		program_cache[previous].lru_next = next;
	else
		program_cache_mru = next;
	if (next < MAX_PROGRAMS)
		program_cache[next].lru_prev = previous;
	else
		program_cache_lru = previous;
	program_cache[slot].lru_prev = program_cache[slot].lru_next = MAX_PROGRAMS;
}

static void
program_cache_touch (unsigned slot)
{
	if (program_cache_mru == slot)
		return;
	program_cache_unlink (slot);
	program_cache_link_mru (slot);
}

static void
program_cache_reset (void)
{
	memset (program_cache, 0, sizeof (program_cache));
	num_programs = 0;
	program_cache_mru = program_cache_lru = MAX_PROGRAMS;
#ifdef HIKARU_VENDOR_TESTING
	program_cache_test_capacity = 0;
#endif
}

#ifdef HIKARU_VENDOR_TESTING
/* Start pixel regressions with a real cache and an optional smaller capacity. */
void hikaru_vendor_test_reset_shader_cache(unsigned capacity)
{
    VK_ASSERT(capacity <= MAX_PROGRAMS);
    GLint previous_program;
    glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
    for (unsigned i = 0; i < num_programs; ++i)
        vk_renderer_destroy_program(program_cache[i].program);
    program_cache_reset();
    program_cache_test_capacity = capacity;
    if (previous_program && glIsProgram((GLuint)previous_program))
        glUseProgram((GLuint)previous_program);
}
static unsigned uniform_location_queries;
static unsigned state_uploads[3]; /* viewport, model matrices, lightset */
static unsigned palette_uploads[5]; /* primary matrices, alternate matrices, depth, texture modes, shading modes */
static unsigned viewport_updates;
static unsigned program_binds;
static unsigned spot_param_uploads, spot_table_uploads;
void hikaru_vendor_test_spot_upload_counts(unsigned *params, unsigned *tables) { *params = spot_param_uploads; *tables = spot_table_uploads; }
void hikaru_vendor_test_spot_upload_counts_reset(void) { spot_param_uploads = spot_table_uploads = 0; }
static bool uniform_cache_bypass;
void hikaru_vendor_test_uniform_cache_bypass(bool enabled) { uniform_cache_bypass = enabled; }
#define GET_MESH_UNIFORM(program, name) \
	(++uniform_location_queries, glGetUniformLocation ((program), (name)))
#else
#define GET_MESH_UNIFORM(program, name) glGetUniformLocation ((program), (name))
#endif

/* Only sorted replay owns the current mesh program between its draws.
 * Other passes must always bind, even when their renderer cache matches. */
static void
bind_mesh_program(hikaru_renderer_t *hr)
{
	if (!hr->triangle_replay.enabled || hr->triangle_replay.program != hr->meshes.program) {
		glUseProgram(hr->meshes.program);
		hr->triangle_replay.program = hr->meshes.program;
#ifdef HIKARU_VENDOR_TESTING
		++program_binds;
#endif
	}
}

static void
upload_palette_modes(hikaru_mesh_uniform_cache_t *cache, unsigned which,
                     GLint location, unsigned count, const GLint *values)
{
    if (location < 0) return;
    const size_t bytes = (size_t)count * sizeof(*values);
    if (cache->palette_mode_counts[which] >= count &&
        !memcmp(cache->palette_modes[which], values, bytes)) {
        if (hikaru_gl_diagnostics_collecting) hikaru_gl_diagnostics_count(HIKARU_GL_DIAG_PALETTE_HITS, 1);
        return;
    }
    if (hikaru_gl_diagnostics_collecting) hikaru_gl_diagnostics_palette(true);
    glUniform1iv(location, (GLsizei)count, values);
    if (hikaru_gl_diagnostics_collecting) hikaru_gl_diagnostics_palette(false);
    /* Uniform array writes replace only the active prefix. Retain the cached
     * tail and high-water count so a shorter update cannot hide stale values
     * when a later draw grows the palette again. Each linked program owns it. */
    memcpy(cache->palette_modes[which], values, bytes);
    cache->palette_mode_counts[which] = MAX2(cache->palette_mode_counts[which], count);
#ifdef HIKARU_VENDOR_TESTING
    ++palette_uploads[3 + which];
#endif
}

static void
upload_glsl_program (hikaru_renderer_t *hr, hikaru_mesh_t *mesh, bool texture_available)
{
	static const char *definitions_template =
	"#define HAS_TEXTURE %d\n"
	"#define HAS_LIGHTING %d\n"
	"#define HAS_TWO_SIDED_LIGHTING %d\n"
	"#define HAS_PHONG %d\n"
	"#define HAS_LIGHT0 %d\n"
	"#define LIGHT0_TYPE %d\n"
	"#define LIGHT0_ATT_TYPE %d\n"
	"#define HAS_LIGHT0_SPECULAR %d\n"
	"#define HAS_LIGHT1 %d\n"
	"#define LIGHT1_TYPE %d\n"
	"#define LIGHT1_ATT_TYPE %d\n"
	"#define HAS_LIGHT1_SPECULAR %d\n"
	"#define HAS_LIGHT2 %d\n"
	"#define LIGHT2_TYPE %d\n"
	"#define LIGHT2_ATT_TYPE %d\n"
	"#define HAS_LIGHT2_SPECULAR %d\n"
	"#define HAS_LIGHT3 %d\n"
	"#define LIGHT3_TYPE %d\n"
	"#define LIGHT3_ATT_TYPE %d\n"
	"#define HAS_LIGHT3_SPECULAR %d\n"
	"#define HAS_FOG %d\n"
	"#define HAS_PATTERN %d\n"
	"#define SHADING_MODE %d\n"
	"#define ALPHA_MODE %d\n"
	"#define TEXTURE_MODE %d\n"
	"#define HAS_DRAW_PALETTE %d\n"
	"#define HAS_TEXTURE_PALETTE %d\n"
	"#define HAS_SHADING_PALETTE %d\n"
	"#define DRAW_PALETTE_SIZE %u\n"
	"#define HAS_FRAGMENT_LIST %d\n";

	hikaru_glsl_variant_t variant;
	char *definitions, *vs_source, *fs_source;
	int ret, i;
	unsigned slot;

	variant = get_glsl_variant (hr, mesh, texture_available);
    if (hikaru_gl_diagnostics_collecting) hikaru_gl_diagnostics_count(HIKARU_GL_DIAG_PROGRAM_LOOKUPS, 1);
	if (hr->meshes.variant.full == variant.full && hr->meshes.cache_slot < num_programs &&
	    program_cache[hr->meshes.cache_slot].program == hr->meshes.program &&
	    program_cache[hr->meshes.cache_slot].variant.full == variant.full &&
	    !memcmp (&program_cache[hr->meshes.cache_slot].locs, &hr->meshes.locs,
	             sizeof (hr->meshes.locs))) {
		/* Layer resolve can bind the bitmap program between mesh passes. */
		program_cache_touch (hr->meshes.cache_slot);
        if (hikaru_gl_diagnostics_collecting) hikaru_gl_diagnostics_count(HIKARU_GL_DIAG_PROGRAM_HITS, 1);
		bind_mesh_program(hr);
		return;
	}

	/* Uniforms are stored by the linked program, so returning to a shader
	 * during sorted triangle replay can reuse its actual uploaded values. */
	hr->meshes.variant.full = variant.full;

	for (i = 0; i < num_programs; i++) {
		if (program_cache[i].variant.full == variant.full) {
            if (hikaru_gl_diagnostics_collecting) hikaru_gl_diagnostics_count(HIKARU_GL_DIAG_PROGRAM_HITS, 1);
			program_cache_touch ((unsigned)i);
			hr->meshes.cache_slot = (unsigned)i;
			hr->meshes.program = program_cache[i].program;
#ifdef HIKARU_VENDOR_TESTING
			if (uniform_cache_bypass) { slot = (unsigned)i; goto update_locations; }
#endif
			hr->meshes.locs = program_cache[i].locs;
			bind_mesh_program(hr);
			VK_ASSERT_NO_GL_ERROR ();
			return;
		}
	}

	VK_LOG ("compiling shader for variant %" PRIX64 "", variant.full);

	ret = vk_asprintf (&definitions, definitions_template,
	                variant.has_texture,
	                variant.has_lighting,
	                variant.has_two_sided_lighting,
	                variant.has_phong,
	                variant.has_light0,
	                variant.light0_type,
	                variant.light0_att_type,
	                variant.has_light0_specular,
	                variant.has_light1,
	                variant.light1_type,
	                variant.light1_att_type,
	                variant.has_light1_specular,
	                variant.has_light2,
	                variant.light2_type,
	                variant.light2_att_type,
	                variant.has_light2_specular,
	                variant.has_light3,
	                variant.light3_type,
	                variant.light3_att_type,
	                variant.has_light3_specular,
	                variant.has_fog,
	                variant.has_pattern,
	                variant.shading_mode,
	                variant.alpha_mode,
	                variant.texture_mode,
 variant.has_draw_palette, variant.has_texture_palette, variant.has_shading_palette, (unsigned)NUMELEM(hr->triangle_replay.depths), variant.has_fragment_list);
	if (ret < 0) VK_ABORT("out of memory building shader definitions");

	const char *version = variant.has_fragment_list ? "#version 430" : "#version 150";
	ret = vk_asprintf (&vs_source, mesh_vs_source, version, definitions);
	if (ret < 0) { free(definitions); VK_ABORT("out of memory building vertex shader"); }

	ret = vk_asprintf (&fs_source, mesh_fs_source, version, definitions,
	                   variant.has_fragment_list ? hikaru_gl_fragment_list_shader_source() : "");
	if (ret < 0) { free(vs_source); free(definitions); VK_ABORT("out of memory building fragment shader"); }

	hr->meshes.variant = variant;
    const uint64_t compile_started = hikaru_gl_diagnostics_cpu_begin();
	hr->meshes.program = vk_renderer_compile_program (vs_source, fs_source);
    if (hikaru_gl_diagnostics_collecting) hikaru_gl_diagnostics_count(HIKARU_GL_DIAG_PROGRAM_COMPILES, 1);
    hikaru_gl_diagnostics_cpu_end(HIKARU_GL_DIAG_PROGRAM_COMPILE_NS, compile_started);

	free (definitions);
	free (vs_source);
	free (fs_source);
	if (!hr->meshes.program) {
		if (variant.has_fragment_list) {
			/* Keep the opaque scene and retry with the established peel path. */
			hr->fragment_lists.failed = true;
			hikaru_gl_fragment_list_fail(hr->fragment_lists.state);
			return;
		}
		VK_ABORT("could not compile Hikaru shader program");
	}

	if (0) {
		vk_renderer_print_uniforms (hr->meshes.program);
		VK_ASSERT_NO_GL_ERROR ();
	}

	/* Keep the cache bounded and retain recently used shader variants. */
#ifdef HIKARU_VENDOR_TESTING
	unsigned cache_capacity = program_cache_test_capacity &&
	                          program_cache_test_capacity < MAX_PROGRAMS
	                              ? program_cache_test_capacity : MAX_PROGRAMS;
#else
	const unsigned cache_capacity = MAX_PROGRAMS;
#endif
	if (num_programs < cache_capacity) {
		slot = num_programs++;
	} else {
		slot = program_cache_lru;
		VK_ASSERT (slot < MAX_PROGRAMS);
		program_cache_unlink (slot);
	}
	if (program_cache[slot].program)
		vk_renderer_destroy_program(program_cache[slot].program);
	memset (program_cache[slot].spot, 0, sizeof(program_cache[slot].spot));
	memset (&program_cache[slot].uniforms, 0, sizeof(program_cache[slot].uniforms));
	hr->meshes.cache_slot = slot;
	program_cache[slot].variant.full = variant.full;
	program_cache[slot].program = hr->meshes.program;
	program_cache_link_mru (slot);

#ifdef HIKARU_VENDOR_TESTING
update_locations:
#endif
	/* Evicting any program unbinds GL, and program names can be recycled.
	 * A rebuilt program must bind regardless of the replay's cached name. */
	hr->triangle_replay.program = 0;
	bind_mesh_program(hr);
	VK_ASSERT_NO_GL_ERROR ();

	memset(hr->meshes.locs.u_list_parameters, -1, sizeof(hr->meshes.locs.u_list_parameters));
	if (variant.has_fragment_list) {
		static const char *names[] = {
			"listParams.width", "listParams.height", "listParams.capacity",
			"listParams.orderBase", "listParams.colorLevels",
			"listParams.alphaLevels", "listParams.blockCapacity"
		};
		for (unsigned j = 0; j < NUMELEM(names); ++j)
			hr->meshes.locs.u_list_parameters[j] = GET_MESH_UNIFORM(hr->meshes.program, names[j]);
	}
	hr->meshes.locs.u_projection =
		GET_MESH_UNIFORM (hr->meshes.program, "u_projection");
	hr->meshes.locs.u_modelview =
		GET_MESH_UNIFORM (hr->meshes.program, variant.has_draw_palette ? "u_modelview_palette[0]" : "u_modelview");
	hr->meshes.locs.u_normal =
		GET_MESH_UNIFORM (hr->meshes.program, variant.has_draw_palette ? "u_normal_palette[0]" : "u_normal");
	hr->meshes.locs.u_modelview_alternate = GET_MESH_UNIFORM (hr->meshes.program, variant.has_draw_palette ? "u_modelview_alternate_palette[0]" : "u_modelview_alternate");
	hr->meshes.locs.u_normal_alternate = GET_MESH_UNIFORM (hr->meshes.program, variant.has_draw_palette ? "u_normal_alternate_palette[0]" : "u_normal_alternate");
	for (i = 0; i < 4; i++) {
		char temp[64];

		sprintf (temp, "u_lights[%d].position", i);
		hr->meshes.locs.u_lights[i].position =
			GET_MESH_UNIFORM (hr->meshes.program, temp);
		sprintf (temp, "u_lights[%d].direction", i);
		hr->meshes.locs.u_lights[i].direction =
			GET_MESH_UNIFORM (hr->meshes.program, temp);
        sprintf(temp,"u_lights[%d].ambient",i);
        hr->meshes.locs.u_lights[i].ambient=GET_MESH_UNIFORM(hr->meshes.program,temp);
		sprintf (temp, "u_lights[%d].diffuse", i);
		hr->meshes.locs.u_lights[i].diffuse =
			GET_MESH_UNIFORM (hr->meshes.program, temp);
		sprintf (temp, "u_lights[%d].specular", i);
		hr->meshes.locs.u_lights[i].specular =
			GET_MESH_UNIFORM (hr->meshes.program, temp);
		sprintf (temp, "u_lights[%d].spot", i);
		hr->meshes.locs.u_lights[i].spot = GET_MESH_UNIFORM (hr->meshes.program, temp);
		sprintf (temp, "u_lights[%d].spot_table[0]", i);
		hr->meshes.locs.u_lights[i].spot_table = GET_MESH_UNIFORM (hr->meshes.program, temp);
		sprintf (temp, "u_lights[%d].extents", i);
		hr->meshes.locs.u_lights[i].extents =
			GET_MESH_UNIFORM (hr->meshes.program, temp);
	}
	hr->meshes.locs.u_ambient =
		GET_MESH_UNIFORM (hr->meshes.program, "u_ambient");
	hr->meshes.locs.u_texture =
		GET_MESH_UNIFORM (hr->meshes.program, "u_texture");
	hr->meshes.locs.u_fog =
		GET_MESH_UNIFORM (hr->meshes.program, "u_fog");
	hr->meshes.locs.u_fog_color =
		GET_MESH_UNIFORM (hr->meshes.program, "u_fog_color");
	hr->meshes.locs.u_alpha_ref =
		GET_MESH_UNIFORM (hr->meshes.program, "u_alpha_ref");
	hr->meshes.locs.u_weigh_by_alpha =
		GET_MESH_UNIFORM (hr->meshes.program, "u_weigh_by_alpha");
	hr->meshes.locs.u_force_coverage =
		GET_MESH_UNIFORM (hr->meshes.program, "u_force_coverage");
	hr->meshes.locs.u_blend_mode =
		GET_MESH_UNIFORM (hr->meshes.program, "u_blend_mode");
	hr->meshes.locs.u_pattern = GET_MESH_UNIFORM (hr->meshes.program, "u_pattern");
	hr->meshes.locs.u_lod_bias = GET_MESH_UNIFORM (hr->meshes.program, "u_lod_bias");
	hr->meshes.locs.u_peel_enabled = GET_MESH_UNIFORM(hr->meshes.program, "u_peel_enabled");
	hr->meshes.locs.u_peel_first = GET_MESH_UNIFORM(hr->meshes.program, "u_peel_first");
	hr->meshes.locs.u_peel_size = GET_MESH_UNIFORM(hr->meshes.program, "u_peel_size");
	hr->meshes.locs.u_peel_depth = GET_MESH_UNIFORM(hr->meshes.program, "u_peel_depth");
	hr->meshes.locs.u_peel_opaque_depth = GET_MESH_UNIFORM(hr->meshes.program, "u_peel_opaque_depth");
	hr->meshes.locs.u_depth = GET_MESH_UNIFORM(hr->meshes.program, "u_depth");
	hr->meshes.locs.u_draw_depth = GET_MESH_UNIFORM(hr->meshes.program, "u_draw_depth[0]");
	hr->meshes.locs.u_textures = GET_MESH_UNIFORM(hr->meshes.program, "u_textures[0]");
	hr->meshes.locs.u_texture_modes = GET_MESH_UNIFORM(hr->meshes.program, "u_texture_modes[0]");
	hr->meshes.locs.u_shading_modes = GET_MESH_UNIFORM(hr->meshes.program, "u_shading_modes[0]");
    hr->meshes.locs.u_sort_scale = GET_MESH_UNIFORM(hr->meshes.program, "u_sort_scale");
    hr->meshes.locs.u_family = GET_MESH_UNIFORM(hr->meshes.program, "u_family");
    hr->meshes.locs.u_family_other = GET_MESH_UNIFORM(hr->meshes.program, "u_family_other");
	VK_ASSERT_NO_GL_ERROR ();
	program_cache[slot].locs = hr->meshes.locs;
	/* Sampler units are fixed for the lifetime of this linked program. */
	glUniform1i(hr->meshes.locs.u_texture, 0);
	if (hr->meshes.locs.u_textures != (GLuint)-1) {
		GLint texture_units[HIKARU_DRAW_PALETTE_SIZE];
		for (unsigned unit = 0; unit < NUMELEM(texture_units); ++unit)
			texture_units[unit] = (GLint)(4 + unit);
		glUniform1iv(hr->meshes.locs.u_textures, NUMELEM(texture_units), texture_units);
	}
	glUniform1i(hr->meshes.locs.u_peel_depth, 1);
	glUniform1i(hr->meshes.locs.u_peel_opaque_depth, 2);
    glUniform1i(hr->meshes.locs.u_family_other, 3);
}

#undef GET_MESH_UNIFORM

#ifdef HIKARU_VENDOR_TESTING
/* Compare cached prefix updates with actual linked-program array storage,
 * including shorter writes, regrowth, program switches and invalidation. */
static int
test_palette_mode_cache(void)
{
    static const char *vs = "#version 150\nvoid main(){gl_Position=vec4(0,0,0,1);}\n";
    static const char *fs = "#version 150\nuniform int texture_modes[4], shading_modes[4];\nvoid main(){vk_frag_color=vec4(float(texture_modes[0]+texture_modes[1]+texture_modes[2]+texture_modes[3]+shading_modes[0]+shading_modes[1]+shading_modes[2]+shading_modes[3]));}\n";
    const GLint a[4] = {0,1,2,3}, b[4] = {3,2,1,0};
    const struct { unsigned count; const GLint *values; bool upload; } steps[] = {
        {4,a,true}, {4,a,false}, {1,b,true}, {4,a,true},
        {2,b,true}, {1,a,true}, {4,a,true}, {4,a,false}
    };
    GLuint programs[2] = {vk_renderer_compile_program(vs,fs),vk_renderer_compile_program(vs,fs)};
    hikaru_mesh_uniform_cache_t caches[2] = {{0}};
    GLint previous;
    glGetIntegerv(GL_CURRENT_PROGRAM,&previous);
    int ok = programs[0] && programs[1];
    for (unsigned which = 0; ok && which < 2; ++which) {
        const char *name = which ? "shading_modes" : "texture_modes";
        glUseProgram(programs[0]);
        const GLint location = glGetUniformLocation(programs[0],name);
        ok &= location >= 0;
        GLint expected_values[4] = {0};
        for (unsigned step = 0; ok && step < NUMELEM(steps); ++step) {
            const unsigned before = palette_uploads[3+which];
            upload_palette_modes(&caches[0],which,location,steps[step].count,steps[step].values);
            ok &= palette_uploads[3+which] == before + steps[step].upload;
            memcpy(expected_values,steps[step].values,steps[step].count*sizeof(GLint));
            for (unsigned i = 0; i < 4; ++i) {
                char element[32];GLint actual = -1;
                snprintf(element,sizeof(element),"%s[%u]",name,i);
                glGetUniformiv(programs[0],glGetUniformLocation(programs[0],element),&actual);
                ok &= actual == expected_values[i];
            }
        }
        glUseProgram(programs[1]);
        const unsigned before = palette_uploads[3+which];
        upload_palette_modes(&caches[1],which,glGetUniformLocation(programs[1],name),4,b);
        glUseProgram(programs[0]);
        upload_palette_modes(&caches[0],which,location,4,a);
        ok &= palette_uploads[3+which] == before+1;
        upload_palette_modes(&caches[0],which,-1,4,b);
        ok &= palette_uploads[3+which] == before+1;
        memset(&caches[0],0,sizeof(caches[0]));
        upload_palette_modes(&caches[0],which,location,4,a);
        ok &= palette_uploads[3+which] == before+2;
    }
    ok &= glGetError() == GL_NO_ERROR;
    glUseProgram((GLuint)previous);
    for (unsigned i = 0; i < 2; ++i)if (programs[i])vk_renderer_destroy_program(programs[i]);
    return ok;
}
/* Exercise two linked variants, including an optimized-out uniform. */
int hikaru_vendor_test_shader_uniform_cache(void)
{
	if (num_programs) return 0;
	hikaru_renderer_t *hr = calloc (1, sizeof(*hr));
	hikaru_renderer_t *other = calloc (1, sizeof(*other));
	hikaru_renderer_t *stale = calloc (1, sizeof(*stale));
	if (!hr || !other || !stale) { free(hr); free(other); free(stale); return 0; }
	hikaru_material_t material = {0};
	hikaru_lightset_t lightset = {0};
	hikaru_mesh_t mesh = {0};
	hikaru_viewport_t viewport = {0};
	viewport.depth.q_enabled = 1;
	hr->vp_list = &viewport; hr->num_vps = 1;
	material.depth_blend = 1;
	lightset.mask = 0xf;
	hr->mat_list = &material; hr->num_mats = 1;
	hr->ls_list = &lightset; hr->num_lss = 1;
	hr->meshes.variant.full = ~0ULL;
	*other = *hr;
	other->meshes.variant.full = ~0ULL;
	GLint previous_program, current_program;
	glGetIntegerv (GL_CURRENT_PROGRAM, &previous_program);
	program_cache_test_capacity = 2;
	uniform_location_queries = 0;
	hr->triangle_replay.enabled = true;
	upload_glsl_program (hr, &mesh, true);
	const GLuint first_program = hr->meshes.program;
	const hikaru_uniform_locations_t first = hr->meshes.locs;
	const unsigned first_binds = program_binds;
	upload_glsl_program(hr, &mesh, true);
	const unsigned locations_per_program = 60;
	int ok = program_binds == first_binds && uniform_location_queries == locations_per_program && first.u_texture == (GLuint)-1 &&
	      first.u_depth == (GLuint)glGetUniformLocation(first_program, "u_depth");
	material.has_texture = 1;
	upload_glsl_program (hr, &mesh, true);
	const GLuint second_program = hr->meshes.program;
	const hikaru_uniform_locations_t second = hr->meshes.locs;
	ok &= second_program != first_program && uniform_location_queries == 2 * locations_per_program;
	ok &= second.u_texture == (GLuint)glGetUniformLocation (second_program, "u_texture");
	*stale = *hr;
	material.has_texture = 0;
	upload_glsl_program (other, &mesh, true);
	ok &= other->meshes.program == first_program &&
	      !memcmp (&other->meshes.locs, &first, sizeof(first)) &&
	      uniform_location_queries == 2 * locations_per_program;

	/* A real third upload overflows the two-slot test cache and evicts B. */
	hr->debug.flags[HR_DEBUG_FOG] = 1;
	upload_glsl_program (hr, &mesh, true);
	const GLuint third_program = hr->meshes.program;
	glGetIntegerv(GL_CURRENT_PROGRAM, &current_program);
	ok &= uniform_location_queries == 3 * locations_per_program && !glIsProgram (second_program) &&
	      glIsProgram (first_program) && hr->meshes.locs.u_texture == (GLuint)-1 &&
	      current_program == (GLint)third_program;

	/* A same-variant hit must refresh recency before another real overflow. */
	upload_glsl_program (other, &mesh, true);
	glGetIntegerv (GL_CURRENT_PROGRAM, &current_program);
	ok &= other->meshes.program == first_program &&
	      current_program == (GLint)first_program && uniform_location_queries == 3 * locations_per_program;
	material.has_texture = 1;
	upload_glsl_program (hr, &mesh, true);
	const GLuint fourth_program = hr->meshes.program;
	ok &= fourth_program != third_program && uniform_location_queries == 4 * locations_per_program &&
	      !glIsProgram (third_program) && glIsProgram (first_program) &&
	      hr->meshes.locs.u_texture ==
	          (GLuint)glGetUniformLocation (fourth_program, "u_texture");

	/* A recycled GL name with stale locations must fall back to cache lookup. */
	other->meshes.locs.u_modelview = (GLuint)-1;
	material.has_texture = 0;
	upload_glsl_program (other, &mesh, true);
	ok &= other->meshes.program == first_program &&
	      !memcmp (&other->meshes.locs, &first, sizeof(first)) &&
	      uniform_location_queries == 4 * locations_per_program;

	/* The renderer still holding B must reject its replaced slot and recompile. */
	material.has_texture = 1;
	upload_glsl_program (stale, &mesh, true);
	const GLuint recompiled_program = stale->meshes.program;
	ok &= recompiled_program != 0 && uniform_location_queries == 5 * locations_per_program &&
	      stale->meshes.locs.u_texture ==
	          (GLuint)glGetUniformLocation (recompiled_program, "u_texture") &&
	      glGetError() == GL_NO_ERROR;
	if (!ok)
		fprintf(stderr, "shader uniform cache contract failed after %u location queries\n", uniform_location_queries);
	for (unsigned i = 0; i < num_programs; ++i)
		vk_renderer_destroy_program (program_cache[i].program);
	program_cache_reset ();
	glUseProgram ((GLuint)previous_program);
	free (hr);
	free (other);
	free (stale);
	return ok && test_palette_mode_cache();
}
#endif

static void
viewport_projection (mtx4x4f_t projection, const hikaru_viewport_t *vp, float horizontal_scale)
{
	/* Offset relative to the clip origin for nonzero clip origins is not yet
	 * verified; the BIOS and game cases tested use a (0,0) clip origin. */
	const float w = vp->clip.r - vp->clip.l, h = vp->clip.t - vp->clip.b;
	const float scale = vp->clip.n / vp->clip.f;
	const float hh = (h / 2.0f) * scale;
	const float hw = hh * (w / h) * horizontal_scale;
	const float dx = (vp->offset.x - w / 2.0f) * scale;
	const float dy = (vp->offset.y - h / 2.0f) * scale;
	vk_renderer_frustum (projection,
	                     -hw - dx, hw - dx, -hh + dy, hh + dy,
	                     vp->clip.n, 1e5);
}

#ifdef HIKARU_VENDOR_TESTING
int hikaru_vendor_test_viewport_origin(void)
{
	hikaru_viewport_t vp = {0};
	mtx4x4f_t p;
	vp.clip.r = 640; vp.clip.t = 480; vp.clip.f = 1280; vp.clip.n = 0.1f;
	viewport_projection (p, &vp, 1.0f);
	/* A guest point on the optical axis maps to the top-left origin. */
	float x = (1.0f - p[2][0]) * 320.0f;
	float y = (1.0f + p[2][1]) * 240.0f;
	if (fabsf(x) > 0.01f || fabsf(y) > 0.01f) return 0;
	/* A centred origin preserves the existing centred gameplay projection. */
	vp.offset.x = 320; vp.offset.y = 240;
	viewport_projection (p, &vp, 1.0f);
	return fabsf(p[2][0]) < 0.0001f && fabsf(p[2][1]) < 0.0001f;
}
#endif

/* Independent fit to measured NASCAR reference GPU uniforms: 101=0x500
 * gave test scale .978124976 and sort scale 1.01171875; 0x700 gave
 * .934374988 and 1.00390625. Placement uses the low ten bits, while the
 * translucent ordering field is signed eleven-bit. These are measured
 * compatibility rules, not a claim about an undocumented hardware unit. */
static float
mesh_depth_scale(float raw)
{
    unsigned bits=(unsigned)(int32_t)raw;
    return 1.0f-(bits&0x3ffu)*(5.6f/65536.0f);
}

static float
mesh_sort_scale(float raw)
{
    unsigned bits=(unsigned)(int32_t)raw&0x7ffu;
    int signed_bias=(int)bits-((bits&0x400u)?0x800:0);
    return 1.0f-signed_bias*(1.0f/65536.0f);
}

static void
upload_viewport (hikaru_renderer_t *hr, hikaru_mesh_t *mesh)
{
	VK_ASSERT (mesh->vp_index < hr->num_vps);
	hikaru_viewport_t *vp = &hr->vp_list[mesh->vp_index];
	const float sx = hr->base.internal_width / 640.0f;
	const float sy = hr->base.internal_height / 480.0f;
	/* Expand full-width scene views. Inset views retain their native-sized,
	 * centred rectangle instead of widening instruments or split panels. */
	const bool full_width = vp->clip.l == 0.0f && vp->clip.r == 640.0f;
	const float viewport_sx = full_width ? sx : MIN2(sx, sy);
	const float offset_x = (hr->base.internal_width - 640.0f * viewport_sx) * 0.5f;
	const float horizontal_scale = full_width ? MAX2(1.0f, sx / sy) : 1.0f;
	const GLint left = (GLint) lroundf(offset_x + vp->clip.l * viewport_sx);
	const GLint bottom = (GLint) lroundf(vp->clip.b * sy);
	const GLint right = (GLint) lroundf(offset_x + vp->clip.r * viewport_sx);
	const GLint top = (GLint) lroundf(vp->clip.t * sy);
	const GLint rectangle[4] = {left, bottom, right - left, top - bottom};
	/* Sorted replay owns context state between its draws. Other passes can
	 * change the viewport, so each replay starts with an invalid rectangle. */
	if (!hr->triangle_replay.enabled || !hr->triangle_replay.viewport_valid ||
	    memcmp(hr->triangle_replay.viewport, rectangle, sizeof(rectangle))) {
		glViewport(rectangle[0], rectangle[1], rectangle[2], rectangle[3]);
		memcpy(hr->triangle_replay.viewport, rectangle, sizeof(rectangle));
		hr->triangle_replay.viewport_valid = true;
#ifdef HIKARU_VENDOR_TESTING
		++viewport_updates;
#endif
	}
	hikaru_mesh_uniform_cache_t *cache = &program_cache[hr->meshes.cache_slot].uniforms;
    // Apply relative guest placement before the existing canonical log depth.
    // Changing the camera near plane must not change a surface's placement.
    const vec2f_t depth = {vp->clip.n, hr->triangle_replay.palette_enabled ? 1.0f : mesh_depth_scale(mesh->depth_bias)};
	if (!cache->depth_valid || memcmp(cache->depth, depth, sizeof(depth))) {
		glUniform2fv(hr->meshes.locs.u_depth, 1, depth);
		memcpy(cache->depth, depth, sizeof(depth));
		cache->depth_valid = true;
	}
	if (cache->viewport_valid && cache->viewport_horizontal_scale == horizontal_scale &&
	    cache->alpha_ref == hr->pass_alpha_ref &&
	    !memcmp(&cache->viewport, vp, sizeof(*vp))) {
        if (hikaru_gl_diagnostics_collecting) hikaru_gl_diagnostics_count(HIKARU_GL_DIAG_UNIFORM_HITS, 1);
        return;
    }
	cache->viewport_horizontal_scale = horizontal_scale;
	cache->viewport = *vp;
	cache->alpha_ref = hr->pass_alpha_ref;
	cache->viewport_valid = true;
#ifdef HIKARU_VENDOR_TESTING
	++state_uploads[0];
#endif
	const float h = vp->clip.t - vp->clip.b;
	const float w = vp->clip.r - vp->clip.l;
	const float dcx = (vp->offset.x - (w / 2.0f));
	const float dcy = (vp->offset.y - (h / 2.0f));
	mtx4x4f_t projection;

	VK_ASSERT (mesh->vp_index != ~0);

	if (!isnonnegative (vp->clip.l) || !isnonnegative (vp->clip.r) ||
	    !isnonnegative (vp->clip.b) || !isnonnegative (vp->clip.t) ||
	    !isnonnegative (vp->clip.f) || !isnonnegative (vp->clip.n)) {
		VK_ERROR ("non-positive viewport clipping planes: %s",
		          get_viewport_str (vp));
		/* continue anyway */
	}

	if ((vp->clip.l >= vp->clip.r) ||
	    (vp->clip.b >= vp->clip.t) ||
	    (vp->clip.n >= vp->clip.f)) {
		VK_ERROR ("inverted viewport clipping planes: %s",
		          get_viewport_str (vp));
		/* continue anyway */
	}

	if (!isnonnegative (vp->offset.x) || (vp->offset.x >= 640.0f) ||
	    !isnonnegative (vp->offset.y) || (vp->offset.y >= 480.0f)) {
		VK_ERROR ("invalid viewport offset: %s",
		          get_viewport_str (vp));
		/* continue anyway */
	}

	LOG ("vp  = %s : [w=%f h=%f dcx=%f dcy=%f]",
	     get_viewport_str (vp), w, h, dcx, dcy);

	/* Guest offsets specify the projection centre in top-left coordinates. */
	viewport_projection (projection, vp, horizontal_scale);

	glUniformMatrix4fv (hr->meshes.locs.u_projection, 1, GL_FALSE,
	                    (const GLfloat *) projection);


	if (hr->meshes.variant.has_fog) {
		vec2f_t fog;
		vec3f_t fog_color;

		/* 621 stores P = 1/(end-start), Q = near/end, not a start
		 * distance. Decode it as Odin's view_fog before shading. */
		fog[0] = fog[1] = 0.0f;
		if (vp->depth.density > 0.0f && vp->depth.bias > 0.0f) {
			fog[0] = vp->depth.density;
			fog[1] = vp->clip.n / vp->depth.bias - 1.0f / vp->depth.density;
		}
		glUniform2fv (hr->meshes.locs.u_fog, 1, fog);

		fog_color[0] = vp->depth.mask[0] * INV255;
		fog_color[1] = vp->depth.mask[1] * INV255;
		fog_color[2] = vp->depth.mask[2] * INV255;
		glUniform3fv (hr->meshes.locs.u_fog_color, 1, fog_color);
	}
	glUniform1f (hr->meshes.locs.u_alpha_ref, hr->pass_alpha_ref);
}

/* Matrix fallback is shared by sorting and draw submission. Returning the
 * same values avoids CPU pretransformation or changing floating-point order. */
static bool
mesh_modelviews(const hikaru_renderer_t *hr, const hikaru_mesh_t *mesh, unsigned instance,
                const hikaru_modelview_t **primary, const hikaru_modelview_t **alternate)
{
	static const hikaru_modelview_t identity = {.mtx = {
		{1,0,0,0}, {0,1,0,0}, {0,0,1,0}, {0,0,0,1}
	}};
	*primary = &identity;
	if (mesh->mv_index != ~0u) {
		if (mesh->mv_index >= hr->num_mvs || instance >= hr->num_mvs - mesh->mv_index) return false;
		*primary = &hr->mv_list[mesh->mv_index + instance];
	}
	*alternate = *primary;
	if (mesh->alternate_mv_index != ~0u) {
		if (mesh->alternate_mv_index >= hr->num_alternate_mvs) return false;
		*alternate = &hr->alternate_mv_list[mesh->alternate_mv_index];
	}
	return true;
}

static void
upload_modelview (hikaru_renderer_t *hr, hikaru_mesh_t *mesh, unsigned i)
{
	/* Usage is aggregated over the entire replay run, including merged
	 * meshes. Ordinary/native fallback retains both uniform uploads. */
	const unsigned usage = hr->triangle_replay.enabled ? hr->triangle_replay.matrix_usage : 3u;
	if (hr->triangle_replay.palette_enabled) {
		/* Each vertex selects a record; matrices remain GPU operations with
		 * the same values and expressions as the individual-draw path.
		 * Cache the active prefix per linked program: tiny sorted runs often
		 * revisit identical records, and redundant arrays stall GL drivers. */
		const GLsizei count = (GLsizei)hr->triangle_replay.palette_count;
        if (hikaru_gl_diagnostics_collecting) hikaru_gl_diagnostics_palette(true);
		hikaru_mesh_uniform_cache_t *cache = &program_cache[hr->meshes.cache_slot].uniforms;
		const mtx4x4f_t *matrices[2] = {hr->triangle_replay.modelviews, hr->triangle_replay.alternate_modelviews};
		const GLuint modelview_locations[2] = {hr->meshes.locs.u_modelview, hr->meshes.locs.u_modelview_alternate};
		const GLuint normal_locations[2] = {hr->meshes.locs.u_normal, hr->meshes.locs.u_normal_alternate};
		const size_t matrix_bytes = (size_t)count * sizeof(*matrices[0]);
		for (unsigned which = 0; which < 2; ++which) {
			if (!(usage & (1u << which))) continue;
			if (cache->palette_counts[which] < (unsigned)count ||
			    memcmp(cache->palette_modelviews[which], matrices[which], matrix_bytes)) {
				glUniformMatrix4fv(modelview_locations[which], count, GL_FALSE, (const GLfloat *)matrices[which]);
				if (normal_locations[which] != (GLuint)-1) {
					mtx3x3f_t normals[HIKARU_DRAW_PALETTE_SIZE];
					for (GLsizei state = 0; state < count; ++state)
						vk_renderer_compute_normal_matrix(normals[state], matrices[which][state]);
					glUniformMatrix3fv(normal_locations[which], count, GL_FALSE, (const GLfloat *)normals);
				}
				memcpy(cache->palette_modelviews[which], matrices[which], matrix_bytes);
				/* Shorter GL array updates leave the remaining records intact. */
				cache->palette_counts[which] = MAX2(cache->palette_counts[which], (unsigned)count);
#ifdef HIKARU_VENDOR_TESTING
				++palette_uploads[which];
#endif
			} else if (hikaru_gl_diagnostics_collecting) {
                hikaru_gl_diagnostics_count(HIKARU_GL_DIAG_PALETTE_HITS, 1);
            }
		}
		const size_t depth_bytes = (size_t)count * sizeof(*hr->triangle_replay.depths);
		if (cache->palette_counts[2] < (unsigned)count ||
		    memcmp(cache->palette_depths, hr->triangle_replay.depths, depth_bytes)) {
			glUniform2fv(hr->meshes.locs.u_draw_depth, count, (const GLfloat *)hr->triangle_replay.depths);
			memcpy(cache->palette_depths, hr->triangle_replay.depths, depth_bytes);
			cache->palette_counts[2] = MAX2(cache->palette_counts[2], (unsigned)count);
#ifdef HIKARU_VENDOR_TESTING
			++palette_uploads[2];
#endif
		} else if (hikaru_gl_diagnostics_collecting) {
            hikaru_gl_diagnostics_count(HIKARU_GL_DIAG_PALETTE_HITS, 1);
        }
        if (hikaru_gl_diagnostics_collecting) hikaru_gl_diagnostics_palette(false);
		if (hr->triangle_replay.shading_palette_enabled)
			upload_palette_modes(cache, 1, (GLint)hr->meshes.locs.u_shading_modes,
			                     (unsigned)count, hr->triangle_replay.shading_modes);
		return;
	}
	const hikaru_modelview_t *primary, *alternate;
	if (!mesh_modelviews(hr, mesh, i, &primary, &alternate))
		VK_ABORT("invalid Hikaru modelview reference");
	if (mesh->mv_index == ~0u) VK_ERROR("attempting to draw with no modelview!");
	const hikaru_modelview_t *matrices[2] = {primary, alternate};
	const GLuint modelview_locations[2] = {hr->meshes.locs.u_modelview, hr->meshes.locs.u_modelview_alternate};
	const GLuint normal_locations[2] = {hr->meshes.locs.u_normal, hr->meshes.locs.u_normal_alternate};
	hikaru_mesh_uniform_cache_t *cache = &program_cache[hr->meshes.cache_slot].uniforms;
	for (unsigned which = 0; which < 2; ++which) {
		if (!(usage & (1u << which))) continue;
		if (!cache->modelview_valid[which] ||
		    memcmp(cache->modelview[which], matrices[which]->mtx, sizeof(matrices[which]->mtx))) {
			glUniformMatrix4fv(modelview_locations[which], 1, GL_FALSE, (const GLfloat *)matrices[which]->mtx);
			if (normal_locations[which] != (GLuint)-1) {
				mtx3x3f_t normal;
				vk_renderer_compute_normal_matrix(normal, matrices[which]->mtx);
				glUniformMatrix3fv(normal_locations[which], 1, GL_FALSE, (const GLfloat *)normal);
			}
			memcpy(cache->modelview[which], matrices[which]->mtx, sizeof(matrices[which]->mtx));
			cache->modelview_valid[which] = true;
#ifdef HIKARU_VENDOR_TESTING
			++state_uploads[1];
#endif
		} else if (hikaru_gl_diagnostics_collecting) {
            hikaru_gl_diagnostics_count(HIKARU_GL_DIAG_UNIFORM_HITS, 1);
        }
	}
}

#ifdef HIKARU_VENDOR_TESTING
static unsigned sampling_updates;
#endif

static void
apply_texture_sampling(hikaru_texture_t *tex, const hikaru_texhead_t *wanted, GLuint lod_bias_location)
{
	const uint32_t sampling_mask = (3u << 16) | (0xffu << 20);
	const float bias = -0.5f + (float)(int8_t)((wanted->_0C1 >> 20) & 0xff) * 0.125f;
	const bool gles = vk_renderer_is_gles();
	/* Filter and desktop LOD bias belong to the texture object, so repeated
	 * sorted draws need no driver updates until this texhead changes them. */
	if (!tex->sampling_valid || ((tex->th._0C1 ^ wanted->_0C1) & sampling_mask)) {
		const unsigned filter = (wanted->_0C1 >> 16) & 3;
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter == 0 ? GL_NEAREST : GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
		                filter == 0 ? GL_NEAREST : filter == 2 ? GL_LINEAR : GL_LINEAR_MIPMAP_LINEAR);
		if (!gles) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, bias);
		tex->th._0C1 = wanted->_0C1;
		tex->sampling_valid = true;
#ifdef HIKARU_VENDOR_TESTING
		++sampling_updates;
#endif
	}
	/* ES LOD bias is a program uniform, not texture state. It must still be
	 * restored when switching between programs or texture objects. */
	if (gles && lod_bias_location != (GLuint)-1)
		glUniform1f(lod_bias_location, bias);
}

#ifdef HIKARU_VENDOR_TESTING
int hikaru_vendor_test_texture_sampling_cache(void)
{
	GLuint ids[2];
	hikaru_texture_t textures[2] = {0};
	hikaru_texhead_t wanted = {0};
	GLint filter;
	GLfloat bias;
	const unsigned before = sampling_updates;
	glGenTextures(2, ids);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, ids[0]);
	apply_texture_sampling(&textures[0], &wanted, (GLuint)-1);
	apply_texture_sampling(&textures[0], &wanted, (GLuint)-1);
	glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &filter);
	int ok = sampling_updates == before + 1 && filter == GL_NEAREST;
	glBindTexture(GL_TEXTURE_2D, ids[1]);
	wanted._0C1 = (1u << 16) | (20u << 20);
	apply_texture_sampling(&textures[1], &wanted, (GLuint)-1);
	glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &filter);
	ok &= sampling_updates == before + 2 && filter == GL_LINEAR_MIPMAP_LINEAR;
	glBindTexture(GL_TEXTURE_2D, ids[0]);
	wanted._0C1 = 0;
	apply_texture_sampling(&textures[0], &wanted, (GLuint)-1);
	glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &filter);
	ok &= sampling_updates == before + 2 && filter == GL_NEAREST;
	wanted._0C1 = (2u << 16) | (255u << 20);
	apply_texture_sampling(&textures[0], &wanted, (GLuint)-1);
	apply_texture_sampling(&textures[0], &wanted, (GLuint)-1);
	glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &filter);
	ok &= sampling_updates == before + 3 && filter == GL_LINEAR;
	if (!vk_renderer_is_gles()) {
		glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, &bias);
		ok &= fabsf(bias + 0.625f) < 0.0001f;
	}
	/* Bias can change without changing the minification filter. */
	wanted._0C1 = (2u << 16) | (20u << 20);
	apply_texture_sampling(&textures[0], &wanted, (GLuint)-1);
	ok &= sampling_updates == before + 4;
	if (!vk_renderer_is_gles()) {
		glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, &bias);
		ok &= fabsf(bias - 2.0f) < 0.0001f;
	}
	/* Destroying/recreating a texture clears this per-object cache. */
	memset(&textures[0], 0, sizeof(textures[0]));
	apply_texture_sampling(&textures[0], &wanted, (GLuint)-1);
	ok &= sampling_updates == before + 5 && glGetError() == GL_NO_ERROR;
	glBindTexture(GL_TEXTURE_2D, 0);
	glDeleteTextures(2, ids);
	return ok;
}
#endif

/* Sampler objects carry wrap/filter per record, so one GL texture can be
 * sampled with several states inside a single palette draw. */
static GLuint
palette_sampler(hikaru_renderer_t *hr, const hikaru_texhead_t *wanted)
{
	const GLenum wrap_s = texture_wrap(wanted->wrapu, wanted->repeatu);
	const GLenum wrap_t = texture_wrap(wanted->wrapv, wanted->repeatv);
	const unsigned filter = (wanted->_0C1 >> 16) & 3;
	const GLint mag = filter == 0 ? GL_NEAREST : GL_LINEAR;
	const GLint min = filter == 0 ? GL_NEAREST : filter == 2 ? GL_LINEAR : GL_LINEAR_MIPMAP_LINEAR;
	const float bias = -0.5f + (float)(int8_t)((wanted->_0C1 >> 20) & 0xff) * 0.125f;
	for (unsigned i = 0; i < hr->triangle_replay.sampler_count; ++i) {
		if (hr->triangle_replay.samplers[i].wrap_s == wrap_s && hr->triangle_replay.samplers[i].wrap_t == wrap_t &&
		    hr->triangle_replay.samplers[i].mag_filter == mag && hr->triangle_replay.samplers[i].min_filter == min &&
		    hr->triangle_replay.samplers[i].lod_bias == bias) return hr->triangle_replay.samplers[i].id;
	}
	unsigned slot;
	if (hr->triangle_replay.sampler_count < NUMELEM(hr->triangle_replay.samplers))
		slot = hr->triangle_replay.sampler_count++;
	else {
		slot = hr->triangle_replay.sampler_cursor;
		hr->triangle_replay.sampler_cursor = (slot + 1) % NUMELEM(hr->triangle_replay.samplers);
		glDeleteSamplers(1, &hr->triangle_replay.samplers[slot].id);
	}
	glGenSamplers(1, &hr->triangle_replay.samplers[slot].id);
	glSamplerParameteri(hr->triangle_replay.samplers[slot].id, GL_TEXTURE_WRAP_S, (GLint)wrap_s);
	glSamplerParameteri(hr->triangle_replay.samplers[slot].id, GL_TEXTURE_WRAP_T, (GLint)wrap_t);
	glSamplerParameteri(hr->triangle_replay.samplers[slot].id, GL_TEXTURE_MAG_FILTER, mag);
	glSamplerParameteri(hr->triangle_replay.samplers[slot].id, GL_TEXTURE_MIN_FILTER, min);
	glSamplerParameterf(hr->triangle_replay.samplers[slot].id, GL_TEXTURE_LOD_BIAS, bias);
	hr->triangle_replay.samplers[slot].wrap_s = wrap_s; hr->triangle_replay.samplers[slot].wrap_t = wrap_t;
	hr->triangle_replay.samplers[slot].mag_filter = mag; hr->triangle_replay.samplers[slot].min_filter = min;
	hr->triangle_replay.samplers[slot].lod_bias = bias;
	return hr->triangle_replay.samplers[slot].id;
}

static void
upload_texture_palette (hikaru_renderer_t *hr)
{
	const unsigned count = hr->triangle_replay.palette_count;
	hikaru_mesh_uniform_cache_t *cache = &program_cache[hr->meshes.cache_slot].uniforms;
	upload_palette_modes(cache, 0, (GLint)hr->meshes.locs.u_texture_modes,
	                     count, hr->triangle_replay.texture_modes);
	for (unsigned record = 0; record < count; ++record) {
		glActiveTexture(GL_TEXTURE0 + 4 + record);
		const GLuint texture_id = hr->triangle_replay.texture_ids[record];
		if (!hr->triangle_replay.texture_bindings_valid ||
		    hr->triangle_replay.texture_bindings[record] != texture_id) {
			glBindTexture(GL_TEXTURE_2D, texture_id);
			hr->triangle_replay.texture_bindings[record] = texture_id;
		}
		const hikaru_texhead_t *wanted = hr->triangle_replay.texture_heads[record];
		const GLuint sampler = wanted ? palette_sampler(hr, wanted) : 0;
		if (!hr->triangle_replay.texture_bindings_valid ||
		    hr->triangle_replay.sampler_bindings[record] != sampler) {
			glBindSampler(4 + record, sampler);
			hr->triangle_replay.sampler_bindings[record] = sampler;
		}
	}
	hr->triangle_replay.texture_bindings_valid = true;
	glActiveTexture(GL_TEXTURE0);
	VK_ASSERT_NO_GL_ERROR ();
}

static void
upload_material_texhead (hikaru_renderer_t *hr, hikaru_mesh_t *mesh)
{
	hikaru_texture_t *tex;

	if (!hr->meshes.variant.has_texture)
		return;

	if (hr->triangle_replay.texture_palette_enabled) {
		upload_texture_palette (hr);
		return;
	}

	tex = get_texture (hr, &hr->tex_list[mesh->tex_index]);

	const GLuint texture_id = tex ? tex->id : 0;
	if (!hr->triangle_replay.enabled || !hr->triangle_replay.texture_binding_valid ||
	    hr->triangle_replay.texture_binding != texture_id) {
		glActiveTexture (GL_TEXTURE0);
		glBindTexture (GL_TEXTURE_2D, texture_id);
		VK_ASSERT_NO_GL_ERROR ();
		hr->triangle_replay.texture_binding = texture_id;
		hr->triangle_replay.texture_binding_valid = true;
	}
	if (tex && texture_wrap_changed (&tex->th, &hr->tex_list[mesh->tex_index])) {
		hikaru_texhead_t *wanted = &hr->tex_list[mesh->tex_index];
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, texture_wrap(wanted->wrapu, wanted->repeatu));
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, texture_wrap(wanted->wrapv, wanted->repeatv));
		tex->th.wrapu = wanted->wrapu; tex->th.wrapv = wanted->wrapv;
		tex->th.repeatu = wanted->repeatu; tex->th.repeatv = wanted->repeatv;
		hr->textures.wrap_updates++;
		VK_ASSERT_NO_GL_ERROR ();
	}

	if (tex) {
		apply_texture_sampling(tex, &hr->tex_list[mesh->tex_index], hr->meshes.locs.u_lod_bias);
		VK_ASSERT_NO_GL_ERROR ();
	}

}

static void
get_light_ambient (hikaru_renderer_t *hr, hikaru_mesh_t *mesh, float *out)
{
	hikaru_viewport_t *vp =
		(mesh->vp_index == ~0) ? NULL : &hr->vp_list[mesh->vp_index];

	if (hr->debug.flags[HR_DEBUG_NO_AMBIENT] || !vp)
		out[0] = out[1] = out[2] = 0.0f;
	else {
		out[0] = vp->color.ambient[0] * INV255;
		out[1] = vp->color.ambient[1] * INV255;
		out[2] = vp->color.ambient[2] * INV255;
	}
}

static void
get_light_diffuse (hikaru_renderer_t *hr, hikaru_light_t *lit, float *out)
{
	if (hr->debug.flags[HR_DEBUG_NO_DIFFUSE])
		out[0] = out[1] = out[2] = 0.0f;
	else {
		out[0] = lit->diffuse[0] * INV255;
		out[1] = lit->diffuse[1] * INV255;
		out[2] = lit->diffuse[2] * INV255;
	}
}

static void
get_light_specular (hikaru_renderer_t *hr, hikaru_light_t *lit, float *out)
{
	if (!lit->has_specular || hr->debug.flags[HR_DEBUG_NO_SPECULAR])
		out[0] = out[1] = out[2] = 0.0f;
	else {
		/* Make sure that specular enabled matches non-zero specular
		 * colors. */
		if (lit->specular[0] == 0.0f &&
		    lit->specular[1] == 0.0f &&
		    lit->specular[2] == 0.0f) {
			/* This state is common in Planet Harriers; warn once instead
			 * of flooding stderr on every affected draw. */
			static bool warned = false;
			if (!warned) { warned = true; VK_ERROR ("light with specular enabled but no specular color!"); }
		}

		out[0] = lit->specular[0] * INV255;
		out[1] = lit->specular[1] * INV255;
		out[2] = lit->specular[2] * INV255;
	}
}

static void
upload_lightset (hikaru_renderer_t *hr, hikaru_mesh_t *mesh)
{
	hikaru_lightset_t *ls;
	float tmp[4];
	unsigned i;

	if (!hr->meshes.variant.shading_mode && !hr->triangle_replay.shading_palette_enabled)
		return;
	VK_ASSERT (mesh->ls_index < hr->num_lss);
	ls = &hr->ls_list[mesh->ls_index];

	LOG ("lightset = %s", get_lightset_str (ls));

	hikaru_mesh_uniform_cache_t *cache = &program_cache[hr->meshes.cache_slot].uniforms;
	get_light_ambient (hr, mesh, tmp);
	if (!cache->ambient_valid || memcmp(cache->ambient, tmp, sizeof(cache->ambient))) {
		glUniform3fv(hr->meshes.locs.u_ambient, 1, tmp);
		memcpy(cache->ambient, tmp, sizeof(cache->ambient));
		cache->ambient_valid = true;
	}
	const unsigned debug_flags = (hr->debug.flags[HR_DEBUG_NO_DIFFUSE] ? 1u : 0u) |
	                             (hr->debug.flags[HR_DEBUG_NO_SPECULAR] ? 2u : 0u) |
                                 (hr->debug.flags[HR_DEBUG_NO_AMBIENT] ? 4u : 0u);
	const bool changed = !cache->lightset_valid || cache->light_debug_flags != debug_flags ||
	                     !same_lightset_draw_state(&cache->lightset, ls);
	if (changed) {
		cache->lightset = *ls;
		cache->light_debug_flags = debug_flags;
		cache->lightset_valid = true;
	} else if (hikaru_gl_diagnostics_collecting) {
        hikaru_gl_diagnostics_count(HIKARU_GL_DIAG_UNIFORM_HITS, 1);
    }
#ifdef HIKARU_VENDOR_TESTING
	if (changed) ++state_uploads[2];
#endif
	for (i = 0; i < 4; i++) {
		hikaru_light_t *lt = &ls->lights[i];

		if (ls->mask & (1 << i))
			continue;

		if (changed) {
            // Measured NASCAR 051 level 4 uploads .25 in the reference GPU.
            // Keep the authored constant fill independent of the normal.
            glUniform1f(hr->meshes.locs.u_lights[i].ambient,
                hr->debug.flags[HR_DEBUG_NO_AMBIENT] ? 0.0f : lt->_051_index * (1.0f/16.0f));
			glUniform3fv (hr->meshes.locs.u_lights[i].position, 1,
			              lt->position);
			VK_ASSERT_NO_GL_ERROR ();

			glUniform3fv (hr->meshes.locs.u_lights[i].direction, 1,
			              lt->direction);
			VK_ASSERT_NO_GL_ERROR ();

			get_light_diffuse (hr, lt, tmp);
			glUniform3fv (hr->meshes.locs.u_lights[i].diffuse, 1, tmp);
			VK_ASSERT_NO_GL_ERROR ();

			get_light_specular (hr, lt, tmp);
			glUniform3fv (hr->meshes.locs.u_lights[i].specular, 1, tmp);
			VK_ASSERT_NO_GL_ERROR ();

			glUniform2fv (hr->meshes.locs.u_lights[i].extents, 1,
			              lt->attenuation);

		}

		/* Spotlight LUTs are draw-time state, independent of the light snapshot.
		 * Air Trix's 451 builder stores a Q1.15 cosine and the high eight
		 * bits of (float_bits(1.0) - float_bits(cos(inner)-cos(outer))).
		 * Interpret that reciprocal approximation as four exponent and
		 * four mantissa bits. The legacy specular alias is unchanged. */
		if (hr->meshes.locs.u_lights[i].spot != (GLuint)-1) {
			hikaru_spot_uniform_cache_t *cache = &program_cache[hr->meshes.cache_slot].spot[i];
			bool enabled = lt->has_451 && lt->has_specular &&
			               get_light_type (lt) == HIKARU_LIGHT_TYPE_SPOT;
			if (!cache->params_valid || cache->enabled != enabled ||
			    (enabled && memcmp (cache->raw, lt->spot_raw, sizeof(cache->raw)))) {
				float spot[3] = {0};
				if (enabled) {
					unsigned cutoff = lt->spot_raw[0] | ((unsigned)lt->spot_raw[1] << 8);
					unsigned code = lt->spot_raw[2];
					spot[0] = cutoff / 32768.0f;
					spot[1] = ldexpf (1.0f + (code & 15) / 16.0f, code >> 4);
					spot[2] = 1.0f;
					memcpy (cache->raw, lt->spot_raw, sizeof(cache->raw));
				}
				glUniform3fv (hr->meshes.locs.u_lights[i].spot, 1, spot);
#ifdef HIKARU_VENDOR_TESTING
				++spot_param_uploads;
#endif
				cache->enabled = enabled;
				cache->params_valid = true;
			}
			/* A disabled cone does not read its LUT. Retaining its prior value
			 * avoids an upload when the same table is enabled again. */
			if (enabled && hr->meshes.locs.u_lights[i].spot_table != (GLuint)-1) {
				uint32_t words[8];
				/* Bank = light slot and the Q10 sample interpretation are provisional;
				 * tables reflect draw-time state, not mid-frame snapshots. */
				unsigned curve = (lt->spot_raw[3] >> 1) & 3;
				for (unsigned j = 0; j < 8; ++j)
					words[j] = hr->gpu->state.light_table[i][curve * 8 + j].full;
				if (!cache->table_valid || memcmp (cache->table, words, sizeof(words))) {
					float table[16];
					for (unsigned j = 0; j < 16; ++j)
						table[j] = ((words[j / 2] >> ((j & 1) ? 0 : 16)) & 0xffff) / 1024.0f;
					glUniform1fv (hr->meshes.locs.u_lights[i].spot_table, 16, table);
#ifdef HIKARU_VENDOR_TESTING
					++spot_table_uploads;
#endif
					memcpy (cache->table, words, sizeof(words));
					cache->table_valid = true;
				}
			}
		}
	}
}

#ifdef HIKARU_VENDOR_TESTING
static void hikaru_renderer_begin_frame(vk_renderer_t *renderer);
/* Query real linked-program values after cache hits, state changes and shader
 * switches. Upload counts also ensure identical draws actually skip the work. */
int hikaru_vendor_test_mesh_uniform_values(void)
{
	if (num_programs) return 0;
	hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
	hikaru_renderer_t *other = calloc(1, sizeof(*other));
	if (!hr || !other) { free(hr); free(other); return 0; }
	hikaru_viewport_t vp = {0};
	hikaru_modelview_t mv = {0}, alternate = {0};
	hikaru_material_t material = {0};
	hikaru_lightset_t lights = {0};
	hikaru_mesh_t mesh = {0};
	GLint previous_program, viewport[4];
	GLfloat matrix[16], value[4];
	glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
	program_cache_test_capacity = 2;
	hr->vp_list = &vp; hr->num_vps = 1;
	hr->mv_list = &mv; hr->num_mvs = 1;
	hr->alternate_mv_list = &alternate; hr->num_alternate_mvs = 1;
	hr->mat_list = &material; hr->num_mats = 1;
	hr->ls_list = &lights; hr->num_lss = 1;
	hr->base.internal_width = 640; hr->base.internal_height = 480;
	hr->meshes.variant.full = ~UINT64_C(0);
	hr->debug.flags[HR_DEBUG_FOG] = 1;
	vp.clip.r = 640; vp.clip.t = 480; vp.clip.n = 1; vp.clip.f = 2;
	vp.offset.x = 320; vp.offset.y = 240;
	vp.depth.q_enabled = 1; vp.depth.density = 0.01f; vp.depth.bias = 0.1f;
	/* Mode 1 consumes ambient; mode 2 permits drivers to optimize that
	 * uniform out, making its value unreadable through glGetUniformfv. */
	material.shading_mode = 1; material.depth_blend = 1; material.has_alpha = 1;
	mesh.depth_bias = 31;
	lights.mask = 14; lights.lights[0].has_direction = 1;
	lights.lights[0].direction[2] = -1; lights.lights[0].diffuse[0] = 128;
	for (unsigned i = 0; i < 4; ++i) mv.mtx[i][i] = alternate.mtx[i][i] = 1.0f;
	memset(state_uploads, 0, sizeof(state_uploads));
	upload_glsl_program(hr, &mesh, false);
	for (unsigned repeat = 0; repeat < 3; ++repeat) {
		upload_viewport(hr, &mesh); upload_modelview(hr, &mesh, 0); upload_lightset(hr, &mesh);
	}
	int ok = state_uploads[0] == 1 && state_uploads[1] == 2 && state_uploads[2] == 1;
	const float depth_bias = mesh_depth_scale(31);
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_depth, value);
	ok &= value[0] == 1.0f && fabsf(value[1] - depth_bias) < 1e-10f;
	/* Bias changes must bypass the otherwise unchanged viewport cache. */
	mesh.depth_bias = 0;
	upload_viewport(hr, &mesh);
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_depth, value);
	ok &= value[0] == 1.0f && value[1] == 1.0f && state_uploads[0] == 1;
	mesh.depth_bias = 31;
	upload_viewport(hr, &mesh);
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_depth, value);
	ok &= value[0] == 1.0f && fabsf(value[1] - depth_bias) < 1e-10f && state_uploads[0] == 1;
	/* Program cache hits must still restore context-global viewport state. */
	glViewport(1, 2, 3, 4);
	hr->base.internal_width = 1280; hr->base.internal_height = 960;
	upload_viewport(hr, &mesh);
	glGetIntegerv(GL_VIEWPORT, viewport);
	ok &= state_uploads[0] == 1 && viewport[0] == 0 && viewport[1] == 0 &&
	      viewport[2] == 1280 && viewport[3] == 960;
	vp.offset.x = 240; vp.color.ambient[0] = 32;
	mv.mtx[3][0] = 5; alternate.mtx[3][1] = 7;
	lights.lights[0].diffuse[0] = 64; hr->pass_alpha_ref = 0.5f;
	for (unsigned repeat = 0; repeat < 2; ++repeat) {
		upload_viewport(hr, &mesh); upload_modelview(hr, &mesh, 0); upload_lightset(hr, &mesh);
	}
	ok &= state_uploads[0] == 2 && state_uploads[1] == 4 && state_uploads[2] == 2;
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_projection, matrix);
	ok &= fabsf(matrix[8] - 0.25f) < 0.0001f;
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_modelview, matrix);
	ok &= matrix[12] == 5.0f;
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_modelview_alternate, matrix);
	ok &= matrix[13] == 7.0f;
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_alpha_ref, value);
	ok &= value[0] == 0.5f;
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_ambient, value);
	ok &= fabsf(value[0] - 32.0f / 255.0f) < 0.0001f;
	hr->debug.flags[HR_DEBUG_NO_DIFFUSE] = 1;
	upload_lightset(hr, &mesh);
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_lights[0].diffuse, value);
	ok &= value[0] == 0.0f && state_uploads[2] == 3;
	hr->debug.flags[HR_DEBUG_NO_DIFFUSE] = 0;
	upload_lightset(hr, &mesh);
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_lights[0].diffuse, value);
	ok &= fabsf(value[0] - 64.0f / 255.0f) < 0.0001f;
	mesh.alternate_mv_index = ~0u;
	upload_modelview(hr, &mesh, 0);
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_modelview_alternate, matrix);
	ok &= matrix[12] == 5.0f && matrix[13] == 0.0f && state_uploads[1] == 5;
	/* A(X), B(Y), A(X): values and validity belong to each linked program. */
	const GLuint program_a = hr->meshes.program;
	const hikaru_viewport_t viewport_a = vp;
	const hikaru_lightset_t lights_a = lights;
	material.depth_blend = 0; vp.offset.x = 400; vp.color.ambient[0] = 96;
	vp.clip.n = 0.5f; mesh.depth_bias = 0;
	mv.mtx[3][0] = 11; lights.lights[0].diffuse[0] = 192; hr->pass_alpha_ref = 0.25f;
	upload_glsl_program(hr, &mesh, false);
	const GLuint program_b = hr->meshes.program;
	upload_viewport(hr, &mesh); upload_modelview(hr, &mesh, 0); upload_lightset(hr, &mesh);
	glGetUniformfv(program_b, hr->meshes.locs.u_projection, matrix);
	ok &= program_a != program_b && fabsf(matrix[8] + 0.25f) < 0.0001f;
	glGetUniformfv(program_b, hr->meshes.locs.u_modelview, matrix);
	ok &= matrix[12] == 11.0f;
	glGetUniformfv(program_b, hr->meshes.locs.u_ambient, value);
	ok &= fabsf(value[0] - 96.0f / 255.0f) < 0.0001f;
	glGetUniformfv(program_b, hr->meshes.locs.u_alpha_ref, value);
	ok &= value[0] == 0.25f;
	glGetUniformfv(program_b, hr->meshes.locs.u_depth, value);
	ok &= value[0] == 0.5f && value[1] == 1.0f;
	unsigned before[3]; memcpy(before, state_uploads, sizeof(before));
	material.depth_blend = 1; vp = viewport_a; lights = lights_a;
	mesh.depth_bias = 31;
	mv.mtx[3][0] = 5; hr->pass_alpha_ref = 0.5f;
	upload_glsl_program(hr, &mesh, false);
	upload_viewport(hr, &mesh); upload_modelview(hr, &mesh, 0); upload_lightset(hr, &mesh);
	ok &= hr->meshes.program == program_a && !memcmp(before, state_uploads, sizeof(before));
	glGetUniformfv(program_a, hr->meshes.locs.u_projection, matrix);
	ok &= fabsf(matrix[8] - 0.25f) < 0.0001f;
	glGetUniformfv(program_a, hr->meshes.locs.u_modelview, matrix);
	ok &= matrix[12] == 5.0f;
	glGetUniformfv(program_a, hr->meshes.locs.u_lights[0].diffuse, value);
	ok &= fabsf(value[0] - 64.0f / 255.0f) < 0.0001f;
	glGetUniformfv(program_a, hr->meshes.locs.u_alpha_ref, value);
	ok &= value[0] == 0.5f;
	glGetUniformfv(program_a, hr->meshes.locs.u_depth, value);
	ok &= value[0] == 1.0f && fabsf(value[1] - depth_bias) < 1e-10f;
	mv.mtx[3][0] = 13;
	upload_modelview(hr, &mesh, 0);
	ok &= state_uploads[0] == before[0] && state_uploads[1] == before[1] + 2 && state_uploads[2] == before[2];
	glGetUniformfv(program_a, hr->meshes.locs.u_modelview_alternate, matrix);
	ok &= matrix[12] == 13.0f;
	/* Real frame setup discards draw snapshots, not program uniform values. */
	memcpy(before, state_uploads, sizeof(before));
	hikaru_renderer_begin_frame(&hr->base);
	hr->num_vps = hr->num_mvs = hr->num_alternate_mvs = hr->num_mats = hr->num_lss = 1;
	glViewport(1, 2, 3, 4);
	upload_glsl_program(hr, &mesh, false);
	upload_viewport(hr, &mesh); upload_modelview(hr, &mesh, 0); upload_lightset(hr, &mesh);
	glGetIntegerv(GL_VIEWPORT, viewport);
	ok &= !memcmp(before, state_uploads, sizeof(before)) && viewport[0] == 0 && viewport[1] == 0 &&
	      viewport[2] == 1280 && viewport[3] == 960;
	/* Two renderers can share one program; the second one's uploads must be
	 * visible to the first one's comparisons even on its same-variant path. */
	*other = *hr;
	hikaru_modelview_t other_mv = mv; other_mv.mtx[3][0] = 23;
	other->mv_list = &other_mv; other->pass_alpha_ref = 0.75f;
	upload_glsl_program(other, &mesh, false);
	upload_viewport(other, &mesh); upload_modelview(other, &mesh, 0); upload_lightset(other, &mesh);
	glGetUniformfv(other->meshes.program, other->meshes.locs.u_modelview, matrix);
	ok &= other->meshes.program == program_a && matrix[12] == 23.0f;
	glGetUniformfv(other->meshes.program, other->meshes.locs.u_alpha_ref, value);
	ok &= value[0] == 0.75f;
	upload_glsl_program(hr, &mesh, false);
	upload_viewport(hr, &mesh); upload_modelview(hr, &mesh, 0); upload_lightset(hr, &mesh);
	glGetUniformfv(program_a, hr->meshes.locs.u_modelview, matrix);
	ok &= matrix[12] == 13.0f;
	glGetUniformfv(program_a, hr->meshes.locs.u_alpha_ref, value);
	ok &= value[0] == 0.5f;
	/* Make B most recent, then overflow the two-slot cache with a real variant. */
	material.depth_blend = 0;
	upload_glsl_program(other, &mesh, false);
	material.has_alpha = 0;
	upload_glsl_program(other, &mesh, false);
	const GLuint program_c = other->meshes.program;
	ok &= program_c != program_b && !glIsProgram(program_a);
	material.has_alpha = 1;
	material.depth_blend = 1;
	memcpy(before, state_uploads, sizeof(before));
	upload_glsl_program(hr, &mesh, false);
	upload_viewport(hr, &mesh); upload_modelview(hr, &mesh, 0); upload_lightset(hr, &mesh);
	ok &= state_uploads[0] == before[0] + 1 && state_uploads[1] == before[1] + 2 && state_uploads[2] == before[2] + 1;
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_modelview, matrix);
	ok &= matrix[12] == 13.0f;
	glGetUniformfv(hr->meshes.program, hr->meshes.locs.u_lights[0].diffuse, value);
	ok &= fabsf(value[0] - 64.0f / 255.0f) < 0.0001f;
	ok &= !glIsProgram(program_b) && glIsProgram(program_c);
	ok &= glGetError() == GL_NO_ERROR;
	for (unsigned i = 0; i < num_programs; ++i)
		vk_renderer_destroy_program(program_cache[i].program);
	program_cache_reset ();
	glUseProgram((GLuint)previous_program);
	free(hr);
	free(other);
	return ok;
}
#endif

/****************************************************************************
 Meshes
****************************************************************************/

#define VK_COPY_VEC2F(dst_, src_) \
	do { \
		dst_[0] = src_[0]; \
		dst_[1] = src_[1]; \
	} while (0)

#define VK_COPY_VEC3F(dst_, src_) \
	do { \
		dst_[0] = src_[0]; \
		dst_[1] = src_[1]; \
		dst_[2] = src_[2]; \
	} while (0)

static float
clampf (float x, float min_, float max_)
{
	return (min_ > x) ? min_ :
	       (max_ < x) ? max_ : x;
}

static void
copy_colors (hikaru_renderer_t *hr, hikaru_vertex_t *dst, hikaru_vertex_t *src)
{
	hikaru_gpu_t *gpu = hr->gpu;
	hikaru_material_t *mat = &MAT.scratch;
	float alpha;
	unsigned i;

	for (i = 0; i < 3; i++)
		dst->body.diffuse[i] = mat->diffuse[i];

	for (i = 0; i < 3; i++)
		dst->body.ambient[i] = mat->ambient[i];

	for (i = 0; i < 4; i++)
		dst->body.specular[i] = mat->specular[i];

	for (i = 0; i < 3; i++)
		dst->body.unknown[i] = mat->unknown[i];

	/* Patch diffuse alpha depending on poly type. NOTE: transparent
	 * polygons also have an alpha, with unknown meaning (it seems to have
	 * opposite sign w.r.t. translucent alpha though). */
	alpha = 1.0f;
	if (POLY.type == HIKARU_POLYTYPE_TRANSLUCENT ||
	    POLY.type == HIKARU_POLYTYPE_BACKGROUND || mat->has_alpha) {
		float p_alpha = POLY.alpha;
		float v_alpha = src->info.alpha * INV255;
		alpha = clampf (p_alpha * v_alpha, 0.0f, 1.0f);
	}
	dst->body.alpha = (uint8_t) (alpha * 255.0f);
}

static void
copy_texcoords (hikaru_renderer_t *hr,
                hikaru_vertex_t *dst, hikaru_vertex_t *src)
{
	hikaru_gpu_t *gpu = hr->gpu;
	hikaru_texhead_t *th = &TEX.scratch;
	float w = 16 << th->logw;
	float h = 16 << th->logh;

	if (th->format == HIKARU_FORMAT_ABGR1111) {
		w *= 2;
		h *= 2;
	}

	/* Vertex UVs are 12.4 unless the texhead says whole texels (2C1
	 * bit 14); the 0D1 offset the vertex selects (header bits 18-19) is
	 * added in 1/16 of a texel. */
	const float k = ((th->_2C1 >> 14) & 1) ? 16.0f : 1.0f;
	float u = src->body.texcoords[0] * k;
	float v = src->body.texcoords[1] * k;
	const unsigned uvsel = (src->info.full >> 18) & 3;
	if (uvsel) {
		u += gpu->texoffset[uvsel][0] * (1.0f / 16.0f);
		v += gpu->texoffset[uvsel][1] * (1.0f / 16.0f);
	}
	dst->body.texcoords[0] = u / w;
	dst->body.texcoords[1] = v / h;
}

static void
add_triangle (hikaru_renderer_t *hr)
{
	if (hr->push.num_verts >= 3) {
		uint32_t index = hr->push.num_tris * 3;
		unsigned needed = hr->push.tmp[2].info.nocull ? 6 : 3;
		VK_ASSERT (index <= MAX_VERTICES_PER_MESH && needed <= MAX_VERTICES_PER_MESH - index);
		hikaru_vertex_body_t *dst = &hr->push.all[index];

		if (hr->push.tmp[2].info.twosided &&
		    !hr->push.tmp[2].info.nocull) {
			/* This per-vertex condition can flood stderr during gameplay. */
			VK_LOG ("got a vertex with culling and two-sided lighting!");
		}

		if (hr->push.tmp[2].info.twosided)
			hr->meshes.current->has_two_sided_lighting = 1;

		if (hr->push.tmp[2].info.winding) {
			dst[0] = hr->push.tmp[0].body;
			dst[1] = hr->push.tmp[2].body;
			dst[2] = hr->push.tmp[1].body;
		} else {
			dst[0] = hr->push.tmp[0].body;
			dst[1] = hr->push.tmp[1].body;
			dst[2] = hr->push.tmp[2].body;
		}
		if (hr->push.tmp[2].info.nocull) {
			/* Wind the front before duplicating it. Ignoring the winding
			 * bit here assigns reversed normals to alternate strip faces,
			 * leaving triangular dark patches in lit smoke and characters. */
			dst[3] = dst[0];
			dst[4] = dst[2];
			dst[5] = dst[1];
			for (unsigned back = 3; back < 6; ++back)
				for (unsigned axis = 0; axis < 3; ++axis)
					dst[back].normal[axis] = -dst[back].normal[axis];
			hr->push.num_tris += 1;
		}
		hr->push.num_tris += 1;
	}
}

void
hikaru_renderer_push_vertices (vk_renderer_t *rend,
                               hikaru_vertex_t *v,
                               uint32_t flags,
                               unsigned num)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *) rend;
	hikaru_gpu_t *gpu = hr->gpu;
	unsigned i, vp_index = VP0.depth.func;

	VK_ASSERT (hr);
	VK_ASSERT (v);
	VK_ASSERT (num == 1 || num == 3);
	VK_ASSERT (v->info.tricap == 0 || v->info.tricap == 7);

	if (hr->debug.flags[HR_DEBUG_NO_3D])
		return;

	if (hr->debug.flags[HR_DEBUG_SELECT_VIEWPORT] >= 0 &&
	    hr->debug.flags[HR_DEBUG_SELECT_VIEWPORT] != vp_index)
		return;

	switch (num) {

	case 1:
		/* Note that VTX(2) always points to the last pushed vertex,
		 * which for instructions 12x, 1Ax and 1Bx means the vertex
		 * pushed by the instruction itself, and for instructions 1Ex
		 * and 15x the vertex pushed by the previous "push"
		 * instruction.
		 */

		/* If the incoming vertex includes the position, push it
		 * in the temporary buffer, updating it according to the
		 * p(osition)pivot bit. */
		if (flags & HR_PUSH_POS) {

			/* Do not change the pivot if it is not required */
			if (!v->info.ppivot)
				hr->push.tmp[0] = hr->push.tmp[1];
			hr->push.tmp[1] = hr->push.tmp[2];
			memset ((void *) &hr->push.tmp[2], 0, sizeof (hikaru_vertex_t));

			/* Set the position, colors and alpha. */
			VK_COPY_VEC3F (hr->push.tmp[2].body.position, v->body.position);
			copy_colors (hr, &hr->push.tmp[2], v);
			/* 1: second modelview, +64 without its 3x3, +128 without
			 * its last row (header bits 12, 13, 14). */
			hr->push.tmp[2].body.matrix_select =
			    (uint8_t) ((v->info.unknown1 ? 1 : 0) +
			               (((v->info.full >> 13) & 1) ? 0 : 64) +
			               (((v->info.full >> 14) & 1) ? 0 : 128));

			/* Account for the added vertex. */
			hr->push.num_verts += 1;
			VK_ASSERT (hr->push.num_verts < MAX_VERTICES_PER_MESH);
		}

		/* Set the normal. */
		if (flags & HR_PUSH_NRM)
			VK_COPY_VEC3F (hr->push.tmp[2].body.normal, v->body.normal);

		/* Set the texcoords. */
		if (flags & HR_PUSH_TXC)
			copy_texcoords (hr, &hr->push.tmp[2], v);
		break;

	case 3:
		VK_ASSERT (flags == HR_PUSH_TXC);

		if (hr->push.num_verts < 3)
			return;

		for (i = 0; i < 3; i++)
			copy_texcoords (hr, &hr->push.tmp[2 - i], &v[i]);
		break;

	default:
		VK_ASSERT (!"num is neither 1 nor 3");
		break;
	}

	/* Finish the previous triangle. */
	if (v[0].info.tricap == 7) {
		hr->push.tmp[2].info.full = v[0].info.full;
		add_triangle (hr);
	}
}

#ifdef HIKARU_VENDOR_TESTING
/* The submitted normal must agree with the face selected by the winding
 * bit. Check the production baker, including the reversed back-face copy. */
int hikaru_vendor_test_triangle_winding(unsigned winding, unsigned nocull)
{
	hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
	if (!hr) return 0;
	hr->push.num_verts = 3;
	hr->push.tmp[1].body.position[winding ? 1 : 0] = 1.0f;
	hr->push.tmp[2].body.position[winding ? 0 : 1] = 1.0f;
	for (unsigned i = 0; i < 3; ++i)
		hr->push.tmp[i].body.normal[2] = 1.0f;
	hr->push.tmp[2].info.winding = !!winding;
	hr->push.tmp[2].info.nocull = !!nocull;
	add_triangle(hr);
	int ok = hr->push.num_tris == (nocull ? 2u : 1u);
	for (unsigned face = 0; face < hr->push.num_tris; ++face) {
		const hikaru_vertex_body_t *v = &hr->push.all[face * 3];
		float ax = v[1].position[0] - v[0].position[0];
		float ay = v[1].position[1] - v[0].position[1];
		float bx = v[2].position[0] - v[0].position[0];
		float by = v[2].position[1] - v[0].position[1];
		for (unsigned i = 0; i < 3; ++i)
			ok &= (ax * by - ay * bx) * v[i].normal[2] > 0.0f;
	}
	free(hr);
	return ok;
}

int hikaru_vendor_test_static_mesh_dispatch(hikaru_gpu_t *, const uint32_t[4]);
/* Decode real 901/12x packets into the renderer's vertex ring without GL or
 * commercial data. The independent IEEE-754 oracle covers subnormal scales. */
int hikaru_vendor_test_static_mesh_precision(void)
{
    hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
    hikaru_gpu_t *gpu = calloc(1, sizeof(*gpu));
    int ok = 0;
    if (!hr || !gpu) goto cleanup;
    hr->gpu = gpu;
    gpu->renderer = &hr->base;
    hr->debug.flags[HR_DEBUG_SELECT_VIEWPORT] = -1;
    for (unsigned exponent = 0; exponent < 256; ++exponent) {
        /* Byte 15 is the smallest normal scale; lower bytes select exact
         * subnormal powers of two. Byte 0x8E is 2.0, not a negative scale. */
        const uint32_t expected = exponent < 15 ? 1u << (exponent + 8)
                                                : (exponent - 14u) << 23;
        const uint32_t precision_packet[4] = {(exponent << 16) | 0x901u};
        if (!hikaru_vendor_test_static_mesh_dispatch(gpu, precision_packet)) goto cleanup;
        uint32_t actual;
        memcpy(&actual, &gpu->state.poly.static_mesh_precision, sizeof(actual));
        if (actual != expected) {
            fprintf(stderr, "901 exponent %02X: scale bits %08X, expected %08X\n", exponent, actual, expected);
            goto cleanup;
        }
        for (unsigned opcode = 0x12c; opcode <= 0x12f; ++opcode) {
            /* Signed input coordinates (1,-1,0) also stay finite at byte FF. */
            const uint32_t vertex[4] = {opcode, 0x00010000u, 0xffff0000u, 0};
            if (!hikaru_vendor_test_static_mesh_dispatch(gpu, vertex)) goto cleanup;
            uint32_t positions[3];
            memcpy(positions, hr->push.tmp[2].body.position, sizeof(positions));
            if (positions[0] != expected || positions[1] != (expected | 0x80000000u) || positions[2] != 0) {
                fprintf(stderr, "static vertex %03X exponent %02X: position bits %08X,%08X,%08X\n",
                    opcode, exponent, positions[0], positions[1], positions[2]);
                goto cleanup;
            }
        }
    }
    ok = 1;
cleanup:
    free(gpu);
    free(hr);
    return ok;
}

int hikaru_vendor_test_uv_dispatch(hikaru_gpu_t *, const uint32_t[8]);
int hikaru_vendor_test_uv_packets(uint32_t offset_opcode, uint32_t offset_payload,
                                  uint32_t texhead, const uint32_t packet[8],
                                  float uv[3][2], uint16_t decoded[2])
{
    hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
    hikaru_gpu_t *gpu = calloc(1, sizeof(*gpu));
    int ok = 0;
    if (!hr || !gpu || (packet[0] & 0xe00)) goto cleanup;
    hr->gpu = gpu;
    gpu->renderer = &hr->base;
    hr->debug.flags[HR_DEBUG_SELECT_VIEWPORT] = -1;
    /* 0E8 updates the previous three positions; no triangle is capped. */
    hr->push.num_verts = 3;
    TEX.scratch._2C1 = texhead;
    hikaru_gpu_texhead(gpu, 0)->_2C1 = texhead;
    const uint32_t offset[8] = {offset_opcode, offset_payload};
    if (!hikaru_vendor_test_uv_dispatch(gpu, offset) ||
        !hikaru_vendor_test_uv_dispatch(gpu, packet)) goto cleanup;
    decoded[0] = (uint16_t) gpu->texoffset[(offset[0] >> 16) & 3][0];
    decoded[1] = (uint16_t) gpu->texoffset[(offset[0] >> 16) & 3][1];
    const unsigned count = (packet[0] & 0x1ff) == 0x0e8 ? 3 : 1;
    for (unsigned i = 0; i < count; ++i)
        memcpy(uv[i], hr->push.tmp[2-i].body.texcoords, sizeof(uv[i]));
    ok = 1;
cleanup:
    free(gpu);
    free(hr);
    return ok;
}

/* A 0E8 packet names a texhead (top bits, from the base): the three
 * vertices go on under that texhead in a new mesh. */
int hikaru_vendor_test_texhead3_switch(uint32_t texhead_a, uint32_t texhead_b,
                                       const uint32_t packet[8], float uv[3][2],
                                       uint32_t *scratch_after)
{
    hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
    hikaru_gpu_t *gpu = calloc(1, sizeof(*gpu));
    int ok = 0;
    if (!hr || !gpu) goto cleanup;
    hr->gpu = gpu;
    gpu->renderer = &hr->base;
    hr->debug.flags[HR_DEBUG_SELECT_VIEWPORT] = -1;
    hr->push.num_verts = 3;
    TEX.base = 0;
    TEX.scratch._2C1 = texhead_a;
    hikaru_gpu_texhead(gpu, 0)->_2C1 = texhead_a;
    const unsigned index = packet[0] >> 16;
    if (index) hikaru_gpu_texhead(gpu, index)->_2C1 = texhead_b;
    if (!hikaru_vendor_test_uv_dispatch(gpu, packet)) goto cleanup;
    for (unsigned i = 0; i < 3; ++i)
        memcpy(uv[i], hr->push.tmp[2-i].body.texcoords, sizeof(uv[i]));
    *scratch_after = TEX.scratch._2C1;
    ok = 1;
cleanup:
    free(gpu);
    free(hr);
    return ok;
}

int hikaru_vendor_test_vertex_matrix_selector(void)
{
	hikaru_renderer_t *hr = calloc (1, sizeof(*hr));
	hikaru_gpu_t *gpu = calloc (1, sizeof(*gpu));
	if (!hr || !gpu) { free (hr); free (gpu); return 0; }
	hr->gpu = gpu;
	hr->debug.flags[HR_DEBUG_SELECT_VIEWPORT] = -1;
	hikaru_vertex_t vertex = {0};
	vertex.info.unknown1 = 1;
	vertex.info.unknown2 = 3;
	hikaru_renderer_push_vertices (&hr->base, &vertex, HR_PUSH_POS, 1);
	bool selected = hr->push.tmp[2].body.matrix_select == 1;
	vertex.info.unknown1 = 0;
	hikaru_renderer_push_vertices (&hr->base, &vertex, HR_PUSH_TXC, 1);
	bool retained = hr->push.tmp[2].body.matrix_select == 1;
	/* No 3x3 and no last row: eye-space vertices keep both flags. */
	vertex.info.unknown2 = 0;
	hikaru_renderer_push_vertices (&hr->base, &vertex, HR_PUSH_POS, 1);
	bool eye_space = hr->push.tmp[2].body.matrix_select == 192;
	free (gpu); free (hr);
	return selected && retained && eye_space;
}
#endif

static void
print_rendstate (hikaru_renderer_t *hr, hikaru_mesh_t *mesh, char *prefix)
{
	LOG ("RENDSTATE %s @%p #instances = %u", prefix, mesh, mesh->num_instances);
	if (mesh->vp_index < hr->num_vps)
		LOG ("RENDSTATE %s %u vp:  %s", prefix, mesh->num,
		     get_viewport_str (&hr->vp_list[mesh->vp_index]));
	if (mesh->mv_index < hr->num_mvs)
		LOG ("RENDSTATE %s %u mv:  %s", prefix, mesh->num,
		     get_modelview_str (&hr->mv_list[mesh->mv_index]));
	if (mesh->mat_index < hr->num_mats)
		LOG ("RENDSTATE %s %u mat: %s", prefix, mesh->num,
		     get_material_str (&hr->mat_list[mesh->mat_index]));
	if (mesh->tex_index < hr->num_texs)
		LOG ("RENDSTATE %s %u tex: %s", prefix, mesh->num,
		     get_texhead_str (&hr->tex_list[mesh->tex_index]));
	if (mesh->ls_index < hr->num_lss)
		LOG ("RENDSTATE %s %u ls:  %s", prefix, mesh->num,
		     get_lightset_str (&hr->ls_list[mesh->ls_index]));
}

/* Meshes retain indices, not pointers, so arrays may move while a frame is
 * built. Keep the limit tied to the number of mesh slots, and fail through
 * the engine's normal error path for runaway command streams or OOM. */
static void *
reserve_frame_states (void *array, uint32_t *capacity, uint32_t required, size_t item_size)
{
    if (required <= *capacity) return array;
    if (required > MAX_FRAME_STATES || item_size > SIZE_MAX / MAX_FRAME_STATES)
        VK_ABORT("Hikaru frame state limit exceeded");
    uint32_t next = *capacity ? *capacity : INITIAL_STATE_CAPACITY;
    while (next < required) next *= 2;
    void *grown = realloc(array, (size_t)next * item_size);
    if (!grown) VK_ABORT("Hikaru frame state allocation failed");
    *capacity = next;
    return grown;
}

/* TODO check boundary conditions when nothing is uploaded in a frame. */
/* TODO alpha threshold */
static void
update_and_set_rendstate (hikaru_renderer_t *hr, hikaru_mesh_t *mesh)
{
	hikaru_gpu_t *gpu = hr->gpu;
	unsigned i;

	memset ((void *) mesh, 0, sizeof (hikaru_mesh_t));

	hr->vp_list = reserve_frame_states(hr->vp_list, &hr->capacity_vps, hr->num_vps + 1, sizeof(*hr->vp_list));
	hr->mat_list = reserve_frame_states(hr->mat_list, &hr->capacity_mats, hr->num_mats + 1, sizeof(*hr->mat_list));
	hr->tex_list = reserve_frame_states(hr->tex_list, &hr->capacity_texs, hr->num_texs + 1, sizeof(*hr->tex_list));
	hr->ls_list = reserve_frame_states(hr->ls_list, &hr->capacity_lss, hr->num_lss + 1, sizeof(*hr->ls_list));
	hr->vp_list[hr->num_vps++] = VP0;
	hr->mat_list[hr->num_mats++] = MAT0;
	hr->tex_list[hr->num_texs++] = TEX0;
	hr->ls_list[hr->num_lss++] = LS0;

	/* Copy the per-instance modelviews from last to first. */
	/* TODO optimize by setting MV.total to 0 (and fix the fallback). */
	if (MV.total == ~0) {
		LOG ("RENDSTATE adding no mvs %u/%u [#instances=%u]",
		     hr->num_mvs, hr->capacity_mvs, hr->num_instances);

		mesh->mv_index = hr->num_mvs - 1;
		mesh->num_instances = hr->num_instances;
	} else {
		MV.total = 1;

		mesh->mv_index = hr->num_mvs;
		mesh->num_instances = MV.total;
		hr->num_instances = MV.total;

		for (i = 0; i < MV.total; i++, hr->num_mvs++) {
			/* Geometry goes through the local matrix first, where one
			 * was completed (see the 161 handler in hikaru-gpu-cp.c). */
			LOG ("RENDSTATE adding mv %u/%u [#instances=%u]",
			     hr->num_mvs, hr->capacity_mvs, MV.total);
	
			hr->mv_list = reserve_frame_states(hr->mv_list, &hr->capacity_mvs, hr->num_mvs + 1, sizeof(*hr->mv_list));
			hr->mv_list[hr->num_mvs] = MV.table[i];
			if (MV.has_local) {
				hikaru_modelview_t composed;
				const hikaru_modelview_t *m = &MV.table[i], *l = &MV.local;
				unsigned ci, cj;
				for (ci = 0; ci < 4; ci++) {
					for (cj = 0; cj < 3; cj++)
						composed.mtx[ci][cj] = m->mtx[0][cj] * l->mtx[ci][0] +
						                       m->mtx[1][cj] * l->mtx[ci][1] +
						                       m->mtx[2][cj] * l->mtx[ci][2] +
						                       ((ci == 3) ? m->mtx[3][cj] : 0.0f);
					composed.mtx[ci][3] = (ci == 3) ? 1.0f : 0.0f;
				}
				hr->mv_list[hr->num_mvs] = composed;
			}
		}

		MV.total = 0;
		MV.depth = 0;
	}

	mesh->depth_bias = gpu->depth_bias;
	mesh->alternate_mv_index = ~0u;
	/* A second modelview completed after the primary also applies. */
	if (MV.alternate_pending) {
		MV.alternate = MV.pending_alternate;
		MV.has_alternate = true;
		MV.alternate_pending = false;
	}
	if (MV.has_alternate) {
		hr->alternate_mv_list = reserve_frame_states(hr->alternate_mv_list, &hr->capacity_alternate_mvs, hr->num_alternate_mvs + 1, sizeof(*hr->alternate_mv_list));
		mesh->alternate_mv_index = hr->num_alternate_mvs;
		hr->alternate_mv_list[hr->num_alternate_mvs++] = MV.alternate;
	}

	mesh->vp_index = hr->num_vps - 1;
	mesh->mat_index = hr->num_mats - 1;
	mesh->tex_index = hr->num_texs - 1;
	mesh->ls_index = hr->num_lss - 1;

	mesh->num = hr->total_meshes++;
	print_rendstate (hr, mesh, "U");
}

#define OFFSET(member_) \
	((const GLvoid *) offsetof (hikaru_vertex_body_t, member_))

#define VAP(loc_, num_, type_, member_, normalize_) \
	if (loc_ != (GLuint) -1) { \
		glVertexAttribPointer (loc_, num_, type_, normalize_, \
		                       sizeof (hikaru_vertex_body_t), \
		                       OFFSET (member_)); \
		VK_ASSERT_NO_GL_ERROR (); \
		\
		glEnableVertexAttribArray (loc_); \
		VK_ASSERT_NO_GL_ERROR (); \
	}

typedef struct {
	hikaru_mesh_t *mesh;
	unsigned triangle, instance;
	float depth;
} sorted_triangle_ref_t;

typedef struct {
	hikaru_mesh_t *mesh;
	unsigned instance;
	float depth;
} sorted_strip_ref_t;

static int
compare_sorted_triangle_ref(const void *a, const void *b)
{
	const sorted_triangle_ref_t *ta = (const sorted_triangle_ref_t *)a;
	const sorted_triangle_ref_t *tb = (const sorted_triangle_ref_t *)b;
	if (ta->depth < tb->depth) return -1;
	if (ta->depth > tb->depth) return 1;
	if (ta->mesh->num < tb->mesh->num) return -1;
	if (ta->mesh->num > tb->mesh->num) return 1;
	return ta->triangle < tb->triangle ? -1 : ta->triangle > tb->triangle;
}

static int
compare_sorted_strip_ref(const void *a, const void *b)
{
	const sorted_strip_ref_t *sa = (const sorted_strip_ref_t *)a;
	const sorted_strip_ref_t *sb = (const sorted_strip_ref_t *)b;
	if (sa->depth < sb->depth) return -1;
	if (sa->depth > sb->depth) return 1;
	if (sa->mesh->num < sb->mesh->num) return -1;
	if (sa->mesh->num > sb->mesh->num) return 1;
	return sa->instance < sb->instance ? -1 : sa->instance > sb->instance;
}

static float
triangle_view_depth(hikaru_renderer_t *hr, hikaru_mesh_t *mesh,
	                unsigned instance, unsigned triangle)
{
	hikaru_modelview_t identity = { .mtx = {
		{1,0,0,0}, {0,1,0,0}, {0,0,1,0}, {0,0,0,1}
	} };
	hikaru_modelview_t *primary = mesh->mv_index == ~0u ? &identity :
		&hr->mv_list[mesh->mv_index + instance];
	hikaru_modelview_t *alternate = mesh->alternate_mv_index == ~0u ? primary :
		&hr->alternate_mv_list[mesh->alternate_mv_index];
	float sum = 0.0f;
	for (unsigned v = 0; v < 3; ++v) {
		const hikaru_vertex_body_t *vertex = &mesh->cpu_vertices[triangle * 3 + v];
		unsigned selector = vertex->matrix_select;
		hikaru_modelview_t *matrix = (selector == 1 || (selector != 0 && (selector & 1))) ? alternate : primary;
		const float *p = vertex->position;
		float z = ((selector & 64) == 0)
			? matrix->mtx[0][2] * p[0] + matrix->mtx[1][2] * p[1] + matrix->mtx[2][2] * p[2]
			: p[2];
		if ((selector & 128) == 0) z += matrix->mtx[3][2];
		sum += z;
	}
	return (sum / 3.0f) * mesh_sort_scale(mesh->depth_bias);
}

/* Primitive IDs restart at each draw. A monotonically increasing rank keeps
 * equal-depth blending deterministic across mesh and instance boundaries. */
static bool
prepare_fragment_list_draw(hikaru_renderer_t *hr, unsigned triangles, unsigned first_vertex)
{
	if (!hr->fragment_lists.collecting) return true;
	if (hr->fragment_lists.failed) return false;
	HikaruFragmentListParameters value =
		*hikaru_gl_fragment_list_parameters(hr->fragment_lists.state);
	/* Mesa 26's fragment gl_PrimitiveID path can corrupt smooth varyings.
	 * Triangle-list vertices carry the primitive rank instead. Subtract this
	 * draw's vertex offset using unsigned arithmetic so the stored rank still
	 * starts at the original orderBase, including a nonzero VBO offset. */
	VK_ASSERT(first_vertex % 3u == 0);
	value.orderBase -= first_vertex / 3u;
	hikaru_mesh_uniform_cache_t *cache = &program_cache[hr->meshes.cache_slot].uniforms;
	const HikaruFragmentListParameters *previous = &cache->list_parameters;
	const GLint *loc = hr->meshes.locs.u_list_parameters;
	if (!cache->list_valid || previous->width != value.width) glUniform1ui(loc[0], value.width);
	if (!cache->list_valid || previous->height != value.height) glUniform1ui(loc[1], value.height);
	if (!cache->list_valid || previous->capacity != value.capacity) glUniform1ui(loc[2], value.capacity);
	if (!cache->list_valid || previous->orderBase != value.orderBase) glUniform1ui(loc[3], value.orderBase);
	if (!cache->list_valid || previous->colorLevels != value.colorLevels) glUniform1f(loc[4], value.colorLevels);
	if (!cache->list_valid || previous->alphaLevels != value.alphaLevels) glUniform1f(loc[5], value.alphaLevels);
	if (!cache->list_valid || previous->blockCapacity != value.blockCapacity) glUniform1ui(loc[6], value.blockCapacity);
	cache->list_parameters = value;
	cache->list_valid = true;
	if (!hikaru_gl_fragment_list_advance(hr->fragment_lists.state, triangles)) {
		hr->fragment_lists.failed = true;
		return false;
	}
	return true;
}

static void
draw_mesh_geometry(hikaru_renderer_t *hr, hikaru_mesh_t *mesh,
	               int polytype, unsigned instance)
{
	if (hr->triangle_replay.enabled) {
		if (hr->triangle_replay.mesh == mesh && hr->triangle_replay.instance == instance &&
		    prepare_fragment_list_draw(hr, hr->triangle_replay.count, hr->triangle_replay.first * 3u))
			glDrawArrays(GL_TRIANGLES, hr->triangle_replay.first * 3, hr->triangle_replay.count * 3);
		return;
	}
	(void)polytype;
	if (prepare_fragment_list_draw(hr, mesh->num_tris, mesh->first_vertex))
		glDrawArrays(GL_TRIANGLES, mesh->first_vertex, mesh->num_tris * 3);
}

#define VERTEX_CHUNK_SIZE (4u * 1024u * 1024u)
#define VERTEX_CHUNK_COUNT 8u

/* Material RGB rules follow Odin (aa89944, GPL-3.0-or-later,
 * Copyright 2026 Reda Cherif-Touil). Our scene alpha is coverage, whereas
 * Odin stores transmittance: zeroing destination coverage here makes an
 * opaque puff disappear when the bitmap planes are composed. */
static void
apply_material_blend(hikaru_renderer_t *hr, int polytype, const hikaru_material_t *mat)
{
	bool weigh = false;
	const bool blended = polytype == HIKARU_POLYTYPE_TRANSLUCENT ||
	                     polytype == HIKARU_POLYTYPE_BACKGROUND;
	if ((polytype == HIKARU_POLYTYPE_TRANSLUCENT ||
	     polytype == HIKARU_POLYTYPE_BACKGROUND) && !hr->peel.enabled) {
		const unsigned mode = mat ? mat->blending_mode : 0;
		weigh = mode == 0 || mode == 2;
		if (!hr->triangle_replay.enabled || !hr->triangle_replay.blend_function_valid ||
		    hr->triangle_replay.blend_mode != mode) {
			switch (mode) {
			case 1:
				/* Odin writes zero transmittance for product: full coverage here. */
				glBlendFuncSeparate(GL_DST_COLOR, GL_ZERO, GL_ONE, GL_ZERO);
				break;
			case 2:
				glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
				break;
			default:
				glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA,
				                    GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
				break;
			}
			hr->triangle_replay.blend_mode = mode;
			hr->triangle_replay.blend_function_valid = true;
		}
	}
	/* Depth-writing geometry covers the background after its cutout test. */
	const bool force_coverage = !blended || (mat && mat->blending_mode == 1);
	hikaru_mesh_uniform_cache_t *cache = &program_cache[hr->meshes.cache_slot].uniforms;
	if (!cache->blend_valid || cache->force_coverage != force_coverage || cache->weigh_by_alpha != weigh || cache->blend_mode != (mat ? mat->blending_mode : 0)) {
		glUniform1f(hr->meshes.locs.u_force_coverage, force_coverage ? 1.0f : 0.0f);
		glUniform1f(hr->meshes.locs.u_weigh_by_alpha, weigh ? 1.0f : 0.0f);
		cache->force_coverage = force_coverage;
		glUniform1f(hr->meshes.locs.u_blend_mode, (float)(mat ? mat->blending_mode : 0));
		cache->blend_mode = mat ? mat->blending_mode : 0;
		cache->weigh_by_alpha = weigh;
		cache->blend_valid = true;
	}
}

/* Odin aa89944, hikaru_draw.hpp: 501 patterns, GPL-3.0-or-later,
 * Copyright 2026 Reda Cherif-Touil. 0/16 cover all pixels; 8 covers none. */
static uint16_t
pattern_bits(unsigned pattern)
{
    static const uint16_t patterns[32] = {
		0xFFFF, 0xFBFE, 0xFAFA, 0x7ADA, 0x5A5A, 0x5258, 0x5050, 0x1040,
		0x0000, 0x0401, 0x0505, 0x8525, 0xA5A5, 0xADA7, 0xAFAF, 0xEFBF,
		0xFFFF, 0xFDF7, 0xF5F5, 0xE5B5, 0xA5A5, 0xA4A1, 0xA0A0, 0x8020,
		0x0000, 0x0208, 0x0A0A, 0x1A4A, 0x5A5A, 0x5B5E, 0x5F5F, 0x7FDF,
	};
    return patterns[pattern & 31];
}

static void
draw_mesh (hikaru_renderer_t *hr, hikaru_mesh_t *mesh, int polytype, GLuint *bound_vao)
{
	unsigned i;
	bool configure = true;
	unsigned chunk_index = 0;
	bool upload_chunk = false;

	VK_ASSERT (mesh);
	if (!mesh->num_tris || !mesh->num_instances || hr->fragment_lists.failed) return;
    const unsigned family = ((unsigned)(int32_t)mesh->depth_bias >> 10) & 1;
    if (hr->families.active && hr->families.depth_pass && family != hr->families.selected) return;
	/* Sorted replay already owns the uploaded stream and its VAO. A lazy
	 * fallback upload here would replace those bindings before the draw. */
	if (!hr->triangle_replay.enabled && !mesh->vbo && !mesh->vertex_chunk && mesh->cpu_vertices) {
		/* Capturing cannot create a VBO when the shared CPU chunks fill.
		 * Upload that retained fallback only after entering the graphics thread. */
		if (!hr->meshes.vao) glGenVertexArrays(1, &hr->meshes.vao);
		glBindVertexArray(hr->meshes.vao);
		glGenBuffers(1, &mesh->vbo);
		glBindBuffer(GL_ARRAY_BUFFER, mesh->vbo);
		glBufferData(GL_ARRAY_BUFFER, (size_t)mesh->num_tris * 3 * sizeof(*mesh->cpu_vertices),
		             mesh->cpu_vertices, GL_DYNAMIC_DRAW);
	}
	VK_ASSERT (hr->triangle_replay.enabled || mesh->vbo || mesh->vertex_chunk);

	LOG ("==== DRAWING MESH @%p (#vertices=%u #instances=%u) ====",
	     mesh, mesh->num_tris * 3, mesh->num_instances);

	print_rendstate (hr, mesh, "D");

	if (hr->triangle_replay.enabled) {
		if (*bound_vao != hr->triangle_replay.vao) {
			glBindVertexArray(hr->triangle_replay.vao);
			*bound_vao = hr->triangle_replay.vao;
		}
		configure = !hr->triangle_replay.configured;
	} else if (mesh->vertex_chunk) {
		chunk_index = mesh->vertex_chunk - 1;
		VK_ASSERT (chunk_index < VERTEX_CHUNK_COUNT);
		VK_ASSERT ((size_t)mesh->first_vertex * sizeof(hikaru_vertex_body_t) <= hr->vertex_chunks[chunk_index].used);
		VK_ASSERT ((size_t)mesh->num_tris * 3 * sizeof(hikaru_vertex_body_t) <=
		           hr->vertex_chunks[chunk_index].used - (size_t)mesh->first_vertex * sizeof(hikaru_vertex_body_t));
		if (!hr->vertex_chunks[chunk_index].vao) {
			glGenVertexArrays (1, &hr->vertex_chunks[chunk_index].vao);
			hr->vertex_chunks[chunk_index].uploaded = false;
			hr->vertex_chunks[chunk_index].configured = false;
		}
		if (!hr->vertex_chunks[chunk_index].vbo) {
			glGenBuffers (1, &hr->vertex_chunks[chunk_index].vbo);
			hr->vertex_chunks[chunk_index].uploaded = false;
			hr->vertex_chunks[chunk_index].configured = false;
		}
		VK_ASSERT (hr->vertex_chunks[chunk_index].vao && hr->vertex_chunks[chunk_index].vbo);
		if (*bound_vao != hr->vertex_chunks[chunk_index].vao) {
			glBindVertexArray (hr->vertex_chunks[chunk_index].vao);
			*bound_vao = hr->vertex_chunks[chunk_index].vao;
		}
		configure = !hr->vertex_chunks[chunk_index].configured;
		if (!hr->vertex_chunks[chunk_index].uploaded || configure) {
			glBindBuffer (GL_ARRAY_BUFFER, hr->vertex_chunks[chunk_index].vbo);
			if (!hr->vertex_chunks[chunk_index].uploaded) {
				glBufferData (GL_ARRAY_BUFFER, hr->vertex_chunks[chunk_index].used,
				              hr->vertex_chunks[chunk_index].data, GL_DYNAMIC_DRAW);
				upload_chunk = true;
			}
		}
	} else {
		if (*bound_vao != hr->meshes.vao) {
			glBindVertexArray (hr->meshes.vao);
			*bound_vao = hr->meshes.vao;
		}
		glBindBuffer (GL_ARRAY_BUFFER, mesh->vbo);
	}
	VK_ASSERT_NO_GL_ERROR ();
	if (upload_chunk) hr->vertex_chunks[chunk_index].uploaded = true;

	const hikaru_material_t *material = mesh->mat_index < hr->num_mats
		? &hr->mat_list[mesh->mat_index] : NULL;
	const bool texture_available = hr->triangle_replay.texture_palette_enabled
		? (material && material->has_texture &&
		   !hr->debug.flags[HR_DEBUG_NO_TEXTURES] && mesh->tex_index < hr->num_texs)
		: (material && material->has_texture &&
		!hr->debug.flags[HR_DEBUG_NO_TEXTURES] && mesh->tex_index < hr->num_texs &&
		get_texture(hr, &hr->tex_list[mesh->tex_index]) != NULL);
	upload_glsl_program (hr, mesh, texture_available);
	if (hr->fragment_lists.failed) return;
	VK_ASSERT_NO_GL_ERROR ();

	apply_material_blend(hr, polytype,
	    mesh->mat_index < hr->num_mats ? &hr->mat_list[mesh->mat_index] : NULL);

	upload_viewport (hr, mesh);
    const bool family_test = polytype == HIKARU_POLYTYPE_TRANSLUCENT &&
        (hr->families.active || hr->families.depth[0] || hr->peel.enabled);
    const bool family_write = (hr->families.active && hr->families.depth_pass) || hr->scene_depth.capture_writers;
    unsigned pass_rank = polytype == HIKARU_POLYTYPE_TRANSPARENT ? 0 :
        polytype == HIKARU_POLYTYPE_OPAQUE ? 1 : polytype == HIKARU_POLYTYPE_SHADOW_A ? 2 : 3;
    // The pass rank precedes the immutable guest mesh number. Both fit exactly
    // in a float uniform; the uint metadata retains the LEQUAL winner on ties.
	hikaru_mesh_uniform_cache_t *cache = &program_cache[hr->meshes.cache_slot].uniforms;
	const vec3f_t family_state = {
		family_test ? (hr->families.active ? 2.0f : 1.0f) : 0.0f,
		family_write ? 1.0f : 0.0f,
		family_write ? (float)(pass_rank * MAX_FRAME_STATES + mesh->num + 1) : 0.0f
	};
	const float sort_scale = family_test && !hr->triangle_replay.palette_enabled ? mesh_sort_scale(mesh->depth_bias) : 0.0f;
	if (!cache->family_valid || memcmp(cache->family, family_state, sizeof(family_state)) ||
	    memcmp(&cache->sort_scale, &sort_scale, sizeof(sort_scale))) {
		glUniform3f(hr->meshes.locs.u_family, family_state[0], family_state[1], family_state[2]);
		glUniform1f(hr->meshes.locs.u_sort_scale, sort_scale);
		memcpy(cache->family, family_state, sizeof(family_state));
		cache->sort_scale = sort_scale;
		cache->family_valid = true;
	}
	if (hr->meshes.variant.has_pattern)
		glUniform1f(hr->meshes.locs.u_pattern, pattern_bits(mesh->pattern));
	const unsigned peel_mode = (hr->peel.enabled ? 1u : 0u) | (hr->peel.first ? 2u : 0u);
	if (!cache->peel_valid || cache->peel_mode != peel_mode ||
	    cache->peel_width != hr->base.internal_width || cache->peel_height != hr->base.internal_height) {
		glUniform1i(hr->meshes.locs.u_peel_enabled, hr->peel.enabled ? 1 : 0);
		glUniform1i(hr->meshes.locs.u_peel_first, hr->peel.first ? 1 : 0);
		glUniform2f(hr->meshes.locs.u_peel_size, (float)hr->base.internal_width, (float)hr->base.internal_height);
		cache->peel_mode = peel_mode;
		cache->peel_width = hr->base.internal_width;
		cache->peel_height = hr->base.internal_height;
		cache->peel_valid = true;
	}
    // No render target may remain bound as a sampler, even when a uniform
    // branch would skip that read on this draw.
	const GLuint auxiliary_textures[3] = {
		hr->peel.enabled ? hr->peel.previous_depth : 0,
		family_test ? (hr->families.active ? hr->families.depth[family] :
		              hr->peel.enabled ? hr->peel.opaque_depth : hr->families.depth[0]) : 0,
		family_test && hr->families.active ? hr->families.metadata[1 - family] : 0
	};
	/* Only sorted replay owns these units across consecutive mesh draws.
	 * Other passes can change attachments/samplers, so the first replay draw
	 * always restores all three bindings, including zero to prevent feedback. */
	if (hr->peel.enabled && hr->framebuffer.peel_aux_valid &&
	    !memcmp(hr->framebuffer.peel_aux_textures, auxiliary_textures, sizeof(auxiliary_textures))) {
		/* This layer's depth samplers are still bound from the last mesh. */
	} else if (!hr->triangle_replay.enabled || !hr->triangle_replay.auxiliary_textures_valid ||
	    memcmp(hr->triangle_replay.auxiliary_textures, auxiliary_textures, sizeof(auxiliary_textures))) {
		for (unsigned unit = 0; unit < NUMELEM(auxiliary_textures); ++unit) {
			glActiveTexture(GL_TEXTURE1 + unit);
			glBindTexture(GL_TEXTURE_2D, auxiliary_textures[unit]);
		}
		glActiveTexture(GL_TEXTURE0);
		memcpy(hr->triangle_replay.auxiliary_textures, auxiliary_textures, sizeof(auxiliary_textures));
		hr->triangle_replay.auxiliary_textures_valid = true;
		if (hr->peel.enabled) {
			memcpy(hr->framebuffer.peel_aux_textures, auxiliary_textures, sizeof(auxiliary_textures));
			hr->framebuffer.peel_aux_valid = true;
		} else {
			hr->framebuffer.peel_aux_valid = false;
		}
	}
	upload_material_texhead (hr, mesh);
	upload_lightset (hr, mesh);
	VK_ASSERT_NO_GL_ERROR ();

	/* We must do it here since locs are computed in upload_glsl_program. */
	if (configure) {
		VAP (0, 3, GL_FLOAT,          position,  GL_FALSE);
		VAP (1, 3, GL_FLOAT,          normal,    GL_FALSE);
		VAP (2, 3, GL_UNSIGNED_BYTE,  diffuse,   GL_TRUE);
		VAP (3, 3, GL_UNSIGNED_BYTE,  ambient,   GL_TRUE);
		VAP (4, 4, GL_UNSIGNED_BYTE,  specular,  GL_TRUE);
		VAP (5, 3, GL_UNSIGNED_SHORT, unknown,   GL_TRUE);
		VAP (6, 2, GL_FLOAT,          texcoords, GL_FALSE);
		VAP (7, 1, GL_UNSIGNED_BYTE,  alpha,     GL_TRUE);
		VAP (8, 1, GL_UNSIGNED_BYTE,  matrix_select, GL_FALSE);
		if (hr->triangle_replay.enabled)
			hr->triangle_replay.configured = true;
		else if (mesh->vertex_chunk) {
			VK_ASSERT_NO_GL_ERROR ();
			hr->vertex_chunks[mesh->vertex_chunk - 1].configured = true;
		}
	}

	if (hr->triangle_replay.enabled || hr->strip_replay.enabled) {
		/* A sorted run already selects one instance; do not scan every other
		 * instance again for each interleaved run of the same mesh. */
		hikaru_mesh_t *selected = hr->triangle_replay.enabled
			? hr->triangle_replay.mesh : hr->strip_replay.mesh;
		const unsigned instance = hr->triangle_replay.enabled
			? hr->triangle_replay.instance : hr->strip_replay.instance;
		if (selected == mesh && instance < mesh->num_instances) {
			upload_modelview(hr, mesh, instance);
			draw_mesh_geometry(hr, mesh, polytype, instance);
		}
	} else if (hr->debug.flags[HR_DEBUG_NO_INSTANCING]) {
		unsigned i = MIN2 (hr->debug.flags[HR_DEBUG_SELECT_INSTANCE],
		                   mesh->num_instances - 1);
		upload_modelview (hr, mesh, i);
		draw_mesh_geometry(hr, mesh, polytype, i);
	} else {
		for (i = 0; i < mesh->num_instances; i++) {
			upload_modelview (hr, mesh, i);
			draw_mesh_geometry(hr, mesh, polytype, i);
		}
	}
}

static sorted_triangle_ref_t *
stable_sort_triangle_refs (sorted_triangle_ref_t *refs, sorted_triangle_ref_t *tmp, size_t count)
{
	/* Stable merge sort: qsort is unstable, so equal-depth translucent
	 * triangles (smoke fans, layered sprites) reshuffled every frame
	 * and their seams showed. Ties keep submission order here. */
	for (size_t width = 1; width < count; width *= 2) {
		for (size_t base = 0; base < count; base += 2 * width) {
			const size_t mid = base + width < count ? base + width : count;
			const size_t end = base + 2 * width < count ? base + 2 * width : count;
			size_t left = base, right = mid, out = base;
			while (left < mid && right < end)
				tmp[out++] = compare_sorted_triangle_ref (&refs[left], &refs[right]) <= 0
					? refs[left++] : refs[right++];
			while (left < mid) tmp[out++] = refs[left++];
			while (right < end) tmp[out++] = refs[right++];
		}
		/* Reuse both retained arrays as alternating merge destinations.
		 * Returning the final array avoids copying every pass while keeping
		 * the exact merge schedule, including NaN and equal-depth ordering. */
		sorted_triangle_ref_t *previous = refs;
		refs = tmp;
		tmp = previous;
	}
	return refs;
}

#ifdef HIKARU_VENDOR_TESTING
/* Preserve the former merge schedule as a differential oracle. In particular,
 * a different stable-sort algorithm is not an equivalent oracle for NaNs:
 * the depth comparator falls through to mesh/triangle keys for those pairs. */
static void
reference_sort_triangle_refs(sorted_triangle_ref_t *refs, sorted_triangle_ref_t *tmp, size_t count)
{
	for (size_t width = 1; width < count; width *= 2) {
		for (size_t base = 0; base < count; base += 2 * width) {
			const size_t mid = base + width < count ? base + width : count;
			const size_t end = base + 2 * width < count ? base + 2 * width : count;
			size_t left = base, right = mid, out = base;
			while (left < mid && right < end)
				tmp[out++] = compare_sorted_triangle_ref(&refs[left], &refs[right]) <= 0
					? refs[left++] : refs[right++];
			while (left < mid) tmp[out++] = refs[left++];
			while (right < end) tmp[out++] = refs[right++];
		}
		memcpy(refs, tmp, count * sizeof(*refs));
	}
}

int
hikaru_vendor_test_triangle_sort_order(void)
{
	static const size_t counts[] = {0, 1, 2, 3, 4, 5, 255, 256, 257, 258, 1023, 1024, 1025};
	static const uint32_t depth_bits[] = {
		0xff800000u, 0xbf800000u, 0x80000000u, 0x00000000u,
		0x3f800000u, 0x7f800000u, 0x7fc00001u, 0xffc00002u
	};
	hikaru_mesh_t meshes[4] = {0};
	sorted_triangle_ref_t refs[1025], tmp[1025], expected[1025], reference_tmp[1025];
	meshes[0].num = 7;
	meshes[1].num = 2;
	meshes[2].num = 9;
	meshes[3].num = 2;
	/* Repeated calls reuse the same storage, with odd/even merge counts and
	 * partial final runs. Instance identifies the original submission order. */
	for (unsigned mode = 0; mode < 3; ++mode) {
		for (size_t test = 0; test < NUMELEM(counts); ++test) {
			const size_t count = counts[test];
			memset(refs, 0, sizeof(refs));
			memset(tmp, 0x5a, sizeof(tmp));
			for (size_t i = 0; i < count; ++i) {
				refs[i].mesh = &meshes[mode ? (i * 3) % NUMELEM(meshes) : 0];
				refs[i].triangle = mode ? (unsigned)(i % 7) : 0;
				refs[i].instance = (unsigned)i;
				if (mode == 2) {
					uint32_t bits = depth_bits[(i * 5 + test) % NUMELEM(depth_bits)];
					memcpy(&refs[i].depth, &bits, sizeof(bits));
				} else {
					refs[i].depth = mode ? (float)((count - i) / 3) : 1.0f;
				}
			}
			memcpy(expected, refs, count * sizeof(*refs));
			reference_sort_triangle_refs(expected, reference_tmp, count);
			const sorted_triangle_ref_t *sorted = stable_sort_triangle_refs(refs, tmp, count);
			if (sorted != refs && sorted != tmp)
				return __LINE__;
			for (size_t i = 0; i < count; ++i) {
				if (sorted[i].mesh != expected[i].mesh ||
				    sorted[i].triangle != expected[i].triangle ||
				    sorted[i].instance != expected[i].instance ||
				    memcmp(&sorted[i].depth, &expected[i].depth, sizeof(sorted[i].depth)))
					return __LINE__;
				if (mode == 0 && sorted[i].instance != i)
					return __LINE__;
			}
		}
	}
	return 0;
}
#endif

/* Baked vertex colours/UVs are already in the sorted stream. This key covers
 * only draw-time state read by get_glsl_variant and the uniform/sampler paths;
 * new draw-time inputs must be added here before they can share a batch. */
static bool
same_triangle_pipeline(const hikaru_renderer_t *hr,
                       bool ignore_texture, bool ignore_shading,
                       const sorted_triangle_ref_t *a, const sorted_triangle_ref_t *b)
{
	const hikaru_mesh_t *ma = a->mesh, *mb = b->mesh;
	if (ma == mb) return true;
	if (ma->pattern != mb->pattern ||
	    (hr->families.active && (((uint32_t)(int32_t)ma->depth_bias ^ (uint32_t)(int32_t)mb->depth_bias) & 0x400u))) return false;
	if (ma->vp_index >= hr->num_vps || mb->vp_index >= hr->num_vps ||
	    ma->mat_index >= hr->num_mats || mb->mat_index >= hr->num_mats ||
	    ma->tex_index >= hr->num_texs || mb->tex_index >= hr->num_texs ||
	    ma->ls_index >= hr->num_lss || mb->ls_index >= hr->num_lss) return false;
	if (memcmp(&hr->vp_list[ma->vp_index], &hr->vp_list[mb->vp_index], sizeof(*hr->vp_list))) return false;
	const hikaru_material_t *am = &hr->mat_list[ma->mat_index], *bm = &hr->mat_list[mb->mat_index];
	if (am->has_texture != bm->has_texture || (!ignore_shading && am->shading_mode != bm->shading_mode) ||
	    am->has_alpha != bm->has_alpha || am->depth_blend != bm->depth_blend ||
	    am->blending_mode != bm->blending_mode) return false;
	if (!ignore_texture && am->has_texture && !hr->debug.flags[HR_DEBUG_NO_TEXTURES]) {
		const hikaru_texhead_t *at = &hr->tex_list[ma->tex_index], *bt = &hr->tex_list[mb->tex_index];
		const uint32_t sampling_mask = (3u << 16) | (0xffu << 20);
		if (!is_texhead_eq(at, bt) || texture_wrap_changed(at, bt) ||
		    ((at->_0C1 ^ bt->_0C1) & sampling_mask) || ((at->_2C1 ^ bt->_2C1) & 0xe0000000u)) return false;
	}
	if ((am->shading_mode || (ignore_shading && bm->shading_mode)) && !hr->debug.flags[HR_DEBUG_NO_LIGHTING]) {
		const hikaru_lightset_t *al = &hr->ls_list[ma->ls_index], *bl = &hr->ls_list[mb->ls_index];
		if (!same_lightset_draw_state(al, bl) ||
		    (al->mask != 15 && ma->has_two_sided_lighting != mb->has_two_sided_lighting)) return false;
	}
	return true;
}

static bool
same_triangle_transform(const hikaru_renderer_t *hr,
                        const sorted_triangle_ref_t *a, const sorted_triangle_ref_t *b)
{
	if (a->mesh == b->mesh && a->instance == b->instance) return true;
	/* Placement consumes the low ten bits; the eleventh is the depth-family
	 * selector and only splits draws while family targets are in use. */
	const uint32_t depth_mask = hr->families.active || hr->families.depth[0] ? 0x7ffu : 0x3ffu;
	if (((uint32_t)(int32_t)a->mesh->depth_bias ^ (uint32_t)(int32_t)b->mesh->depth_bias) & depth_mask) return false;
	const hikaru_modelview_t *ap, *aa, *bp, *ba;
	return mesh_modelviews(hr, a->mesh, a->instance, &ap, &aa) &&
	       mesh_modelviews(hr, b->mesh, b->instance, &bp, &ba) &&
	       !memcmp(ap, bp, sizeof(*ap)) && !memcmp(aa, ba, sizeof(*aa));
}

static bool
same_triangle_draw_state(const hikaru_renderer_t *hr,
                         const sorted_triangle_ref_t *a, const sorted_triangle_ref_t *b)
{
	return same_triangle_pipeline(hr, false, false, a, b) && same_triangle_transform(hr, a, b);
}


/* Texture palette records carry one texture each; wrap and sampling stay
 * texture-object state on the scalar path; palette draws use sampler objects. */
static bool
same_triangle_texture(const hikaru_renderer_t *hr,
                      const sorted_triangle_ref_t *a, const sorted_triangle_ref_t *b)
{
	const hikaru_mesh_t *ma = a->mesh, *mb = b->mesh;
	if (ma->mat_index >= hr->num_mats || mb->mat_index >= hr->num_mats) return false;
	if (!hr->mat_list[ma->mat_index].has_texture || hr->debug.flags[HR_DEBUG_NO_TEXTURES]) return true;
	if (ma->tex_index >= hr->num_texs || mb->tex_index >= hr->num_texs) return false;
	const hikaru_texhead_t *at = &hr->tex_list[ma->tex_index], *bt = &hr->tex_list[mb->tex_index];
	const uint32_t sampling_mask = (3u << 16) | (0xffu << 20);
	return is_texhead_eq(at, bt) && !texture_wrap_changed(at, bt) &&
	       ((at->_0C1 ^ bt->_0C1) & sampling_mask) == 0 &&
	       ((at->_2C1 ^ bt->_2C1) & 0xe0000000u) == 0;
}

static bool
same_triangle_shading(const hikaru_renderer_t *hr,
                      const sorted_triangle_ref_t *a, const sorted_triangle_ref_t *b)
{
	if (a->mesh->mat_index >= hr->num_mats || b->mesh->mat_index >= hr->num_mats) return false;
	return hr->mat_list[a->mesh->mat_index].shading_mode ==
	       hr->mat_list[b->mesh->mat_index].shading_mode;
}

static bool
triangle_texture_conflict(const hikaru_renderer_t *hr,
                          const sorted_triangle_ref_t **states, unsigned used,
                          const sorted_triangle_ref_t *candidate)
{
	const hikaru_mesh_t *cm = candidate->mesh;
	if (cm->mat_index >= hr->num_mats || !hr->mat_list[cm->mat_index].has_texture ||
	    hr->debug.flags[HR_DEBUG_NO_TEXTURES] || cm->tex_index >= hr->num_texs) return false;
	const hikaru_texhead_t *ct = &hr->tex_list[cm->tex_index];
	unsigned layouts = 0;
	for (unsigned i = 0; i < used; ++i) {
		const hikaru_mesh_t *sm = states[i]->mesh;
		if (sm->mat_index >= hr->num_mats || !hr->mat_list[sm->mat_index].has_texture ||
		    sm->tex_index >= hr->num_texs) continue;
		const hikaru_texhead_t *st = &hr->tex_list[sm->tex_index];
		if (st->bank != ct->bank || st->slotx != ct->slotx || st->sloty != ct->sloty) continue;
		/* Wrap and sampling are per-unit sampler state now; only the bounded
		 * two-layout texture residency still splits a run. */
		if (!is_texhead_eq(st, ct) && ++layouts >= 2) return true;
	}
	return false;
}

static bool
texture_palette_supported(void)
{
	/* The active API may change without restarting the emulated machine.
	 * Do not retain another GL context's sampler limit or GLES decision. */
	const GLint native = hikaru_graphics_native_texture_palette();
	if (native >= 0) return native != 0;
	if (vk_renderer_is_gles()) return false;
	GLint units = 0;
	glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
	return units >= 4 + HIKARU_DRAW_PALETTE_SIZE;
}
#ifdef HIKARU_VENDOR_TESTING
static _Thread_local bool separate_triangle_meshes;
static _Thread_local bool disable_triangle_palette;
static _Thread_local unsigned triangle_draw_runs;
static _Thread_local unsigned peel_composite_draws;

int hikaru_vendor_test_triangle_batch_state(void)
{
	hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
	if (!hr) return __LINE__;
	hikaru_viewport_t viewports[2] = {0};
	hikaru_material_t materials[2] = {0};
	hikaru_texhead_t textures[2] = {0};
	hikaru_lightset_t lights[2] = {0};
	hikaru_modelview_t matrices[3] = {0}, alternates[2] = {0};
	materials[0].has_texture = materials[1].has_texture = 1;
	materials[0].shading_mode = materials[1].shading_mode = 1;
	hr->vp_list = viewports; hr->num_vps = NUMELEM(viewports);
	hr->mat_list = materials; hr->num_mats = NUMELEM(materials);
	hr->tex_list = textures; hr->num_texs = NUMELEM(textures);
	hr->ls_list = lights; hr->num_lss = NUMELEM(lights);
	hr->mv_list = matrices; hr->num_mvs = NUMELEM(matrices);
	hr->alternate_mv_list = alternates; hr->num_alternate_mvs = NUMELEM(alternates);
	hikaru_mesh_t meshes[2] = {0};
	meshes[0].num_instances = meshes[1].num_instances = 2;
	meshes[0].alternate_mv_index = meshes[1].alternate_mv_index = ~0u;
	meshes[1].vp_index = meshes[1].mat_index = meshes[1].tex_index = meshes[1].ls_index = 1;
	meshes[1].mv_index = 1;
	sorted_triangle_ref_t first = {.mesh = &meshes[0]}, next = {.mesh = &meshes[1]};
	int failure = 0;
#define CHECK_BATCH(expected_) do { \
	if (same_triangle_draw_state(hr, &first, &next) != (expected_)) { \
		failure = __LINE__; goto cleanup; } \
} while (0)
	CHECK_BATCH(true); /* Distinct snapshots with identical values. */
	materials[1].diffuse[0] = 255; CHECK_BATCH(true); materials[1] = materials[0];
	lights[1].set = 1; CHECK_BATCH(true); lights[1] = lights[0];
	lights[0].mask = lights[1].mask = 14;
	lights[0].lights[0].has_direction = lights[1].lights[0].has_direction = 1;
	lights[1].lights[1].has_position = lights[1].lights[1].has_direction = 1;
	lights[1].lights[1].has_specular = 1;
	lights[1].lights[1].attenuation[1] = 1;
	CHECK_BATCH(true); /* A masked slot changes neither shader nor draw state. */
	if (get_glsl_variant(hr, &meshes[0], true).full != get_glsl_variant(hr, &meshes[1], true).full) {
		failure = __LINE__; goto cleanup;
	}
	lights[1].lights[0].diffuse[0] = 1; CHECK_BATCH(false); lights[1].lights[0] = lights[0].lights[0];
	meshes[1].has_two_sided_lighting = true; CHECK_BATCH(false);
	lights[0].mask = lights[1].mask = 15; CHECK_BATCH(true);
	meshes[1].has_two_sided_lighting = false;
	memset(lights, 0, sizeof(lights));
	textures[1]._2C1 ^= 1u << 14; CHECK_BATCH(true); textures[1] = textures[0];
	viewports[1].clip.r = 1; CHECK_BATCH(false); viewports[1] = viewports[0];
	materials[1].blending_mode = 2; CHECK_BATCH(false); materials[1] = materials[0];
	textures[1].wrapu = 1; CHECK_BATCH(false); textures[1] = textures[0];
	lights[1].mask = 1; CHECK_BATCH(false); lights[1] = lights[0];
	materials[0].shading_mode = materials[1].shading_mode = 0;
	lights[1].mask = 1; CHECK_BATCH(true); lights[1] = lights[0];
	materials[0].shading_mode = materials[1].shading_mode = 1;
	meshes[1].pattern = 1; CHECK_BATCH(false); meshes[1].pattern = 0;
	meshes[1].has_two_sided_lighting = true; CHECK_BATCH(false); meshes[1].has_two_sided_lighting = false;
	meshes[1].depth_bias = 1; CHECK_BATCH(false); meshes[1].depth_bias = 0;
	meshes[1].depth_bias = 4096; CHECK_BATCH(true); meshes[1].depth_bias = 0;
	/* The family selector bit only splits draws while families are active. */
	meshes[1].depth_bias = 1024; CHECK_BATCH(true);
	hr->families.active = true; CHECK_BATCH(false); hr->families.active = false;
	meshes[1].depth_bias = 0;
	meshes[1].depth_bias = -2048; CHECK_BATCH(true); meshes[1].depth_bias = 0;
	/* Captured alpha_thresh is not a draw input; pass_alpha_ref is global. */
	meshes[1].alpha_thresh[1] = 1; CHECK_BATCH(true); meshes[1].alpha_thresh[1] = 0;
	next.instance = 1; CHECK_BATCH(true);
	matrices[2].mtx[3][0] = 1; CHECK_BATCH(false); matrices[2] = matrices[0];
	meshes[1].alternate_mv_index = 1; CHECK_BATCH(true);
	alternates[1].mtx[3][1] = 1; CHECK_BATCH(false); alternates[1] = alternates[0];
	meshes[1].mv_index = hr->num_mvs; CHECK_BATCH(false); meshes[1].mv_index = 1;
	meshes[1].alternate_mv_index = hr->num_alternate_mvs; CHECK_BATCH(false);
	meshes[1].alternate_mv_index = ~0u;
	meshes[1].vp_index = hr->num_vps; CHECK_BATCH(false); meshes[1].vp_index = 1;
	meshes[1].mv_index = ~0u; CHECK_BATCH(false);
	meshes[0].mv_index = ~0u; CHECK_BATCH(true);
	/* Shading-palette records: a shading change is a new record, while the
	 * pipeline key may span shading modes when shading is ignored. */
	materials[1].shading_mode = 2;
	if (same_triangle_shading(hr, &first, &next)) { failure = __LINE__; goto cleanup; }
	if (!same_triangle_pipeline(hr, false, true, &first, &next)) { failure = __LINE__; goto cleanup; }
	if (same_triangle_pipeline(hr, false, false, &first, &next)) { failure = __LINE__; goto cleanup; }
	materials[1].shading_mode = materials[0].shading_mode;
	/* Texture-palette records: a new texhead, wrap or mode is a new record,
	 * while the pipeline key may span texheads when textures are ignored. */
	if (!same_triangle_texture(hr, &first, &next)) { failure = __LINE__; goto cleanup; }
	textures[1].slotx = 1;
	if (same_triangle_texture(hr, &first, &next)) { failure = __LINE__; goto cleanup; }
	if (!same_triangle_pipeline(hr, true, false, &first, &next)) { failure = __LINE__; goto cleanup; }
	if (same_triangle_pipeline(hr, false, false, &first, &next)) { failure = __LINE__; goto cleanup; }
	textures[1] = textures[0]; textures[1].wrapu = 1;
	if (same_triangle_texture(hr, &first, &next)) { failure = __LINE__; goto cleanup; }
	textures[1] = textures[0]; textures[1]._2C1 = 1u << 29;
	if (same_triangle_texture(hr, &first, &next)) { failure = __LINE__; goto cleanup; }
	textures[1] = textures[0];
cleanup:
#undef CHECK_BATCH
	free(hr);
	return failure;
}
#endif

/* Palette metadata is optional: allocation failure keeps the existing sorted
 * draws, rather than dropping sorting or making the optimisation unbounded. */
static bool
reserve_triangle_palette(hikaru_renderer_t *hr)
{
	if (hr->triangle_replay.palette_capacity >= hr->triangle_replay.refs_capacity) return true;
	const size_t capacity = hr->triangle_replay.refs_capacity;
	uint8_t *states = realloc(hr->triangle_replay.draw_states, capacity * 3);
	if (!states) return false;
	hr->triangle_replay.draw_states = states;
	size_t *ends = realloc(hr->triangle_replay.run_ends, capacity * sizeof(*ends));
	if (!ends) return false;
	hr->triangle_replay.run_ends = ends;
	hr->triangle_replay.palette_capacity = capacity;
	return true;
}

static void build_triangle_palette_runs(hikaru_renderer_t *hr, const sorted_triangle_ref_t *refs, size_t count, bool texture_palette)
{
	for (size_t first = 0; first < count;) {
		const sorted_triangle_ref_t *states[NUMELEM(hr->triangle_replay.depths)];
		unsigned used = 1;
		states[0] = &refs[first];
		memset(&hr->triangle_replay.draw_states[first * 3], 0, 3);
		size_t end = first + 1;
		while (end < count && same_triangle_pipeline(hr, texture_palette, texture_palette, &refs[first], &refs[end])) {
			unsigned state = 0;
			while (state < used && !(same_triangle_transform(hr, states[state], &refs[end]) && (!texture_palette || (same_triangle_texture(hr, states[state], &refs[end]) && same_triangle_shading(hr, states[state], &refs[end]))))) ++state;
			if (state == used) {
				if (used == NUMELEM(states)) break;
				if (texture_palette && triangle_texture_conflict(hr, states, used, &refs[end])) break;
				states[used++] = &refs[end];
			}
			memset(&hr->triangle_replay.draw_states[end * 3], (int)state, 3);
			++end;
		}
		hr->triangle_replay.run_ends[first] = end;
		first = end;
	}
}

static void
load_triangle_palette(hikaru_renderer_t *hr, const sorted_triangle_ref_t *refs, size_t first, size_t end)
{
	uint32_t loaded = 0;
	hr->triangle_replay.palette_count = 0;
	hr->triangle_replay.matrix_usage = 0;
	for (size_t i = first; i < end; ++i) {
		const unsigned usage = refs[i].mesh->matrix_usage & 3u;
		hr->triangle_replay.matrix_usage |= usage ? usage : 3u;
		const unsigned state = hr->triangle_replay.draw_states[i * 3];
		VK_ASSERT(state < NUMELEM(hr->triangle_replay.depths));
		if (loaded & (1u << state)) continue;
		loaded |= 1u << state;
		const hikaru_modelview_t *primary, *alternate;
		if (!mesh_modelviews(hr, refs[i].mesh, refs[i].instance, &primary, &alternate))
			VK_ABORT("invalid Hikaru palette modelview reference");
		memcpy(hr->triangle_replay.modelviews[state], primary->mtx, sizeof(primary->mtx));
		memcpy(hr->triangle_replay.alternate_modelviews[state], alternate->mtx, sizeof(alternate->mtx));
		hr->triangle_replay.depths[state][0] = mesh_depth_scale(refs[i].mesh->depth_bias);
		hr->triangle_replay.depths[state][1] = hr->families.active || hr->families.depth[0]
			? mesh_sort_scale(refs[i].mesh->depth_bias) : 0.0f;
		hr->triangle_replay.shading_modes[state] = refs[i].mesh->mat_index < hr->num_mats &&
			!hr->debug.flags[HR_DEBUG_NO_LIGHTING] ?
			(int)hr->mat_list[refs[i].mesh->mat_index].shading_mode : 0;
		if (state + 1 > hr->triangle_replay.palette_count) hr->triangle_replay.palette_count = state + 1;
		const hikaru_mesh_t *record_mesh = refs[i].mesh;
		if (record_mesh->mat_index < hr->num_mats && record_mesh->tex_index < hr->num_texs) {
			static const int modes[8] = {0, 1, 2, 0, 3, 4, 0, 0};
			const hikaru_texhead_t *head = &hr->tex_list[record_mesh->tex_index];
			hr->triangle_replay.texture_heads[state] = head;
			hr->triangle_replay.texture_modes[state] = modes[head->_2C1 >> 29];
			hr->triangle_replay.textures[state] = hr->mat_list[record_mesh->mat_index].has_texture &&
				!hr->debug.flags[HR_DEBUG_NO_TEXTURES] ? get_texture(hr, (hikaru_texhead_t *)head) : NULL;
			hr->triangle_replay.texture_ids[state] = hr->triangle_replay.textures[state] ?
				hr->triangle_replay.textures[state]->id : 0;
		} else {
			hr->triangle_replay.texture_heads[state] = NULL;
			hr->triangle_replay.textures[state] = NULL;
			hr->triangle_replay.texture_ids[state] = 0;
			hr->triangle_replay.texture_modes[state] = 0;
		}
	}
}

static bool
draw_sorted_translucent_triangles(hikaru_renderer_t *hr, unsigned vpi,
	                             hikaru_mesh_t *meshes, unsigned num)
{
	size_t total = 0;
	for (unsigned m = 0; m < num; ++m) {
		if (!meshes[m].num_tris || !meshes[m].num_instances) continue;
		if (!meshes[m].cpu_vertices) return false;
		unsigned instances = hr->debug.flags[HR_DEBUG_NO_INSTANCING]
			? 1u : meshes[m].num_instances;
		if (meshes[m].num_tris && instances > (SIZE_MAX - total) / meshes[m].num_tris)
			return false;
		total += (size_t)meshes[m].num_tris * instances;
	}
	if (!total) return true;
	/* Both the GL draw offsets and the retained upload must represent the
	 * complete sorted stream without narrowing or allocation overflow. */
	const size_t max_triangles = MIN2((size_t)INT_MAX / 3,
	    (size_t)PTRDIFF_MAX / (3 * sizeof(*hr->triangle_replay.batch)));
	if (total > max_triangles)
		return false;
	if (hr->triangle_replay.refs_capacity < total) {
		size_t grown = hr->triangle_replay.refs_capacity ? hr->triangle_replay.refs_capacity : 1024;
		while (grown < total) grown = grown > max_triangles / 2 ? total : grown * 2;
		void *resized = realloc(hr->triangle_replay.refs, grown * sizeof(sorted_triangle_ref_t));
		if (!resized) return false;
		hr->triangle_replay.refs = resized;
		resized = realloc(hr->triangle_replay.refs_tmp, grown * sizeof(sorted_triangle_ref_t));
		if (!resized) return false;
		hr->triangle_replay.refs_tmp = resized;
		resized = realloc(hr->triangle_replay.batch, grown * 3 * sizeof(*hr->triangle_replay.batch));
		if (!resized) return false;
		hr->triangle_replay.batch = resized;
		hr->triangle_replay.refs_capacity = grown;
	}
	sorted_triangle_ref_t *refs = (sorted_triangle_ref_t *)hr->triangle_replay.refs;
	size_t at = 0;
	for (unsigned m = 0; m < num; ++m) {
		hikaru_mesh_t *mesh = &meshes[m];
		if (!mesh->num_tris || !mesh->num_instances) continue;
		unsigned begin = 0, end = mesh->num_instances;
		if (hr->debug.flags[HR_DEBUG_NO_INSTANCING]) {
			begin = end = MIN2(hr->debug.flags[HR_DEBUG_SELECT_INSTANCE], mesh->num_instances - 1);
			++end;
		}
		for (unsigned instance = begin; instance < end; ++instance)
			for (unsigned triangle = 0; triangle < mesh->num_tris; ++triangle) {
				refs[at].mesh = mesh;
				refs[at].triangle = triangle;
				refs[at].instance = instance;
				refs[at].depth = triangle_view_depth(hr, mesh, instance, triangle);
				++at;
			}
	}
	refs = stable_sort_triangle_refs(refs, (sorted_triangle_ref_t *)hr->triangle_replay.refs_tmp, at);
	/* Preserve the stable triangle sequence in one upload. Replacing the VBO
	 * for every material run serializes driver allocation and submission. */
	for (size_t n = 0; n < at; ++n)
		memcpy(&hr->triangle_replay.batch[n * 3],
		       &refs[n].mesh->cpu_vertices[refs[n].triangle * 3],
		       3 * sizeof(*hr->triangle_replay.batch));
	if (!hr->triangle_replay.vao) glGenVertexArrays(1, &hr->triangle_replay.vao);
	if (!hr->triangle_replay.vbo) glGenBuffers(1, &hr->triangle_replay.vbo);
	GLuint scratch_vao = hr->triangle_replay.vao, scratch_vbo = hr->triangle_replay.vbo;
	if (!scratch_vao || !scratch_vbo) return false;
	glBindVertexArray(scratch_vao);
	glBindBuffer(GL_ARRAY_BUFFER, scratch_vbo);
	glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(at * 3 * sizeof(*hr->triangle_replay.batch)),
	             hr->triangle_replay.batch, GL_DYNAMIC_DRAW);
	bool palette = hikaru_graphics_supports_draw_palette() && !hr->families.depth_pass;
#ifdef HIKARU_VENDOR_TESTING
	if (separate_triangle_meshes || disable_triangle_palette) palette = false;
#endif
	if (palette && !reserve_triangle_palette(hr)) palette = false;
	if (palette && !hr->triangle_replay.state_vbo) glGenBuffers(1, &hr->triangle_replay.state_vbo);
	if (palette && !hr->triangle_replay.state_vbo) palette = false;
	bool texture_palette = palette && texture_palette_supported();
	if (palette) {
		build_triangle_palette_runs(hr, refs, at, texture_palette);
		hikaru_graphics_bind_draw_palette(hr->triangle_replay.state_vbo);

		glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(at * 3), hr->triangle_replay.draw_states, GL_DYNAMIC_DRAW);
	} else {
		hikaru_graphics_bind_draw_palette(0);
	}
	glBindBuffer(GL_ARRAY_BUFFER, scratch_vbo);
	GLuint bound_vao = scratch_vao;
	hr->triangle_replay.enabled = true;
	hr->triangle_replay.program = 0;
	hr->triangle_replay.matrix_usage = 3;
	hr->triangle_replay.palette_enabled = palette;
		hr->triangle_replay.texture_palette_enabled = texture_palette;
	hr->triangle_replay.shading_palette_enabled = texture_palette;
	hr->triangle_replay.vao = scratch_vao;
	hr->triangle_replay.vbo = scratch_vbo;
	hr->triangle_replay.configured = false;
	hr->triangle_replay.auxiliary_textures_valid = false;
	hr->triangle_replay.texture_binding_valid = false;
	hr->triangle_replay.texture_bindings_valid = false;
	hr->triangle_replay.blend_function_valid = false;
	hr->triangle_replay.viewport_valid = false;
	for (size_t i = 0; i < at;) {
		const sorted_triangle_ref_t *first = &refs[i];
		size_t end = i + 1;
		if (palette) {
			end = hr->triangle_replay.run_ends[i];
			load_triangle_palette(hr, refs, i, end);
		} else {
			while (end < at) {
#ifdef HIKARU_VENDOR_TESTING
				if (separate_triangle_meshes &&
				    (refs[end].mesh != first->mesh || refs[end].instance != first->instance)) break;
#endif
				if (!same_triangle_draw_state(hr, first, &refs[end])) break;
				++end;
			}
		}
		const unsigned count = (unsigned)(end - i);
		/* Single-record draws use the scalar program: indirect array access
		 * costs more on some GL drivers than keeping this cached variant. */
		hr->triangle_replay.palette_enabled = palette && hr->triangle_replay.palette_count > 1;
		hr->triangle_replay.texture_palette_enabled = texture_palette && hr->triangle_replay.palette_enabled;
		hr->triangle_replay.shading_palette_enabled = hr->triangle_replay.texture_palette_enabled;
		hr->triangle_replay.mesh = first->mesh;
		hr->triangle_replay.instance = first->instance;
		hr->triangle_replay.first = (unsigned)i;
		hr->triangle_replay.count = count;
#ifdef HIKARU_VENDOR_TESTING
		if (separate_triangle_meshes) {
			/* The differential oracle also restores the former per-run state
			 * setup, so binding/uniform reuse is covered by the pixel comparison. */
			hr->triangle_replay.auxiliary_textures_valid = false;
			hr->triangle_replay.texture_binding_valid = false;
			hr->triangle_replay.blend_function_valid = false;
			hr->triangle_replay.viewport_valid = false;
			hr->triangle_replay.program = 0;
			for (unsigned slot = 0; slot < num_programs; ++slot)
				program_cache[slot].uniforms.family_valid = false;
		}
#endif
		draw_mesh(hr, first->mesh, HIKARU_POLYTYPE_TRANSLUCENT,
		          &bound_vao);
#ifdef HIKARU_VENDOR_TESTING
		++triangle_draw_runs;
#endif
		i = end;
	}
	hr->triangle_replay.enabled = false;
	hr->triangle_replay.program = 0;
	hr->triangle_replay.matrix_usage = 0;
	hr->triangle_replay.palette_enabled = false;
	/* Only the GL texture palette binds these sampler units. Native backends
	 * have no GL entry points and must not enter its cleanup path. */
	if (texture_palette)
		for (unsigned unit = 0; unit < HIKARU_DRAW_PALETTE_SIZE; ++unit)
			glBindSampler(4 + unit, 0);
	hr->triangle_replay.texture_palette_enabled = false;
	hr->triangle_replay.shading_palette_enabled = false;
	hr->triangle_replay.mesh = NULL;
	hr->triangle_replay.count = 0;
	hr->triangle_replay.first = 0;
	hr->triangle_replay.configured = false;
	hr->triangle_replay.auxiliary_textures_valid = false;
	hr->triangle_replay.texture_binding_valid = false;
	hr->triangle_replay.blend_function_valid = false;
	hr->triangle_replay.viewport_valid = false;
	glBindVertexArray(0);
	/* Scratch objects and sort buffers stay in triangle_replay. */
	(void)vpi;
	return true;
}

static bool
draw_sorted_translucent_strips(hikaru_renderer_t *hr, hikaru_mesh_t *meshes, unsigned num)
{
	size_t total = 0;
	for (unsigned m = 0; m < num; ++m) {
		if (!meshes[m].num_tris || !meshes[m].num_instances) continue;
		if (!meshes[m].cpu_vertices) return false;
		unsigned instances = hr->debug.flags[HR_DEBUG_NO_INSTANCING] ? 1u : meshes[m].num_instances;
		if (instances > SIZE_MAX - total) return false;
		total += instances;
	}
	if (!total) return true;
	sorted_strip_ref_t *refs = malloc(total * sizeof(*refs));
	if (!refs) return false;
	size_t at = 0;
	for (unsigned m = 0; m < num; ++m) {
		hikaru_mesh_t *mesh = &meshes[m];
		if (!mesh->num_tris || !mesh->num_instances) continue;
		unsigned begin = 0, end = mesh->num_instances;
		if (hr->debug.flags[HR_DEBUG_NO_INSTANCING]) {
			begin = MIN2(hr->debug.flags[HR_DEBUG_SELECT_INSTANCE], mesh->num_instances - 1);
			end = begin + 1;
		}
		for (unsigned instance = begin; instance < end; ++instance) {
			float depth = 0.0f;
			for (unsigned t = 0; t < mesh->num_tris; ++t)
				depth += triangle_view_depth(hr, mesh, instance, t);
			refs[at++] = (sorted_strip_ref_t){mesh, instance,
				mesh->num_tris ? depth / mesh->num_tris : 0.0f};
		}
	}
	qsort(refs, at, sizeof(*refs), compare_sorted_strip_ref);
	GLuint bound_vao = 0;
	hr->strip_replay.enabled = true;
	for (size_t i = 0; i < at; ++i) {
		hr->strip_replay.mesh = refs[i].mesh;
		hr->strip_replay.instance = refs[i].instance;
		draw_mesh(hr, refs[i].mesh, HIKARU_POLYTYPE_TRANSLUCENT,
		          &bound_vao);
	}
	hr->strip_replay.enabled = false;
	hr->strip_replay.mesh = NULL;
	glBindVertexArray(0);
	free(refs);
	return true;
}

#ifdef HIKARU_VENDOR_TESTING
#include "tests/material_pixels.h"
/* Render a flat region through the real material copy, vertex layout and
 * shader variant cache. The caller owns expected colors from captured cases. */
static int test_material_pixels(uint32_t flags,
                                             const uint8_t diffuse[3],
                                             const uint8_t ambient[3],
                                             const uint8_t texel[4], uint8_t pixel[4], float *depth_pixel, unsigned options,
                                             const uint16_t prelit[3], bool has_prelit, uint32_t texture_head_raw, const hikaru_material_pixel_case_t *test)
{
    hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
    hikaru_gpu_t *gpu = calloc(1, sizeof(*gpu));
    GLuint fbo = 0, target = 0, texture = 0, depth_target = 0, vao = 0, vbo = 0;
    int ok = 0;
    if (!hr || !gpu) goto cleanup;
    hr->gpu = gpu;
    hr->debug.flags[HR_DEBUG_FOG] = !!(options & 1u);
    hikaru_viewport_t viewport = {0};
    viewport.depth.q_enabled = !(options & 4u);
    viewport.clip.r = 640; viewport.clip.t = 480;
    viewport.clip.f = 1280; viewport.clip.n = 0.1f;
    viewport.offset.x = 320; viewport.offset.y = 240;
    viewport.depth.density = (options & 16u) ? 0.0f : 1.0f;
    viewport.depth.bias = (options & 8u) ? 0.2f : 0.1f;
    viewport.depth.mask[0] = 64; viewport.depth.mask[1] = 128; viewport.depth.mask[2] = 192;
    hr->base.internal_width = hr->base.internal_height = 8;
    hr->vp_list = &viewport; hr->num_vps = 1;
    hikaru_material_t *material = &MAT.scratch;
    material->_881 = flags;
    memcpy(material->diffuse, diffuse, 3);
    memcpy(material->ambient, ambient, 3);
    if (!prelit) for (unsigned c = 0; c < 3; ++c) material->unknown[c] = 255;
    if (prelit && has_prelit) {
        memcpy(material->unknown, prelit, sizeof(material->unknown));
        material->has_691 = has_prelit;
    }
    POLY.type = test ? test->polytype : HIKARU_POLYTYPE_OPAQUE;
    POLY.alpha = test ? test->polygon_alpha / 255.0f : 1.0f;
    material->blending_mode = test ? test->blend_mode : 0;
    hikaru_texhead_t texture_head = {0};
    texture_head._2C1 = test ? test->texture_head : texture_head_raw;
    hr->tex_list = &texture_head; hr->num_texs = 1;
    hikaru_lightset_t lights = {0};
    lights.mask = 0xf;
    if (options & 2u) {
        lights.mask = 0xe;
        for (unsigned i = 0; i < 4; ++i) lights.lights[i].has_direction = 1;
        lights.lights[0].attenuation[0] = lights.lights[0].attenuation[1] = 1;
        if (!prelit) {
            lights.lights[0].has_specular = 1;
            material->specular[0] = material->specular[1] = material->specular[2] = 255;
            material->specular[3] = 1;
        }
    }
    hikaru_mesh_t mesh = {0};
    mesh.pattern = test ? test->pattern : 0;
    hr->mat_list = material; hr->num_mats = 1;
    hr->ls_list = &lights; hr->num_lss = 1;
    hr->meshes.variant.full = ~0ULL;

    glGenTextures(1, &target); glBindTexture(GL_TEXTURE_2D, target);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    if (depth_pixel) {
        glGenTextures(1, &depth_target); glBindTexture(GL_TEXTURE_2D, depth_target);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 8, 8, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth_target, 0);
    }
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) goto cleanup;
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &texture); glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    hikaru_vertex_body_t vertices[3] = {{0}};
    const float positions[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
    for (unsigned i = 0; i < 3; ++i) {
        hikaru_vertex_t src = {0}, dst = {0};
        src.info.alpha = test ? test->vertex_alpha : 255;
        copy_colors(hr, &dst, &src);
        vertices[i] = dst.body;
        vertices[i].position[0] = positions[i][0];
        vertices[i].position[1] = positions[i][1];
        vertices[i].position[2] = -0.5f;
        vertices[i].normal[2] = 1;
        vertices[i].texcoords[0] = vertices[i].texcoords[1] = 0.5f;
    }
    glGenVertexArrays(1, &vao); glBindVertexArray(vao);
    glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    VAP(0, 3, GL_FLOAT, position, GL_FALSE);
    VAP(1, 3, GL_FLOAT, normal, GL_FALSE);
    VAP(2, 3, GL_UNSIGNED_BYTE, diffuse, GL_TRUE);
    VAP(3, 3, GL_UNSIGNED_BYTE, ambient, GL_TRUE);
    VAP(4, 4, GL_UNSIGNED_BYTE, specular, GL_TRUE);
    VAP(5, 3, GL_UNSIGNED_SHORT, unknown, GL_TRUE);
    VAP(6, 2, GL_FLOAT, texcoords, GL_FALSE);
    VAP(7, 1, GL_UNSIGNED_BYTE, alpha, GL_TRUE);
    VAP(8, 1, GL_UNSIGNED_BYTE, matrix_select, GL_FALSE);
    upload_glsl_program(hr, &mesh, true);
    upload_viewport(hr, &mesh);
    if (hr->meshes.variant.has_pattern) glUniform1f(hr->meshes.locs.u_pattern, pattern_bits(mesh.pattern));
    GLfloat projection[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    /* Distinct eye and clip depths catch fog accidentally using projected depth. */
    if (options & 1u) { projection[10] = -1; projection[14] = -0.5f; }
    const GLfloat identity4[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    const GLfloat identity3[9] = {1,0,0, 0,1,0, 0,0,1};
    glUniformMatrix4fv(hr->meshes.locs.u_projection, 1, GL_FALSE, projection);
    glUniformMatrix4fv(hr->meshes.locs.u_modelview, 1, GL_FALSE, identity4);
    glUniformMatrix4fv(hr->meshes.locs.u_modelview_alternate, 1, GL_FALSE, identity4);
    glUniformMatrix3fv(hr->meshes.locs.u_normal, 1, GL_FALSE, identity3);
    glUniformMatrix3fv(hr->meshes.locs.u_normal_alternate, 1, GL_FALSE, identity3);
    glUniform1i(hr->meshes.locs.u_texture, 0);
    if (options & 2u) {
        glUniform3f(hr->meshes.locs.u_ambient, 1, 1, 1);
        glUniform3f(hr->meshes.locs.u_lights[0].direction, 0, 0, 1);
        glUniform3f(hr->meshes.locs.u_lights[0].diffuse, 0, 0, 0);
        glUniform3f(hr->meshes.locs.u_lights[0].specular, 0.25f, 0.25f, 0.25f);
        glUniform2f(hr->meshes.locs.u_lights[0].extents, 1, 1);
    }
    glViewport(0, 0, 8, 8);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST);
    if (test && test->blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    apply_material_blend(hr, POLY.type, material);
    /* Unblended probes inspect the material output before RGB weighting. */
    if (test && !test->blend) glUniform1f(hr->meshes.locs.u_weigh_by_alpha, 0);
    if ((!test && !depth_pixel) || (test && test->raw_material))
        glUniform1f(hr->meshes.locs.u_force_coverage, 0);
    glUniform1f(hr->meshes.locs.u_alpha_ref, 0.0f);
    glUniform3f(hr->meshes.locs.u_ambient, 1, 1, 1);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (test) glClearColor(test->background[0], test->background[1], test->background[2], test->background[3]);
    else glClearColor(1, 0, 1, 1);
    if (depth_pixel) {
        glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS); glDepthMask(GL_TRUE);
        vk_renderer_depth_range(0, 1); vk_renderer_clear_depth(1);
    }
    glClear(GL_COLOR_BUFFER_BIT | (depth_pixel ? GL_DEPTH_BUFFER_BIT : 0));
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (depth_pixel) {
        /* An opaque object farther away must be visible through alpha-zero
         * cutouts. Reuse the same production variant and vertex copy path. */
        const uint8_t background[3] = {17, 34, 51};
        const uint8_t white[4] = {255, 255, 255, 255};
        memcpy(material->diffuse, background, 3);
        memcpy(material->ambient, background, 3);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, white);
        for (unsigned i = 0; i < 3; ++i) {
            hikaru_vertex_t src = {0}, dst = {0};
            src.info.alpha = 255;
            copy_colors(hr, &dst, &src);
            vertices[i].position[2] = -1.0f;
            memcpy(vertices[i].diffuse, dst.body.diffuse, 3);
            memcpy(vertices[i].ambient, dst.body.ambient, 3);
            if (options & 2u) memset(vertices[i].specular, 0, 3);
        }
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(vertices), vertices);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glReadPixels(4, 4, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, depth_pixel);
    }
    if (test && test->coverage_pixels)
        glReadPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, test->coverage_pixels);
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    ok = glGetError() == GL_NO_ERROR;
cleanup:
    glDeleteBuffers(1, &vbo); glDeleteVertexArrays(1, &vao);
    glDeleteFramebuffers(1, &fbo); glDeleteTextures(1, &target); glDeleteTextures(1, &texture);
    glDeleteTextures(1, &depth_target);
    /* This fixture overrides cached uniforms directly on a shared program. */
    if (hr && hr->meshes.cache_slot < num_programs &&
        program_cache[hr->meshes.cache_slot].program == hr->meshes.program)
        memset(&program_cache[hr->meshes.cache_slot].uniforms, 0,
               sizeof(program_cache[hr->meshes.cache_slot].uniforms));
    free(gpu); free(hr);
    return ok;
}
int hikaru_vendor_test_material_case_pixels(const hikaru_material_pixel_case_t *test, uint8_t pixel[4])
{
    return test_material_pixels(test->flags, test->diffuse, test->color1, test->texel,
                               pixel, NULL, 0, test->color691, true, 0, test);
}
int hikaru_vendor_test_prelit_material_pixels(uint32_t flags, const uint16_t prelit[3],
                                             bool has_prelit, const uint8_t diffuse[3],
                                             const uint8_t ambient[3], const uint8_t texel[4], uint8_t pixel[4], uint32_t texture_head)
{
    return test_material_pixels(flags, diffuse, ambient, texel, pixel, NULL, 2u, prelit, has_prelit, texture_head, NULL);
}
int hikaru_vendor_test_unlit_material_pixels(uint32_t flags,
                                             const uint8_t diffuse[3],
                                             const uint8_t ambient[3],
                                             const uint8_t texel[4], uint8_t pixel[4], uint32_t texture_head)
{
    return test_material_pixels(flags, diffuse, ambient, texel, pixel, NULL, 0, NULL, false, texture_head, NULL);
}
int hikaru_vendor_test_material_depth_pixels(uint32_t flags,
                                             const uint8_t diffuse[3],
                                             const uint8_t ambient[3],
                                             const uint8_t texel[4], uint8_t pixel[4], float *depth, uint32_t texture_head)
{
    return test_material_pixels(flags, diffuse, ambient, texel, pixel, depth, 0, NULL, false, texture_head, NULL);
}
int hikaru_vendor_test_material_fog_depth_pixels(uint32_t flags,
                                             const uint8_t diffuse[3],
                                             const uint8_t ambient[3],
                                             const uint8_t texel[4], uint8_t pixel[4], float *depth,
                                             unsigned options, uint32_t texture_head)
{
    return test_material_pixels(flags, diffuse, ambient, texel, pixel, depth, options, NULL, false, texture_head, NULL);
}
#endif

#undef OFFSET

static void
upload_vertex_data (hikaru_renderer_t *hr, hikaru_mesh_t *mesh, unsigned polytype)
{
	VK_ASSERT (mesh);

	mesh->num_tris = hr->push.num_tris;
	mesh->matrix_usage = 0;
	for (unsigned v = 0; v < mesh->num_tris * 3 && mesh->matrix_usage != 3; ++v)
		mesh->matrix_usage |= (uint8_t)(1u << (hr->push.all[v].matrix_select & 1u));
	size_t bytes = sizeof(hikaru_vertex_body_t) * (size_t)mesh->num_tris * 3;
	free(mesh->cpu_vertices);
	mesh->cpu_vertices = NULL;
	mesh->vertex_chunk = mesh->first_vertex = 0;
	if (bytes && bytes <= VERTEX_CHUNK_SIZE) {
		for (unsigned i = 0; i < VERTEX_CHUNK_COUNT; ++i) {
			if (hr->vertex_chunks[i].used > VERTEX_CHUNK_SIZE - bytes)
				continue;
			if (!hr->vertex_chunks[i].data)
				hr->vertex_chunks[i].data = malloc (VERTEX_CHUNK_SIZE);
			if (!hr->vertex_chunks[i].data)
				break;
			memcpy (hr->vertex_chunks[i].data + hr->vertex_chunks[i].used, hr->push.all, bytes);
			mesh->vertex_chunk = i + 1;
			mesh->first_vertex = hr->vertex_chunks[i].used / sizeof(hikaru_vertex_body_t);
			hr->vertex_chunks[i].used += bytes;
			break;
		}
	}

	/* Chunk-backed opaque/punch-through/background meshes need no duplicate
	 * CPU allocation. Keep all translucent vertices for sorting-mode changes,
	 * and retain the independent CPU fallback when no chunk is available. */
	if (bytes && (!mesh->vertex_chunk || polytype == HIKARU_POLYTYPE_TRANSLUCENT)) {
		mesh->cpu_vertices = malloc(bytes);
		if (hr->capture_only && !mesh->cpu_vertices)
			VK_ABORT("Hikaru captured vertex allocation failed");
		if (mesh->cpu_vertices) memcpy(mesh->cpu_vertices, hr->push.all, bytes);
	}
	if (mesh->vertex_chunk || hr->capture_only) return;

	/* Generate the VAO if required. */
	if (!hr->meshes.vao) {
		glGenVertexArrays (1, &hr->meshes.vao);
		VK_ASSERT_NO_GL_ERROR ();
	}

	/* Bind the VAO. */
	glBindVertexArray (hr->meshes.vao);
	VK_ASSERT_NO_GL_ERROR ();

	/* Generate the mesh VBO. */
	glGenBuffers (1, &mesh->vbo);

	/* Upload the vertex data to the VBO. */
	glBindBuffer (GL_ARRAY_BUFFER, mesh->vbo);
	glBufferData (GL_ARRAY_BUFFER,
	              sizeof (hikaru_vertex_body_t) * mesh->num_tris * 3,
	              (const GLvoid *) hr->push.all, GL_DYNAMIC_DRAW);
	VK_ASSERT_NO_GL_ERROR ();
}

void
hikaru_renderer_begin_mesh (vk_renderer_t *rend, uint32_t addr,
                            bool is_static)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *) rend;
	hikaru_gpu_t *gpu = hr->gpu;
	unsigned vp_index = VP0.depth.func;
	unsigned polytype = POLY.type;
	unsigned mesh_index;
	hikaru_mesh_t *mesh;

	VK_ASSERT (hr);
	VK_ASSERT (!hr->meshes.current);
	VK_ASSERT (vp_index < 8 && polytype < 8);
	mesh_index = hr->num_meshes[vp_index][polytype];

	if (hr->debug.flags[HR_DEBUG_NO_3D])
		return;

	/* Create a new mesh. */
	VK_ASSERT (mesh_index < MAX_MESHES);
	if (hr->capture_only && mesh_index == hr->capacity_meshes[vp_index][polytype]) {
		/* A packet allocates only buckets actually used by the guest, rather
		 * than multiplying the serial renderer's full mesh arena by two. */
		uint32_t capacity = hr->capacity_meshes[vp_index][polytype];
		uint32_t grown = capacity ? MIN2(capacity * 2, MAX_MESHES) : 64;
		void *meshes = realloc(hr->mesh_list[vp_index][polytype], grown * sizeof(*mesh));
		if (!meshes) VK_ABORT("Hikaru captured mesh allocation failed");
		hr->mesh_list[vp_index][polytype] = meshes;
		hr->capacity_meshes[vp_index][polytype] = grown;
	}
	mesh = &hr->mesh_list[vp_index][polytype][mesh_index++];

	hr->num_meshes[vp_index][polytype] = mesh_index;

	/* Make the mesh current and set the rendering state. */
	hr->meshes.current = mesh;
	update_and_set_rendstate (hr, mesh);
	mesh->addr[0] = addr;
	mesh->pattern = gpu->state.pattern;

	/* The last vertices stay and take the new state: a strip goes on
	 * through a recall (seen in the BOOTROM colour bars). Dropping
	 * them tore segmented character strips. */
	if (hr->push.num_verts > 3)
		hr->push.num_verts = 3;
	for (unsigned kept = 0; kept < hr->push.num_verts; ++kept)
		copy_colors (hr, &hr->push.tmp[kept], &hr->push.tmp[kept]);
	hr->push.num_tris = 0;
}

void
hikaru_renderer_end_mesh (vk_renderer_t *rend, uint32_t addr)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *) rend;

	VK_ASSERT (hr);

	if (hr->debug.flags[HR_DEBUG_NO_3D])
		return;

	VK_ASSERT (hr->meshes.current);

	/* CP state-changing commands close the mesh before changing POLY.type. */
	upload_vertex_data (hr, hr->meshes.current, hr->gpu->state.poly.type);
	hr->meshes.current->addr[1] = addr;

	/* Make sure there is no current mesh bound. */
	hr->meshes.current = NULL;
}

static void
draw_meshes_for_polytype (hikaru_renderer_t *hr, unsigned vpi, int polytype)
{
	hikaru_mesh_t *meshes = hr->mesh_list[vpi][polytype];
	unsigned num = hr->num_meshes[vpi][polytype];
	GLuint bound_vao = 0;
	int j;

	if (num == 0)
		return;

	if (hr->debug.flags[HR_DEBUG_SELECT_POLYTYPE] >= 0 &&
	    hr->debug.flags[HR_DEBUG_SELECT_POLYTYPE] != polytype)
		goto destroy_meshes;

	LOG (" ==== DRAWING VP %u, POLYTYPE %d ====", vpi, polytype);

    if (polytype == HIKARU_POLYTYPE_TRANSLUCENT && (hr->families.active || hr->families.depth[0]) && !hr->peel.enabled)
        glDisable(GL_DEPTH_TEST);
    else
        glEnable(GL_DEPTH_TEST);
	/* Per-class state: punch-through writes depth under an 0.5 alpha
	 * test with blending off; translucent and background blend
	 * without writing depth. */
	/* Mesh shaders apply guest bias in eye space before writing depth. */
	glDisable (GL_POLYGON_OFFSET_FILL);
	switch (polytype) {
	case HIKARU_POLYTYPE_TRANSPARENT:
		glDisable (GL_BLEND);
		glDepthMask (GL_TRUE);
		hr->pass_alpha_ref = 0.5f;
		break;
	case HIKARU_POLYTYPE_TRANSLUCENT:
		glEnable (GL_BLEND);
		glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glDepthMask (GL_FALSE);
		hr->pass_alpha_ref = 1.0f / 255.0f;
		break;
	case HIKARU_POLYTYPE_BACKGROUND:
		glEnable (GL_BLEND);
		glBlendFunc (GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR);
		glDepthMask (GL_FALSE);
		hr->pass_alpha_ref = 1.0f / 255.0f;
		break;
	default:
		glDisable (GL_BLEND);
		glDepthMask (GL_TRUE);
		hr->pass_alpha_ref = 0.0f;
		break;
	}
	if (polytype == HIKARU_POLYTYPE_TRANSLUCENT && hr->peel.enabled) {
		glDisable(GL_BLEND);
		glDepthMask(GL_TRUE);
	}
	if (polytype == HIKARU_POLYTYPE_TRANSLUCENT && !hr->peel.enabled &&
	    hr->transparency_sorting == HIKARU_TRANSPARENCY_PER_TRIANGLE &&
	    draw_sorted_translucent_triangles(hr, vpi, meshes, num))
		goto destroy_meshes;
	if (polytype == HIKARU_POLYTYPE_TRANSLUCENT && !hr->peel.enabled &&
	    hr->transparency_sorting == HIKARU_TRANSPARENCY_PER_STRIP &&
	    draw_sorted_translucent_strips(hr, meshes, num))
		goto destroy_meshes;
	
	for (j = 0; j < num; j++) {
		hikaru_mesh_t *mesh = &meshes[j];
		draw_mesh (hr, mesh, polytype, &bound_vao);
	}
	glBindVertexArray (0);

destroy_meshes:
    // The second family still needs meshes skipped by the first family pass.
    if (hr->families.active && hr->families.depth_pass && hr->families.selected == 0) return;
	for (j = 0; j < num; j++) {
		hikaru_mesh_t *mesh = &meshes[j];
		if (mesh->vbo && !hr->peel.enabled)
			glDeleteBuffers (1, &mesh->vbo);
		if (!hr->peel.enabled) mesh->vbo = 0;
	}
}

static void
setup_scene_scissor (unsigned width, unsigned height)
{
	/* The internal 3D target is 640x480; the host UI may have left an
	 * unrelated scissor rectangle in drawable coordinates. */
	glScissor (0, 0, width, height);
	glEnable (GL_SCISSOR_TEST);
}

/* RGBA8, a conservatively four-byte depth texel and an eight-byte metadata
 * texel per target. Reserve one target for the overflow query instead of
 * silently exceeding the budget. */
static unsigned
transparency_layer_capacity(unsigned width, unsigned height, uint64_t budget, unsigned requested)
{
	const uint64_t pixels = (uint64_t)width * height;
	if (!pixels || pixels > UINT64_MAX / 16) return 0;
	const uint64_t targets = budget / (pixels * 16);
	if (targets < 2) return 0;
	return (unsigned)MIN2(MIN2(targets - 1, requested), HIKARU_MAX_PEEL_LAYERS);
}

#ifdef HIKARU_VENDOR_TESTING
unsigned hikaru_vendor_test_transparency_budget(unsigned width, unsigned height, uint64_t budget, unsigned requested)
{ return transparency_layer_capacity(width, height, budget, requested); }
#endif

static void
release_peel_targets(hikaru_renderer_t *hr)
{
	if (!hr->framebuffer.peel_layers_allocated) return;
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.peel_fb);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
	glDeleteTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_color);
	glDeleteTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_meta);
	glDeleteTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_depth);
	glGenTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_color);
	glGenTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_meta);
	glGenTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_depth);
	hr->framebuffer.peel_layers_allocated = 0;
	hr->framebuffer.peel_aux_valid = false;
}

static void
allocate_peel_targets(hikaru_renderer_t *hr, unsigned width, unsigned height,
                      unsigned required, unsigned maximum_targets)
{
	static const GLenum targets[] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
	if (!required || required > maximum_targets || maximum_targets > HIKARU_MAX_PEEL_LAYERS + 1)
		VK_ABORT("Hikaru peel target count is out of range");
	const bool resize = hr->framebuffer.peel_width != width || hr->framebuffer.peel_height != height;
	if (hr->framebuffer.peel_layers_allocated &&
	    (resize || hr->framebuffer.peel_layers_allocated > maximum_targets)) {
		/* Drop all old storage on resize/budget reduction. Keeping the old
		 * allocation count would incorrectly reuse images of the old size. */
		release_peel_targets(hr);
	}
	const unsigned old_count = hr->framebuffer.peel_layers_allocated;
	/* The caller has bound peel_fb; retained, correctly sized targets need
	 * no attachment checks or allocation calls before selecting the layer. */
	if (required <= old_count) return;
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.peel_fb);
	for (unsigned i = 0; i < required; ++i) {
		if (i < old_count) continue;
		glBindTexture(GL_TEXTURE_2D, hr->framebuffer.peel_color[i]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0,
		             GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glBindTexture(GL_TEXTURE_2D, hr->framebuffer.peel_meta[i]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32UI, width, height, 0,
		             GL_RG_INTEGER, GL_UNSIGNED_INT, NULL);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glBindTexture(GL_TEXTURE_2D, hr->framebuffer.peel_depth[i]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, width, height, 0,
		             GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
	                       hr->framebuffer.peel_color[0], 0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D,
	                       hr->framebuffer.peel_depth[0], 0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
	                       hr->framebuffer.peel_meta[0], 0);
	glDrawBuffers(2, targets);
	if (glGetError() != GL_NO_ERROR || glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		VK_ABORT("Cannot allocate Hikaru transparency peel targets at %ux%u", width, height);
	hr->framebuffer.peel_width = width;
	hr->framebuffer.peel_height = height;
	hr->framebuffer.peel_layers_allocated = MAX2(hr->framebuffer.peel_layers_allocated, required);
}

static void
composite_peel_layers(hikaru_renderer_t *hr, GLuint scene_fb, unsigned vpi, unsigned count)
{
	/* A peel can contain only modes supplied by this viewport's translucent
	 * meshes. Cleared pixels have zero alpha and leave the scene unchanged. */
	unsigned mode_mask = 0;
	const hikaru_mesh_t *meshes = hr->mesh_list[vpi][HIKARU_POLYTYPE_TRANSLUCENT];
	const unsigned num_meshes = hr->num_meshes[vpi][HIKARU_POLYTYPE_TRANSLUCENT];
	for (unsigned i = 0; i < num_meshes && mode_mask != 0xf; ++i) {
		if (!meshes[i].num_tris) continue;
		const unsigned material = meshes[i].mat_index;
		const unsigned mode = material < hr->num_mats ? hr->mat_list[material].blending_mode : 0;
		mode_mask |= 1u << mode;
	}
	glBindFramebuffer(GL_FRAMEBUFFER, scene_fb);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
	                    GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	glUseProgram(hr->framebuffer.peel_composite.program);
	glBindVertexArray(hr->framebuffer.vao);
	glViewport(0, 0, hr->base.internal_width, hr->base.internal_height);
	glUniform1i(hr->framebuffer.peel_composite.u_color, 0);
	glUniform1i(hr->framebuffer.peel_composite.u_metadata, 2);
	for (unsigned i = count; i > 0; --i) {
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, hr->framebuffer.peel_color[i - 1]);
		glActiveTexture(GL_TEXTURE2);
		glBindTexture(GL_TEXTURE_2D, hr->framebuffer.peel_meta[i - 1]);
		for (unsigned mode = 0; mode < 4; ++mode) {
			if (!(mode_mask & (1u << mode))) continue;
			glUniform1i(hr->framebuffer.peel_composite.u_mode, (int)mode);
			if (mode == 1)
				glBlendFuncSeparate(GL_DST_COLOR, GL_ZERO, GL_ONE, GL_ZERO);
			else if (mode == 2)
				glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
			else
				glBlendFuncSeparate(mode == 3 ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
				                    GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
			glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
#ifdef HIKARU_VENDOR_TESTING
			++peel_composite_draws;
#endif
		}
	}
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
	                    GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	glActiveTexture(GL_TEXTURE0);
	glDisable(GL_BLEND);
	glEnable(GL_DEPTH_TEST);
	glEnable(GL_CULL_FACE);
}

static void
draw_transparency_peels(hikaru_renderer_t *hr, unsigned vpi, GLuint scene_fb,
	                    unsigned scene_index)
{
	if (hr->transparency_sorting != HIKARU_TRANSPARENCY_PER_PIXEL ||
	    hr->num_meshes[vpi][HIKARU_POLYTYPE_TRANSLUCENT] == 0)
		return;
	const unsigned width = hr->base.internal_width, height = hr->base.internal_height;
	const unsigned requested = hr->transparency_peel_capacity ? hr->transparency_peel_capacity : HIKARU_DEFAULT_TRANSPARENCY_LAYERS;
	const uint64_t budget = hr->transparency_memory_budget ? hr->transparency_memory_budget : HIKARU_DEFAULT_TRANSPARENCY_BUDGET;
	glBindFramebuffer(GL_FRAMEBUFFER, scene_fb);
	const bool native_list = hikaru_graphics_begin_fragment_list(budget);
	const bool gl_list =
#ifdef HIKARU_VENDOR_TESTING
	                    !force_depth_peeling &&
#endif
	                    !native_list && !hr->capture_only &&
	                    !hikaru_graphics_has_native_dispatch() &&
	                    hikaru_gl_fragment_list_begin(&hr->fragment_lists.state,
	                        scene_fb, hr->framebuffer.cb[scene_index], width, height, budget);
	if (native_list || gl_list) {
		if (native_list) {
			release_peel_targets(hr);
			glBindFramebuffer(GL_FRAMEBUFFER, scene_fb);
		}
		hr->fragment_lists.collecting = gl_list;
		hr->fragment_lists.failed = false;
		glViewport(0, 0, width, height);
		glDisable(GL_SCISSOR_TEST);
		glDisable(GL_BLEND);
		glEnable(GL_DEPTH_TEST);
		glDepthFunc(GL_LEQUAL);
		glDepthMask(GL_TRUE);
		glEnable(GL_CULL_FACE);
		glCullFace(GL_BACK);
		/* Collection reuses the existing material/family tests, but
		 * commits color only after all fragments fit. An unsuccessful collection
		 * leaves the scene intact and falls through to depth peeling below. */
		hr->peel.enabled = true;
		hr->peel.first = true;
		hr->peel.opaque_depth = hr->framebuffer.db[scene_index];
		hr->peel.previous_depth = 0;
		hr->framebuffer.peel_aux_valid = false;
		draw_meshes_for_polytype(hr, vpi, HIKARU_POLYTYPE_TRANSLUCENT);
		const bool complete = native_list ? hikaru_graphics_end_fragment_list() :
		                      hikaru_gl_fragment_list_end(hr->fragment_lists.state);
		hr->fragment_lists.collecting = hr->fragment_lists.failed = false;
		hr->peel.enabled = false;
		hr->framebuffer.peel_aux_valid = false;
		if (complete) {
#ifdef HIKARU_VENDOR_TESTING
			if (gl_list) ++fragment_list_completions;
#endif
			/* Release only after GL collection: detaching old peel textures binds
			 * their FBO, which must not replace the collector's attachmentless FBO. */
			if (gl_list) {
				release_peel_targets(hr);
				glBindFramebuffer(GL_FRAMEBUFFER, scene_fb);
			}
			/* Match peeling's public GL-state postconditions for later 2D/UI
			 * composition; the native resolve itself bypasses this dispatch. */
			glViewport(0, 0, width, height);
			glDisable(GL_SCISSOR_TEST);
			glActiveTexture(GL_TEXTURE0);
			glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
			                    GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
			glDepthFunc(GL_LEQUAL);
			glDepthMask(GL_TRUE);
			glDisable(GL_BLEND);
			glEnable(GL_DEPTH_TEST);
			glEnable(GL_CULL_FACE);
			return;
		}
	}
	const unsigned layers = transparency_layer_capacity(width, height, budget, requested);
	if (!layers)
		VK_ABORT("Hikaru per-pixel memory budget is too small at %ux%u; increase Pixel Buffer Size or lower the resolution", width, height);
	bool overflow = false;
	unsigned captured = 0;
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.peel_fb);
	glViewport(0, 0, width, height);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_BLEND);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDepthMask(GL_TRUE);
	glEnable(GL_CULL_FACE);
	glCullFace(GL_BACK);
	hr->peel.enabled = true;
	hr->peel.opaque_depth = hr->framebuffer.db[scene_index];
	/* Submit a batch before collecting its queries. History predicts the first
	 * batch only: if every layer is occupied, keep peeling in this frame until
	 * an empty layer or the configured overflow probe is reached. This retains
	 * batching without dropping newly exposed surfaces or borrowing another
	 * viewport's depth. No query survives a viewport, resize or state load. */
	unsigned rendered = 0;
	unsigned render = MIN2(MAX2(hr->framebuffer.peel_hint[vpi] + 1, 2), layers + 1);
	for (;;) {
		for (unsigned layer = rendered; layer < render; ++layer) {
			allocate_peel_targets(hr, width, height, layer + 1, layers + 1);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
			                       hr->framebuffer.peel_color[layer], 0);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D,
			                       hr->framebuffer.peel_depth[layer], 0);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
			                       hr->framebuffer.peel_meta[layer], 0);
			if (layer == 0 && glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
				VK_ABORT("Hikaru transparency peel framebuffer is incomplete");
			/* Integer metadata needs an unsigned clear, independently of color. */
			static const GLenum color_target = GL_COLOR_ATTACHMENT0;
			static const GLenum both[] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
			static const GLuint zero[4] = { 0, 0, 0, 0 };
			glDrawBuffers(1, &color_target);
			glClearColor(0, 0, 0, 0);
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
			glDrawBuffers(2, both);
			glClearBufferuiv(GL_COLOR, 1, zero);
			hr->peel.first = layer == 0;
			hr->peel.previous_depth = layer ? hr->framebuffer.peel_depth[layer - 1] : hr->framebuffer.db[scene_index];
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, hr->framebuffer.cb[scene_index]);
			hikaru_graphics_begin_occlusion(hr->framebuffer.peel_layer_query[layer]);
			draw_meshes_for_polytype(hr, vpi, HIKARU_POLYTYPE_TRANSLUCENT);
			hikaru_graphics_finish_occlusion(hr->framebuffer.peel_layer_query[layer]);
		}
		bool occupied = false;
		for (unsigned layer = rendered; layer < render; ++layer) {
			/* Native backends consume a FIFO. Drain the complete batch in submit
			 * order, including empty layers, before reusing queries or targets. */
			occupied = hikaru_graphics_occlusion_result(hr->framebuffer.peel_layer_query[layer]);
			if (layer == layers) overflow = occupied;
			else if (occupied) ++captured;
		}
		rendered = render;
		if (!occupied || render == layers + 1) break;
		render = MIN2(render * 2, layers + 1);
	}
	hr->framebuffer.peel_hint[vpi] = captured;
	hr->peel.enabled = false;
	if (overflow) hr->transparency_overflow_seen = true;
	if (overflow && !hr->transparency_overflow_warned) {
		fprintf(stderr, "Hikaru: per-pixel transparency capacity (%u layers, %llu-byte budget) exceeded; deeper fragments were discarded\n",
		        layers, (unsigned long long)budget);
		hr->transparency_overflow_warned = true;
	}
	hr->framebuffer.peel_aux_valid = false;
	composite_peel_layers(hr, scene_fb, vpi, captured);
}

#ifdef HIKARU_VENDOR_TESTING
void hikaru_vendor_test_setup_scene_scissor(void) { setup_scene_scissor(640, 480); }
#endif

/* A hidden winner must survive later changes in the other family. Retain
 * independent color/raw-depth/biased-depth winners and resolve only after all
 * depth writers; rejecting a hidden fragment early makes draw order visible. */
static void
bind_scene_color_target(hikaru_renderer_t *hr, unsigned scene_index)
{
    static const GLenum target=GL_COLOR_ATTACHMENT0;
    if(!hr->families.color_fb)glGenFramebuffers(1,&hr->families.color_fb);
    glBindFramebuffer(GL_FRAMEBUFFER,hr->families.color_fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,hr->framebuffer.cb[scene_index],0);
    glDrawBuffers(1,&target);
    if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)VK_ABORT("incomplete Hikaru scene color target");
}

static void
allocate_family_targets(hikaru_renderer_t *hr, unsigned scene_index)
{
    static const GLenum both[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    const unsigned width=hr->base.internal_width, height=hr->base.internal_height;
    if (!hr->families.program) {
        hr->families.program=vk_renderer_compile_program("#version 150\nin vec3 i_position;\nvoid main(){gl_Position=vec4(i_position.x*2.0-1.0,1.0-i_position.y*2.0,0.0,1.0);}\n", "#version 150\n#define FAMILY_RESOLVE 1\nuniform sampler2D u_front, u_back;\nuniform usampler2D u_layer1, u_layer2;\nvoid main(){\n    ivec2 pixel=ivec2(gl_FragCoord.xy);\n    uvec2 first=texelFetch(u_layer1,pixel,0).rg, second=texelFetch(u_layer2,pixel,0).rg;\n    if(first.y==0u&&second.y==0u)discard;\n    bool choose_first=second.y==0u||(first.y!=0u&&\n        (first.x<second.x||(first.x==second.x&&first.y>second.y)));\n    vk_frag_color=choose_first?texelFetch(u_front,pixel,0):texelFetch(u_back,pixel,0);\n}\n");
        if (!hr->families.program) VK_ABORT("could not compile Hikaru depth-family resolve");
        glUseProgram(hr->families.program);
        static const char *samplers[]={"u_front","u_back","u_layer1","u_layer2"};
        for (unsigned i=0;i<4;++i) glUniform1i(get_uniform_loc(hr->families.program,samplers[i]),i);
        glGenFramebuffers(2,hr->families.fb);
        glGenTextures(2,hr->families.color);glGenTextures(2,hr->families.metadata);
        glGenTextures(1,&hr->families.second_depth);
    }
    hr->families.depth[0]=hr->framebuffer.db[scene_index];
    hr->families.depth[1]=hr->families.second_depth;
    if (hr->families.width!=width || hr->families.height!=height) {
        // RG32UI is renderable in GLES3 without float-color extensions. Its
        // second word is an exact ordinal; zero denotes an empty family.
        for (unsigned i=0;i<5;++i) {
            GLuint id=i<2?hr->families.color[i]:i<4?hr->families.metadata[i-2]:hr->families.second_depth;
            GLenum internal=i<2?GL_RGBA8:i<4?GL_RG32UI:GL_DEPTH_COMPONENT24;
            GLenum format=i<2?GL_RGBA:i<4?GL_RG_INTEGER:GL_DEPTH_COMPONENT;
            glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,id);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,0);
            glTexImage2D(GL_TEXTURE_2D,0,internal,width,height,0,format,i<2?GL_UNSIGNED_BYTE:GL_UNSIGNED_INT,NULL);
        }
        hr->families.width=width;hr->families.height=height;
    }
    for (unsigned family=0;family<2;++family) {
        glBindFramebuffer(GL_FRAMEBUFFER,hr->families.fb[family]);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,hr->families.color[family],0);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT1,GL_TEXTURE_2D,hr->families.metadata[family],0);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,hr->families.depth[family],0);
        glDrawBuffers(2,both);
        if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)VK_ABORT("incomplete Hikaru depth-family target");
    }
    bind_scene_color_target(hr,scene_index);
}

static void
resolve_family_targets(hikaru_renderer_t *hr)
{
    glBindFramebuffer(GL_FRAMEBUFFER,hr->families.color_fb);
    glDisable(GL_DEPTH_TEST);glDepthMask(GL_FALSE);glDisable(GL_CULL_FACE);glDisable(GL_BLEND);
    glUseProgram(hr->families.program);glBindVertexArray(hr->framebuffer.vao);
    glViewport(0,0,hr->base.internal_width,hr->base.internal_height);
    for (unsigned i=0;i<4;++i) {
        glActiveTexture(GL_TEXTURE0+i);
        glBindTexture(GL_TEXTURE_2D,i<2?hr->families.color[i]:hr->families.metadata[i-2]);
    }
    glDrawArrays(GL_TRIANGLE_STRIP,0,4);
    glActiveTexture(GL_TEXTURE0);glEnable(GL_CULL_FACE);glDepthMask(GL_TRUE);
}

static void
capture_viewport_depth(hikaru_renderer_t *hr, unsigned scene, GLuint first, GLuint second)
{
	/* Depth tests restart at each guest viewport. Keep earlier viewport pixels
	 * wherever this viewport produced no depth-writing fragment. */
	glBindFramebuffer(GL_FRAMEBUFFER, hr->scene_depth.capture_fb);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hr->scene_depth.retained[scene], 0);
	glViewport(0, 0, hr->base.internal_width, hr->base.internal_height);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	glUseProgram(hr->scene_depth.capture_program);
	glBindVertexArray(hr->framebuffer.vao);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, 0);
	glActiveTexture(GL_TEXTURE0 + 1);
	glBindTexture(GL_TEXTURE_2D, 0);
	glActiveTexture(GL_TEXTURE0 + 2);
	glBindTexture(GL_TEXTURE_2D, first);
	glActiveTexture(GL_TEXTURE0 + 3);
	glBindTexture(GL_TEXTURE_2D, second);
	/* The RGB bytes encode an integer, so normalized-color dithering must
	 * not perturb the least significant byte on GLES implementations. */
	const bool dither = !hikaru_graphics_has_native_dispatch() && glIsEnabled(GL_DITHER);
	if (dither) glDisable(GL_DITHER);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	if (dither) glEnable(GL_DITHER);
	glActiveTexture(GL_TEXTURE0);
	glEnable(GL_CULL_FACE);
}

static void
draw_scene (hikaru_renderer_t *hr)
{
	static const int sorted_polytypes[] = {
		HIKARU_POLYTYPE_BACKGROUND,
		HIKARU_POLYTYPE_TRANSPARENT,
		HIKARU_POLYTYPE_OPAQUE,
		HIKARU_POLYTYPE_SHADOW_A,
		HIKARU_POLYTYPE_SHADOW_B,
		HIKARU_POLYTYPE_TRANSLUCENT,
	};
	hikaru_gpu_t *gpu = hr->gpu;
	unsigned vpi, i;
	GLint scene_binding = 0;
	unsigned scene_index = 0;

	if (hr->debug.flags[HR_DEBUG_NO_3D])
		return;
	hr->transparency_overflow_seen = false;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &scene_binding);
	if ((GLuint)scene_binding == hr->framebuffer.fb[1]) scene_index = 1;
	if (hr->scene_depth.enabled && !hr->scene_depth.failed) {
		glBindFramebuffer(GL_FRAMEBUFFER, hr->scene_depth.capture_fb);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hr->scene_depth.retained[scene_index], 0);
		glDisable(GL_SCISSOR_TEST);
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		glClearColor(1, 1, 1, 0);
		glClear(GL_COLOR_BUFFER_BIT);
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)scene_binding);
	}

	/* Note that "the pixel ownership test, the scissor test, dithering,
	 * and the buffer writemasks affect the operation of glClear". */
	glDepthMask (GL_TRUE);
	glDisable (GL_SCISSOR_TEST);
	/* Scene RGB is premultiplied, including the hardware clear color. */
	const float coverage = gpu->fb_config.clear[3] * INV255;
	glClearColor (gpu->fb_config.clear[0] * INV255 * coverage,
	              gpu->fb_config.clear[1] * INV255 * coverage,
	              gpu->fb_config.clear[2] * INV255 * coverage, coverage);
	glClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	setup_scene_scissor (hr->base.internal_width, hr->base.internal_height);

	glEnable (GL_DEPTH_TEST);
	glDepthFunc (GL_LEQUAL);

	glEnable (GL_CULL_FACE);
	glCullFace (GL_BACK);

	for (vpi = 0; vpi < 8; vpi++) {
        hr->families.depth[0]=hr->framebuffer.db[scene_index];
		glDepthMask (GL_TRUE);
		glClear (GL_DEPTH_BUFFER_BIT);
        unsigned families=0;
        for (unsigned pass=1;pass<NUMELEM(sorted_polytypes);++pass) {
            unsigned type=sorted_polytypes[pass];
            for (unsigned index=0;index<hr->num_meshes[vpi][type];++index) {
                const hikaru_mesh_t *mesh=&hr->mesh_list[vpi][type][index];
                if(mesh->num_tris&&mesh->num_instances)
                    families|=1u<<(((unsigned)(int32_t)mesh->depth_bias>>10)&1);
            }
        }
        hr->families.active=families==3;
        hr->families.depth_pass=false;
		const bool capture_depth = hr->scene_depth.enabled && !hr->scene_depth.failed &&
			(hr->num_meshes[vpi][HIKARU_POLYTYPE_TRANSPARENT] || hr->num_meshes[vpi][HIKARU_POLYTYPE_OPAQUE] ||
			 hr->num_meshes[vpi][HIKARU_POLYTYPE_SHADOW_A] || hr->num_meshes[vpi][HIKARU_POLYTYPE_SHADOW_B]);
        if (!hr->families.active) {
            for (i=0;i<NUMELEM(sorted_polytypes);++i) {
				if (capture_depth && i == 1) {
					static const GLenum targets[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
					static const GLuint empty[4] = {0};
					glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, hr->scene_depth.metadata, 0);
					glDrawBuffers(2, targets);
					glDisable(GL_SCISSOR_TEST);
					glClearBufferuiv(GL_COLOR, 1, empty);
					setup_scene_scissor(hr->base.internal_width, hr->base.internal_height);
					hr->scene_depth.capture_writers = true;
				}
                if (hr->transparency_sorting==HIKARU_TRANSPARENCY_PER_PIXEL &&
                    sorted_polytypes[i]==HIKARU_POLYTYPE_TRANSLUCENT)
                    continue;
                if (sorted_polytypes[i]==HIKARU_POLYTYPE_TRANSLUCENT &&
                    hr->num_meshes[vpi][HIKARU_POLYTYPE_TRANSLUCENT])
                    bind_scene_color_target(hr,scene_index);
                draw_meshes_for_polytype(hr,vpi,sorted_polytypes[i]);
				if (capture_depth && sorted_polytypes[i] == HIKARU_POLYTYPE_SHADOW_B) {
					static const GLenum target = GL_COLOR_ATTACHMENT0;
					hr->scene_depth.capture_writers = false;
					glDrawBuffers(1, &target);
					glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
					capture_viewport_depth(hr, scene_index, hr->scene_depth.metadata, hr->scene_depth.metadata);
					glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)scene_binding);
				}
            }
            draw_transparency_peels(hr,vpi,(GLuint)scene_binding,scene_index);
        } else {
            draw_meshes_for_polytype(hr,vpi,HIKARU_POLYTYPE_BACKGROUND);
            allocate_family_targets(hr,scene_index);
            static const GLenum both[]={GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};
            static const GLuint empty[4]={0,0,0,0};
            hr->families.depth_pass=true;
            for (unsigned family=0;family<2;++family) {
                hr->families.selected=family;
                glBindFramebuffer(GL_FRAMEBUFFER,hr->families.fb[family]);
                glDisable(GL_SCISSOR_TEST);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glDepthMask(GL_TRUE);
                glDrawBuffers(1,both);glClearColor(0,0,0,0);glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
                glDrawBuffers(2,both);glClearBufferuiv(GL_COLOR,1,empty);
                setup_scene_scissor(hr->base.internal_width,hr->base.internal_height);
                for (i=1;i+1<NUMELEM(sorted_polytypes);++i)
                    draw_meshes_for_polytype(hr,vpi,sorted_polytypes[i]);
            }
            hr->families.depth_pass=false;
            resolve_family_targets(hr);
			if (capture_depth) {
				capture_viewport_depth(hr, scene_index, hr->families.metadata[0], hr->families.metadata[1]);
				glBindFramebuffer(GL_FRAMEBUFFER, hr->families.color_fb);
			}
            if(hr->transparency_sorting!=HIKARU_TRANSPARENCY_PER_PIXEL)
                draw_meshes_for_polytype(hr,vpi,HIKARU_POLYTYPE_TRANSLUCENT);
            draw_transparency_peels(hr,vpi,hr->families.color_fb,scene_index);
        }
        // The next viewport clears the original scene depth, never the
        // color-only resolve target or a retained family depth attachment.
        glBindFramebuffer(GL_FRAMEBUFFER,(GLuint)scene_binding);
        hr->families.active=false;
	}

	glDepthMask (GL_TRUE);

	glDisable (GL_SCISSOR_TEST);
	glViewport (0, 0, hr->base.internal_width, hr->base.internal_height);
}

#ifdef HIKARU_VENDOR_TESTING
static int build_fb_state(hikaru_renderer_t *hr);
static void destroy_fb_state(hikaru_renderer_t *hr);
static int build_3d_state(hikaru_renderer_t *hr);
static void destroy_3d_state(hikaru_renderer_t *hr);
/* Two translucent triangles exchange depth across the viewport. Their average
 * depths are equal, so a triangle/strip ordering cannot match both samples. */
static int test_transparency_sorting_pixels(bool test_lists)
{
	force_depth_peeling = !test_lists;
	const unsigned list_start = fragment_list_completions;
	hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
	hikaru_gpu_t *gpu = calloc(1, sizeof(*gpu));
	int ok = 0;
	uint8_t left[4] = {0}, right[4] = {0};
	uint8_t *reference_pixels = NULL, *batched_pixels = NULL;
	if (!hr || !gpu) goto cleanup;
	hr->gpu = gpu;
	hr->base.internal_width = 640;
	hr->base.internal_height = 480;
	hr->transparency_peel_capacity = 1; /* Second surface exercises overflow detection. */
	hr->transparency_sorting = HIKARU_TRANSPARENCY_PER_PIXEL;
	hr->meshes.variant.full = ~UINT64_C(0);
	hr->debug.flags[HR_DEBUG_SELECT_POLYTYPE] = -1;
	if (build_fb_state(hr) || build_3d_state(hr)) goto cleanup;
	/* Validate on a cold boot, before any peel draw can initialize samplers. */
	glValidateProgram(hr->framebuffer.program);
	GLint valid = GL_FALSE;
	glGetProgramiv(hr->framebuffer.program, GL_VALIDATE_STATUS, &valid);
	if (valid != GL_TRUE) {
		fprintf(stderr, "cold bitmap sampler validation failed\n");
		goto cleanup;
	}
	if (!hr->vp_list || !hr->mv_list || !hr->mat_list || !hr->tex_list || !hr->ls_list) goto cleanup;
	for (unsigned vp = 0; vp < 8; ++vp)
		for (unsigned type = 0; type < 8; ++type)
			memset(hr->mesh_list[vp][type], 0, sizeof(hikaru_mesh_t) * MAX_MESHES);
	memset(hr->vp_list, 0, sizeof(*hr->vp_list));
	memset(hr->mv_list, 0, sizeof(*hr->mv_list));
	memset(hr->mat_list, 0, sizeof(*hr->mat_list));
	memset(hr->tex_list, 0, sizeof(*hr->tex_list));
	memset(hr->ls_list, 0, sizeof(*hr->ls_list));
	hr->num_vps = hr->num_mvs = hr->num_mats = hr->num_texs = hr->num_lss = 1;
	hr->vp_list[0].clip.r = 640; hr->vp_list[0].clip.b = 0; hr->vp_list[0].clip.t = 480;
	hr->vp_list[0].clip.n = 1; hr->vp_list[0].clip.f = 2;
	hr->vp_list[0].offset.x = 320; hr->vp_list[0].offset.y = 240;
	for (unsigned i = 0; i < 4; ++i) hr->mv_list[0].mtx[i][i] = 1.0f;
	hr->mat_list[0].shading_mode = 0;
	hr->mat_list[1] = hr->mat_list[0];
	hr->mat_list[1].blending_mode = 2;
	hr->num_mats = hr->num_texs = 2;
	hr->tex_list[0].slotx = 0x80; hr->tex_list[0].sloty = 0xc0;
	for (unsigned bank = 0; bank < 2; ++bank) {
		gpu->texram[bank] = vk_buffer_le32_new(4u * 1024u * 1024u, 0);
		if (!gpu->texram[bank]) goto cleanup;
		memset(gpu->texram[bank]->ptr, 0xff, gpu->texram[bank]->size);
	}
	hr->ls_list[0].mask = 15;
	gpu->fb_config.clear[0] = gpu->fb_config.clear[1] = gpu->fb_config.clear[2] = 0;
	gpu->fb_config.clear[3] = 255;
	hikaru_mesh_t *meshes = hr->mesh_list[0][HIKARU_POLYTYPE_TRANSLUCENT];
	const unsigned deferred_triangles = 256u;
	const unsigned mesh0_triangles = deferred_triangles + 1;
	const unsigned total_vertices = (mesh0_triangles + 1) * 3;
	hikaru_vertex_body_t *vertices = calloc(total_vertices, sizeof(*vertices));
	if (!vertices) goto cleanup;
	static const float xy[3][2] = {{-1200,-1000},{1200,-1000},{0,1000}};
	/* More than 256 triangles exercise the retained stream beyond the old
	 * upload limit. Blue follows this red run at a nonzero VBO offset; its
	 * pixels verify both that offset and the stable equal-depth ordering. */
	for (unsigned triangle = 0; triangle < mesh0_triangles; ++triangle)
		for (unsigned v = 0; v < 3; ++v) {
			hikaru_vertex_body_t *dst = &vertices[triangle * 3 + v];
			if (triangle < deferred_triangles) {
				dst->position[0] = 2000.0f + v * 100.0f;
				dst->position[1] = 2000.0f + (v == 2 ? 100.0f : 0.0f);
				dst->position[2] = -6.0f;
			} else {
				dst->position[0] = xy[v][0]; dst->position[1] = xy[v][1];
				dst->position[2] = v == 0 ? -4.0f : v == 1 ? -8.0f : -6.0f;
			}
			dst->diffuse[0] = 255;
			dst->alpha = 128;
		}
	for (unsigned v = 0; v < 3; ++v) {
		hikaru_vertex_body_t *dst = &vertices[mesh0_triangles * 3 + v];
		dst->position[0] = xy[v][0]; dst->position[1] = xy[v][1];
		dst->position[2] = v == 0 ? -8.0f : v == 1 ? -4.0f : -6.0f;
		dst->diffuse[2] = 255;
		dst->alpha = 128;
	}
	/* Empty command meshes must not disable sorting of the real geometry. */
	hr->num_meshes[0][HIKARU_POLYTYPE_TRANSLUCENT] = 4;
	meshes[2].num_instances = 1;
	meshes[3].num_tris = 1;
	for (unsigned side = 0; side < 2; ++side) {
		hikaru_mesh_t *mesh = &meshes[side];
		const unsigned triangle_count = side == 0 ? mesh0_triangles : 1;
		const unsigned vertex_offset = side == 0 ? 0 : mesh0_triangles * 3;
		mesh->cpu_vertices = malloc((size_t)triangle_count * 3 * sizeof(*mesh->cpu_vertices));
		if (!mesh->cpu_vertices) { free(vertices); goto cleanup; }
		memcpy(mesh->cpu_vertices, &vertices[vertex_offset],
		       (size_t)triangle_count * 3 * sizeof(*vertices));
		mesh->num_tris = triangle_count; mesh->num_instances = 1; mesh->num = side;
		mesh->vertex_chunk = 1; mesh->first_vertex = vertex_offset;
		mesh->vp_index = mesh->mv_index = mesh->mat_index = mesh->tex_index = mesh->ls_index = 0;
		mesh->alternate_mv_index = ~0u;
	}
	hr->vertex_chunks[0].data = (uint8_t *)vertices;
	hr->vertex_chunks[0].used = (size_t)total_vertices * sizeof(*vertices);
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
	const HikaruTransparencySorting modes[] = {HIKARU_TRANSPARENCY_PER_STRIP,
		HIKARU_TRANSPARENCY_PER_TRIANGLE, HIKARU_TRANSPARENCY_PER_PIXEL,
		HIKARU_TRANSPARENCY_PER_PIXEL};
	const unsigned capacities[] = {32, 32, 32, 1};
	uint8_t pixels[4][2][4] = {{{0}}};
	bool overflowed[4] = {false};
	bool batching_matches = true;
	const size_t image_bytes = 640u * 480u * 4u;
	reference_pixels = malloc(image_bytes);
	batched_pixels = malloc(image_bytes);
	if (!reference_pixels || !batched_pixels) goto cleanup;
	for (unsigned pass = 0; pass < 4; ++pass) {
		/* Retain explicit peeling overflow coverage on modern GL contexts. */
		force_depth_peeling = !test_lists || pass == 3;
		hr->transparency_sorting = modes[pass];
		hr->transparency_peel_capacity = capacities[pass];
		if (modes[pass] == HIKARU_TRANSPARENCY_PER_TRIANGLE) {
			hr->mat_list[0].has_texture = hr->mat_list[1].has_texture = 1;
			hr->num_vps = 2;
			hr->num_lss = 2;
			hr->vp_list[1] = hr->vp_list[0];
			hr->vp_list[1].clip.r = 320;
			/* Compare full images to the former mesh boundaries and state setup.
			 * Identical state merges; blend/texture changes must keep both draws. */
			hr->num_mvs = HIKARU_DRAW_PALETTE_SIZE + 2;
			for (unsigned mv = 1; mv < hr->num_mvs; ++mv) {
				hr->mv_list[mv] = hr->mv_list[0];
				hr->mv_list[mv].mtx[3][0] = (float)(mv - 1) * 4.0f;
			}
			hr->alternate_mv_list = reserve_frame_states(hr->alternate_mv_list,
				&hr->capacity_alternate_mvs, 1, sizeof(*hr->alternate_mv_list));
			hr->num_alternate_mvs = 1;
			hr->alternate_mv_list[0] = hr->mv_list[0];
			hr->alternate_mv_list[0].mtx[3][1] = 32.0f;
			/* Exercise matrix/depth selection, alternate/bypass selectors, and
			 * one extra record spilling into a new bounded GPU table. */
			for (unsigned boundary = 0; boundary < 17; ++boundary) {
				const bool lit_case = boundary == 10 || boundary == 15;
				hr->mat_list[0].shading_mode = lit_case ? 1 : 0;
				hr->ls_list[0].mask = lit_case ? 14 : 15;
				hr->ls_list[0].lights[0].has_direction = 1;
				hr->ls_list[0].lights[0].direction[2] = 1;
				hr->ls_list[0].lights[0].attenuation[0] = hr->ls_list[0].lights[0].attenuation[1] = 1;
				for (unsigned c = 0; c < 3; ++c) hr->ls_list[0].lights[0].diffuse[c] = 255;
				hr->ls_list[1] = hr->ls_list[0];
				hr->ls_list[1].lights[1].has_direction = hr->ls_list[1].lights[1].has_position = 1;
				hr->ls_list[1].lights[1].has_specular = 1;
				hr->ls_list[1].lights[1].attenuation[1] = 1;
				hr->mv_list[2].mtx[0][0] = boundary == 10 ? 2.0f : 1.0f;
				hr->mv_list[2].mtx[1][1] = boundary == 10 ? 0.5f : 1.0f;
				meshes[1].mat_index = boundary == 1 || boundary == 3 ? 1 : 0;
				meshes[1].vp_index = boundary == 11 ? 1 : 0;
				meshes[1].ls_index = boundary == 15 ? 1 : 0;
				meshes[1].has_two_sided_lighting = boundary == 16;
				meshes[1].tex_index = boundary == 1 || boundary == 2 ? 1 : 0;
				meshes[1].mv_index = boundary == 7 ? 1 : boundary == 4 || boundary == 9 || boundary == 10 || boundary == 14 ? 2 : 0;
				meshes[1].num_instances = boundary == 7 ? HIKARU_DRAW_PALETTE_SIZE + 1 : 1;
				meshes[1].depth_bias = boundary == 5 ? 100.0f : boundary == 8 ? 1024.0f : boundary == 12 ? 4096.0f : 0.0f;
				meshes[1].alpha_thresh[1] = boundary == 12 ? 1.0f : 0.0f;
				meshes[1].alternate_mv_index = boundary == 6 || boundary == 13 ? 0 : ~0u;
				meshes[0].alternate_mv_index = boundary == 14 ? 0 : ~0u;
				hr->mat_list[1] = hr->mat_list[0];
				hr->mat_list[1].blending_mode = boundary == 1 ? 2 : 0;
				if (boundary == 3) hr->mat_list[1].diffuse[0] ^= 255;
				hr->tex_list[1] = hr->tex_list[0];
				hr->tex_list[1].bank = boundary == 1;
				hr->tex_list[1].format = boundary == 2 ? HIKARU_FORMAT_ABGR4444 : HIKARU_FORMAT_ABGR1555;
				for (unsigned v = 0; v < 3; ++v)
					meshes[1].cpu_vertices[v].matrix_select = boundary == 6 || boundary == 14 ? 1 :
						boundary == 9 ? 0xc1 : boundary == 13 ? (v == 0 ? 0 : v == 1 ? 1 : 0xc1) : 0;
				/* A nonuniform modelview changes the inverse-transpose normal.
				 * Nonzero directional lighting makes its palette selection visible. */
				for (unsigned side = 0; side < 2; ++side)
					for (unsigned v = 0; v < meshes[side].num_tris * 3; ++v) {
						if (side == 0) meshes[side].cpu_vertices[v].matrix_select = boundary == 14 ? 1 : 0;
						meshes[side].cpu_vertices[v].normal[0] = lit_case ? 0.5f : 0.0f;
						meshes[side].cpu_vertices[v].normal[2] = lit_case ? 1.0f : 0.0f;
					}
				separate_triangle_meshes = true;
				triangle_draw_runs = 0;
				const unsigned reference_viewport_start = viewport_updates;
				const unsigned reference_program_start = program_binds;
				draw_scene(hr);
				glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
				glReadPixels(0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE, reference_pixels);
				const unsigned reference_runs = triangle_draw_runs;
				if (program_binds - reference_program_start != reference_runs) {
					fprintf(stderr, "triangle reference program boundary %u: binds=%u expected=%u\n",
					        boundary, program_binds - reference_program_start, reference_runs);
					batching_matches = false;
				}
				if (viewport_updates - reference_viewport_start != reference_runs) {
					fprintf(stderr, "triangle reference viewport boundary %u: updates=%u expected=%u\n",
					        boundary, viewport_updates - reference_viewport_start, reference_runs);
					batching_matches = false;
				}
				if (lit_case &&
				    reference_pixels[(240u * 640u + 320u) * 4u] == 0 &&
				    reference_pixels[(240u * 640u + 320u) * 4u + 2u] == 0) {
					fprintf(stderr, "triangle palette lighting probe is black\n");
					batching_matches = false;
				}
				const unsigned expected_reference_runs = boundary == 7 ? HIKARU_DRAW_PALETTE_SIZE + 2 : 2;
				batching_matches &= triangle_draw_runs == expected_reference_runs;
				separate_triangle_meshes = false;
				/* The oracle uses conservative unknown metadata. Exercise known
				 * primary-only, alternate-only and mixed usage in the live path. */
				meshes[0].matrix_usage = boundary == 14 ? 2 : 1;
				meshes[1].matrix_usage = boundary == 6 || boundary == 9 || boundary == 14 ? 2 : boundary == 13 ? 3 : 1;
				disable_triangle_palette = true;
				triangle_draw_runs = 0;
				draw_scene(hr);
				glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
				glReadPixels(0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE, batched_pixels);
				const unsigned fallback_runs = boundary == 0 || boundary == 3 || boundary == 12 || boundary == 15 || boundary == 16 ? 1 :
					boundary == 7 ? HIKARU_DRAW_PALETTE_SIZE + 1 : expected_reference_runs;
				if (triangle_draw_runs != fallback_runs || memcmp(reference_pixels, batched_pixels, image_bytes)) {
					fprintf(stderr, "triangle fallback boundary %u: runs=%u expected=%u\n",
					        boundary, triangle_draw_runs, fallback_runs);
					batching_matches = false;
				}
				disable_triangle_palette = false;
				triangle_draw_runs = 0;
				const unsigned batched_viewport_start = viewport_updates;
				const unsigned batched_program_start = program_binds;
				const unsigned batched_light_start = state_uploads[2];
				draw_scene(hr);
				glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
				glReadPixels(0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE, batched_pixels);
				const bool same_pixels = !memcmp(reference_pixels, batched_pixels, image_bytes);
				/* GLES uses scalar texture bindings, so differing formats still
				 * split draws even when the transform palette is available. */
				const unsigned expected_runs = boundary == 1 || boundary == 7 || boundary == 8 || boundary == 11 ||
					(boundary == 2 && !texture_palette_supported()) ? 2u : 1u;
				const unsigned expected_viewports = boundary == 11 ? 2u : 1u;
				if (boundary == 15 && state_uploads[2] != batched_light_start) {
					fprintf(stderr, "masked light change invalidated active light uniforms\n");
					batching_matches = false;
				}
				if ((boundary == 1 || boundary == 2 || boundary == 11 || boundary == 15 || boundary == 16) && program_binds - batched_program_start != 1) {
					fprintf(stderr, "triangle program boundary %u: binds=%u expected=1\n",
					        boundary, program_binds - batched_program_start);
					batching_matches = false;
				}
				if (viewport_updates - batched_viewport_start != expected_viewports) {
					fprintf(stderr, "triangle viewport boundary %u: updates=%u expected=%u\n",
					        boundary, viewport_updates - batched_viewport_start, expected_viewports);
					batching_matches = false;
				}
				if (reference_runs != expected_reference_runs || triangle_draw_runs != expected_runs || !same_pixels)
					fprintf(stderr, "triangle batch boundary %u: reference runs=%u batched runs=%u expected=%u pixels=%s\n",
					        boundary, reference_runs, triangle_draw_runs, expected_runs, same_pixels ? "equal" : "different");
				batching_matches &= triangle_draw_runs == expected_runs && same_pixels;
				if (boundary == 4) {
					/* An unchanged two-record draw must reuse its matrix and
					 * depth arrays while producing the same complete image. */
					unsigned uploads[5];
					memcpy(uploads, palette_uploads, sizeof(uploads));
					draw_scene(hr);
					glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
					glReadPixels(0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE, batched_pixels);
					if (memcmp(uploads, palette_uploads, sizeof(uploads)) ||
					    memcmp(reference_pixels, batched_pixels, image_bytes)) {
						fprintf(stderr, "triangle palette repeat changed uploads or pixels\n");
						batching_matches = false;
					}
				}
				meshes[0].matrix_usage = meshes[1].matrix_usage = 0;
			}
			meshes[1].vp_index = meshes[1].mat_index = meshes[1].tex_index = meshes[1].mv_index = 0;
			meshes[1].ls_index = 0;
			meshes[1].has_two_sided_lighting = false;
			meshes[1].alpha_thresh[1] = 0;
			meshes[1].num_instances = 1;
			meshes[1].depth_bias = 0;
			meshes[1].alternate_mv_index = ~0u;
			meshes[0].alternate_mv_index = ~0u;
			for (unsigned side = 0; side < 2; ++side)
				for (unsigned v = 0; v < meshes[side].num_tris * 3; ++v) {
					meshes[side].cpu_vertices[v].matrix_select = 0;
					memset(meshes[side].cpu_vertices[v].normal, 0, sizeof(meshes[side].cpu_vertices[v].normal));
				}
			hr->ls_list[0].mask = 15;
			hr->mat_list[0].shading_mode = hr->mat_list[1].shading_mode = 0;
			hr->mat_list[0].has_texture = hr->mat_list[1].has_texture = 0;
		}
		draw_scene(hr);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
		glReadPixels(220, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels[pass][0]);
		glReadPixels(420, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels[pass][1]);
		overflowed[pass] = hr->transparency_overflow_seen;
	}
	left[0] = pixels[2][0][0]; left[2] = pixels[2][0][2];
	right[0] = pixels[2][1][0]; right[2] = pixels[2][1][2];
	ok = batching_matches && glGetError() == GL_NO_ERROR &&
		/* Strip and triangle order use one global back-to-front sequence. */
		pixels[0][0][2] > pixels[0][0][0] && pixels[0][1][2] > pixels[0][1][0] &&
		pixels[1][0][2] > pixels[1][0][0] && pixels[1][1][2] > pixels[1][1][0] &&
		/* Peeling composes both layers and picks a different nearest surface per pixel. */
		left[0] > left[2] && left[2] > 0 && right[2] > right[0] && right[0] > 0 &&
		!overflowed[2];
	hr->transparency_sorting = HIKARU_TRANSPARENCY_PER_PIXEL;
	hr->transparency_peel_capacity = 1;
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
	draw_scene(hr);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
	glReadPixels(220, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
	glReadPixels(420, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, right);
	ok = ok && overflowed[3] && pixels[3][0][0] > pixels[3][0][2] &&
		pixels[3][1][2] > pixels[3][1][0] && glGetError() == GL_NO_ERROR;
	force_depth_peeling = !test_lists;
	/* Forty overlapping surfaces verify that the renderer actually retains
	 * more than 32 layers. The deepest blue surface must survive the faint
	 * red foreground; truncating the stream loses that blue contribution. */
	const unsigned deep_layers = 40;
	for (unsigned triangle = 0; triangle < deep_layers; ++triangle)
		for (unsigned v = 0; v < 3; ++v) {
			hikaru_vertex_body_t *dst = &vertices[triangle * 3 + v];
			memset(dst, 0, sizeof(*dst));
			dst->position[0] = xy[v][0]; dst->position[1] = xy[v][1];
			dst->position[2] = -4.0f - triangle;
			dst->diffuse[triangle + 1 == deep_layers ? 2 : 0] = 255;
			dst->alpha = triangle + 1 == deep_layers ? 255 : 2;
		}
	memcpy(meshes[0].cpu_vertices, vertices, deep_layers * 3 * sizeof(*vertices));
	meshes[0].num_tris = deep_layers; meshes[1].num_tris = 0;
	glBindVertexArray(hr->vertex_chunks[0].vao);
	glBindBuffer(GL_ARRAY_BUFFER, hr->vertex_chunks[0].vbo);
	glBufferData(GL_ARRAY_BUFFER, total_vertices * sizeof(*vertices), vertices, GL_DYNAMIC_DRAW);
	hr->transparency_peel_capacity = 128;
	hr->transparency_memory_budget = HIKARU_DEFAULT_TRANSPARENCY_BUDGET;
	/* Warm up on one surface, then expose forty without a settings change.
	 * A previous-frame layer limit used to lose the deep blue contribution. */
	meshes[0].num_tris = 1;
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
	draw_scene(hr);
	meshes[0].num_tris = deep_layers;
	peel_composite_draws = 0;
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
	draw_scene(hr);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
	glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
	if (hr->transparency_overflow_seen || left[2] <= 100 || left[0] <= 10) {
		fprintf(stderr, "same-frame depth growth lost layers: %u %u %u\n", left[0], left[1], left[2]);
		ok = 0;
	}
	if (!test_lists && peel_composite_draws != deep_layers) {
		fprintf(stderr, "single-mode peel drew %u composite passes for %u layers\n",
		        peel_composite_draws, deep_layers);
		ok = 0;
	}
	if (!test_lists) ok &= hr->framebuffer.peel_layers_allocated > 32;
	else {
		/* The first deep collection may overflow its one-node-per-pixel
		 * starting pool. Its observed peak must grow the next collection
		 * enough to exercise the actual >8-node resolver, without peeling. */
		const unsigned completed = fragment_list_completions;
		glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
		draw_scene(hr);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
		glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
		if (fragment_list_completions == completed ||
		    hr->framebuffer.peel_layers_allocated || left[2] <= 100) {
			fprintf(stderr, "deep GL fragment collection did not grow and resolve without peeling\n");
			ok = 0;
		}
	}
	/* A later empty viewport must not overwrite the world's prediction.
	 * Its submitted triangle is outside the view, but still exercises queries. */
	hikaru_mesh_t *later = hr->mesh_list[1][HIKARU_POLYTYPE_TRANSLUCENT];
	*later = meshes[1];
	later->cpu_vertices = malloc(3 * sizeof(*later->cpu_vertices));
	if (!later->cpu_vertices) { ok = 0; goto cleanup; }
	later->num_tris = later->num_instances = 1;
	for (unsigned v = 0; v < 3; ++v) {
		vertices[mesh0_triangles * 3 + v].position[0] += 100000.0f;
		later->cpu_vertices[v] = vertices[mesh0_triangles * 3 + v];
	}
	glBindVertexArray(hr->vertex_chunks[0].vao);
	glBindBuffer(GL_ARRAY_BUFFER, hr->vertex_chunks[0].vbo);
	glBufferData(GL_ARRAY_BUFFER, total_vertices * sizeof(*vertices), vertices, GL_DYNAMIC_DRAW);
	hr->num_meshes[1][HIKARU_POLYTYPE_TRANSLUCENT] = 1;
	for (unsigned frame = 0; frame < 3; ++frame) {
		glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
		draw_scene(hr);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
		glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
		if (left[2] <= 100) {
			fprintf(stderr, "viewport history lost world layers on frame %u: blue=%u\n", frame, left[2]);
			ok = 0;
		}
	}
	free(later->cpu_vertices);
	memset(later, 0, sizeof(*later));
	hr->num_meshes[1][HIKARU_POLYTYPE_TRANSLUCENT] = 0;
	/* A high hint must also shrink without duplicating empty peel targets.
	 * Restore the deep scene afterward so the budget transition stays covered. */
	meshes[0].num_tris = 1;
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
	draw_scene(hr);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
	glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
	if (left[0] < 1 || left[0] > 3 || left[2] != 0) {
		fprintf(stderr, "depth shrink retained stale layers: %u %u %u\n", left[0], left[1], left[2]);
		ok = 0;
	}
	meshes[0].num_tris = deep_layers;
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
	draw_scene(hr);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
	glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
	ok &= left[2] > 100;
	/* Budget reduction must release old targets and reserve the probe. */
	hr->transparency_memory_budget = UINT64_C(16) * 1024 * 1024;
	const unsigned limited = transparency_layer_capacity(640, 480, hr->transparency_memory_budget, 128);
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
	draw_scene(hr);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
	glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
	ok &= hr->transparency_overflow_seen && left[2] == 0 &&
	      hr->framebuffer.peel_layers_allocated <= limited + 1;
	/* Reallocating just the first target must reset the retained count, so
	 * the following target is also created at the new dimensions. */
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.peel_fb);
	allocate_peel_targets(hr, 320, 240, 1, 3);
	ok &= hr->framebuffer.peel_layers_allocated == 1;
	allocate_peel_targets(hr, 320, 240, 2, 3);
	ok &= hr->framebuffer.peel_layers_allocated == 2 && glGetError() == GL_NO_ERROR;
	/* Per-pixel layers must keep their material blend mode: a product layer
	 * multiplies what is behind it and an additive layer adds, matching the
	 * per-triangle blend functions instead of plain alpha-over. */
	hr->mat_list[2] = hr->mat_list[0];
	hr->mat_list[2].blending_mode = 1;
	hr->mat_list[3] = hr->mat_list[0];
	hr->mat_list[3].blending_mode = 2;
	hr->num_mats = 4;
	for (unsigned v = 0; v < 3; ++v) {
		hikaru_vertex_body_t *back = &vertices[v];
		hikaru_vertex_body_t *front = &vertices[mesh0_triangles * 3 + v];
		memset(back, 0, sizeof(*back));
		memset(front, 0, sizeof(*front));
		back->position[0] = front->position[0] = xy[v][0];
		back->position[1] = front->position[1] = xy[v][1];
		back->position[2] = -8.0f;
		front->position[2] = -4.0f;
		back->diffuse[0] = 200; back->diffuse[1] = 40; back->diffuse[2] = 40;
		back->alpha = 255;
		front->diffuse[0] = front->diffuse[1] = front->diffuse[2] = 128;
		front->alpha = 255;
	}
	memcpy(meshes[0].cpu_vertices, vertices, 3 * sizeof(*vertices));
	memcpy(meshes[1].cpu_vertices, &vertices[mesh0_triangles * 3], 3 * sizeof(*vertices));
	meshes[0].num_tris = 1; meshes[1].num_tris = 1;
	meshes[0].mat_index = 0; meshes[1].mat_index = 2;
	glBindVertexArray(hr->vertex_chunks[0].vao);
	glBindBuffer(GL_ARRAY_BUFFER, hr->vertex_chunks[0].vbo);
	glBufferData(GL_ARRAY_BUFFER, total_vertices * sizeof(*vertices), vertices, GL_DYNAMIC_DRAW);
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
	draw_scene(hr);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
	glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
	if (!(left[0] > 88 && left[0] < 112 && left[1] < 32 && left[2] < 32)) {
		fprintf(stderr, "per-pixel product layer: got %u %u %u, expected about 100 20 20\n",
		        left[0], left[1], left[2]);
		ok = 0;
	}
	for (unsigned v = 0; v < 3; ++v) {
		hikaru_vertex_body_t *back = &vertices[v];
		hikaru_vertex_body_t *front = &vertices[mesh0_triangles * 3 + v];
		back->diffuse[0] = 40; back->diffuse[1] = 40; back->diffuse[2] = 200;
		front->diffuse[0] = 0; front->diffuse[1] = 200; front->diffuse[2] = 0;
		front->alpha = 128;
	}
	memcpy(meshes[0].cpu_vertices, vertices, 3 * sizeof(*vertices));
	memcpy(meshes[1].cpu_vertices, &vertices[mesh0_triangles * 3], 3 * sizeof(*vertices));
	meshes[1].mat_index = 3;
	glBindVertexArray(hr->vertex_chunks[0].vao);
	glBindBuffer(GL_ARRAY_BUFFER, hr->vertex_chunks[0].vbo);
	glBufferData(GL_ARRAY_BUFFER, total_vertices * sizeof(*vertices), vertices, GL_DYNAMIC_DRAW);
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
	draw_scene(hr);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
	glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
	if (!(left[0] > 28 && left[0] < 52 && left[1] > 130 && left[1] < 154 && left[2] > 188)) {
		fprintf(stderr, "per-pixel additive layer: got %u %u %u, expected about 40 142 200\n",
		        left[0], left[1], left[2]);
		ok = 0;
	}
	/* Compare every material mode with ordered replay, including fractional
	 * product alpha and the already-premultiplied mode 3. Scene alpha matters
	 * here because bitmap planes behind the scene consume that coverage. */
	gpu->fb_config.clear[3] = 0;
	for (unsigned mode = 0; mode < 4; ++mode) {
		hr->mat_list[2].blending_mode = mode;
		meshes[1].mat_index = 2;
		for (unsigned v = 0; v < 3; ++v) {
			hikaru_vertex_body_t *front = &vertices[mesh0_triangles * 3 + v];
			front->diffuse[0] = 100; front->diffuse[1] = 50; front->diffuse[2] = 25;
			front->alpha = 128;
			meshes[1].cpu_vertices[v] = *front;
		}
		/* Product must cover an otherwise empty scene after its alpha test. */
		meshes[0].num_tris = mode == 1 ? 0 : 1;
		glBindVertexArray(hr->vertex_chunks[0].vao);
		glBindBuffer(GL_ARRAY_BUFFER, hr->vertex_chunks[0].vbo);
		glBufferData(GL_ARRAY_BUFFER, total_vertices * sizeof(*vertices), vertices, GL_DYNAMIC_DRAW);
		for (unsigned pass = 0; pass < 2; ++pass) {
			hr->transparency_sorting = pass ? HIKARU_TRANSPARENCY_PER_PIXEL : HIKARU_TRANSPARENCY_PER_TRIANGLE;
			glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
			draw_scene(hr);
			glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
			glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pass ? right : left);
		}
		for (unsigned channel = 0; channel < 4; ++channel)
			if (abs((int)left[channel] - right[channel]) > 1) {
				fprintf(stderr, "peel mode %u channel %u: triangle=%u pixel=%u\n", mode, channel, left[channel], right[channel]);
				ok = 0;
			}
		if (mode == 1) ok &= left[3] == 255 && right[3] == 255;
	}
	if (test_lists) {
		/* Equal-depth submission ties must match stable triangle replay. The
		 * two meshes use a nonzero vertex offset and separate primitive IDs. */
		meshes[0].num_tris = meshes[1].num_tris = 1;
		meshes[0].mat_index = meshes[1].mat_index = 0;
		/* Keep pixel centers inside the geometry for the full-image material
		 * comparisons below. A clipped triangle edge through a pixel center
		 * makes that oracle depend on rasterization at the boundary instead
		 * of the pattern, fog, alpha and stable-order behavior being tested.
		 * These coordinates project to (-2,-2), (6,-2), (-2,6). */
		static const float coverage_xy[3][2] = {
			{-1920,-1440}, {5760,-1440}, {-1920,4320}
		};
		for (unsigned v = 0; v < 3; ++v) {
			for (unsigned axis = 0; axis < 2; ++axis)
				vertices[v].position[axis] = vertices[mesh0_triangles * 3 + v].position[axis] = coverage_xy[v][axis];
			vertices[v].position[2] = vertices[mesh0_triangles * 3 + v].position[2] = -6.0f;
			memset(vertices[v].diffuse, 0, sizeof(vertices[v].diffuse));
			vertices[v].diffuse[0] = 255; vertices[v].alpha = 128;
			memset(vertices[mesh0_triangles * 3 + v].diffuse, 0, sizeof(vertices[v].diffuse));
			vertices[mesh0_triangles * 3 + v].diffuse[2] = 255;
			vertices[mesh0_triangles * 3 + v].alpha = 128;
			meshes[0].cpu_vertices[v] = vertices[v];
			meshes[1].cpu_vertices[v] = vertices[mesh0_triangles * 3 + v];
		}
		glBindVertexArray(hr->vertex_chunks[0].vao);
		glBindBuffer(GL_ARRAY_BUFFER, hr->vertex_chunks[0].vbo);
		glBufferData(GL_ARRAY_BUFFER, total_vertices * sizeof(*vertices), vertices, GL_DYNAMIC_DRAW);
		for (unsigned pass = 0; pass < 2; ++pass) {
			hr->transparency_sorting = pass ? HIKARU_TRANSPARENCY_PER_PIXEL : HIKARU_TRANSPARENCY_PER_TRIANGLE;
			glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
			draw_scene(hr);
			glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
			glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pass ? right : left);
		}
		if (memcmp(left, right, sizeof(left))) {
			fprintf(stderr, "fragment-list equal-depth order differs from stable replay\n");
			ok = 0;
		}
		/* Pattern holes, fog and alpha rejection must occur before allocation.
		 * Compare complete images, including holes, against ordered replay. */
		for (unsigned boundary = 0; boundary < 3; ++boundary) {
			meshes[1].pattern = boundary == 0 ? 1 : 0;
			hr->debug.flags[HR_DEBUG_FOG] = boundary == 1;
			hr->vp_list[0].depth.q_enabled = boundary == 1;
			hr->vp_list[0].depth.density = 0.2f;
			hr->vp_list[0].depth.bias = 0.1f;
			hr->vp_list[0].depth.mask[0] = 255;
			hr->vp_list[0].depth.mask[1] = 64;
			hr->mat_list[0].depth_blend = boundary == 1;
			meshes[1].alpha_thresh[1] = boundary == 2 ? 200 : 0;
			for (unsigned pass = 0; pass < 2; ++pass) {
				hr->transparency_sorting = pass ? HIKARU_TRANSPARENCY_PER_PIXEL : HIKARU_TRANSPARENCY_PER_TRIANGLE;
				glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
				draw_scene(hr);
				glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
				glReadPixels(0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE,
				             pass ? batched_pixels : reference_pixels);
			}
			/* Nodes store RGBA8; one unit covers source quantization before
			 * blending, rather than accepting a changed mask or blend order. */
			for (size_t channel = 0; channel < image_bytes; ++channel)
				if (abs((int)reference_pixels[channel] - batched_pixels[channel]) > 1) {
					fprintf(stderr, "fragment-list pattern/fog/alpha boundary %u differs at %zu: %u/%u\n",
					        boundary, channel, reference_pixels[channel], batched_pixels[channel]);
					ok = 0;
					break;
				}
		}
		meshes[1].pattern = meshes[1].alpha_thresh[1] = 0;
		hr->mat_list[0].depth_blend = 0;
		hr->vp_list[0].depth.q_enabled = 0;
		/* Two equal-depth primitives in one draw must retain their individual
		 * ranks before the next mesh. Swap which draw starts at a nonzero VBO
		 * offset to catch both a constant primitive ID and offset-dependent ties. */
		static const unsigned tie_offsets[2][2] = {{9, 0}, {0, 9}};
		meshes[0].num_tris = 2;
		hr->transparency_memory_budget = HIKARU_DEFAULT_TRANSPARENCY_BUDGET;
		for (unsigned layout = 0; layout < NUMELEM(tie_offsets); ++layout) {
			meshes[0].first_vertex = tie_offsets[layout][0];
			meshes[1].first_vertex = tie_offsets[layout][1];
			for (unsigned triangle = 0; triangle < 3; ++triangle) {
				const unsigned side = triangle == 2;
				const unsigned local = triangle == 1 ? 3 : 0;
				for (unsigned v = 0; v < 3; ++v) {
					hikaru_vertex_body_t vertex = {0};
					vertex.position[0] = coverage_xy[v][0];
					vertex.position[1] = coverage_xy[v][1];
					vertex.position[2] = -6.0f;
					vertex.diffuse[triangle] = 255;
					vertex.alpha = 128;
					vertices[meshes[side].first_vertex + local + v] = vertex;
					meshes[side].cpu_vertices[local + v] = vertex;
				}
			}
			glBindVertexArray(hr->vertex_chunks[0].vao);
			glBindBuffer(GL_ARRAY_BUFFER, hr->vertex_chunks[0].vbo);
			glBufferData(GL_ARRAY_BUFFER, total_vertices * sizeof(*vertices), vertices, GL_DYNAMIC_DRAW);
			for (unsigned pass = 0; pass < 2; ++pass) {
				hr->transparency_sorting = pass ? HIKARU_TRANSPARENCY_PER_PIXEL : HIKARU_TRANSPARENCY_PER_TRIANGLE;
				glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
				const unsigned completed = fragment_list_completions;
				draw_scene(hr);
				/* An initial pool overflow may peel while learning the required
				 * capacity. Require an actual list resolve for this order test. */
				if (pass && fragment_list_completions == completed) {
					glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
					draw_scene(hr);
				}
				if (pass && fragment_list_completions == completed) {
					fprintf(stderr, "fragment-list primitive order layout %u never collected\n", layout);
					ok = 0;
				}
				glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
				glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pass ? right : left);
			}
			for (unsigned channel = 0; channel < 4; ++channel) {
				if (abs((int)left[channel] - right[channel]) > 1) {
					fprintf(stderr, "fragment-list primitive order layout %u channel %u: triangle=%u pixel=%u\n",
					        layout, channel, left[channel], right[channel]);
					ok = 0;
				}
			}
		}
		if (fragment_list_completions == list_start) {
			fprintf(stderr, "modern GL test never completed fragment-list collection\n");
			ok = 0;
		}
	}
	/* The compositor must not touch an unrelated host binding on unit 4. */
	GLuint sentinel = 0;
	glGenTextures(1, &sentinel);
	glActiveTexture(GL_TEXTURE4);
	glBindTexture(GL_TEXTURE_2D, sentinel);
	glActiveTexture(GL_TEXTURE0);
	glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
	draw_scene(hr);
	glActiveTexture(GL_TEXTURE4);
	GLint binding = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
	ok &= (GLuint)binding == sentinel;
	glDeleteTextures(1, &sentinel);
	glActiveTexture(GL_TEXTURE0);
	ok &= glGetError() == GL_NO_ERROR;
cleanup:
	force_depth_peeling = false;
	separate_triangle_meshes = false;
	disable_triangle_palette = false;
	free(reference_pixels);
	free(batched_pixels);
	if (hr) {
		if (hr->mesh_list[0][0]) destroy_3d_state(hr);
		if (hr->framebuffer.program || hr->framebuffer.fb[0]) destroy_fb_state(hr);
		free(hr);
	}
	if (gpu)
		for (unsigned bank = 0; bank < 2; ++bank) vk_buffer_destroy(&gpu->texram[bank]);
	free(gpu);
	return ok;
}

int hikaru_vendor_test_transparency_sorting_pixels(void)
{
	return test_transparency_sorting_pixels(false);
}

int hikaru_vendor_test_fragment_list_pixels(void)
{
	return test_transparency_sorting_pixels(true);
}
#endif

static void
reset_vertex_chunks (hikaru_renderer_t *hr)
{
	for (unsigned i = 0; i < VERTEX_CHUNK_COUNT; ++i) {
		if (hr->capture_only)
			VK_ASSERT(!hr->vertex_chunks[i].vbo && !hr->vertex_chunks[i].vao);
		hr->vertex_chunks[i].used = 0;
		hr->vertex_chunks[i].uploaded = false;
	}
}

static void
release_pending_frame_handles(hikaru_renderer_t *hr)
{
	/* Keep counts until a deletion returns. Retrying deletion after an
	 * aborted backend call is safe, with no intervening resource creation. */
	if (hr->pending_buffer_count) {
		glDeleteBuffers((GLsizei)hr->pending_buffer_count, hr->pending_buffers);
		hr->pending_buffer_count = 0;
	}
}

static void
clear_frame_meshes (hikaru_renderer_t *hr)
{
	reset_vertex_chunks(hr);
	hr->meshes.current = NULL;
	for (unsigned vpi = 0; vpi < 8; ++vpi)
		for (unsigned i = 0; i < 8; ++i) {
			if (hr->mesh_list[vpi][i])
				for (unsigned j = 0; j < hr->num_meshes[vpi][i]; ++j) {
					hikaru_mesh_t *mesh = &hr->mesh_list[vpi][i][j];
					if (hr->capture_only) VK_ASSERT(!mesh->vbo);
					if (!hr->capture_only && mesh->vbo) glDeleteBuffers(1, &mesh->vbo);
					mesh->vbo = 0;
					free(mesh->cpu_vertices);
					mesh->cpu_vertices = NULL;
				}
			hr->num_meshes[vpi][i] = 0;
		}
}

static void
destroy_3d_state (hikaru_renderer_t *hr)
{
	unsigned vpi, i;

	hikaru_gl_diagnostics_destroy(&hr->diagnostics);
	hikaru_gl_fragment_list_destroy(&hr->fragment_lists.state);
	release_pending_frame_handles(hr);
	free(hr->pending_buffers);
	hr->pending_buffers = NULL;
	hr->pending_buffer_capacity = 0;
	clear_frame_meshes (hr);
	for (unsigned i = 0; i < VERTEX_CHUNK_COUNT; ++i) {
		if (hr->capture_only) {
			VK_ASSERT(!hr->vertex_chunks[i].vbo && !hr->vertex_chunks[i].vao);
		} else {
			if (hr->vertex_chunks[i].vbo) glDeleteBuffers(1, &hr->vertex_chunks[i].vbo);
			if (hr->vertex_chunks[i].vao) glDeleteVertexArrays(1, &hr->vertex_chunks[i].vao);
		}
		hr->vertex_chunks[i].vbo = hr->vertex_chunks[i].vao = 0;
		free(hr->vertex_chunks[i].data);
	}
	free (hr->vp_list);
	free (hr->mv_list);
	free (hr->alternate_mv_list);
	free (hr->mat_list);
	free (hr->tex_list);
	free (hr->ls_list);

	for (vpi = 0; vpi < 8; vpi++)
		for (i = 0; i < 8; i++)
			free (hr->mesh_list[vpi][i]);

	for (i = 0; i < num_programs; ++i)
		vk_renderer_destroy_program (program_cache[i].program);
	program_cache_reset ();
	VK_ASSERT_NO_GL_ERROR ();

	if (hr->meshes.vao) {
		glBindVertexArray (0);
		glDeleteVertexArrays (1, &hr->meshes.vao);
	}
	if (hr->triangle_replay.vbo) glDeleteBuffers (1, &hr->triangle_replay.vbo);
	if (hr->triangle_replay.state_vbo) glDeleteBuffers (1, &hr->triangle_replay.state_vbo);
	if (hr->triangle_replay.vao) glDeleteVertexArrays (1, &hr->triangle_replay.vao);
	hr->triangle_replay.vbo = hr->triangle_replay.vao = 0;
	hr->triangle_replay.state_vbo = 0;
	for (unsigned i = 0; i < hr->triangle_replay.sampler_count; ++i)
		glDeleteSamplers(1, &hr->triangle_replay.samplers[i].id);
	hr->triangle_replay.sampler_count = hr->triangle_replay.sampler_cursor = 0;
	free (hr->triangle_replay.refs);
	free (hr->triangle_replay.refs_tmp);
	free (hr->triangle_replay.batch);
	free (hr->triangle_replay.draw_states);
	free (hr->triangle_replay.run_ends);
	hr->triangle_replay.refs = hr->triangle_replay.refs_tmp = NULL;
	hr->triangle_replay.batch = NULL;
	hr->triangle_replay.draw_states = NULL;
	hr->triangle_replay.run_ends = NULL;
	hr->triangle_replay.refs_capacity = 0;
	hr->triangle_replay.palette_capacity = 0;
	hr->triangle_replay.palette_enabled = false;
	hr->triangle_replay.texture_palette_enabled = false;
	hr->triangle_replay.shading_palette_enabled = false;
}

static int
build_3d_state (hikaru_renderer_t *hr)
{
	unsigned vpi, i;

	hr->vp_list = (hikaru_viewport_t *)
			malloc (sizeof (hikaru_viewport_t) * INITIAL_STATE_CAPACITY);
	hr->mv_list = (hikaru_modelview_t *)
			malloc (sizeof (hikaru_modelview_t) * INITIAL_STATE_CAPACITY);
	hr->alternate_mv_list = (hikaru_modelview_t *)
			malloc (sizeof (hikaru_modelview_t) * INITIAL_STATE_CAPACITY);
	hr->mat_list = (hikaru_material_t *)
			malloc (sizeof (hikaru_material_t) * INITIAL_STATE_CAPACITY);
	hr->tex_list = (hikaru_texhead_t *)
			malloc (sizeof (hikaru_texhead_t) * INITIAL_STATE_CAPACITY);
	hr->ls_list = (hikaru_lightset_t *)
			malloc (sizeof (hikaru_lightset_t) * INITIAL_STATE_CAPACITY);

	if (!hr->vp_list || !hr->mv_list || !hr->alternate_mv_list || !hr->mat_list || !hr->tex_list || !hr->ls_list)
		return -1;

	hr->capacity_vps = hr->capacity_mvs = hr->capacity_alternate_mvs = INITIAL_STATE_CAPACITY;
	hr->capacity_mats = hr->capacity_texs = hr->capacity_lss = INITIAL_STATE_CAPACITY;

	for (vpi = 0; vpi < 8; vpi++) {
		for (i = 0; i < 8; i++) {
			hr->mesh_list[vpi][i] =
				(hikaru_mesh_t *) malloc (sizeof (hikaru_mesh_t) * MAX_MESHES);
			if (!hr->mesh_list[vpi][i])
				return -1;
		}
	}

	return 0;
}

/****************************************************************************
 Framebuffers
****************************************************************************/

typedef struct {
       vec3f_t position;
       vec2f_t texcoords;
} framebuffer_vertex_t;

static const framebuffer_vertex_t fb_vbo_data[] = {
       { { 1.0f, 0.0f, 0.0f }, { 1.0f, 1.0f } },
       { { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f } },
       { { 1.0f, 1.0f, 0.0f }, { 1.0f, 0.0f } },
       { { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } },
};

static const char *fb_vs_source =
"#version 150									\n"
"										\n"
"										\n"
"const mat4 u_projection =							\n"
"	mat4 (vec4 ( 2.0,  0.0,  0.0,  0.0),					\n"
"	      vec4 ( 0.0, -2.0,  0.0,  0.0),					\n"
"	      vec4 ( 0.0,  0.0, -1.0,  0.0),					\n"
"	      vec4 (-1.0,  1.0,  0.0,  1.0));					\n"
"										\n"
"in vec3 i_position;					\n"
"in vec2 i_fb_texcoords;					\n"
"										\n"
"out vec2 p_texcoords;								\n"
"										\n"
"void main (void) {								\n"
"	gl_Position = u_projection * vec4 (i_position, 1.0);			\n"
"	p_texcoords = i_fb_texcoords;						\n"
"}										\n";

#define BITMAP_COORDINATES \
"	vec2 layer_uv = vec2((p_texcoords.x - 0.5) / u_layer_x_scale + 0.5, 1.0 - p_texcoords.y);\n" \
"	float layer_visible = step(0.0, layer_uv.x) * step(layer_uv.x, 1.0);\n"

#define BITMAP_COVERAGE \
"	float cover_1 = layer_visible * (u_keyed_1 != 0 ? step(0.1, texel_1.a) : 1.0);\n" \
"	float cover_2 = layer_visible * (u_keyed_2 != 0 ? step(0.1, texel_2.a) : 1.0);\n"

static const char *fb_fs_source =
"#version 150									\n"
"										\n"
"uniform sampler2D u_front;							\n"
"uniform sampler2D u_back;							\n"
"uniform sampler2D u_layer1;							\n"
"uniform sampler2D u_layer2;							\n"
"uniform float u_factor;							\n"
"uniform float u_mult_f;							\n"
"uniform float u_mult_b;							\n"
"uniform float u_mult_1;							\n"
"uniform int u_direct_1;\n"
"uniform int u_direct_2;\n"
"uniform int u_keyed_1;							\n"
"uniform int u_keyed_2;							\n"
"uniform float u_mult_2;							\n"
"uniform int u_invert_f;							\n"
"uniform int u_invert_b;							\n"
"uniform float u_layer_x_scale;\n"
"										\n"
"in vec2 p_texcoords;								\n"
"										\n"
"void main (void) {								\n"
/* Screen stretching belongs to the final output rectangle. Bitmap planes use
 * native pixel proportions, including their opaque/key-disabled coverage. */
BITMAP_COORDINATES
"	vec4 texel_f, texel_b;							\n"
"										\n"
"	if (u_invert_f == 0)							\n"
"		texel_f = texture (u_front, p_texcoords);			\n"
"	else									\n"
"		texel_f = texture (u_front, layer_uv) * layer_visible;			\n"
"	texel_f = texel_f * u_mult_f;						\n"
"										\n"
"	if (u_invert_b == 0)							\n"
"		texel_b = texture (u_back,  p_texcoords);			\n"
"	else									\n"
"		texel_b = texture (u_back,  layer_uv) * layer_visible;			\n"
"	texel_b = texel_b * u_mult_b;						\n"
"										\n"
"	vec4 texel_1 = texture (u_layer1, layer_uv);			\n"
"	vec4 texel_2 = texture (u_layer2, layer_uv);			\n"
"										\n"
/* Bitmap alpha is a coverage key, including the value 1 in Planet Harriers'
 * two-bit alpha. Adding 10-bit pixels lets the 3D show through solid HUD art.
 * Layer 1 covers layer 2 on either side of the 3D picture;
 * unit 38 chooses that side and unit 3C enables each layer's alpha key. */
"\tvec4 scene = mix (texel_f, texel_b, u_factor);\n"
"\tvec4 color = vec4 (0.0);\n"
BITMAP_COVERAGE
"\tbool combined = (u_mult_1 != 0.0 && u_direct_1 == 0) || (u_mult_2 != 0.0 && u_direct_2 == 0);\n"
"\tif (u_mult_2 != 0.0 && u_direct_2 == 0)\n"
"\t\tcolor = mix (color, vec4 (texel_2.rgb * u_mult_2, 1.0), cover_2);\n"
"\tif (u_mult_1 != 0.0 && u_direct_1 == 0)\n"
"\t\tcolor = mix (color, vec4 (texel_1.rgb * u_mult_1, 1.0), cover_1);\n"
/* Scene alpha is fractional coverage, not the binary key used by a
 * bitmap plane. Its RGB has already been weighted during mesh blending. */
"\tcolor = combined ? scene + color * (1.0 - scene.a) : scene;\n"
"\tif (u_mult_2 != 0.0 && u_direct_2 != 0)\n"
"\t\tcolor = mix (color, vec4 (texel_2.rgb * u_mult_2, 1.0), cover_2);\n"
"\tif (u_mult_1 != 0.0 && u_direct_1 != 0)\n"
"\t\tcolor = mix (color, vec4 (texel_1.rgb * u_mult_1, 1.0), cover_1);\n"
"	vk_frag_color = color;							\n"
"}\n";

/* Keep D24 exact without requiring float color attachments on GLES 3. */
static const char *capture_depth_fs =
"#version 150\n"
"#define FAMILY_RESOLVE 1\n"
"#define HIKARU_CAPTURE_DEPTH 1\n"
"uniform sampler2D u_front;\n"
"uniform usampler2D u_layer1, u_layer2;\n"
"void main() {\n"
"    ivec2 pixel = ivec2(gl_FragCoord.xy);\n"
"    uvec2 a = texelFetch(u_layer1, pixel, 0).rg, b = texelFetch(u_layer2, pixel, 0).rg;\n"
"    if (a.y == 0u && b.y == 0u) discard;\n"
"    uint z = b.y == 0u || (a.y != 0u && (a.x < b.x || (a.x == b.x && a.y > b.y))) ? a.x : b.x;\n"
"    vk_frag_color = vec4(float(z >> 16), float((z >> 8) & 255u), float(z & 255u), 255.0) / 255.0;\n"
"}\n";

static const char *compose_depth_fs =
"#version 150\n"
"#define HIKARU_COMPOSE_DEPTH 1\n"
"uniform sampler2D u_front, u_back, u_layer1, u_layer2;\n"
"uniform float u_factor, u_mult_1, u_mult_2, u_layer_x_scale;\n"
"uniform int u_direct_1, u_direct_2, u_keyed_1, u_keyed_2, u_invert_f, u_invert_b;\n"
"in vec2 p_texcoords;\n"
"float unpack_depth(vec3 packed_rgb) {\n"
"    return dot(round(packed_rgb * 255.0), vec3(65536.0, 256.0, 1.0));\n"
"}\n"
"void main() {\n"
BITMAP_COORDINATES
"    vec4 texel_1 = texture(u_layer1, layer_uv), texel_2 = texture(u_layer2, layer_uv);\n"
BITMAP_COVERAGE
"    float depth = 16777215.0;\n"
"    if (u_invert_f == 0 && u_factor < 1.0) depth = unpack_depth(texture(u_front, p_texcoords).rgb);\n"
"    if (u_invert_b == 0 && u_factor > 0.0) depth = min(depth, unpack_depth(texture(u_back, p_texcoords).rgb));\n"
"    if ((u_mult_1 != 0.0 && u_direct_1 != 0 && cover_1 > 0.0) ||\n"
"        (u_mult_2 != 0.0 && u_direct_2 != 0 && cover_2 > 0.0)) depth = 16777215.0;\n"
"    gl_FragDepth = (16777215.0 - depth) / 16777215.0;\n"
"}\n";

/* A separate program keeps integer metadata off the bitmap program's active
 * float samplers. Both programs fit the native backends' four-unit contract. */
static const char *peel_fs_source =
"#version 150\n"
"#define PEEL_COMPOSITE 1\n"
"uniform sampler2D u_front;\n"
"uniform usampler2D u_peel_meta;\n"
"uniform int u_peel_mode;\n"
"void main(void) {\n"
"    ivec2 pixel = ivec2(gl_FragCoord.xy);\n"
"    uint stored_mode = texelFetch(u_peel_meta, pixel, 0).x >> 24;\n"
"    if (int(stored_mode) != u_peel_mode) discard;\n"
"    vk_frag_color = texelFetch(u_front, pixel, 0);\n"
"}\n";

#define NUM_FRAMEBUFFERS 2

#define OFFSET(member_) \
	((const GLvoid *) offsetof (framebuffer_vertex_t, member_))

static void
locate_composite_uniforms(GLuint program, hikaru_composite_uniforms_t *locs)
{
	locs->u_front = get_uniform_loc(program, "u_front");
	locs->u_back = get_uniform_loc(program, "u_back");
	locs->u_layer1 = get_uniform_loc(program, "u_layer1");
	locs->u_layer2 = get_uniform_loc(program, "u_layer2");
	locs->u_factor = get_uniform_loc(program, "u_factor");
	locs->u_mult_f = glGetUniformLocation(program, "u_mult_f");
	locs->u_mult_b = glGetUniformLocation(program, "u_mult_b");
	locs->u_mult_1 = get_uniform_loc(program, "u_mult_1");
	locs->u_mult_2 = get_uniform_loc(program, "u_mult_2");
	locs->u_direct_1 = get_uniform_loc(program, "u_direct_1");
	locs->u_direct_2 = get_uniform_loc(program, "u_direct_2");
	locs->u_keyed_1 = get_uniform_loc(program, "u_keyed_1");
	locs->u_keyed_2 = get_uniform_loc(program, "u_keyed_2");
	locs->u_invert_f = get_uniform_loc(program, "u_invert_f");
	locs->u_invert_b = get_uniform_loc(program, "u_invert_b");
	locs->u_layer_x_scale = get_uniform_loc(program, "u_layer_x_scale");
}

static void
allocate_depth_image(GLuint texture, GLenum internal, GLenum format, GLenum type,
                     unsigned width, unsigned height)
{
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
	glTexImage2D(GL_TEXTURE_2D, 0, internal, width, height, 0, format, type, NULL);
}

static void release_scene_depth(hikaru_renderer_t *hr);

static void
prepare_scene_depth(hikaru_renderer_t *hr)
{
	const unsigned width = hr->base.internal_width, height = hr->base.internal_height;
	if ((hr->scene_depth.failed || hr->scene_depth.capture_program) &&
	    hr->scene_depth.width == width && hr->scene_depth.height == height &&
	    hr->scene_depth.output_width == hr->base.width && hr->scene_depth.output_height == hr->base.height)
		return;
	if (!hr->scene_depth.capture_program) {
		hr->scene_depth.width = hr->scene_depth.output_width = 0;
		hr->scene_depth.capture_program = vk_renderer_compile_program(fb_vs_source, capture_depth_fs);
		hr->scene_depth.compose_program = vk_renderer_compile_program(fb_vs_source, compose_depth_fs);
		if (!hr->scene_depth.capture_program || !hr->scene_depth.compose_program)
			goto failed;
		glUseProgram(hr->scene_depth.capture_program);
		glUniform1i(get_uniform_loc(hr->scene_depth.capture_program, "u_layer1"), 2);
		glUniform1i(get_uniform_loc(hr->scene_depth.capture_program, "u_layer2"), 3);
		locate_composite_uniforms(hr->scene_depth.compose_program, &hr->scene_depth.locs);
		glGenTextures(2, hr->scene_depth.retained);
		glGenTextures(1, &hr->scene_depth.metadata);
		glGenTextures(1, &hr->scene_depth.output);
		glGenFramebuffers(1, &hr->scene_depth.capture_fb);
		if (!hikaru_graphics_has_native_dispatch()) glGenFramebuffers(1, &hr->scene_depth.output_fb);
	}
	if (hr->scene_depth.failed || hr->scene_depth.width != width || hr->scene_depth.height != height) {
		allocate_depth_image(hr->scene_depth.metadata, GL_RG32UI, GL_RG_INTEGER, GL_UNSIGNED_INT, width, height);
		static const GLenum targets[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
		glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, hr->scene_depth.metadata, 0);
		glDrawBuffers(2, targets);
		const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		glDrawBuffers(1, targets);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
		if (status != GL_FRAMEBUFFER_COMPLETE) goto failed;
		glBindFramebuffer(GL_FRAMEBUFFER, hr->scene_depth.capture_fb);
		glDisable(GL_SCISSOR_TEST);
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		glClearColor(1, 1, 1, 0);
		for (unsigned i = 0; i < 2; ++i) {
			allocate_depth_image(hr->scene_depth.retained[i], GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, width, height);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hr->scene_depth.retained[i], 0);
			if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
				goto failed;
			glClear(GL_COLOR_BUFFER_BIT);
		}
		hr->scene_depth.width = width;
		hr->scene_depth.height = height;
	}
	if (hr->scene_depth.failed || hr->scene_depth.output_width != hr->base.width || hr->scene_depth.output_height != hr->base.height) {
		allocate_depth_image(hr->scene_depth.output, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT,
		                     GL_UNSIGNED_INT, hr->base.width, hr->base.height);
		if (hr->scene_depth.output_fb) {
			/* A dedicated real-GL FBO also works when the host draws to framebuffer zero. */
			static const GLenum none = GL_NONE;
			glBindFramebuffer(GL_FRAMEBUFFER, hr->scene_depth.output_fb);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, hr->scene_depth.output, 0);
			glDrawBuffers(1, &none);
			glReadBuffer(GL_NONE);
			if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
				goto failed;
		}
		hr->scene_depth.output_width = hr->base.width;
		hr->scene_depth.output_height = hr->base.height;
	}
	glBindTexture(GL_TEXTURE_2D, 0);
	if (glGetError() != GL_NO_ERROR) goto failed;
	hr->scene_depth.failed = false;
	return;

failed:
	/* Keep the color frame available. Retry on a size or selection change. */
	release_scene_depth(hr);
	glBindFramebuffer(GL_FRAMEBUFFER, hr->base.target_fbo);
	glBindTexture(GL_TEXTURE_2D, 0);
	(void)glGetError();
	hr->scene_depth.enabled = hr->scene_depth.failed = true;
	hr->scene_depth.width = width;
	hr->scene_depth.height = height;
	hr->scene_depth.output_width = hr->base.width;
	hr->scene_depth.output_height = hr->base.height;
	fprintf(stderr, "Hikaru scene depth unavailable at %ux%u (output %ux%u)\n",
	        width, height, hr->base.width, hr->base.height);
}

static void
release_scene_depth(hikaru_renderer_t *hr)
{
	if (hr->scene_depth.capture_fb) glDeleteFramebuffers(1, &hr->scene_depth.capture_fb);
	if (hr->scene_depth.output_fb) glDeleteFramebuffers(1, &hr->scene_depth.output_fb);
	glDeleteTextures(1, &hr->scene_depth.metadata);
	glDeleteTextures(2, hr->scene_depth.retained);
	glDeleteTextures(1, &hr->scene_depth.output);
	vk_renderer_destroy_program(hr->scene_depth.capture_program);
	vk_renderer_destroy_program(hr->scene_depth.compose_program);
	memset(&hr->scene_depth, 0, sizeof(hr->scene_depth));
}

static int
build_fb_state (hikaru_renderer_t *hr)
{
	static const GLenum targets[] = { GL_COLOR_ATTACHMENT0 };
	unsigned i;

	/* Compile the framebuffer GLSL program and retrieve the uniforms. */
	hr->framebuffer.program =
		vk_renderer_compile_program (fb_vs_source, fb_fs_source);
	if (!hr->framebuffer.program) return -1;
	VK_ASSERT_NO_GL_ERROR ();

	locate_composite_uniforms(hr->framebuffer.program, &hr->framebuffer.locs);
	hr->framebuffer.peel_composite.program = vk_renderer_compile_program(fb_vs_source, peel_fs_source);
	if (!hr->framebuffer.peel_composite.program) return -1;
	hr->framebuffer.peel_composite.u_color = get_uniform_loc(hr->framebuffer.peel_composite.program, "u_front");
	hr->framebuffer.peel_composite.u_metadata = get_uniform_loc(hr->framebuffer.peel_composite.program, "u_peel_meta");
	hr->framebuffer.peel_composite.u_mode = get_uniform_loc(hr->framebuffer.peel_composite.program, "u_peel_mode");
	/* Sampler types must select different units even before the first draw. */
	glUseProgram(hr->framebuffer.peel_composite.program);
	glUniform1i(hr->framebuffer.peel_composite.u_color, 0);
	glUniform1i(hr->framebuffer.peel_composite.u_metadata, 2);

	/* Scene depth is sampleable for exact per-pixel transparency peeling. */
	glGenFramebuffers (NUM_FRAMEBUFFERS, hr->framebuffer.fb);
	glGenTextures (NUM_FRAMEBUFFERS, hr->framebuffer.cb);
	glGenTextures (NUM_FRAMEBUFFERS, hr->framebuffer.db);
	VK_ASSERT_NO_GL_ERROR ();

	for (i = 0; i < NUM_FRAMEBUFFERS; i++) {

		/* Bind the i'th framebuffer */
		glBindFramebuffer (GL_FRAMEBUFFER, hr->framebuffer.fb[i]);
		VK_ASSERT_NO_GL_ERROR ();

		/* Create and attach a texture as color buffer. */
		glBindTexture (GL_TEXTURE_2D, hr->framebuffer.cb[i]);
		VK_ASSERT_NO_GL_ERROR ();
		glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, 640, 480, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		VK_ASSERT_NO_GL_ERROR ();
		/* Storage allocated above; no pixel upload yet. */
		VK_ASSERT_NO_GL_ERROR ();
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		VK_ASSERT_NO_GL_ERROR ();
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		VK_ASSERT_NO_GL_ERROR ();

		glFramebufferTexture2D (GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		                        GL_TEXTURE_2D, hr->framebuffer.cb[i], 0);
		VK_ASSERT_NO_GL_ERROR ();

		glDrawBuffers (1, targets);
		VK_ASSERT_NO_GL_ERROR ();

		glBindTexture(GL_TEXTURE_2D, hr->framebuffer.db[i]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 640, 480, 0,
		             GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
		                       GL_TEXTURE_2D, hr->framebuffer.db[i], 0);
		VK_ASSERT_NO_GL_ERROR ();

		if (glCheckFramebufferStatus (GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
			return -1;
	}
	glGenFramebuffers(1, &hr->framebuffer.peel_fb);
	glGenTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_color);
	glGenTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_depth);
	glGenTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_meta);
	hr->framebuffer.width = 640;
	hr->framebuffer.height = 480;

	glBindFramebuffer (GL_FRAMEBUFFER, 0);
	VK_ASSERT_NO_GL_ERROR ();

	/* Create the VAO/VBO. */
	glGenVertexArrays (1, &hr->framebuffer.vao);
	glBindVertexArray (hr->framebuffer.vao);
	VK_ASSERT_NO_GL_ERROR ();

	glGenBuffers (1, &hr->framebuffer.vbo);
	glBindBuffer (GL_ARRAY_BUFFER, hr->framebuffer.vbo);
	glBufferData (GL_ARRAY_BUFFER,
	              sizeof (fb_vbo_data), fb_vbo_data, GL_STATIC_DRAW);
	VK_ASSERT_NO_GL_ERROR ();

	glVertexAttribPointer (0, 3, GL_FLOAT, GL_FALSE,
	                       sizeof (fb_vbo_data[0]),
	                       OFFSET (position));
	glVertexAttribPointer (1, 2, GL_FLOAT, GL_FALSE,
	                       sizeof (fb_vbo_data[0]),
	                       OFFSET (texcoords));
	VK_ASSERT_NO_GL_ERROR ();

	glEnableVertexAttribArray (0);
	glEnableVertexAttribArray (1);
	VK_ASSERT_NO_GL_ERROR ();

	glBindVertexArray (0);
	VK_ASSERT_NO_GL_ERROR ();

	return 0;
}

#undef OFFSET

static void
destroy_fb_state (hikaru_renderer_t *hr)
{
	glBindFramebuffer (GL_FRAMEBUFFER, 0);
	if (hr->scene_depth.capture_program || hr->scene_depth.compose_program) release_scene_depth(hr);
	if (hr->framebuffer.vao) glDeleteVertexArrays (1, &hr->framebuffer.vao);
	if (hr->framebuffer.vbo) glDeleteBuffers (1, &hr->framebuffer.vbo);
	glDeleteFramebuffers (NUM_FRAMEBUFFERS, hr->framebuffer.fb);
	glDeleteTextures (NUM_FRAMEBUFFERS, hr->framebuffer.cb);
	glDeleteTextures (NUM_FRAMEBUFFERS, hr->framebuffer.db);
	glDeleteFramebuffers(1, &hr->framebuffer.peel_fb);
	glDeleteTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_color);
	glDeleteTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_depth);
	glDeleteTextures(HIKARU_MAX_PEEL_LAYERS + 1, hr->framebuffer.peel_meta);
	for (unsigned layer = 0; layer <= HIKARU_MAX_PEEL_LAYERS; ++layer)
		hikaru_graphics_delete_occlusion(hr->framebuffer.peel_layer_query[layer]);
	VK_ASSERT_NO_GL_ERROR ();

    glDeleteFramebuffers(2,hr->families.fb);glDeleteFramebuffers(1,&hr->families.color_fb);
    glDeleteTextures(2,hr->families.color);glDeleteTextures(2,hr->families.metadata);
    glDeleteTextures(1,&hr->families.second_depth);
    if(hr->families.program)vk_renderer_destroy_program(hr->families.program);
    memset(&hr->families,0,sizeof(hr->families));
	vk_renderer_destroy_program(hr->framebuffer.peel_composite.program);
	vk_renderer_destroy_program (hr->framebuffer.program);
}

#ifdef HIKARU_VENDOR_TESTING
static unsigned layer_texture_definitions, layer_texture_updates;
#endif

/* Layer writes are not tracked. Compare exact active source bytes; row padding
 * is not uploaded and must not invalidate the retained layer texture. */
static void
upload_layer (hikaru_renderer_t *hr, hikaru_layer_t *layer, unsigned slot,
              GLuint *id, float *mult)
{
	hikaru_layer_texture_t *texture = &hr->layer_upload.textures[slot];
	void *data;
	const uint8_t *source;
	uint64_t start;
	size_t source_size;
	unsigned row_bytes;
	const unsigned width = 640, height = 480;
	const bool new_texture = texture->id == 0;
	bool new_storage, source_unchanged = false;

	LOG ("uploading LAYER %s", get_layer_str (layer));

	if (layer->format == HIKARU_FORMAT_ABGR1555) row_bytes = 640 * 2;
	else if (layer->format == HIKARU_FORMAT_A2BGR10) row_bytes = 640 * 4;
	else VK_ABORT("unsupported Hikaru layer format");
	start = (uint64_t)layer->y0 * 4096 + (uint64_t)layer->x0 * 4;
	if (!valid_layer_span(hr->gpu->fb, layer->x0, layer->y0, row_bytes)) VK_ABORT("Hikaru layer upload exceeds framebuffer");
	data = vk_buffer_get_ptr (hr->gpu->fb, (uint32_t)start);
	if (!data) VK_ABORT("invalid Hikaru layer address");
	source = data;
	source_size = (size_t) row_bytes * height;

	new_storage = new_texture || !texture->storage_valid ||
	              texture->format != layer->format ||
	              texture->width != width || texture->height != height;
	if (texture->id && texture->storage_valid && !new_storage &&
	    texture->source_valid && texture->source_format == layer->format &&
	    texture->source_x == layer->x0 && texture->source_y == layer->y0 &&
	    texture->source_snapshot &&
	    texture->source_snapshot_capacity >= source_size) {
		source_unchanged = true;
		for (unsigned row = 0; row < height; ++row) {
			if (memcmp (source + (size_t) row * 4096,
			            texture->source_snapshot + (size_t) row * row_bytes,
			            row_bytes) != 0) {
				source_unchanged = false;
				break;
			}
		}
	}
	if (source_unchanged) {
		*id = texture->id;
		*mult = layer->format == HIKARU_FORMAT_ABGR1555 ? 1.0f : 4.0f;
		VK_ASSERT_NO_GL_ERROR ();
		return;
	}

	/* A failed upload may already have changed GL storage. Keep the old
	 * snapshot ineligible until a complete upload has succeeded. */
	texture->source_valid = false;
	if (new_storage) texture->storage_valid = false;

	if (new_texture) {
		glGenTextures (1, &texture->id);
		if (!texture->id) VK_ABORT("could not allocate Hikaru layer texture");
	}
	*id = texture->id;
	glActiveTexture (GL_TEXTURE0 + 0);
	glBindTexture (GL_TEXTURE_2D, texture->id);
	VK_ASSERT_NO_GL_ERROR ();

	if (new_texture) {
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
	}

	glPixelStorei (GL_UNPACK_ALIGNMENT, 1);
	glPixelStorei (GL_UNPACK_SKIP_ROWS, 0);
	glPixelStorei (GL_UNPACK_SKIP_PIXELS, 0);
	switch (layer->format) {
	case HIKARU_FORMAT_ABGR1555:
		if (!hr->layer_upload.abgr1555_staging) {
			hr->layer_upload.abgr1555_staging = malloc (width * height * 2);
			if (!hr->layer_upload.abgr1555_staging)
				VK_ABORT("could not allocate Hikaru layer staging buffer");
		}
		if (!decode_layer_abgr1555_into (hr->gpu->fb, layer->x0, layer->y0,
		                                 hr->layer_upload.abgr1555_staging))
			VK_ABORT("could not decode Hikaru layer pixels");
		glPixelStorei (GL_UNPACK_ROW_LENGTH, width);
		const int uploaded = upload_abgr16 (new_storage, 0, GL_RGB5_A1, width, height,
		                                    GL_UNSIGNED_SHORT_1_5_5_5_REV,
		                                    hr->layer_upload.abgr1555_staging,
		                                    &hr->layer_upload.rgba8_staging,
		                                    &hr->layer_upload.rgba8_staging_size);
		if (uploaded) VK_ABORT("could not upload Hikaru layer pixels");

		*mult = 1.0f;
		break;
	case HIKARU_FORMAT_A2BGR10:
		glPixelStorei (GL_UNPACK_ROW_LENGTH, 1024);
		if (new_storage)
			glTexImage2D (GL_TEXTURE_2D, 0, GL_RGB10_A2, width, height, 0,
			              GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, data);
		else
			glTexSubImage2D (GL_TEXTURE_2D, 0, 0, 0, width, height,
			                 GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, data);

		*mult = 4.0f;
		break;
	default:
		VK_ASSERT (0);
	}
	glPixelStorei (GL_UNPACK_ROW_LENGTH, 0);
	VK_ASSERT_NO_GL_ERROR ();
	if (new_storage) {
		texture->format = layer->format;
		texture->width = width;
		texture->height = height;
		texture->storage_valid = true;
#ifdef HIKARU_VENDOR_TESTING
		++layer_texture_definitions;
#endif
	} else {
#ifdef HIKARU_VENDOR_TESTING
		++layer_texture_updates;
#endif
	}

	/* Snapshot allocation is optional: if memory is tight, keep uploading
	 * normally and retry the cache on a later successful upload. */
	if (texture->source_snapshot_capacity < source_size) {
		uint8_t *snapshot = realloc (texture->source_snapshot, source_size);
		if (snapshot) {
			texture->source_snapshot = snapshot;
			texture->source_snapshot_capacity = source_size;
		}
	}
	if (texture->source_snapshot &&
	    texture->source_snapshot_capacity >= source_size) {
		for (unsigned row = 0; row < height; ++row)
			memcpy (texture->source_snapshot + (size_t) row * row_bytes,
			        source + (size_t) row * 4096, row_bytes);
		texture->source_format = layer->format;
		texture->source_x = layer->x0;
		texture->source_y = layer->y0;
		texture->source_valid = true;
	} else {
		texture->source_valid = false;
	}
}

static void
destroy_layer_upload (hikaru_renderer_t *hr)
{
	bool deleted_texture = false;
	for (unsigned i = 0; i < NUMELEM (hr->layer_upload.textures); ++i) {
		hikaru_layer_texture_t *texture = &hr->layer_upload.textures[i];
		if (texture->id) {
			glDeleteTextures (1, &texture->id);
			deleted_texture = true;
		}
		free (texture->source_snapshot);
		memset (texture, 0, sizeof (*texture));
	}
	free (hr->layer_upload.abgr1555_staging);
	hr->layer_upload.abgr1555_staging = NULL;
	free (hr->layer_upload.rgba8_staging);
	hr->layer_upload.rgba8_staging = NULL;
	hr->layer_upload.rgba8_staging_size = 0;
	if (deleted_texture) VK_ASSERT_NO_GL_ERROR ();
}

/* TODO make use of the framebuffer configuration in the GPU:1A registers,
 * right now it only uses the information in the 781/181 commands. */
static void
resize_3d_targets (hikaru_renderer_t *hr)
{
	const unsigned width = hr->base.internal_width, height = hr->base.internal_height;
	if (width == hr->framebuffer.width && height == hr->framebuffer.height) return;
	glActiveTexture (GL_TEXTURE0);
	glDisable (GL_SCISSOR_TEST);
	glColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDepthMask (GL_TRUE);
	glClearColor (0, 0, 0, 0);
	vk_renderer_clear_depth (1.0);
	for (unsigned i = 0; i < NUM_FRAMEBUFFERS; ++i) {
		glBindFramebuffer (GL_FRAMEBUFFER, hr->framebuffer.fb[i]);
		glBindTexture (GL_TEXTURE_2D, hr->framebuffer.cb[i]);
		glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glBindTexture(GL_TEXTURE_2D, hr->framebuffer.db[i]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, width, height, 0,
		             GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		if (glGetError () != GL_NO_ERROR || glCheckFramebufferStatus (GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
			VK_ABORT ("Cannot allocate Hikaru 3D render targets at %ux%u", width, height);
		/* Either target may be sampled before it is next drawn. */
		glClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	}
	/* Peel images resize lazily under the current transparency budget; a
	 * resolution change must not eagerly recreate the old layer count. */
	hr->framebuffer.width = width;
	hr->framebuffer.height = height;
}

static void
composite_framebuffers (hikaru_renderer_t *hr, GLuint n1, GLuint n2,
                        GLuint layer1, GLuint layer2, float mult1, float mult2,
                        float factor, bool depth_output)
{
    hikaru_gpu_t *gpu = hr->gpu;
    const uint32_t direct = REG1AUNIT(0, 0x38);
	const GLuint *scene = depth_output ? hr->scene_depth.retained : hr->framebuffer.cb;
	const hikaru_composite_uniforms_t *locs = depth_output ? &hr->scene_depth.locs : &hr->framebuffer.locs;
	GLuint f = n1 < 2 ? scene[n1] : n1 == 2 ? layer1 : layer2;
	GLuint b = n2 < 2 ? scene[n2] : n2 == 2 ? layer1 : layer2;
	/* Composite all the buffers (front, back, layers). */
	glUseProgram(depth_output ? hr->scene_depth.compose_program : hr->framebuffer.program);
	VK_ASSERT_NO_GL_ERROR ();

	const GLuint textures[] = {f, b, f != layer1 && b != layer1 ? layer1 : 0,
	                           f != layer2 && b != layer2 ? layer2 : 0};
	for (unsigned i = 0; i < NUMELEM(textures); ++i) {
		glActiveTexture(GL_TEXTURE0 + i);
		glBindTexture(GL_TEXTURE_2D, textures[i]);
	}
	VK_ASSERT_NO_GL_ERROR ();

	glUniform1i (locs->u_front,  0);
	glUniform1i (locs->u_back,   1);
	glUniform1i (locs->u_layer1, 2);
	glUniform1i (locs->u_layer2, 3);
	glUniform1f (locs->u_factor, factor);
	glUniform1f(locs->u_mult_f, n1 == 2 ? mult1 : n1 == 3 ? mult2 : 1.0f);
	glUniform1f(locs->u_mult_b, n2 == 2 ? mult1 : n2 == 3 ? mult2 : 1.0f);
	/* A layer selected by the combiner is already included in front/back. */
	glUniform1f(locs->u_mult_1,
	            layer1 && f != layer1 && b != layer1 ? mult1 : 0.0f);
	glUniform1f(locs->u_mult_2,
	            layer2 && f != layer2 && b != layer2 ? mult2 : 0.0f);
    glUniform1i(locs->u_direct_1, !!(direct & 1));
    glUniform1i(locs->u_direct_2, !!(direct & 2));
	glUniform1i(locs->u_keyed_1, !!(REG1AUNIT(0, 0x3C) & 2));
	glUniform1i(locs->u_keyed_2, !!(REG1AUNIT(0, 0x3C) & 4));
	glUniform1i(locs->u_invert_f, n1 >= 2);
	glUniform1i(locs->u_invert_b, n2 >= 2);
	glUniform1f(locs->u_layer_x_scale,
	    MIN2(1.0f, (hr->base.internal_height * 4.0f) / (hr->base.internal_width * 3.0f)));
	VK_ASSERT_NO_GL_ERROR ();

	glBindVertexArray (hr->framebuffer.vao);
	VK_ASSERT_NO_GL_ERROR ();

	glDrawArrays (GL_TRIANGLE_STRIP, 0, 4);
	VK_ASSERT_NO_GL_ERROR ();
	if (!depth_output)
		memcpy(hr->last_composite.textures, textures, sizeof(textures));
}

bool
hikaru_renderer_recompose(vk_renderer_t *renderer, unsigned width, unsigned height)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *)renderer;
	if (hr->last_composite.width != width || hr->last_composite.height != height)
		return false;

	const unsigned view_width = hr->last_composite.view_width;
	const unsigned view_height = hr->last_composite.view_height;
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	glDisable(GL_POLYGON_OFFSET_FILL);
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glViewport((width - view_width) / 2, (height - view_height) / 2, view_width, view_height);

	// The color compositor retains its uniforms. Depth uses a separate
	// program, and the scene and bitmap textures live until the next draw.
	glUseProgram(hr->framebuffer.program);
	for (unsigned i = 0; i < NUMELEM(hr->last_composite.textures); ++i) {
		glActiveTexture(GL_TEXTURE0 + i);
		glBindTexture(GL_TEXTURE_2D, hr->last_composite.textures[i]);
	}
	glBindVertexArray(hr->framebuffer.vao);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	return glGetError() == GL_NO_ERROR;
}

static void
compose_output_depth(hikaru_renderer_t *hr, GLuint n1, GLuint n2, GLuint layer1, GLuint layer2,
                     float mult1, float mult2, float factor)
{
	/* Native framebuffer zero represents its presentation image. Attaching
	 * depth to it retains the color pass's native row orientation. */
	if (hr->scene_depth.output_fb)
		glBindFramebuffer(GL_FRAMEBUFFER, hr->scene_depth.output_fb);
	else
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, hr->scene_depth.output, 0);
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_ALWAYS);
	glDepthMask(GL_TRUE);
	vk_renderer_clear_depth(0.0f);
	glClear(GL_DEPTH_BUFFER_BIT);
	composite_framebuffers(hr, n1, n2, layer1, layer2, mult1, mult2, factor, true);
	if (hr->scene_depth.output_fb)
		glBindFramebuffer(GL_FRAMEBUFFER, hr->base.target_fbo);
	else
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDisable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	vk_renderer_clear_depth(1.0f);
	hr->scene_depth.ready = true;
}

static void
draw (hikaru_renderer_t *hr)
{
	hr->last_composite.width = 0;
    /* Capture packets do no GL work. Queries and CPU counters stay with the
     * real graphics owner, and the native backends collect their own costs. */
    if (!hr->capture_only && !hikaru_graphics_has_native_dispatch()) {
        if (!hr->diagnostics_checked) {
            hr->diagnostics = hikaru_gl_diagnostics_create();
            hr->diagnostics_checked = true;
        }
        hikaru_gl_diagnostics_begin_frame(hr->diagnostics);
    }
	hikaru_gpu_t *gpu = hr->gpu;
	GLuint n1, n2, layer1 = 0, layer2 = 0;
	float factor, mult1 = 0.0f, mult2 = 0.0f;

	/* Figure out the GPU framebuffer assignments */
	VK_LOG ("FRAMEBUFFER 781=%08X 181=%08X", gpu->fb_config._781, gpu->fb_config._181);

	n1 = gpu->fb_config.num_1;
	n2 = gpu->fb_config.num_2;

	factor = 0.0f;
	if (gpu->fb_config.blend)
		factor = gpu->fb_config.alpha * (1.0f / 255);


	resize_3d_targets (hr);
	hr->scene_depth.ready = false;
	if (hr->scene_depth.enabled) prepare_scene_depth(hr);
	else if (hr->scene_depth.capture_program) release_scene_depth(hr);

	/* We only care about unit 0 for now. (Unit 1 is probably only used
	 * for the dual-monitor case.) */
	if (layer_selected(gpu, 0) &&
	    !hr->debug.flags[HR_DEBUG_NO_LAYER1])
		upload_layer (hr, &LAYERS.layer[0][0], 0, &layer1, &mult1);

	if (layer_selected(gpu, 1) &&
	    !hr->debug.flags[HR_DEBUG_NO_LAYER2])
		upload_layer (hr, &LAYERS.layer[0][1], 1, &layer2, &mult2);


	/* FBO handles and color texture handles occupy separate namespaces. */
	glBindFramebuffer (GL_FRAMEBUFFER, hr->framebuffer.fb[n1 < 2 ? n1 : 0]);
	VK_ASSERT_NO_GL_ERROR ();

	/* A frame with no new meshes keeps the last completed scene, as the
	 * board's displayed buffer does; clearing here turned the 3D
	 * background black on alternate frames while the 2D layers stayed. */
	{
		unsigned meshes = 0;
		for (unsigned vp = 0; vp < 8; ++vp)
			for (unsigned type = 0; type < 8; ++type)
				meshes += hr->num_meshes[vp][type];
		if (meshes)
			draw_scene (hr);
	}
	VK_ASSERT_NO_GL_ERROR ();

	glBindFramebuffer (GL_FRAMEBUFFER, hr->base.target_fbo);
	/* Preserve the selected output aspect ratio on resized and high-DPI host
	 * drawables, clearing the unused bars. */
	const unsigned output_width = hr->base.width;
	const unsigned output_height = hr->base.height;
	const float output_aspect_ratio = hr->base.output_aspect_ratio;
	unsigned view_width, view_height;
	if ((double) output_width > (double) output_height * output_aspect_ratio) {
		view_height = output_height;
		view_width = (unsigned) lroundf(output_height * output_aspect_ratio);
	} else {
		view_width = output_width;
		view_height = (unsigned) lroundf(output_width / output_aspect_ratio);
	}
	if (view_width > output_width) view_width = output_width;
	if (view_height > output_height) view_height = output_height;
	glDisable (GL_SCISSOR_TEST);
	glColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glClearColor (0.0f, 0.0f, 0.0f, 1.0f);
	glClear (GL_COLOR_BUFFER_BIT);
	glViewport ((output_width - view_width) / 2, (output_height - view_height) / 2,
	            view_width, view_height);
	VK_ASSERT_NO_GL_ERROR ();


	/* Setup the GL state for 2D drawing. */
	glDisable (GL_DEPTH_TEST);
	glDisable (GL_BLEND);
	glDisable (GL_POLYGON_OFFSET_FILL);
	VK_ASSERT_NO_GL_ERROR ();


	composite_framebuffers(hr, n1, n2, layer1, layer2, mult1, mult2, factor, false);
	if (hr->scene_depth.enabled && !hr->scene_depth.failed)
		compose_output_depth(hr, n1, n2, layer1, layer2, mult1, mult2, factor);
	/* Opt-in diagnosis for distinguishing a black composite from a host
	 * presentation failure; disabled during normal gameplay. */
	if (getenv ("HIKARU_TRACE_FRAME")) {
		static unsigned frame;
		if ((frame++ % 120) == 0 && view_width && view_height) {
			unsigned char pixel[4] = {0}, internal[4] = {0};
			char master[256], slave[256];
			unsigned mesh_count = 0, triangle_count = 0;
			for (unsigned vp = 0; vp < 8; ++vp)
				for (unsigned type = 0; type < 8; ++type) {
					mesh_count += hr->num_meshes[vp][type];
					for (unsigned m = 0; m < hr->num_meshes[vp][type]; ++m)
						triangle_count += hr->mesh_list[vp][type][m].num_tris;
				}
			if (hr->packet_trace) {
				snprintf(master, sizeof(master), "%s", hr->trace_master);
				snprintf(slave, sizeof(slave), "%s", hr->trace_slave);
			} else {
				hikaru_t *machine = (hikaru_t *) gpu->base.mach;
				snprintf (master, sizeof(master), "%s", vk_cpu_get_debug_string (machine->sh_m));
				snprintf (slave, sizeof(slave), "%s", vk_cpu_get_debug_string (machine->sh_s));
			}
			GLint pack_buffer, pack_alignment, pack_row_length, pack_skip_rows, pack_skip_pixels, read_fbo, draw_buffer;
			glGetIntegerv (GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
			glGetIntegerv (GL_DRAW_BUFFER0, &draw_buffer);
			glGetIntegerv (GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
			glGetIntegerv (GL_PACK_ALIGNMENT, &pack_alignment);
			glGetIntegerv (GL_PACK_ROW_LENGTH, &pack_row_length);
			glGetIntegerv (GL_PACK_SKIP_ROWS, &pack_skip_rows);
			glGetIntegerv (GL_PACK_SKIP_PIXELS, &pack_skip_pixels);
			glBindBuffer (GL_PIXEL_PACK_BUFFER, 0);
			glPixelStorei (GL_PACK_ALIGNMENT, 1);
			glPixelStorei (GL_PACK_ROW_LENGTH, 0);
			glPixelStorei (GL_PACK_SKIP_ROWS, 0);
			glPixelStorei (GL_PACK_SKIP_PIXELS, 0);
			glReadPixels ((GLint) (output_width / 2), (GLint) (output_height / 2),
			              1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
			glBindFramebuffer (GL_READ_FRAMEBUFFER, hr->framebuffer.fb[n1 < 2 ? n1 : 0]);
			glReadPixels (hr->base.internal_width / 2, hr->base.internal_height / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, internal);
			glBindFramebuffer (GL_READ_FRAMEBUFFER, (GLuint) read_fbo);
			glPixelStorei (GL_PACK_ALIGNMENT, pack_alignment);
			glPixelStorei (GL_PACK_ROW_LENGTH, pack_row_length);
			glPixelStorei (GL_PACK_SKIP_ROWS, pack_skip_rows);
			glPixelStorei (GL_PACK_SKIP_PIXELS, pack_skip_pixels);
			glBindBuffer (GL_PIXEL_PACK_BUFFER, (GLuint) pack_buffer);
			fprintf (stderr, "Hikaru frame %u: target=%u draw=%x size=%ux%u buffers=%u,%u layers=%u,%u meshes=%u triangles=%u cp=%08x/%u textures=%llu/%llu/%llu center=%02x%02x%02x%02x scene=%02x%02x%02x%02x %s %s\n",
			         frame, hr->base.target_fbo, (unsigned)draw_buffer, output_width, output_height, n1, n2,
			         LAYERS.layer[0][0].enabled, LAYERS.layer[0][1].enabled,
			         mesh_count, triangle_count, gpu->cp.pc, gpu->cp.is_running,
			         (unsigned long long)hr->textures.uploads, (unsigned long long)hr->textures.invalidations, (unsigned long long)hr->textures.wrap_updates,
			         pixel[0], pixel[1], pixel[2], pixel[3],
			         internal[0], internal[1], internal[2], internal[3], master, slave);
		}
	}

	glBindVertexArray (0);
	glUseProgram (0);
	VK_ASSERT_NO_GL_ERROR ();
    hikaru_gl_diagnostics_end_frame(hr->diagnostics, true);
	hr->last_composite.width = output_width;
	hr->last_composite.height = output_height;
	hr->last_composite.view_width = view_width;
	hr->last_composite.view_height = view_height;
}

/****************************************************************************
 Interface
****************************************************************************/

static void
hikaru_renderer_begin_frame (vk_renderer_t *renderer)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *) renderer;
	unsigned vpi, i;

	hr->meshes.variant.full = ~0;
	clear_frame_meshes (hr);

	hr->num_vps = 0;
	hr->num_mvs = 0;
	hr->num_alternate_mvs = 0;
	hr->num_instances = 0;
	hr->num_mats = 0;
	hr->num_texs = 0;
	hr->num_lss = 0;

	for (vpi = 0; vpi < 8; vpi++)
		for (i = 0; i < 8; i++)
			hr->num_meshes[vpi][i] = 0;
	hr->total_meshes = 0;

	update_debug_flags (hr);

	if (!hr->capture_only) VK_ASSERT_NO_GL_ERROR ();
}

#ifdef HIKARU_VENDOR_TESTING
/* Exercise the real mesh append path across the original 4096-entry limit. */
int hikaru_vendor_test_frame_state_growth(vk_renderer_t *renderer)
{
    hikaru_renderer_t *hr = (hikaru_renderer_t *)renderer;
    hikaru_gpu_t *gpu = hr->gpu;
    /* Anonymous GPU state has no C11 type name; copy its bytes. */
    void *saved = malloc(sizeof(gpu->state));
    if (!saved) return 0;
    memcpy(saved, &gpu->state, sizeof(gpu->state));
    hikaru_renderer_begin_frame(renderer);
    VP0.depth.func = 0;
    POLY.type = HIKARU_POLYTYPE_OPAQUE;
    MV.has_alternate = true;
    MV.total = 0;
    for (unsigned i = 0; i < 4098; ++i) {
        VP0.clip.r = (float)i;
        MAT0.diffuse[0] = (uint8_t)i;
        TEX0._0C1 = i;
        LS0.flags = i;
        MV.table[0].mtx[0][0] = (float)i;
        MV.alternate.mtx[0][0] = (float)i;
        hikaru_renderer_begin_mesh(renderer, i, false);
        hikaru_renderer_end_mesh(renderer, i + 1);
    }
    int ok = hr->num_vps == 4098 && hr->num_mats == 4098 &&
        hr->num_texs == 4098 && hr->num_lss == 4098 && hr->num_mvs == 4098 &&
        hr->num_alternate_mvs == 4098;
    for (unsigned i = 0; i < 4098; i += 4097) {
        hikaru_mesh_t *mesh = &hr->mesh_list[0][HIKARU_POLYTYPE_OPAQUE][i];
        ok = ok && mesh->vp_index == i && mesh->mat_index == i && mesh->tex_index == i &&
            mesh->ls_index == i && mesh->mv_index == i && mesh->alternate_mv_index == i &&
            hr->vp_list[mesh->vp_index].clip.r == (float)i &&
            hr->mat_list[mesh->mat_index].diffuse[0] == (uint8_t)i &&
            hr->tex_list[mesh->tex_index]._0C1 == i && hr->ls_list[mesh->ls_index].flags == i &&
            hr->mv_list[mesh->mv_index].mtx[0][0] == (float)i &&
            hr->alternate_mv_list[mesh->alternate_mv_index].mtx[0][0] == (float)i;
    }
    hikaru_renderer_begin_frame(renderer);
    ok = ok && !hr->num_vps && !hr->num_mats && !hr->num_texs && !hr->num_lss &&
        !hr->num_mvs && !hr->num_alternate_mvs && !hr->total_meshes &&
        !hr->num_meshes[0][HIKARU_POLYTYPE_OPAQUE];
    VP0.clip.r = 73.0f;
    hikaru_renderer_begin_mesh(renderer, 0, false);
    hikaru_renderer_end_mesh(renderer, 1);
    hikaru_mesh_t *first = &hr->mesh_list[0][HIKARU_POLYTYPE_OPAQUE][0];
    ok = ok && first->vp_index == 0 && hr->vp_list[0].clip.r == 73.0f;
    hikaru_renderer_begin_frame(renderer);
    memcpy(&gpu->state, saved, sizeof(gpu->state));
    free(saved);
    return ok;
}
#endif

static void
hikaru_renderer_end_frame (vk_renderer_t *renderer)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *) renderer;

	VK_ASSERT_NO_GL_ERROR ();
	/* A host frame can end while the CP is partway through a mesh. Finish
	 * this batch before drawing and clearing the next frame's mesh list. */
	hikaru_gpu_cp_finish_mesh (hr->gpu);

	draw (hr);
	reset_vertex_chunks(hr);
	VK_ASSERT_NO_GL_ERROR ();

	LOG (" ==== RENDSTATE STATISTICS ==== ");
	LOG ("  vp  : %u", hr->num_vps);
	LOG ("  mv  : %u", hr->num_mvs);
	LOG ("  mat : %u", hr->num_mats);
	LOG ("  tex : %u", hr->num_texs);
	LOG ("  ls  : %u", hr->num_lss);
}

static void
hikaru_renderer_reset (vk_renderer_t *renderer)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *)renderer;
	hr->scene_depth.ready = hr->scene_depth.capture_writers = false;
	hr->scene_depth.width = 0;
    hikaru_gl_diagnostics_end_frame(hr->diagnostics, false);
	hikaru_gl_fragment_list_reset(hr->fragment_lists.state);
	hr->fragment_lists.collecting = hr->fragment_lists.failed = false;
	clear_frame_meshes (hr);
	hikaru_renderer_invalidate_texcache (renderer, NULL);
	((hikaru_renderer_t *)renderer)->textures.cpu_dirty = false;
	((hikaru_renderer_t *)renderer)->capture_started = false;
	((hikaru_renderer_t *)renderer)->capture_invalidate_all = false;
	/* Host strip carry is not part of a machine snapshot. Never connect
	 * restored/reset geometry to vertices from the discarded timeline. */
	((hikaru_renderer_t *)renderer)->push.num_verts = 0;
	((hikaru_renderer_t *)renderer)->push.num_tris = 0;
	memset(((hikaru_renderer_t *)renderer)->framebuffer.peel_hint, 0,
	       sizeof(((hikaru_renderer_t *)renderer)->framebuffer.peel_hint));
}

HikaruFrame *
hikaru_frame_create(void)
{
	HikaruFrame *frame = calloc(1, sizeof(*frame));
	if (!frame) return NULL;
	frame->capture = calloc(1, sizeof(*frame->capture));
	frame->fb = vk_buffer_le32_new(8u * 1024 * 1024, 0);
	frame->texram[0] = vk_buffer_le32_new(4u * 1024 * 1024, 0);
	frame->texram[1] = vk_buffer_le32_new(4u * 1024 * 1024, 0);
	if (!frame->capture || !frame->fb || !frame->texram[0] || !frame->texram[1]) {
		hikaru_frame_destroy(frame);
		return NULL;
	}
	frame->capture->capture_only = true;
	frame->capture->base.begin_frame = hikaru_renderer_begin_frame;
	init_debug_flags(frame->capture);
	return frame;
}

void
hikaru_frame_destroy(HikaruFrame *frame)
{
	if (!frame) return;
	hikaru_renderer_t *hr = frame->capture;
	if (hr) {
		/* Packets never own GL resources after draw returns. Even an aborted
		 * context teardown must not make this CPU-only destructor invoke GL. */
		for (unsigned vp = 0; vp < 8; ++vp)
			for (unsigned type = 0; type < 8; ++type) {
				for (unsigned i = 0; i < hr->num_meshes[vp][type]; ++i)
					free(hr->mesh_list[vp][type][i].cpu_vertices);
				free(hr->mesh_list[vp][type]);
			}
		for (unsigned i = 0; i < VERTEX_CHUNK_COUNT; ++i) free(hr->vertex_chunks[i].data);
		free(hr->vp_list); free(hr->mv_list); free(hr->alternate_mv_list);
		free(hr->mat_list); free(hr->tex_list); free(hr->ls_list);
		free(hr);
	}
	vk_buffer_destroy(&frame->fb);
	vk_buffer_destroy(&frame->texram[0]);
	vk_buffer_destroy(&frame->texram[1]);
	free(frame);
}

vk_renderer_t *
hikaru_renderer_begin_capture(vk_renderer_t *renderer, void *gpu_as_void, HikaruFrame *frame)
{
	hikaru_renderer_t *owner = (hikaru_renderer_t *)renderer;
	hikaru_renderer_t *capture = frame->capture;
	hikaru_gpu_t *gpu = gpu_as_void;
	frame->ready = false;
	capture->gpu = gpu;
	capture->invalidate_all = !owner->capture_started || owner->capture_invalidate_all;
	owner->capture_invalidate_all = false;
	capture->num_invalidations = 0;
	capture->textures.cpu_dirty = false;
	owner->capture_started = true;
	owner->capture_target = capture;
	gpu->renderer = &capture->base;
	vk_renderer_begin_frame(&capture->base);
	/* Only the strip's last few vertices cross packet boundaries. Keeping
	 * this producer-owned assembler separate avoids touching a drawing slot. */
	capture->push.num_verts = owner->push.num_verts;
	memcpy(capture->push.tmp, owner->push.tmp, sizeof(capture->push.tmp));
	capture->push.num_tris = 0;
	return &capture->base;
}

void
hikaru_renderer_end_capture(vk_renderer_t *renderer, void *gpu_as_void)
{
	hikaru_renderer_t *owner = (hikaru_renderer_t *)renderer;
	((hikaru_gpu_t *)gpu_as_void)->renderer = renderer;
	owner->capture_target = NULL;
}

void
hikaru_renderer_seal_capture(vk_renderer_t *renderer, void *gpu_as_void, HikaruFrame *frame)
{
	hikaru_renderer_t *owner = (hikaru_renderer_t *)renderer;
	hikaru_renderer_t *capture = frame->capture;
	hikaru_gpu_t *gpu = gpu_as_void;
	hikaru_gpu_cp_finish_mesh(gpu);
	owner->push.num_verts = capture->push.num_verts;
	memcpy(owner->push.tmp, capture->push.tmp, sizeof(owner->push.tmp));
	VK_ASSERT(gpu->fb->size == frame->fb->size);
	VK_ASSERT(gpu->texram[0]->size == frame->texram[0]->size);
	VK_ASSERT(gpu->texram[1]->size == frame->texram[1]->size);
	freeze_framebuffer(gpu, frame->fb);
	freeze_texture_ram(gpu, frame);
	/* Logical table banks belong to the CP producer. Draws use the immutable
	 * per-mesh material/texhead lists, so copying the legacy prefix is enough
	 * and avoids moving the unused upper banks on every frame. */
	memcpy(&frame->gpu, gpu, offsetof(hikaru_gpu_t, material_high));
	/* A frozen GPU is only a draw-state view. It must expose no live machine,
	 * command RAM, callback, or renderer pointers to the consumer. */
	memset(&frame->gpu.base, 0, sizeof(frame->gpu.base));
	frame->gpu.cmdram = NULL;
	frame->gpu.renderer = NULL;
	frame->gpu.fb = frame->fb;
	frame->gpu.texram[0] = frame->texram[0];
	frame->gpu.texram[1] = frame->texram[1];
	capture->gpu = &frame->gpu;
	capture->packet_trace = true;
	if (getenv("HIKARU_TRACE_FRAME")) {
		hikaru_t *machine = (hikaru_t *)gpu->base.mach;
		snprintf(capture->trace_master, sizeof(capture->trace_master), "%s", vk_cpu_get_debug_string(machine->sh_m));
		snprintf(capture->trace_slave, sizeof(capture->trace_slave), "%s", vk_cpu_get_debug_string(machine->sh_s));
	}
	frame->ready = true;
}

static void
swap_packet_state(hikaru_renderer_t *hr, hikaru_renderer_t *capture)
{
	/* Move CPU payloads, retaining the renderer's context-owned shader,
	 * texture, framebuffer and sorting workspaces on the graphics thread. */
#define SWAP_PACKET_FIELD(field) do { \
	unsigned char saved[sizeof(hr->field)]; \
	memcpy(saved, &hr->field, sizeof(saved)); \
	memcpy(&hr->field, &capture->field, sizeof(saved)); \
	memcpy(&capture->field, saved, sizeof(saved)); \
} while (0)
	SWAP_PACKET_FIELD(gpu);
	SWAP_PACKET_FIELD(vp_list); SWAP_PACKET_FIELD(num_vps); SWAP_PACKET_FIELD(capacity_vps);
	SWAP_PACKET_FIELD(mv_list); SWAP_PACKET_FIELD(num_mvs); SWAP_PACKET_FIELD(capacity_mvs);
	SWAP_PACKET_FIELD(alternate_mv_list); SWAP_PACKET_FIELD(num_alternate_mvs); SWAP_PACKET_FIELD(capacity_alternate_mvs);
	SWAP_PACKET_FIELD(mat_list); SWAP_PACKET_FIELD(num_mats); SWAP_PACKET_FIELD(capacity_mats);
	SWAP_PACKET_FIELD(tex_list); SWAP_PACKET_FIELD(num_texs); SWAP_PACKET_FIELD(capacity_texs);
	SWAP_PACKET_FIELD(ls_list); SWAP_PACKET_FIELD(num_lss); SWAP_PACKET_FIELD(capacity_lss);
	SWAP_PACKET_FIELD(mesh_list); SWAP_PACKET_FIELD(num_meshes); SWAP_PACKET_FIELD(capacity_meshes);
	SWAP_PACKET_FIELD(total_meshes); SWAP_PACKET_FIELD(num_instances);
	for (unsigned i = 0; i < VERTEX_CHUNK_COUNT; ++i) {
		SWAP_PACKET_FIELD(vertex_chunks[i].data);
		SWAP_PACKET_FIELD(vertex_chunks[i].used);
	}
	SWAP_PACKET_FIELD(debug); SWAP_PACKET_FIELD(packet_trace);
	SWAP_PACKET_FIELD(trace_master); SWAP_PACKET_FIELD(trace_slave);
	SWAP_PACKET_FIELD(base.internal_width); SWAP_PACKET_FIELD(base.internal_height);
	SWAP_PACKET_FIELD(transparency_sorting); SWAP_PACKET_FIELD(transparency_peel_capacity);
	SWAP_PACKET_FIELD(transparency_memory_budget);
#undef SWAP_PACKET_FIELD
}

void
hikaru_renderer_draw_packet(vk_renderer_t *renderer, HikaruFrame *frame)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *)renderer;
	hikaru_renderer_t *capture = frame->capture;
	VK_ASSERT(frame->ready && !hr->packet_active);
	release_pending_frame_handles(hr);
	size_t required = 0;
	for (unsigned vp = 0; vp < 8; ++vp)
		for (unsigned type = 0; type < 8; ++type)
			required += capture->num_meshes[vp][type];
	if (required > hr->pending_buffer_capacity) {
		GLuint *buffers = realloc(hr->pending_buffers, required * sizeof(*buffers));
		if (!buffers) VK_ABORT("Hikaru frame resource tracking allocation failed");
		hr->pending_buffers = buffers;
		hr->pending_buffer_capacity = required;
	}
	clear_frame_meshes(hr);
	if (capture->invalidate_all || capture->textures.cpu_dirty)
		hikaru_renderer_invalidate_texcache(renderer, NULL);
	else
		for (unsigned i = 0; i < capture->num_invalidations; ++i)
			hikaru_renderer_invalidate_texcache(renderer, &capture->invalidations[i]);
	swap_packet_state(hr, capture);
	hr->packet_active = true;
	hr->meshes.variant.full = ~UINT64_C(0);
	draw(hr);
#ifdef HIKARU_VENDOR_TESTING
	if (fail_packet_draw_once) {
		fail_packet_draw_once = false;
		VK_ABORT("injected packet draw failure");
	}
#endif
}

void
hikaru_renderer_finish_packet(vk_renderer_t *renderer, HikaruFrame *frame)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *)renderer;
	if (!hr->packet_active) return;
    /* An aborted draw can leave a timestamp pair open. Retire it as invalid
     * without borrowing the emulation thread or waiting for the GPU. */
    hikaru_gl_diagnostics_end_frame(hr->diagnostics, false);
	swap_packet_state(hr, frame->capture);
	hr->packet_active = false;
	frame->ready = false;
	/* Chunk buffers stay with the graphics owner; only packet-local fallback
	 * buffers are queued for deletion. */
	hikaru_renderer_t *capture = frame->capture;
	for (unsigned i = 0; i < VERTEX_CHUNK_COUNT; ++i) {
		VK_ASSERT(!capture->vertex_chunks[i].vbo && !capture->vertex_chunks[i].vao);
		capture->vertex_chunks[i].used = 0;
		capture->vertex_chunks[i].uploaded = false;
	}
	for (unsigned vp = 0; vp < 8; ++vp)
		for (unsigned type = 0; type < 8; ++type)
			for (unsigned i = 0; i < capture->num_meshes[vp][type]; ++i) {
				hikaru_mesh_t *mesh = &capture->mesh_list[vp][type][i];
				if (mesh->vbo) hr->pending_buffers[hr->pending_buffer_count++] = mesh->vbo;
				mesh->vbo = 0;
			}
	release_pending_frame_handles(hr);
}

#ifdef HIKARU_VENDOR_TESTING
/* Exercise the production projection, depth upload, material passes, sorting
 * and peel targets together. The gauge distances are from the NASCAR capture;
 * no game content is needed to reproduce their former D24 collision. */
int hikaru_vendor_test_depth_precision_pixels(void)
{
	/* Equal-depth expectations below exercise peeling's single-layer ties.
	 * A 3.2 context request can return 4.3+, enabling stable fragment lists;
	 * those have their own tie-order coverage in the fragment-list fixture. */
	const bool previous_force_peeling = force_depth_peeling;
	force_depth_peeling = true;
	typedef struct {
		float z, bias;
		unsigned type;
		uint8_t r, g, b, alpha, viewport, pattern;
	} surface_t;
	static const struct {
		const char *name;
		surface_t surfaces[4];
		unsigned count;
		bool reverse;
		uint8_t expected[4], pixel_expected[4];
	} cases[] = {
		{"captured numeral before disk", {
			{772.7384033f,0,HIKARU_POLYTYPE_TRANSPARENT,255,255,255,255,0,0},
			{772.7579346f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,0,204,0,0}},2,false,{255,255,255,255},{255,255,255,255}},
		{"captured disk before numeral", {
			{772.7384033f,0,HIKARU_POLYTYPE_TRANSPARENT,255,255,255,255,0,0},
			{772.7579346f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,0,204,0,0}},2,true,{255,255,255,255},{255,255,255,255}},
		{"real equal depth retains LEQUAL", {
			{772.7384033f,0,HIKARU_POLYTYPE_TRANSPARENT,255,255,255,255,0,0},
			{772.7384033f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,0,204,0,0}},2,false,{51,51,51,255},{51,51,51,255}},
		{"nearby world remains visible", {
			{3,0,HIKARU_POLYTYPE_OPAQUE,0,255,0,255,0,0},
			{772.7579346f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,0,204,0,0}},2,false,{0,255,0,255},{0,255,0,255}},
		{"close peel layers remain distinct", {
			{772.7384033f,0,HIKARU_POLYTYPE_TRANSLUCENT,255,0,0,128,0,0},
			{772.7403564f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,255,128,0,0}},2,false,{128,0,64,255},{128,0,64,255}},
		{"close opaque occlusion", {
			{772.7384033f,0,HIKARU_POLYTYPE_OPAQUE,255,0,0,255,0,0},
			{772.7403564f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,255,128,0,0}},2,false,{255,0,0,255},{255,0,0,255}},
		{"equal translucent depth retains ordering", {
			{772.7384033f,0,HIKARU_POLYTYPE_TRANSLUCENT,255,0,0,128,0,0},
			{772.7384033f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,255,128,0,0}},2,false,{64,0,128,255},{0,0,128,255}},
		{"close layers across half-depth transition", {
			{315.2290216f,0,HIKARU_POLYTYPE_TRANSLUCENT,255,0,0,128,0,0},
			{315.2298897f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,255,128,0,0}},2,false,{128,0,64,255},{128,0,64,255}},
		{"equal layers at half-depth transition", {
			{315.2293472f,0,HIKARU_POLYTYPE_TRANSLUCENT,255,0,0,128,0,0},
			{315.2293472f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,255,128,0,0}},2,false,{64,0,128,255},{0,0,128,255}},
		{"close layers around code sixteen million", {
			{58663.5857042f,0,HIKARU_POLYTYPE_TRANSLUCENT,255,0,0,128,0,0},
			{58663.7467327f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,255,128,0,0}},2,false,{128,0,64,255},{128,0,64,255}},
		{"equal layers around code sixteen million", {
			{58663.5857042f,0,HIKARU_POLYTYPE_TRANSLUCENT,255,0,0,128,0,0},
			{58663.5857042f,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,255,128,0,0}},2,false,{64,0,128,255},{0,0,128,255}},
		{"close layers at far boundary", {
			{99999.5f,0,HIKARU_POLYTYPE_TRANSLUCENT,255,0,0,128,0,0},
			{100000,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,255,128,0,0}},2,false,{128,0,64,255},{128,0,64,255}},
		{"equal layers at far boundary", {
			{100000,0,HIKARU_POLYTYPE_TRANSLUCENT,255,0,0,128,0,0},
			{100000,0,HIKARU_POLYTYPE_TRANSLUCENT,0,0,255,128,0,0}},2,false,{64,0,128,255},{0,0,128,255}},
		{"bias zero reset across programs", {
			{772.7384033f,0,HIKARU_POLYTYPE_OPAQUE,255,255,255,255,0,0},
			{772.7579346f,31,HIKARU_POLYTYPE_OPAQUE,255,0,0,255,0,1},
			{772.7579346f,0,HIKARU_POLYTYPE_OPAQUE,0,0,255,255,0,0}},3,false,{255,0,0,255},{255,0,0,255}},
		{"bias reenabled after zero", {
			{772.7384033f,0,HIKARU_POLYTYPE_OPAQUE,255,255,255,255,0,0},
			{772.7579346f,31,HIKARU_POLYTYPE_OPAQUE,255,0,0,255,0,0},
			{772.7579346f,0,HIKARU_POLYTYPE_OPAQUE,0,0,255,255,0,0},
			{772.7579346f,31,HIKARU_POLYTYPE_OPAQUE,0,255,0,255,0,0}},4,false,{0,255,0,255},{0,255,0,255}},
		{"reserved bias bits do not erase cross-family depth", {
			{772.7384033f,0,HIKARU_POLYTYPE_OPAQUE,255,255,255,255,0,0},
			{90000,65535,HIKARU_POLYTYPE_OPAQUE,255,0,0,255,0,0}},2,false,{255,255,255,255},{255,255,255,255}},
		{"relative bias is independent of viewport near", {
			{50,0,HIKARU_POLYTYPE_OPAQUE,255,255,255,255,0,0},
			{50.03f,31,HIKARU_POLYTYPE_OPAQUE,255,0,0,255,1,0}},2,false,{255,0,0,255},{255,0,0,255}},
		{"viewport near changes on same program", {
			{50,0,HIKARU_POLYTYPE_OPAQUE,255,255,255,255,0,0},
			{50.03f,31,HIKARU_POLYTYPE_OPAQUE,255,0,0,255,1,0},
			{50.03f,31,HIKARU_POLYTYPE_OPAQUE,0,0,255,255,0,0}},3,false,{0,0,255,255},{0,0,255,255}}
	};
	hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
	hikaru_gpu_t *gpu = calloc(1, sizeof(*gpu));
	int ok = 0;
	if (!hr || !gpu) goto cleanup;
	hr->gpu = gpu;
	hr->base.internal_width = hr->base.internal_height = 8;
	hr->debug.flags[HR_DEBUG_SELECT_POLYTYPE] = -1;
	hr->meshes.variant.full = ~UINT64_C(0);
	hr->transparency_peel_capacity = 8;
	if (build_fb_state(hr) || build_3d_state(hr)) goto cleanup;
	resize_3d_targets(hr);
	hr->num_vps = 2;
	memset(hr->vp_list, 0, 2 * sizeof(*hr->vp_list));
	for (unsigned i = 0; i < 2; ++i) {
		hr->vp_list[i].clip.r = 640; hr->vp_list[i].clip.t = 480;
		hr->vp_list[i].clip.f = 1280; hr->vp_list[i].clip.n = i ? 0.2f : 0.1f;
		hr->vp_list[i].offset.x = 320; hr->vp_list[i].offset.y = 240;
	}
	memset(hr->mv_list, 0, sizeof(*hr->mv_list));
	for (unsigned i = 0; i < 4; ++i) hr->mv_list[0].mtx[i][i] = 1;
	memset(hr->mat_list, 0, sizeof(*hr->mat_list));
	memset(hr->tex_list, 0, sizeof(*hr->tex_list));
	memset(hr->ls_list, 0, sizeof(*hr->ls_list));
	hr->ls_list[0].mask = 15;
	hr->num_mvs = hr->num_mats = hr->num_texs = hr->num_lss = 1;
	gpu->fb_config.clear[3] = 255;
	/* Deliberately disagree with the snapshots, as a producer may have
	 * advanced to another viewport/bias before a frozen packet is drawn. */
	VP0.clip.n = 10; gpu->depth_bias = 65535;
	vk_renderer_depth_range(0, 1); vk_renderer_clear_depth(1);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	ok = 1;
	const unsigned mode_count = HIKARU_TRANSPARENCY_PER_PIXEL + 1;
	for (unsigned pass = 0; pass < 2 * mode_count; ++pass) {
		const unsigned storage = pass / mode_count, mode = pass % mode_count;
		if (pass == mode_count) {
			/* Native Metal uses D32F for a D24 request; Vulkan may do the
			 * same. Exercise those stored-depth groups through real GL too. */
			glActiveTexture(GL_TEXTURE0);
			for (unsigned i = 0; i < NUM_FRAMEBUFFERS; ++i) {
				glBindTexture(GL_TEXTURE_2D, hr->framebuffer.db[i]);
				glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, 8, 8, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
			}
			for (unsigned i = 0; i < hr->framebuffer.peel_layers_allocated; ++i) {
				glBindTexture(GL_TEXTURE_2D, hr->framebuffer.peel_depth[i]);
				glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, 8, 8, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
			}
		}
		hr->transparency_sorting = mode;
		for (unsigned test = 0; test < NUMELEM(cases); ++test) {
			clear_frame_meshes(hr);
			for (unsigned i = 0; i < cases[test].count; ++i) {
				const surface_t *s = &cases[test].surfaces[i];
				unsigned *count = &hr->num_meshes[0][s->type];
				hikaru_mesh_t *mesh = &hr->mesh_list[0][s->type][(*count)++];
				memset(mesh, 0, sizeof(*mesh));
				/* Keep these CPU-only: normal drawing must lazily upload them,
				 * while triangle replay must retain its shared stream bindings. */
				mesh->cpu_vertices = calloc(3, sizeof(*mesh->cpu_vertices));
				if (!mesh->cpu_vertices) { ok = 0; goto cleanup; }
				mesh->num_tris = mesh->num_instances = 1;
				mesh->alternate_mv_index = ~0u;
				mesh->vp_index = s->viewport; mesh->depth_bias = s->bias;
				mesh->pattern = s->pattern; mesh->num = i;
				static const float xy[3][2] = {{-1,-1},{3,-1},{-1,3}};
				for (unsigned v = 0; v < 3; ++v) {
					hikaru_vertex_body_t *vertex = &mesh->cpu_vertices[v];
					vertex->position[0] = xy[v][0] * s->z;
					vertex->position[1] = xy[v][1] * s->z;
					vertex->position[2] = -s->z;
					vertex->diffuse[0] = s->r; vertex->diffuse[1] = s->g; vertex->diffuse[2] = s->b;
					vertex->alpha = s->alpha;
				}
			}
			glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
			if (cases[test].reverse) {
				glDisable(GL_SCISSOR_TEST); glDepthMask(GL_TRUE);
				glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
				glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL);
				glEnable(GL_CULL_FACE); glCullFace(GL_BACK);
				if (mode == HIKARU_TRANSPARENCY_PER_PIXEL)
					draw_transparency_peels(hr, 0, hr->framebuffer.fb[0], 0);
				else
					draw_meshes_for_polytype(hr, 0, HIKARU_POLYTYPE_TRANSLUCENT);
				draw_meshes_for_polytype(hr, 0, HIKARU_POLYTYPE_TRANSPARENT);
			} else {
				draw_scene(hr);
			}
			uint8_t pixel[4] = {0};
			glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->framebuffer.fb[0]);
			glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
			const uint8_t *expected = mode == HIKARU_TRANSPARENCY_PER_PIXEL
				? cases[test].pixel_expected : cases[test].expected;
			for (unsigned c = 0; c < 4; ++c) {
				const int delta = (int)pixel[c] - expected[c];
				if (delta < -1 || delta > 1) {
					fprintf(stderr, "depth %s D%u mode %u channel %u: got %u expected %u\n",
					        cases[test].name, storage ? 32 : 24, mode, c, pixel[c], expected[c]);
					ok = 0;
				}
			}
			ok &= glGetError() == GL_NO_ERROR;
		}
	}
	/* Clear-depth occlusion checks fragment output directly without depth
	 * readback, which GLES does not expose through glReadPixels. The first
	 * pair distinguishes window-range mapping; the second brackets the near
	 * saturation of maximum bias without loosening any color assertions. */
	for (unsigned probe = 0; probe < 4; ++probe) {
		clear_frame_meshes(hr);
		hikaru_mesh_t *mesh = &hr->mesh_list[0][HIKARU_POLYTYPE_OPAQUE][0];
		memset(mesh, 0, sizeof(*mesh));
		mesh->cpu_vertices = calloc(3, sizeof(*mesh->cpu_vertices));
		if (!mesh->cpu_vertices) { ok = 0; goto cleanup; }
		hr->num_meshes[0][HIKARU_POLYTYPE_OPAQUE] = 1;
		mesh->num_tris = mesh->num_instances = 1; mesh->alternate_mv_index = ~0u;
		mesh->depth_bias = probe >= 2 ? 65535 : 0;
		const float z = probe >= 2 ? 0.10001f : 3.0f;
		static const float xy[3][2] = {{-1,-1},{3,-1},{-1,3}};
		for (unsigned v = 0; v < 3; ++v) {
			mesh->cpu_vertices[v].position[0] = xy[v][0] * z;
			mesh->cpu_vertices[v].position[1] = xy[v][1] * z;
			mesh->cpu_vertices[v].position[2] = -z;
			mesh->cpu_vertices[v].diffuse[0] = mesh->cpu_vertices[v].alpha = 255;
		}
		glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
		glDisable(GL_SCISSOR_TEST); glDepthMask(GL_TRUE);
		vk_renderer_depth_range(probe == 0 ? 0.2f : 0.0f, probe == 0 ? 0.4f : 1.0f);
		vk_renderer_clear_depth(probe < 2 ? 0.15f : probe == 2 ? 0.00826f : 0.00829f);
		glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL);
		draw_meshes_for_polytype(hr, 0, HIKARU_POLYTYPE_OPAQUE);
		uint8_t pixel[4] = {0};
		glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
		const unsigned red = probe & 1 ? 255 : 0;
		if (pixel[0] != red || pixel[1] != 0 || pixel[2] != 0 || pixel[3] != 255) {
			fprintf(stderr, "depth range/saturation probe %u: got %u,%u,%u,%u\n",
			        probe, pixel[0], pixel[1], pixel[2], pixel[3]);
			ok = 0;
		}
		ok &= glGetError() == GL_NO_ERROR;
	}
	vk_renderer_depth_range(0, 1); vk_renderer_clear_depth(1);
cleanup:
	if (hr) {
		if (hr->mesh_list[0][0]) destroy_3d_state(hr);
		if (hr->framebuffer.program || hr->framebuffer.fb[0]) destroy_fb_state(hr);
		free(hr);
	}
	free(gpu);
	force_depth_peeling = previous_force_peeling;
	return ok;
}

/* Real projected squares beyond the native view must become visible in a
 * wider target. Both a central 3D square and a bitmap HUD square must retain
 * equal width/height, including after returning to 4:3 with cached programs. */
int hikaru_vendor_test_widescreen_pixels(void)
{
    hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
    hikaru_gpu_t *gpu = calloc(1, sizeof(*gpu));
    uint8_t *bitmap = calloc(640 * 480, 4);
    GLuint layer = 0, target = 0, fbo = 0;
    int ok = 0;
    if (!hr || !gpu || !bitmap) goto cleanup;
    hr->gpu = gpu;
    hr->base.internal_width = 64; hr->base.internal_height = 48;
    hr->debug.flags[HR_DEBUG_SELECT_POLYTYPE] = -1;
    hr->meshes.variant.full = ~UINT64_C(0);
    hr->transparency_sorting = HIKARU_TRANSPARENCY_PER_TRIANGLE;
    if (build_fb_state(hr) || build_3d_state(hr)) goto cleanup;
    hr->num_vps = hr->num_mvs = hr->num_mats = hr->num_texs = hr->num_lss = 1;
    memset(hr->vp_list, 0, sizeof(*hr->vp_list));
    hr->vp_list[0].clip.r = 640; hr->vp_list[0].clip.t = 480;
    hr->vp_list[0].clip.n = 0.1f; hr->vp_list[0].clip.f = 1280;
    hr->vp_list[0].offset.x = 320; hr->vp_list[0].offset.y = 240;
    memset(hr->mv_list, 0, sizeof(*hr->mv_list));
    for (unsigned i = 0; i < 4; ++i) hr->mv_list[0].mtx[i][i] = 1;
    memset(hr->mat_list, 0, sizeof(*hr->mat_list));
    memset(hr->tex_list, 0, sizeof(*hr->tex_list));
    memset(hr->ls_list, 0, sizeof(*hr->ls_list));
    hr->ls_list[0].mask = 15;
    gpu->fb_config.clear[3] = 255;
    static const uint8_t colors[4][3] = {{255,0,0},{0,255,0},{0,0,255},{255,0,255}};
    static const float centers[3] = {-380,380,0};
    static const float corners[6][2] = {{-20,-20},{20,-20},{-20,20},{-20,20},{20,-20},{20,20}};
    hr->num_meshes[0][HIKARU_POLYTYPE_OPAQUE] = 3;
    for (unsigned i = 0; i < 3; ++i) {
        hikaru_mesh_t *mesh = &hr->mesh_list[0][HIKARU_POLYTYPE_OPAQUE][i];
        memset(mesh, 0, sizeof(*mesh));
        mesh->cpu_vertices = calloc(6, sizeof(*mesh->cpu_vertices));
        if (!mesh->cpu_vertices) goto cleanup;
        mesh->num_tris = 2; mesh->num_instances = 1;
        mesh->alternate_mv_index = ~0u; mesh->num = i;
        for (unsigned v = 0; v < 6; ++v) {
            mesh->cpu_vertices[v].position[0] = centers[i] + corners[v][0];
            /* An asymmetric image detects a vertical flip of the depth output. */
            mesh->cpu_vertices[v].position[1] = corners[v][1] + (i == 2 ? 60 : 0);
            mesh->cpu_vertices[v].position[2] = -1280;
            memcpy(mesh->cpu_vertices[v].diffuse, colors[i], 3);
            mesh->cpu_vertices[v].alpha = 255;
        }
    }
    for (unsigned y = 220; y < 260; ++y) for (unsigned x = 400; x < 440; ++x) {
        memcpy(bitmap + (y * 640 + x) * 4, colors[3], 3);
        bitmap[(y * 640 + x) * 4 + 3] = 255;
    }
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &layer); glBindTexture(GL_TEXTURE_2D, layer);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 640, 480, 0, GL_RGBA, GL_UNSIGNED_BYTE, bitmap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenTextures(1, &target); glBindTexture(GL_TEXTURE_2D, target);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 96, 50, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) goto cleanup;
    vk_renderer_depth_range(0, 1); vk_renderer_clear_depth(1);
    hr->base.target_fbo = fbo;
    hr->base.height = 50;
    hr->scene_depth.enabled = true;
    static const unsigned widths[] = {64,86,96,64,96,96};
    ok = 1;
    for (unsigned pass = 0; pass < NUMELEM(widths); ++pass) {
        const unsigned width = widths[pass], padding = (width - 64) / 2;
        uint8_t pixels[96 * 48 * 4] = {0};
        unsigned counts[4] = {0}, minx[4] = {96,96,96,96}, miny[4] = {48,48,48,48};
        unsigned maxx[4] = {0}, maxy[4] = {0};
        hr->base.width = hr->base.internal_width = width;
        hr->mesh_list[0][HIKARU_POLYTYPE_OPAQUE][1].depth_bias = pass & 1 ? 0x400 : 0;
        resize_3d_targets(hr);
        prepare_scene_depth(hr);
        if (hr->scene_depth.failed) { ok = 0; goto cleanup; }
        const unsigned slot = pass & 1;
        const unsigned front = pass == 5 ? 2 : 0;
        const float factor = pass == 5 ? 0 : (float)slot;
        glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[slot]);
        draw_scene(hr);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 1, width, 48);
        glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND);
        REG1AUNIT(0, 0x38) = 1;
        REG1AUNIT(0, 0x3c) = pass == 4 ? 0 : 2;
        composite_framebuffers(hr, front, 1, layer, 0, 1, 0, factor, false);
        glReadPixels(0, 1, width, 48, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        for (unsigned y = 0; y < 48; ++y) for (unsigned x = 0; x < width; ++x)
            for (unsigned c = 0; c < 4; ++c) if (!memcmp(pixels + (y * width + x) * 4, colors[c], 3)) {
                ++counts[c]; minx[c] = MIN2(minx[c], x); miny[c] = MIN2(miny[c], y);
                maxx[c] = MAX2(maxx[c], x); maxy[c] = MAX2(maxy[c], y);
            }
        for (unsigned c = 0; c < 4; ++c) {
            unsigned expected = c < 2 ? (width > 64 && pass != 5 ? 16 : 0)
                : c == 2 && pass >= 4 ? 0 : 16;
            if (counts[c] != expected || (expected && (maxx[c] - minx[c] != 3 || maxy[c] - miny[c] != 3))) {
                fprintf(stderr, "widescreen pass %u color %u: count %u expected %u, bounds %u,%u-%u,%u\n",
                    pass, c, counts[c], expected, minx[c], miny[c], maxx[c], maxy[c]);
                ok = 0;
            }
        }
        if (counts[3] && minx[3] != padding + 40) ok = 0;
        if (counts[2] && minx[2] != padding + 30) ok = 0;
        compose_output_depth(hr, front, 1, layer, 0, 1, 0, factor);
        /* GLES3 cannot portably read a depth attachment with glReadPixels.
         * Sample the published D24 through the normal bitmap pass instead. */
        const GLuint color = hr->framebuffer.cb[0];
        hr->framebuffer.cb[0] = hr->scene_depth.output;
        glViewport(0, 0, width, 50);
        composite_framebuffers(hr, 0, 0, 0, 0, 0, 0, 0, false);
        hr->framebuffer.cb[0] = color;
        uint8_t depth_pixels[96 * 50 * 4];
        glReadPixels(0, 0, width, 50, GL_RGBA, GL_UNSIGNED_BYTE, depth_pixels);
        const int geometry_depth = (int)lroundf(255 * (1 - log2f(1281) / log2f(100001)));
        for (unsigned y = 0; y < 50; ++y) for (unsigned x = 0; x < width; ++x) {
            int expected_depth = 0;
            if (y && y < 49) {
                const uint8_t *rgb = pixels + ((y - 1) * width + x) * 4;
                for (unsigned c = 0; c < 3; ++c)
                    if (!memcmp(rgb, colors[c], 3)) expected_depth = geometry_depth;
            }
            const int actual = depth_pixels[(y * width + x) * 4];
            if (abs(actual - expected_depth) > 1) {
                fprintf(stderr, "widescreen depth pass %u at %u,%u: got %d expected %d\n", pass, x, y, actual, expected_depth);
                ok = 0;
                goto cleanup;
            }
        }
        ok &= glGetError() == GL_NO_ERROR;
    }
cleanup:
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &target); glDeleteTextures(1, &layer);
    if (hr) {
        if (hr->mesh_list[0][0]) destroy_3d_state(hr);
        if (hr->framebuffer.program || hr->framebuffer.fb[0]) destroy_fb_state(hr);
        free(hr);
    }
    free(bitmap); free(gpu);
    return ok;
}

/* Real draw_scene tests: both family targets, resolve, cutout/pattern tests,
 * retained CPU vertices, all transparency choices and allocation transitions.
 * No game data or per-game material exceptions are used. */
int hikaru_vendor_test_depth_family_pixels(void)
{
    typedef struct {
        float z, bias;
        unsigned type;
        uint8_t color[3], alpha, pattern, viewport;
    } surface_t;
    static const struct {
        const char *name;
        surface_t surfaces[4];
        unsigned count, permutations, sample;
        uint8_t expected[4];
    } cases[] = {
        {"late hidden winner", {
            {100,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {95,0x400,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,0,0},
            {95.1f,0x300,HIKARU_POLYTYPE_OPAQUE,{0,0,255},255,0,0},
            {95.2f,0x700,HIKARU_POLYTYPE_OPAQUE,{255,255,0},255,0,0}},4,24,0,{0,0,255,255}},
        {"same family equal placement later blue", {
            {4,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {0,0x100,HIKARU_POLYTYPE_OPAQUE,{0,0,255},255,0,0},
            {3,0x400,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,8,0}},3,1,0,{0,0,255,255}},
        {"same family equal placement later red", {
            {0,0x100,HIKARU_POLYTYPE_OPAQUE,{0,0,255},255,0,0},
            {4,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {3,0x400,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,8,0}},3,1,0,{255,0,0,255}},
        {"pass rank precedes guest number on raw tie", {
            {4,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {4,0x400,HIKARU_POLYTYPE_TRANSPARENT,{0,255,0},255,0,0}},2,1,0,{255,0,0,255}},
        {"equal raw depth later flagged", {
            {4,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {4,0x400,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,0,0}},2,1,0,{0,255,0,255}},
        {"equal raw depth later unflagged", {
            {4,0x400,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,0,0},
            {4,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0}},2,1,0,{255,0,0,255}},
        {"far code is occupied", {
            {100000,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {4,0x400,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,8,0}},2,1,0,{255,0,0,255}},
        {"cutout leaves empty family", {
            {4,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {3,0x400,HIKARU_POLYTYPE_TRANSPARENT,{0,255,0},0,0,0}},2,1,0,{255,0,0,255}},
        {"pattern hole keeps other family", {
            {4,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {3,0x400,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,1,0}},2,1,1,{255,0,0,255}},
        {"pattern covered pixel", {
            {4,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {3,0x400,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,1,0}},2,1,2,{0,255,0,255}},
        {"captured road cut", {
            {30,0,HIKARU_POLYTYPE_OPAQUE,{0,0,255},255,0,0},
            {3.087548f,0x400,HIKARU_POLYTYPE_OPAQUE,{255,255,255},255,0,0},
            {3.095477f,0x700,HIKARU_POLYTYPE_TRANSLUCENT,{0,0,0},200,0,0}},3,1,0,{55,55,55,255}},
        {"shadow cannot cross car family", {
            {3,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {3.087548f,0x400,HIKARU_POLYTYPE_OPAQUE,{255,255,255},255,0,0},
            {3.095477f,0x700,HIKARU_POLYTYPE_TRANSLUCENT,{0,0,0},200,0,0}},3,1,0,{255,0,0,255}},
        {"single family after mixed", {
            {4,0,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,0,0}},1,1,0,{0,255,0,255}},
        {"clipped family inside viewport", {
            {4,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {3,0x400,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,0,1}},2,1,3,{0,255,0,255}},
        {"clipped family outside viewport", {
            {4,0,HIKARU_POLYTYPE_OPAQUE,{255,0,0},255,0,0},
            {3,0x400,HIKARU_POLYTYPE_OPAQUE,{0,255,0},255,0,1}},2,1,4,{255,0,0,255}}
    };
    hikaru_renderer_t *hr=calloc(1,sizeof(*hr));
    hikaru_gpu_t *gpu=calloc(1,sizeof(*gpu));
    int ok=0;
    if(!hr||!gpu)goto cleanup;
    hr->gpu=gpu;hr->base.internal_width=hr->base.internal_height=8;
    hr->debug.flags[HR_DEBUG_SELECT_POLYTYPE]=-1;hr->meshes.variant.full=~UINT64_C(0);
    hr->transparency_peel_capacity=8;
    if(build_fb_state(hr)||build_3d_state(hr))goto cleanup;
    hr->num_vps=2;
    memset(hr->vp_list,0,2*sizeof(*hr->vp_list));
    for(unsigned i=0;i<2;++i){
        hr->vp_list[i].clip.r=i?320:640;hr->vp_list[i].clip.t=i?240:480;
        hr->vp_list[i].clip.f=1280;hr->vp_list[i].clip.n=0.1f;
        hr->vp_list[i].offset.x=i?160:320;hr->vp_list[i].offset.y=i?120:240;
    }
    memset(hr->mv_list,0,sizeof(*hr->mv_list));
    for(unsigned i=0;i<4;++i)hr->mv_list[0].mtx[i][i]=1;
    memset(hr->mat_list,0,sizeof(*hr->mat_list));memset(hr->tex_list,0,sizeof(*hr->tex_list));
    memset(hr->ls_list,0,sizeof(*hr->ls_list));hr->ls_list[0].mask=15;
    hr->num_mvs=hr->num_mats=hr->num_texs=hr->num_lss=1;gpu->fb_config.clear[3]=255;
    vk_renderer_clear_depth(1);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);ok=1;
    for(unsigned mode=0;mode<=HIKARU_TRANSPARENCY_PER_PIXEL;++mode){
        hr->transparency_sorting=mode;
        for(unsigned test=0;test<NUMELEM(cases);++test){
            // Mixed -> single -> mixed and 8 -> 16 -> 8 reuse the same objects.
            unsigned size=test%3==0?16:8;
            hr->base.internal_width=hr->base.internal_height=size;resize_3d_targets(hr);
            /* Check both sides of the pattern, then the single-family path after
             * mixed routing. Seven subsequent empty viewports must retain them. */
            hr->scene_depth.enabled = mode == 0 && (test == 8 || test == 9 || test == 12);
            if (hr->scene_depth.enabled) {
                hr->base.width = hr->base.height = size;
                prepare_scene_depth(hr);
                if (hr->scene_depth.failed) { ok = 0; goto cleanup; }
            }
            vk_renderer_depth_range(test&1?0.2f:0.0f,test&1?0.7f:1.0f);
            unsigned order[4]={0,1,2,3};
            for(unsigned permutation=0;permutation<cases[test].permutations;++permutation){
                clear_frame_meshes(hr);
                for(unsigned i=0;i<cases[test].count;++i){
                    const surface_t *surface=&cases[test].surfaces[order[i]];
                    unsigned *count=&hr->num_meshes[0][surface->type];
                    hikaru_mesh_t *mesh=&hr->mesh_list[0][surface->type][(*count)++];
                    memset(mesh,0,sizeof(*mesh));mesh->cpu_vertices=calloc(3,sizeof(*mesh->cpu_vertices));
                    if(!mesh->cpu_vertices){ok=0;goto cleanup;}
                    mesh->num_tris=mesh->num_instances=1;mesh->alternate_mv_index=~0u;
                    mesh->depth_bias=surface->bias;mesh->num=i;mesh->pattern=surface->pattern;mesh->vp_index=surface->viewport;
                    static const float xy[3][2]={{-1,-1},{3,-1},{-1,3}};
                    for(unsigned v=0;v<3;++v){
                        hikaru_vertex_body_t *vertex=&mesh->cpu_vertices[v];
                        // Zero requests the same canonical placement as z=4
                        // under a different measured bias, without duplicating
                        // the encoder or relying on float-exact eye depths.
                        float z=surface->z?surface->z:4.0f/mesh_depth_scale(surface->bias);
                        vertex->position[0]=xy[v][0]*z;vertex->position[1]=xy[v][1]*z;vertex->position[2]=-z;
                        memcpy(vertex->diffuse,surface->color,3);vertex->alpha=surface->alpha;
                    }
                }
                glBindFramebuffer(GL_FRAMEBUFFER,hr->framebuffer.fb[0]);
                // A host UI scissor must not clip clears, metadata or resolve.
                glEnable(GL_SCISSOR_TEST);glScissor(0,0,1,1);draw_scene(hr);
                unsigned x=size/2,y=size/2;
                if(cases[test].sample==1){x=4;y=7;}else if(cases[test].sample==2){x=5;y=7;}
                else if(cases[test].sample==3)x=y=size/4;else if(cases[test].sample==4)x=y=size*3/4;
                uint8_t pixel[4]={0};glBindFramebuffer(GL_READ_FRAMEBUFFER,hr->framebuffer.fb[0]);
                glReadPixels(x,y,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
                for(unsigned channel=0;channel<4;++channel){
                    int delta=(int)pixel[channel]-cases[test].expected[channel];
                    if(delta < -1 || delta > 1){
                        fprintf(stderr,"family %s mode %u permutation %u: channel %u got %u expected %u\n",
                            cases[test].name,mode,permutation,channel,pixel[channel],cases[test].expected[channel]);ok=0;
                    }
                }
                ok&=glGetError()==GL_NO_ERROR;
                if (hr->scene_depth.enabled) {
                    uint8_t packed[4] = {0};
                    glBindFramebuffer(GL_READ_FRAMEBUFFER, hr->scene_depth.capture_fb);
                    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, packed);
                    const float encoded = log2f(1 + (test == 9 ? 3.0f : 4.0f)) / log2f(100001);
                    const float expected = test & 1 ? 0.2f + 0.5f * encoded : encoded;
                    const int actual = (packed[0] << 16) | (packed[1] << 8) | packed[2];
                    if (packed[3] != 255 || abs(actual - (int)lroundf(expected * 16777215)) > 3) {
                        fprintf(stderr, "family scene depth %s got %06x, expected %f\n", cases[test].name, actual, expected);
                        ok = 0;
                    }
                }
                if(cases[test].permutations>1&&permutation+1<cases[test].permutations){
                    unsigned pivot=2;while(order[pivot]>=order[pivot+1])--pivot;
                    unsigned next=3;while(order[next]<=order[pivot])--next;
                    unsigned temporary=order[pivot];order[pivot]=order[next];order[next]=temporary;
                    for(unsigned left=pivot+1,right=3;left<right;++left,--right){temporary=order[left];order[left]=order[right];order[right]=temporary;}
                }
            }
        }
    }
    vk_renderer_depth_range(0,1);vk_renderer_clear_depth(1);
cleanup:
    if(hr){
        GLuint retained[]={hr->families.color[0],hr->families.color[1],hr->families.metadata[0],hr->families.metadata[1],hr->families.second_depth};
        if(hr->mesh_list[0][0])destroy_3d_state(hr);
        if(hr->framebuffer.program||hr->framebuffer.fb[0])destroy_fb_state(hr);
        for(unsigned i=0;i<NUMELEM(retained);++i)if(retained[i]&&glIsTexture(retained[i]))ok=0;
        free(hr);
    }
    free(gpu);return ok;
}

/* Real capture/texture/light paths with a known center pixel. Style 0 produces
 * red 128*192/255, style 1 blue 192*128/255. A null packet only mutates live
 * state, allowing both completed packets to be checked against a third state.
 * Style 3 captures the current state without RAM writes or invalidations. */
int hikaru_vendor_test_seed_packet_3d(vk_renderer_t *renderer, void *gpu_as_void,
                                     HikaruFrame *frame, unsigned style)
{
    if (!renderer || !gpu_as_void || style > 3) return 0;
    hikaru_renderer_t *owner = (hikaru_renderer_t *)renderer;
    hikaru_gpu_t *gpu = gpu_as_void;
    if (style < 3) {
        static const uint16_t texels[] = {0x801f, 0xfc00, 0x83e0};
        static const uint8_t materials[] = {128, 192, 32};
        static const uint8_t lights[] = {192, 128, 64};
        for (unsigned bank = 0; bank < 2; ++bank)
            for (unsigned offset = 0; offset < gpu->texram[bank]->size; offset += 2)
                vk_buffer_put(gpu->texram[bank], 2, offset, texels[style]);
        hikaru_engine_note_texram_write(gpu->base.mach->host, 3u);
        memset(&gpu->state, 0, sizeof(gpu->state));
        memset(&gpu->fb_config, 0, sizeof(gpu->fb_config));
        gpu->depth_bias = 0;
        gpu->fb_config.clear[3] = 255;
        REG1AUNIT(0, 0x38) = REG1AUNIT(0, 0x3c) = 0;
        POLY.type = HIKARU_POLYTYPE_OPAQUE;
        POLY.alpha = 1;
        VP0.clip.r = 640; VP0.clip.t = 480;
        VP0.clip.n = 1; VP0.clip.f = 2;
        VP0.offset.x = 320; VP0.offset.y = 240;
        for (unsigned axis = 0; axis < 4; ++axis) MV.table[0].mtx[axis][axis] = 1;
        MAT0.has_texture = 1;
        MAT0.shading_mode = 1;
        memset(MAT0.ambient, materials[style], sizeof(MAT0.ambient));
        TEX0._2C1 = 2u << 29; // Texture times material ambient, before lighting.
        TEX0.format = HIKARU_FORMAT_ABGR1555;
        TEX0.slotx = 0x80; TEX0.sloty = 0xc0;
        LS0.mask = 0xe;
        for (unsigned light = 0; light < 4; ++light) LS0.lights[light].has_direction = 1;
        LS0.lights[0].direction[2] = 1;
        LS0.lights[0].attenuation[0] = LS0.lights[0].attenuation[1] = 1;
        for (unsigned channel = 0; channel < 3; ++channel) LS0.lights[0].diffuse[channel] = lights[style];
    }
    if (!frame) return 1;
    owner->push.num_verts = 0;
    hikaru_renderer_t *capture = frame->capture;
    capture->base.internal_width = 640; capture->base.internal_height = 480;
    capture->transparency_sorting = HIKARU_TRANSPARENCY_PER_TRIANGLE;
    capture->transparency_peel_capacity = HIKARU_DEFAULT_TRANSPARENCY_LAYERS;
    capture->transparency_memory_budget = HIKARU_DEFAULT_TRANSPARENCY_BUDGET;
    vk_renderer_t *recorder = hikaru_renderer_begin_capture(renderer, gpu, frame);
    hikaru_renderer_begin_mesh(recorder, 0x100, false);
    gpu->state.in_mesh = 1;
    static const float xy[3][2] = {{-1200, -1000}, {1200, -1000}, {0, 1000}};
    for (unsigned i = 0; i < 3; ++i) {
        hikaru_vertex_t vertex = {0};
        vertex.info.alpha = 255;
        vertex.info.tricap = i == 2 ? 7 : 0;
        /* Mixed selectors retain the fixture's component-bypass geometry
         * while exercising usage metadata across packet ownership swaps. */
        vertex.info.unknown1 = i == 1;
        vertex.body.position[0] = xy[i][0]; vertex.body.position[1] = xy[i][1];
        vertex.body.position[2] = -4;
        vertex.body.normal[2] = 1;
        vertex.body.texcoords[0] = vertex.body.texcoords[1] = 8;
        hikaru_renderer_push_vertices(recorder, &vertex, HR_PUSH_POS | HR_PUSH_NRM | HR_PUSH_TXC, 1);
    }
    if (style < 3) hikaru_renderer_note_cpu_texram_write(renderer);
    hikaru_renderer_seal_capture(renderer, gpu, frame);
    hikaru_renderer_end_capture(renderer, gpu);
    return frame->ready;
}

int hikaru_vendor_test_grow_packet_opaque(HikaruFrame *frame, unsigned triangles)
{
    if (!frame || !frame->ready || triangles < 2) return 0;
    hikaru_renderer_t *capture = frame->capture;
    const unsigned polytype = HIKARU_POLYTYPE_OPAQUE;
    if (!capture->mesh_list[0][polytype] || capture->num_meshes[0][polytype] != 1)
        return 0;
    hikaru_mesh_t *mesh = &capture->mesh_list[0][polytype][0];
    if (mesh->vertex_chunk != 1 || mesh->first_vertex || mesh->num_tris != 1 ||
        mesh->cpu_vertices)
        return 0;
    const size_t triangle_bytes = 3 * sizeof(hikaru_vertex_body_t);
    if (triangles > VERTEX_CHUNK_SIZE / triangle_bytes) return 0;
    const size_t bytes = (size_t)triangles * triangle_bytes;
    if (!capture->vertex_chunks[0].data || capture->vertex_chunks[0].used != triangle_bytes)
        return 0;
    hikaru_vertex_body_t *vertices =
        (hikaru_vertex_body_t *)capture->vertex_chunks[0].data;
    /* Change packet N+1's bytes so the smoke check proves a fresh upload. */
    for (unsigned vertex = 0; vertex < 3; ++vertex)
        vertices[vertex].position[0] += 32.0f;
    for (unsigned triangle = 1; triangle < triangles; ++triangle)
        memcpy((uint8_t *)vertices + triangle * triangle_bytes, vertices, triangle_bytes);
    capture->vertex_chunks[0].used = bytes;
    mesh->num_tris = triangles;
    return 1;
}

int hikaru_vendor_test_packet_ownership(vk_renderer_t *renderer, void *gpu_as_void)
{
    hikaru_renderer_t *owner = (hikaru_renderer_t *)renderer;
    hikaru_gpu_t *gpu = gpu_as_void;
    HikaruFrame *first = hikaru_frame_create(), *second = hikaru_frame_create();
    hikaru_gpu_t *saved_gpu = malloc(sizeof(*saved_gpu));
    if (!first || !second || !saved_gpu) {
        hikaru_frame_destroy(first); hikaru_frame_destroy(second);
        free(saved_gpu);
        return 0;
    }
    *saved_gpu = *gpu;
    uint8_t saved_fb = gpu->fb->ptr[17], saved_tex[2] = {gpu->texram[0]->ptr[31], gpu->texram[1]->ptr[47]};
    unsigned saved_num_verts = owner->push.num_verts;
    hikaru_vertex_t saved_strip[4];
    memcpy(saved_strip, owner->push.tmp, sizeof(saved_strip));
    bool saved_started = owner->capture_started;
    bool saved_invalidate_all = owner->capture_invalidate_all;
    owner->push.num_verts = 0;
    gpu->state.in_mesh = 0;
    VP0.depth.func = 0;
    POLY.type = HIKARU_POLYTYPE_OPAQUE;
    MV.total = 0;
    gpu->fb->ptr[17] = 0x39;
    gpu->texram[0]->ptr[31] = 0x72;
    gpu->texram[1]->ptr[47] = 0xa4;
    hikaru_engine_note_texram_write(gpu->base.mach->host, 3u);
    gpu->fb_config.alpha = 51;
    gpu->state.layers.layer[0][0] = (hikaru_layer_t){
        .format = HIKARU_FORMAT_ABGR1555, .enabled = 1
    };
    gpu->state.layers.layer[0][1].enabled = 0;
    gpu->fb_config.num_1 = gpu->fb_config.num_2 = 0;
    gpu->state.light_table[2][9].full = 0x12345678;
    /* The frozen prefix excludes logical table banks. Actual draw values
     * are captured from scratch into the per-mesh snapshots instead. */
    gpu->material_high[0].diffuse[0] = 23;
    gpu->texhead_high[0]._0C1 = 0x000100c1;
    MAT0 = gpu->material_high[0];
    TEX0 = gpu->texhead_high[0];
    first->gpu.material_high[0].diffuse[0] = 91;
    first->gpu.texhead_high[0]._0C1 = 0x000200c1;
    REG1AUNIT(0, 0x38) = 3;
    vk_renderer_t *capture = hikaru_renderer_begin_capture(renderer, gpu, first);
    hikaru_renderer_begin_mesh(capture, 0x100, false);
    gpu->state.in_mesh = 1;
    hikaru_vertex_t vertex = {0};
    vertex.info.alpha = 255;
    vertex.body.position[0] = 1;
    hikaru_renderer_push_vertices(capture, &vertex, HR_PUSH_POS, 1);
    vertex.body.position[0] = 2;
    hikaru_renderer_push_vertices(capture, &vertex, HR_PUSH_POS, 1);
    hikaru_renderer_note_cpu_texram_write(renderer);
    hikaru_renderer_seal_capture(renderer, gpu, first);
    hikaru_renderer_end_capture(renderer, gpu);
    int ok = first->ready && first->capture->push.num_verts == 2 &&
        first->capture->textures.cpu_dirty && !first->gpu.base.mach &&
        !first->gpu.cmdram && !first->gpu.renderer && first->gpu.fb == first->fb &&
        first->gpu.texram[0] == first->texram[0] && first->gpu.texram[1] == first->texram[1];
    gpu->fb->ptr[17] = 0xf1;
    gpu->texram[0]->ptr[31] = 0xf2;
    gpu->texram[1]->ptr[47] = 0xf3;
    hikaru_engine_note_texram_write(gpu->base.mach->host, 3u);
    gpu->fb_config.alpha = 99;
    gpu->state.light_table[2][9].full = 0x87654321;
    gpu->material_high[0].diffuse[0] = 47;
    gpu->texhead_high[0]._0C1 = 0x000300c1;
    MAT0 = gpu->material_high[0];
    TEX0 = gpu->texhead_high[0];
    REG1AUNIT(0, 0x38) = 0;
    capture = hikaru_renderer_begin_capture(renderer, gpu, second);
    hikaru_renderer_begin_mesh(capture, 0x200, false);
    gpu->state.in_mesh = 1;
    vertex.body.position[0] = 3;
    vertex.info.tricap = 7;
    hikaru_renderer_push_vertices(capture, &vertex, HR_PUSH_POS, 1);
    hikaru_texhead_t invalidation = {0};
    hikaru_renderer_invalidate_texcache(capture, &invalidation);
    hikaru_renderer_seal_capture(renderer, gpu, second);
    hikaru_renderer_end_capture(renderer, gpu);
    hikaru_mesh_t *mesh = &second->capture->mesh_list[0][HIKARU_POLYTYPE_OPAQUE][0];
    ok = ok && first->fb->ptr[17] == 0x39 && first->texram[0]->ptr[31] == 0x72 &&
        first->texram[1]->ptr[47] == 0xa4 && first->gpu.fb_config.alpha == 51 &&
        first->gpu.state.light_table[2][9].full == 0x12345678 &&
        first->gpu.material_high[0].diffuse[0] == 91 &&
        first->gpu.texhead_high[0]._0C1 == 0x000200c1 &&
        first->capture->mat_list[0].diffuse[0] == 23 &&
        first->capture->tex_list[0]._0C1 == 0x000100c1 &&
        second->capture->mat_list[mesh->mat_index].diffuse[0] == 47 &&
        second->capture->tex_list[mesh->tex_index]._0C1 == 0x000300c1 &&
        second->fb->ptr[17] == 0xf1 && second->texram[0]->ptr[31] == 0xf2 &&
        second->texram[1]->ptr[47] == 0xf3 && second->gpu.fb_config.alpha == 99 &&
        !second->capture->textures.cpu_dirty && second->capture->num_invalidations == 1 &&
        mesh->num_tris == 1 && !mesh->cpu_vertices && mesh->vertex_chunk;
    if (mesh->vertex_chunk) {
        const hikaru_vertex_body_t *vertices = (const hikaru_vertex_body_t *)
            second->capture->vertex_chunks[mesh->vertex_chunk - 1].data + mesh->first_vertex;
        ok = ok && vertices[0].position[0] == 1 && vertices[1].position[0] == 2 &&
            vertices[2].position[0] == 3;
    }
    gpu->fb->ptr[17] = saved_fb;
    gpu->texram[0]->ptr[31] = saved_tex[0];
    gpu->texram[1]->ptr[47] = saved_tex[1];
    hikaru_engine_note_texram_write(gpu->base.mach->host, 3u);
    *gpu = *saved_gpu;
    free(saved_gpu);
    owner->push.num_verts = saved_num_verts;
    memcpy(owner->push.tmp, saved_strip, sizeof(saved_strip));
    owner->capture_started = saved_started;
    owner->capture_invalidate_all = saved_invalidate_all;
    hikaru_frame_destroy(first); hikaru_frame_destroy(second);
    return ok;
}

static void
hikaru_vendor_test_store_abgr1555 (vk_buffer_t *fb, const hikaru_layer_t *layer,
                                    unsigned row, uint16_t pixel)
{
	const uint64_t offset = ((uint64_t) layer->y0 + row) * 4096 +
	                        (uint64_t) layer->x0 * 4 + 2;
	fb->ptr[offset] = (uint8_t) pixel;
	fb->ptr[offset + 1] = (uint8_t) (pixel >> 8);
}

static void
hikaru_vendor_test_store_a2bgr10 (vk_buffer_t *fb, const hikaru_layer_t *layer,
                                  unsigned row, uint32_t pixel)
{
	const uint64_t offset = ((uint64_t) layer->y0 + row) * 4096 +
	                        (uint64_t) layer->x0 * 4;
	for (unsigned byte = 0; byte < 4; ++byte)
		fb->ptr[offset + byte] = (uint8_t) (pixel >> (byte * 8));
}

static bool
hikaru_vendor_test_layer_texture (GLuint texture, GLint internal_format)
{
	GLint width, height, actual_format;
	if (!texture || !glIsTexture (texture)) return false;
	glBindTexture (GL_TEXTURE_2D, texture);
	glGetTexLevelParameteriv (GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
	glGetTexLevelParameteriv (GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
	glGetTexLevelParameteriv (GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT,
	                          &actual_format);
	return glGetError () == GL_NO_ERROR && width == 640 && height == 480 &&
	       actual_format == internal_format;
}

static bool
hikaru_vendor_test_layer_pixel (GLuint texture, unsigned x, unsigned y,
                                const uint8_t expected[4])
{
	GLuint fbo = 0;
	uint8_t actual[4] = {0};
	glGenFramebuffers (1, &fbo);
	glBindFramebuffer (GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D (GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
	                         texture, 0);
	const bool complete = glCheckFramebufferStatus (GL_FRAMEBUFFER) ==
	                      GL_FRAMEBUFFER_COMPLETE;
	if (complete)
		glReadPixels (x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual);
	glBindFramebuffer (GL_FRAMEBUFFER, 0);
	if (fbo) glDeleteFramebuffers (1, &fbo);
	if (!complete || glGetError () != GL_NO_ERROR) return false;
	for (unsigned c = 0; c < 4; ++c) {
		const int delta = (int) actual[c] - expected[c];
		if (delta < -1 || delta > 1) return false;
	}
	return true;
}

/* Exercise storage reuse, format redefinition, packed alpha, and teardown
 * through the production layer uploader without touching the live renderer. */
int
hikaru_vendor_test_layer_upload_storage (void)
{
	hikaru_renderer_t *probe = calloc (1, sizeof (*probe));
	hikaru_gpu_t *gpu = calloc (1, sizeof (*gpu));
	vk_buffer_t *fb = vk_buffer_le32_new (8u * 1024 * 1024, 0);
	vk_buffer_t *other_fb = vk_buffer_le32_new (8u * 1024 * 1024, 0);
	GLuint first_id = 0, second_id = 0, recreated_id = 0, updated_id = 0;
	uint8_t *staging = NULL, *rgba_staging = NULL;
	float multiplier = 0.0f;
	int ok = 0;
	const GLint abgr1555_internal = vk_renderer_is_gles () ? GL_RGBA8 : GL_RGB5_A1;
	static const uint8_t red_transparent[4] = {255, 0, 0, 0};
	static const uint8_t red_opaque[4] = {255, 0, 0, 255};
	static const uint8_t green_opaque[4] = {0, 255, 0, 255};
	static const uint8_t blue_opaque[4] = {0, 0, 255, 255};
	static const uint8_t green_alpha_85[4] = {0, 255, 0, 85};
	static const uint8_t black_alpha_170[4] = {0, 0, 0, 170};
	static const uint8_t green_alpha_170[4] = {0, 255, 0, 170};
	static const uint8_t blue_alpha_85[4] = {0, 0, 255, 85};
	static const uint8_t blue_alpha_255[4] = {0, 0, 255, 255};
	if (!probe || !gpu || !fb || !other_fb) goto cleanup;
	/* The pointer-swap checks compare the complete upload, not just the
	 * pixels set below. vk_buffer_new uses malloc, so initialize both sources
	 * identically instead of depending on freshly zeroed allocator pages. */
	memset(fb->ptr, 0, fb->size);
	memset(other_fb->ptr, 0, other_fb->size);
	probe->gpu = gpu;
	gpu->fb = fb;
	layer_texture_definitions = layer_texture_updates = 0;

	hikaru_layer_t first = {0};
	first.x0 = 7;
	first.y0 = 3;
	first.format = HIKARU_FORMAT_ABGR1555;
	hikaru_vendor_test_store_abgr1555 (fb, &first, 0, 0x001f);
	hikaru_vendor_test_store_abgr1555 (fb, &first, 479, 0x83e0);
	upload_layer (probe, &first, 0, &first_id, &multiplier);
	staging = probe->layer_upload.abgr1555_staging;
	rgba_staging = probe->layer_upload.rgba8_staging;
	if (multiplier != 1.0f || !staging ||
	    (vk_renderer_is_gles () ? !rgba_staging : rgba_staging != NULL) ||
	    !hikaru_vendor_test_layer_texture (first_id, abgr1555_internal) ||
	    !hikaru_vendor_test_layer_pixel (first_id, 0, 0, red_transparent) ||
	    !hikaru_vendor_test_layer_pixel (first_id, 0, 479, green_opaque) ||
	    layer_texture_definitions != 1 || layer_texture_updates != 0)
		goto cleanup;

	/* Exact matches reuse the upload, even when framebuffer storage changes. */
	upload_layer (probe, &first, 0, &updated_id, &multiplier);
	if (updated_id != first_id || multiplier != 1.0f ||
	    layer_texture_definitions != 1 || layer_texture_updates != 0)
		goto cleanup;
	hikaru_vendor_test_store_abgr1555 (other_fb, &first, 0, 0x001f);
	hikaru_vendor_test_store_abgr1555 (other_fb, &first, 479, 0x83e0);
	gpu->fb = other_fb;
	upload_layer (probe, &first, 0, &updated_id, &multiplier);
	gpu->fb = fb;
	if (updated_id != first_id || multiplier != 1.0f ||
	    !hikaru_vendor_test_layer_pixel (first_id, 0, 0, red_transparent) ||
	    layer_texture_definitions != 1 || layer_texture_updates != 0)
		goto cleanup;

	hikaru_vendor_test_store_abgr1555 (fb, &first, 0, 0x801f);
	hikaru_vendor_test_store_abgr1555 (fb, &first, 479, 0xfc00);
	upload_layer (probe, &first, 0, &updated_id, &multiplier);
	if (updated_id != first_id ||
	    probe->layer_upload.abgr1555_staging != staging ||
	    probe->layer_upload.rgba8_staging != rgba_staging ||
	    !hikaru_vendor_test_layer_pixel (first_id, 0, 0, red_opaque) ||
	    !hikaru_vendor_test_layer_pixel (first_id, 0, 479, blue_opaque) ||
	    layer_texture_definitions != 1 || layer_texture_updates != 1)
		goto cleanup;

	hikaru_layer_t second = {0};
	second.x0 = 9;
	second.y0 = 4;
	second.format = HIKARU_FORMAT_A2BGR10;
	hikaru_vendor_test_store_a2bgr10 (fb, &second, 0, 0x000003ff);
	hikaru_vendor_test_store_a2bgr10 (fb, &second, 479, 0xc00ffc00);
	upload_layer (probe, &second, 1, &second_id, &multiplier);
	if (multiplier != 4.0f || !second_id || second_id == first_id ||
	    !hikaru_vendor_test_layer_texture (second_id, GL_RGB10_A2) ||
	    !hikaru_vendor_test_layer_pixel (second_id, 0, 0, red_transparent) ||
	    !hikaru_vendor_test_layer_pixel (second_id, 0, 479, green_opaque) ||
	    layer_texture_definitions != 2 || layer_texture_updates != 1)
		goto cleanup;

	upload_layer (probe, &second, 1, &updated_id, &multiplier);
	if (updated_id != second_id || multiplier != 4.0f ||
	    layer_texture_definitions != 2 || layer_texture_updates != 1)
		goto cleanup;
	hikaru_vendor_test_store_a2bgr10 (other_fb, &second, 0, 0x000003ff);
	hikaru_vendor_test_store_a2bgr10 (other_fb, &second, 479, 0xc00ffc00);
	gpu->fb = other_fb;
	upload_layer (probe, &second, 1, &updated_id, &multiplier);
	gpu->fb = fb;
	if (updated_id != second_id || multiplier != 4.0f ||
	    !hikaru_vendor_test_layer_pixel (second_id, 0, 0, red_transparent) ||
	    layer_texture_definitions != 2 || layer_texture_updates != 1)
		goto cleanup;

	hikaru_vendor_test_store_a2bgr10 (fb, &second, 0, 0x400ffc00);
	hikaru_vendor_test_store_a2bgr10 (fb, &second, 479, 0x80000000);
	upload_layer (probe, &second, 1, &updated_id, &multiplier);
	if (updated_id != second_id ||
	    !hikaru_vendor_test_layer_pixel (second_id, 0, 0, green_alpha_85) ||
	    !hikaru_vendor_test_layer_pixel (second_id, 0, 479, black_alpha_170) ||
	    layer_texture_definitions != 2 || layer_texture_updates != 2)
		goto cleanup;

	first.format = HIKARU_FORMAT_A2BGR10;
	hikaru_vendor_test_store_a2bgr10 (fb, &first, 0, 0x800ffc00);
	hikaru_vendor_test_store_a2bgr10 (fb, &first, 479, 0x7ff00000);
	upload_layer (probe, &first, 0, &updated_id, &multiplier);
	if (updated_id != first_id || multiplier != 4.0f ||
	    second_id != probe->layer_upload.textures[1].id ||
	    !hikaru_vendor_test_layer_texture (first_id, GL_RGB10_A2) ||
	    !hikaru_vendor_test_layer_pixel (first_id, 0, 0, green_alpha_170) ||
	    !hikaru_vendor_test_layer_pixel (first_id, 0, 479, blue_alpha_85) ||
	    layer_texture_definitions != 3 || layer_texture_updates != 2)
		goto cleanup;

	hikaru_vendor_test_store_a2bgr10 (fb, &first, 0, 0xfff00000);
	hikaru_vendor_test_store_a2bgr10 (fb, &first, 479, 0x000003ff);
	upload_layer (probe, &first, 0, &updated_id, &multiplier);
	if (updated_id != first_id ||
	    !hikaru_vendor_test_layer_pixel (updated_id, 0, 0, blue_opaque) ||
	    !hikaru_vendor_test_layer_pixel (updated_id, 0, 479, red_transparent) ||
	    layer_texture_definitions != 3 || layer_texture_updates != 3)
		goto cleanup;

	first.format = HIKARU_FORMAT_ABGR1555;
	hikaru_vendor_test_store_abgr1555 (fb, &first, 0, 0x001f);
	hikaru_vendor_test_store_abgr1555 (fb, &first, 479, 0x83e0);
	upload_layer (probe, &first, 0, &updated_id, &multiplier);
	if (updated_id != first_id ||
	    probe->layer_upload.abgr1555_staging != staging ||
	    probe->layer_upload.rgba8_staging != rgba_staging ||
	    !hikaru_vendor_test_layer_texture (updated_id, abgr1555_internal) ||
	    !hikaru_vendor_test_layer_pixel (updated_id, 0, 0, red_transparent) ||
	    !hikaru_vendor_test_layer_pixel (updated_id, 0, 479, green_opaque) ||
	    layer_texture_definitions != 4 || layer_texture_updates != 3)
		goto cleanup;

	glBindFramebuffer (GL_FRAMEBUFFER, 0);
	glActiveTexture (GL_TEXTURE0);
	glBindTexture (GL_TEXTURE_2D, 0);
	destroy_layer_upload (probe);
	if (glIsTexture (first_id) || glIsTexture (second_id)) goto cleanup;

	hikaru_vendor_test_store_abgr1555 (fb, &first, 0, 0x801f);
	upload_layer (probe, &first, 0, &recreated_id, &multiplier);
	if (!recreated_id || !glIsTexture (recreated_id) ||
	    !hikaru_vendor_test_layer_texture (recreated_id, abgr1555_internal) ||
	    !hikaru_vendor_test_layer_pixel (recreated_id, 0, 0, red_opaque) ||
	    layer_texture_definitions != 5 || layer_texture_updates != 3)
		goto cleanup;
	upload_layer (probe, &first, 0, &updated_id, &multiplier);
	if (updated_id != recreated_id ||
	    layer_texture_definitions != 5 || layer_texture_updates != 3)
		goto cleanup;
	hikaru_vendor_test_store_abgr1555 (fb, &first, 0, 0x001f);
	GLuint repeated_id = 0;
	upload_layer (probe, &first, 0, &repeated_id, &multiplier);
	if (repeated_id != recreated_id ||
	    !hikaru_vendor_test_layer_pixel (recreated_id, 0, 0, red_transparent) ||
	    layer_texture_definitions != 5 || layer_texture_updates != 4)
		goto cleanup;
	ok = 1;

cleanup:
	if (probe) {
		glBindFramebuffer (GL_FRAMEBUFFER, 0);
		glActiveTexture (GL_TEXTURE0);
		glBindTexture (GL_TEXTURE_2D, 0);
		destroy_layer_upload (probe);
	}
	GLuint texture_ids[] = {first_id, second_id, recreated_id};
	for (unsigned i = 0; i < NUMELEM (texture_ids); ++i) {
		if (texture_ids[i] && glIsTexture (texture_ids[i])) {
			ok = 0;
			glDeleteTextures (1, &texture_ids[i]);
		}
	}
	vk_buffer_destroy (&other_fb);
	vk_buffer_destroy (&fb);
	free (gpu);
	free (probe);
	return ok;
}

/* Render four packed layer pixels through the real uploader and framebuffer
 * program. `back` selects front (0), back (1), direct layer 1 (2),
 * direct layer 2 (3), or both direct layers (4, with scene as layer 2).
 * Multiplier and factor are explicit to exercise format scaling and blending. */
int hikaru_vendor_test_layer_pixels(vk_renderer_t *renderer, int format, int keyed,
                                    const uint32_t packed[4], const uint8_t scene[4],
                                    int back, float multiplier, float factor, uint8_t pixels[4][4])
{
    hikaru_renderer_t *hr = (hikaru_renderer_t *)renderer;
    hikaru_gpu_t *gpu = hr->gpu;
    const uint32_t saved_direct = REG1AUNIT(0, 0x38);
    const uint32_t saved_keyed = REG1AUNIT(0, 0x3C);
    vk_buffer_t *saved_fb = hr->gpu->fb;
    vk_buffer_t *fb = vk_buffer_le32_new(8u * 1024 * 1024, 0);
    GLuint layer_tex = 0, scene_tex = 0, second_tex = 0, target_tex = 0, fbo = 0;
    GLuint saved_cb0 = hr->framebuffer.cb[0];
    unsigned saved_format1 = hr->gpu->state.layers.layer[0][0].format;
    unsigned saved_format2 = hr->gpu->state.layers.layer[0][1].format;
    float upload_mult = 0;
    int ok = 0;
    if (!fb) return 0;
    REG1AUNIT(0, 0x38) = 3;
    REG1AUNIT(0, 0x3C) = keyed ? 6 : 0;
    hikaru_layer_t layer = {0};
    layer.x0 = 7; layer.y0 = 3;
    layer.format = format ? HIKARU_FORMAT_A2BGR10 : HIKARU_FORMAT_ABGR1555;
    for (unsigned i = 0; i < 4; ++i) {
        size_t row = i < 2 ? 0 : 479;
        size_t column = i & 1;
        size_t offset = ((size_t)layer.y0 + row) * 4096 + (size_t)layer.x0 * 4;
        if (!format) column ^= 1; /* adjacent 16-bit lanes are reversed */
        offset += column * (format ? 4 : 2);
        for (unsigned byte = 0; byte < (format ? 4u : 2u); ++byte)
            fb->ptr[offset + byte] = (uint8_t)(packed[i] >> (byte * 8));
    }
    hr->gpu->fb = fb;
    upload_layer(hr, &layer, 0, &layer_tex, &upload_mult);
    hr->gpu->fb = saved_fb;
    glGenTextures(1, &scene_tex); glBindTexture(GL_TEXTURE_2D, scene_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, scene);
    if (back == 4) {
        glGenTextures(1, &second_tex); glBindTexture(GL_TEXTURE_2D, second_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, scene);
    }
    glGenTextures(1, &target_tex); glBindTexture(GL_TEXTURE_2D, target_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 640, 480, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target_tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) goto cleanup;
    glViewport(0, 0, 640, 480);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    hr->framebuffer.cb[0] = scene_tex;
    hr->gpu->state.layers.layer[0][0].format = layer.format;
    hr->gpu->state.layers.layer[0][1].format = back == 4 ? HIKARU_FORMAT_ABGR1555 : layer.format;
    composite_framebuffers(hr, back == 0 ? 2 : 0, back == 1 ? 2 : 0,
                           back == 3 ? 0 : layer_tex,
                           back == 3 ? layer_tex : second_tex,
                           back == 3 ? 0 : multiplier,
                           back == 3 ? multiplier : back == 4 ? 1.0f : 0,
                           factor, false);
    for (unsigned i = 0; i < 4; ++i)
        glReadPixels(i & 1, i < 2 ? 479 : 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels[i]);
    ok = glGetError() == GL_NO_ERROR && upload_mult == (format ? 4.0f : 1.0f);
cleanup:
    REG1AUNIT(0, 0x38) = saved_direct;
    REG1AUNIT(0, 0x3C) = saved_keyed;
    hr->gpu->fb = saved_fb;
    hr->framebuffer.cb[0] = saved_cb0;
    hr->gpu->state.layers.layer[0][0].format = saved_format1;
    hr->gpu->state.layers.layer[0][1].format = saved_format2;
    glDeleteTextures(1, &second_tex);
    glDeleteFramebuffers(1, &fbo); glDeleteTextures(1, &target_tex);
    glDeleteTextures(1, &scene_tex);
    vk_buffer_destroy(&fb);
    return ok;
}

/* Exercise raw MMIO -> vblank layer decode -> the production draw path.
 * The scene is a green clear with either zero or full alpha. */
void hikaru_vendor_test_fill_layer_info(vk_device_t *);
int hikaru_vendor_test_routed_layers(vk_renderer_t *renderer, uint8_t pixels[10][3][4])
{
    hikaru_renderer_t *hr = (hikaru_renderer_t *)renderer;
    hikaru_gpu_t *gpu = hr->gpu;
    vk_buffer_t *saved_fb = gpu->fb;
    vk_buffer_t *fb = vk_buffer_le32_new(8u * 1024 * 1024, 0);
    /* Anonymous GPU sub-structs have no C11 type names; copy their bytes. */
    unsigned char saved_regs[sizeof(gpu->regs)];
    unsigned char saved_layers[sizeof(gpu->state.layers)];
    unsigned char saved_config[sizeof(gpu->fb_config)];
    memcpy(saved_regs, &gpu->regs, sizeof(saved_regs));
    memcpy(saved_layers, &gpu->state.layers, sizeof(saved_layers));
    memcpy(saved_config, &gpu->fb_config, sizeof(saved_config));
    int ok = 1;
    if (!fb) return 0;
    destroy_layer_upload(hr);
    gpu->fb = fb;
    /* Layer 0 red, layer 1 blue. Bands 1 and 2 respectively remove one
     * layer, so the probe distinguishes overlap priority from enable. */
    for (unsigned y=0; y<480; ++y) for (unsigned x=0; x<640; ++x) {
        uint16_t a = x >= 160 && x < 320 ? 0 : 0x801f;
        uint16_t b = x >= 320 && x < 480 ? 0 : 0xfc00;
        size_t pixel=(x^1u)*2u; /* 1555 halfword lanes */
        size_t o0=(size_t)y*4096+pixel, o1=(size_t)(y+512)*4096+pixel;
        fb->ptr[o0]=(uint8_t)a; fb->ptr[o0+1]=(uint8_t)(a>>8);
        fb->ptr[o1]=(uint8_t)b; fb->ptr[o1+1]=(uint8_t)(b>>8);
    }
    const uint32_t addresses[]={0x1a000190,0x1a000194,0x1a000198,0x1a00019c,0x1a0001b0,0x1a0001bc};
    const uint32_t values[]={0,0,512u<<9,512u<<9,0,6};
    for(unsigned i=0;i<6;++i)
        if(vk_device_put(&gpu->base,4,addresses[i],values[i])) ok=0;
    memset(&gpu->fb_config,0,sizeof(gpu->fb_config));
    gpu->fb_config.clear[1]=255;
    /* title combined/transparent, title/opaque scene, gameplay direct,
     * mixed paths, both individual enables, all disabled, direct layer1. */
    const uint32_t enables[]={3,3,3,3,3,2,1,0,2,1};
    const uint32_t direct[] ={0,0,3,1,2,0,0,3,3,0};
    const uint8_t scene_alpha[]={0,255,255,0,0,0,0,255,255,128};
    GLuint retained_layer_ids[2]={0};
    layer_texture_definitions=layer_texture_updates=0;
    /* Two normal frame lifecycles verify retained layer names survive
     * end-frame and skip an upload when the next frame has identical bytes. */
    for(unsigned step=0;step<10 && ok;++step) {
        gpu->fb_config.clear[3]=scene_alpha[step];
        if(vk_device_put(&gpu->base,4,0x1a0001b4,enables[step]) ||
           vk_device_put(&gpu->base,4,0x1a0001b8,direct[step])) {ok=0; break;}
        hikaru_vendor_test_fill_layer_info(&gpu->base);
        if(step<2) hikaru_renderer_begin_frame(&hr->base);
        /* Seed a completed scene. With no new meshes, draw must preserve it
         * even when the pending clear color changes on the next host frame. */
        resize_3d_targets(hr);
        glBindFramebuffer(GL_FRAMEBUFFER, hr->framebuffer.fb[0]);
        draw_scene(hr);
        gpu->fb_config.clear[1]=0;
        if(step<2) hikaru_renderer_end_frame(&hr->base);
        else draw(hr);
        if(step==0) {
            for(unsigned layer=0;layer<2;++layer) {
                retained_layer_ids[layer]=hr->layer_upload.textures[layer].id;
                if(!retained_layer_ids[layer] || !glIsTexture(retained_layer_ids[layer])) ok=0;
            }
            if(layer_texture_definitions!=2 || layer_texture_updates!=0) ok=0;
        } else if(step==1) {
            for(unsigned layer=0;layer<2;++layer) {
                if(hr->layer_upload.textures[layer].id!=retained_layer_ids[layer] ||
                   !glIsTexture(retained_layer_ids[layer])) ok=0;
            }
            if(layer_texture_definitions!=2 || layer_texture_updates!=0) ok=0;
        }
        gpu->fb_config.clear[1]=255;
        for(unsigned x=0;x<3;++x)
            glReadPixels(80+160*x,240,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixels[step][x]);
        if(glGetError()!=GL_NO_ERROR) ok=0;
    }
    gpu->fb=saved_fb;
    memcpy(&gpu->regs, saved_regs, sizeof(gpu->regs));
    memcpy(&gpu->state.layers, saved_layers, sizeof(gpu->state.layers));
    memcpy(&gpu->fb_config, saved_config, sizeof(gpu->fb_config));
    vk_buffer_destroy(&fb);
    return ok;
}

/* Exercise the production draw loop with both chunk offsets and fallback VBOs. */
int hikaru_vendor_test_mesh_vao_pixels(void)
{
    if (num_programs) return 0;
    static const char *vs = "#version 150\nin vec3 position; in vec3 diffuse; out vec3 c; void main(){gl_Position=vec4(position,1); c=diffuse;}";
    static const char *fs = "#version 150\nin vec3 c; out vec4 color; void main(){color=vec4(c,1);}";
    static const unsigned char colors[5][3] = {{255,0,0},{0,255,0},{0,0,255},{255,255,0},{255,0,255}};
    hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
    if (!hr) return 0;
    hikaru_mesh_t meshes[5] = {{0}};
    hikaru_vertex_body_t vertices[5][3] = {{{0}}};
    hikaru_viewport_t vp = {0};
    hikaru_modelview_t mv = {0};
    hikaru_material_t mat = {0};
    hikaru_texhead_t texhead = {0};
    hikaru_lightset_t light = {0};
    GLuint vert = glCreateShader(GL_VERTEX_SHADER), frag = glCreateShader(GL_FRAGMENT_SHADER);
    GLuint program = glCreateProgram(), fbo = 0, texture = 0;
    GLint linked = 0, complete = 0;
    int ok = 1;
    glShaderSource(vert, 1, &vs, NULL); glCompileShader(vert);
    glShaderSource(frag, 1, &fs, NULL); glCompileShader(frag);
    glAttachShader(program, vert); glAttachShader(program, frag);
    glBindAttribLocation(program, 0, "position"); glBindAttribLocation(program, 2, "diffuse");
    glLinkProgram(program); glGetProgramiv(program, GL_LINK_STATUS, &linked);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenTextures(1, &texture); glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 640, 480, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (!linked || !complete) { ok = 0; goto cleanup; }
    hr->base.internal_width = 640; hr->base.internal_height = 480;
    vp.clip.r = 640; vp.clip.t = 480; vp.clip.f = 1;
    vp.offset.x = 320; vp.offset.y = 240;
    for (unsigned i = 0; i < 4; ++i) mv.mtx[i][i] = 1;
    light.mask = 15;
    hr->vp_list = &vp; hr->num_vps = 1; hr->mv_list = &mv; hr->num_mvs = 1;
    hr->mat_list = &mat; hr->num_mats = 1; hr->tex_list = &texhead; hr->num_texs = 1;
    hr->ls_list = &light; hr->num_lss = 1;
    hr->debug.flags[HR_DEBUG_SELECT_POLYTYPE] = -1;
    hr->mesh_list[0][HIKARU_POLYTYPE_OPAQUE] = meshes;
    hr->num_meshes[0][HIKARU_POLYTYPE_OPAQUE] = 5;
    glGenVertexArrays(1, &hr->meshes.vao);
    memset(&hr->meshes.locs, 0xff, sizeof(hr->meshes.locs));
    for (unsigned i = 0; i < 5; ++i) {
        const float x = -0.8f + 0.4f * i;
        const float coords[3][2] = {{x-0.13f,-0.3f},{x+0.13f,-0.3f},{x,0.3f}};
        for (unsigned v = 0; v < 3; ++v) {
            vertices[i][v].position[0] = coords[v][0]; vertices[i][v].position[1] = coords[v][1];
            memcpy(vertices[i][v].diffuse, colors[i], 3);
        }
        meshes[i].num_tris = 1; meshes[i].num_instances = 1;
        meshes[i].alternate_mv_index = ~0u;
    }
    meshes[0].vertex_chunk = meshes[1].vertex_chunk = 1; meshes[1].first_vertex = 3;
    meshes[4].vertex_chunk = 2;
    hr->vertex_chunks[0].data = (uint8_t *)vertices[0]; hr->vertex_chunks[0].used = sizeof(vertices[0]) * 2;
    hr->vertex_chunks[1].data = (uint8_t *)vertices[4]; hr->vertex_chunks[1].used = sizeof(vertices[4]);
    hr->meshes.variant = get_glsl_variant(hr, &meshes[0], false);
    hr->meshes.program = program; glUseProgram(program);
    /* This fixture supplies a custom shader to isolate vertex bindings.
     * Register it like a linked mesh program so normal cache validation applies. */
    program_cache[0].variant = hr->meshes.variant;
    program_cache[0].program = program;
    program_cache[0].locs = hr->meshes.locs;
    num_programs = 1;
    program_cache_link_mru(0);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned i = 2; i < 4; ++i) {
            glGenBuffers(1, &meshes[i].vbo); glBindBuffer(GL_ARRAY_BUFFER, meshes[i].vbo);
            glBufferData(GL_ARRAY_BUFFER, sizeof(vertices[i]), vertices[i], GL_STATIC_DRAW);
        }
        glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
        draw_meshes_for_polytype(hr, 0, HIKARU_POLYTYPE_OPAQUE);
        GLint bound; glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &bound); ok &= bound == 0;
        for (unsigned i = 0; i < 5; ++i) {
            unsigned char pixel[4] = {0};
            glReadPixels(64 + 128 * i, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            for (unsigned c = 0; c < 3; ++c) ok &= colors[i][c] ? pixel[c] > 240 : pixel[c] < 10;
        }
        ok &= glGetError() == GL_NO_ERROR;
    }
cleanup:
    for (unsigned i = 0; i < 5; ++i) if (meshes[i].vbo) glDeleteBuffers(1, &meshes[i].vbo);
    for (unsigned i = 0; i < 2; ++i) {
        if (hr->vertex_chunks[i].vbo) glDeleteBuffers(1, &hr->vertex_chunks[i].vbo);
        if (hr->vertex_chunks[i].vao) glDeleteVertexArrays(1, &hr->vertex_chunks[i].vao);
    }
    if (hr->meshes.vao) glDeleteVertexArrays(1, &hr->meshes.vao);
    glDeleteFramebuffers(1, &fbo); glDeleteTextures(1, &texture);
    glDeleteProgram(program); glDeleteShader(vert); glDeleteShader(frag);
    for (unsigned i = 0; i < num_programs; ++i)
        if (program_cache[i].program != program)
            vk_renderer_destroy_program(program_cache[i].program);
    program_cache_reset();
    free(hr);
    return ok;
}

int hikaru_vendor_test_vertex_storage(void)
{
    hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
    if (!hr) return 0;
    hr->capture_only = true;
    hikaru_mesh_t mesh = {0};
    const size_t bytes = 3 * sizeof(hikaru_vertex_body_t);
    int ok = 1;
    /* Retention depends on polygon class, never the current sorting mode.
     * Reuse one mesh to exercise replacement of independently owned copies. */
    for (unsigned mode = HIKARU_TRANSPARENCY_PER_STRIP;
         mode <= HIKARU_TRANSPARENCY_PER_PIXEL; ++mode) {
        hr->transparency_sorting = mode;
        for (unsigned type = 0; type < 8; ++type) {
            memset(hr->push.all, 0x31 + mode * 8 + type, bytes);
            hr->push.num_tris = 1;
            upload_vertex_data(hr, &mesh, type);
            ok &= mesh.vertex_chunk != 0 && !mesh.vbo && mesh.num_tris == 1;
            ok &= (mesh.cpu_vertices != NULL) == (type == HIKARU_POLYTYPE_TRANSLUCENT);
            if (mesh.cpu_vertices) ok &= !memcmp(mesh.cpu_vertices, hr->push.all, bytes);
            if (mesh.vertex_chunk) {
                const uint8_t *vertices = hr->vertex_chunks[mesh.vertex_chunk - 1].data +
                    (size_t)mesh.first_vertex * sizeof(hikaru_vertex_body_t);
                ok &= !memcmp(vertices, hr->push.all, bytes);
            }
        }
    }
    /* A near-full chunk must roll over without retaining an opaque copy. */
    hr->vertex_chunks[0].used = VERTEX_CHUNK_SIZE - bytes + 1;
    upload_vertex_data(hr, &mesh, HIKARU_POLYTYPE_OPAQUE);
    ok &= mesh.vertex_chunk == 2 && mesh.first_vertex == 0 && !mesh.cpu_vertices;
    for (unsigned i = 0; i < VERTEX_CHUNK_COUNT; ++i)
        hr->vertex_chunks[i].used = VERTEX_CHUNK_SIZE;
    /* The largest legal mesh fits in a chunk; do not fabricate an oversized
     * push array. Exhaustion exercises the same retained CPU fallback. */
    hr->push.num_tris = MAX_VERTICES_PER_MESH / 3;
    const size_t maximum_bytes = (size_t)hr->push.num_tris * bytes;
    memset(hr->push.all, 0x79, maximum_bytes);
    upload_vertex_data(hr, &mesh, HIKARU_POLYTYPE_OPAQUE);
    ok &= !mesh.vertex_chunk && !mesh.vbo && mesh.cpu_vertices &&
        !memcmp(mesh.cpu_vertices, hr->push.all, maximum_bytes);
    hikaru_renderer_reset(&hr->base);
    hr->push.num_tris = 0;
    upload_vertex_data(hr, &mesh, HIKARU_POLYTYPE_TRANSLUCENT);
    ok &= !mesh.num_tris && !mesh.vertex_chunk && !mesh.cpu_vertices && !mesh.vbo;
    hr->push.num_tris = 1;
    upload_vertex_data(hr, &mesh, HIKARU_POLYTYPE_OPAQUE);
    ok &= mesh.vertex_chunk == 1 && mesh.first_vertex == 0 && !mesh.cpu_vertices;
    free(mesh.cpu_vertices);
    for (unsigned i = 0; i < VERTEX_CHUNK_COUNT; ++i) free(hr->vertex_chunks[i].data);
    free(hr);
    return ok;
}

int hikaru_vendor_test_vertex_chunks(void)
{
	hikaru_renderer_t *hr = calloc (1, sizeof(*hr));
	if (!hr) return 0;
	hikaru_mesh_t a = {0}, b = {0}, fallback = {0}, empty = {0};
	const size_t bytes = 3 * sizeof(hikaru_vertex_body_t);
	int ok = 1;
	memset (hr->push.all, 0x35, bytes);
	hr->push.num_tris = 1;
	upload_vertex_data (hr, &a, HIKARU_POLYTYPE_OPAQUE);
	memset (hr->push.all, 0xa7, bytes);
	upload_vertex_data (hr, &b, HIKARU_POLYTYPE_OPAQUE);
	ok &= a.vertex_chunk == 1 && b.vertex_chunk == 1 && a.first_vertex == 0 && b.first_vertex == 3;
	ok &= !a.cpu_vertices && !b.cpu_vertices;
	ok &= hr->vertex_chunks[0].used == bytes * 2;
	if (hr->vertex_chunks[0].data) {
		for (size_t i = 0; i < bytes; ++i)
			ok &= hr->vertex_chunks[0].data[i] == 0x35 && hr->vertex_chunks[0].data[bytes + i] == 0xa7;
	} else ok = 0;
	/* Filling all chunks forces the original per-mesh GL upload. */
	for (unsigned i = 0; i < VERTEX_CHUNK_COUNT; ++i)
		hr->vertex_chunks[i].used = VERTEX_CHUNK_SIZE;
	upload_vertex_data (hr, &fallback, HIKARU_POLYTYPE_OPAQUE);
	ok &= !fallback.vertex_chunk && fallback.vbo && glIsBuffer (fallback.vbo);
	uint8_t copy[3 * sizeof(hikaru_vertex_body_t)];
	glBindBuffer (GL_ARRAY_BUFFER, fallback.vbo);
	glGetBufferSubData (GL_ARRAY_BUFFER, 0, bytes, copy);
	ok &= !memcmp (copy, hr->push.all, bytes);
	ok &= fallback.cpu_vertices && !memcmp(fallback.cpu_vertices, hr->push.all, bytes);
	glDeleteBuffers (1, &fallback.vbo);
	/* Zero vertices also retain the original upload path. */
	hr->push.num_tris = 0;
	upload_vertex_data (hr, &empty, HIKARU_POLYTYPE_OPAQUE);
	ok &= !empty.vertex_chunk && empty.vbo && glIsBuffer (empty.vbo);
	glDeleteBuffers (1, &empty.vbo);
	/* A reset must discard partially built CPU and GL chunks. */
	glGenBuffers (1, &hr->vertex_chunks[0].vbo);
	glGenVertexArrays (1, &hr->vertex_chunks[0].vao);
	GLuint vbo = hr->vertex_chunks[0].vbo, vao = hr->vertex_chunks[0].vao;
	hr->vertex_chunks[0].uploaded = true;
	glBindVertexArray (vao);
	glBindBuffer (GL_ARRAY_BUFFER, vbo);
	ok &= glIsBuffer (vbo) && glIsVertexArray (vao);
	hikaru_renderer_reset (&hr->base);
	ok &= !hr->vertex_chunks[0].used && !hr->vertex_chunks[0].uploaded &&
	      hr->vertex_chunks[0].vbo == vbo && hr->vertex_chunks[0].vao == vao;
	ok &= glIsBuffer (vbo) && glIsVertexArray (vao) && glGetError() == GL_NO_ERROR;
	glDeleteBuffers (1, &vbo);
	glDeleteVertexArrays (1, &vao);
	if (hr->meshes.vao) glDeleteVertexArrays (1, &hr->meshes.vao);
	for (unsigned i = 0; i < VERTEX_CHUNK_COUNT; ++i) free (hr->vertex_chunks[i].data);
	free(a.cpu_vertices); free(b.cpu_vertices);
	free(fallback.cpu_vertices); free(empty.cpu_vertices);
	free (hr);
	return ok;
}
#endif

static void
hikaru_renderer_destroy (vk_renderer_t **renderer_)
{
	if (renderer_) {
		hikaru_renderer_t *hr = (hikaru_renderer_t *) *renderer_;

		destroy_layer_upload (hr);
		destroy_3d_state (hr);
		destroy_fb_state (hr);

		hikaru_renderer_invalidate_texcache (*renderer_, NULL);
	}
}

vk_renderer_t *
hikaru_renderer_new (vk_machine_t *mach, vk_buffer_t *fb, vk_buffer_t *texram[2])
{
	hikaru_renderer_t *hr;
	int ret;

	hr = ALLOC (hikaru_renderer_t);
	if (!hr)
		goto fail;
	/* Register immediately so fatal errors during construction are cleaned up. */
	mach->renderer = &hr->base;

	hr->base.width = 640;
	hr->base.height = 480;
	hr->base.output_aspect_ratio = 4.0f / 3.0f;
	hr->base.internal_width = 640;
	hr->base.internal_height = 480;
	hr->transparency_peel_capacity = HIKARU_MAX_PEEL_LAYERS;

	hr->base.destroy = hikaru_renderer_destroy;
	hr->base.reset = hikaru_renderer_reset;
	hr->base.begin_frame = hikaru_renderer_begin_frame;
	hr->base.end_frame = hikaru_renderer_end_frame;

#ifdef HIKARU_VENDOR_TESTING
	if (fail_renderer_init_once) {
		fail_renderer_init_once = false;
		VK_ABORT("injected renderer initialization failure");
	}
#endif

	ret = vk_renderer_init ((vk_renderer_t *) hr);
	if (ret)
		goto fail;

	VK_ASSERT_NO_GL_ERROR ();

	program_cache_reset ();

	init_debug_flags (hr);

	if (build_3d_state (hr))
		goto fail;
	VK_ASSERT_NO_GL_ERROR ();

	if (build_fb_state (hr))
		goto fail;
	VK_ASSERT_NO_GL_ERROR ();

	return (vk_renderer_t *) hr;

fail:
	if (hr) {
		hikaru_renderer_destroy ((vk_renderer_t **) &hr);
		free(hr);
		mach->renderer = NULL;
	}
	return NULL;
}

void
hikaru_renderer_set_gpu (vk_renderer_t *renderer, void *gpu_as_void)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *) renderer;
	hikaru_gpu_t *gpu = (hikaru_gpu_t *) gpu_as_void;

	hr->gpu = gpu;
}

void
hikaru_renderer_set_transparency_sorting (vk_renderer_t *renderer,
                                          HikaruTransparencySorting sorting)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *) renderer;
	if (!hr)
		return;
	/* Validate again at the renderer boundary for callers outside the engine API. */
	if (sorting >= HIKARU_TRANSPARENCY_PER_STRIP && sorting <= HIKARU_TRANSPARENCY_PER_PIXEL)
		hr->transparency_sorting = sorting;
}

void
hikaru_renderer_set_transparency_peel_capacity(vk_renderer_t *renderer, unsigned layers)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *)renderer;
	if (hr && layers >= 1 && layers <= HIKARU_MAX_PEEL_LAYERS && hr->transparency_peel_capacity != layers) {
		hr->transparency_peel_capacity = layers;
		hr->transparency_overflow_warned = false;
	}
}

void
hikaru_renderer_set_transparency_memory_budget(vk_renderer_t *renderer, uint64_t bytes)
{
	hikaru_renderer_t *hr = (hikaru_renderer_t *)renderer;
	if (hr && bytes && hr->transparency_memory_budget != bytes) {
		hr->transparency_memory_budget = bytes;
		hr->transparency_overflow_warned = false;
	}
}

#ifdef HIKARU_VENDOR_TESTING
/* Exercise the production variant, light upload, vertex layout and fragment
 * shader at one exact view-space sample. Caller owns hardware-independent
 * expected Lambert/attenuation values; no shader is duplicated here. */
#define SPOT_TEST_VAP(loc,num,type,member,norm) do { \
    glVertexAttribPointer(loc,num,type,norm,sizeof(hikaru_vertex_body_t), \
        (const void *)offsetof(hikaru_vertex_body_t,member)); \
    glEnableVertexAttribArray(loc); \
} while(0)
int hikaru_vendor_test_spot_pixels(const hikaru_light_t *light,
                                   const float position[3],
                                   const float normal[3], int unlit, unsigned slot, unsigned curve,
                                   const uint16_t table[16], uint8_t pixel[4], unsigned flags)
{
    hikaru_renderer_t *hr = calloc(1, sizeof(*hr));
    hikaru_gpu_t *gpu = calloc(1, sizeof(*gpu));
    GLuint fbo = 0, target = 0, vao = 0, vbo = 0;
    int ok = 0;
    if (!hr || !gpu) goto cleanup;
    hr->gpu = gpu;
    hr->debug.flags[HR_DEBUG_NO_SPECULAR] = 1; /* Isolate angular diffuse from the legacy alias. */
    hr->debug.flags[HR_DEBUG_NO_AMBIENT] = !!(flags&8u);
    hr->debug.flags[HR_DEBUG_NO_DIFFUSE] = !!(flags&16u);
    for (unsigned j=0; j<8; ++j)
        gpu->state.light_table[slot][curve*8+j].full = ((uint32_t)table[j*2] <<16) | table[j*2+1];
    hikaru_material_t material = {0};
    material.shading_mode = unlit ? 0 : 1;
    hikaru_lightset_t lights = {0};
    // Test-only flags: masked, two-sided, viewport ambient, no ambient,
    // no diffuse. Existing spotlight callers pass zero.
    lights.mask = flags&1u ? 15 : 15 ^ (1u<<slot);
    for (unsigned i=0;i<4;i++) {
        lights.lights[i].has_direction = 1;
        lights.lights[i].direction[2] = 1;
        lights.lights[i].attenuation[0] = lights.lights[i].attenuation[1] = 1;
    }
    lights.lights[slot] = *light;
    hikaru_viewport_t viewport = {0};
    hikaru_mesh_t mesh = {0};
    mesh.has_two_sided_lighting=!!(flags&2u);
    if(flags&4u)for(unsigned component=0;component<3;++component)viewport.color.ambient[component]=64;
    hr->mat_list = &material; hr->num_mats = 1;
    hr->ls_list = &lights; hr->num_lss = 1;
    hr->vp_list = &viewport; hr->num_vps = 1;
    hr->meshes.variant.full = ~0ULL;

    glGenTextures(1, &target); glBindTexture(GL_TEXTURE_2D, target);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 9, 9, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) goto cleanup;

    hikaru_vertex_body_t vertices[3] = {{0}};
    const float offsets[3][2] = {{-1,-1},{3,-1},{-1,3}};
    for (unsigned i=0;i<3;i++) {
        vertices[i].position[0] = offsets[i][0];
        vertices[i].position[1] = offsets[i][1];
        memcpy(vertices[i].normal, normal, sizeof(vertices[i].normal));
        memset(vertices[i].diffuse, 255, 3);
        vertices[i].alpha = 255;
        if(flags&4u)for(unsigned component=0;component<3;++component)vertices[i].unknown[component]=255;
        vertices[i].specular[3] = 255; /* Keep zero specular RGB; avoid undefined pow(0,0). */
    }
    glGenVertexArrays(1, &vao); glBindVertexArray(vao);
    glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    SPOT_TEST_VAP(0, 3, GL_FLOAT, position, GL_FALSE);
    SPOT_TEST_VAP(1, 3, GL_FLOAT, normal, GL_FALSE);
    SPOT_TEST_VAP(2, 3, GL_UNSIGNED_BYTE, diffuse, GL_TRUE);
    SPOT_TEST_VAP(3, 3, GL_UNSIGNED_BYTE, ambient, GL_TRUE);
    SPOT_TEST_VAP(4, 4, GL_UNSIGNED_BYTE, specular, GL_TRUE);
    SPOT_TEST_VAP(5, 3, GL_UNSIGNED_SHORT, unknown, GL_TRUE);
    SPOT_TEST_VAP(6, 2, GL_FLOAT, texcoords, GL_FALSE);
    SPOT_TEST_VAP(7, 1, GL_UNSIGNED_BYTE, alpha, GL_TRUE);
    SPOT_TEST_VAP(8, 1, GL_UNSIGNED_BYTE, matrix_select, GL_FALSE);
    upload_glsl_program(hr, &mesh, true);
    const GLfloat identity3[9] = {1,0,0, 0,1,0, 0,0,1};
    GLfloat modelview[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    GLfloat projection[16] = {1,0,0,0, 0,1,0,0, 0,0,0,0, 0,0,0,1};
    for(unsigned i=0;i<3;i++) modelview[12+i] = position[i];
    projection[12] = -position[0]; projection[13] = -position[1];
    glUniformMatrix4fv(hr->meshes.locs.u_projection, 1, GL_FALSE, projection);
    glUniformMatrix4fv(hr->meshes.locs.u_modelview, 1, GL_FALSE, modelview);
    glUniformMatrix4fv(hr->meshes.locs.u_modelview_alternate, 1, GL_FALSE, modelview);
    glUniformMatrix3fv(hr->meshes.locs.u_normal, 1, GL_FALSE, identity3);
    glUniformMatrix3fv(hr->meshes.locs.u_normal_alternate, 1, GL_FALSE, identity3);
    upload_lightset(hr, &mesh);
    glViewport(0,0,9,9);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glClearColor(1,0,1,1); glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES,0,3);
    /* In an odd-sized viewport, the middle pixel is exactly NDC (0,0). */
    glReadPixels(4,4,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    ok = glGetError() == GL_NO_ERROR;
cleanup:
    glDeleteBuffers(1,&vbo); glDeleteVertexArrays(1,&vao);
    glDeleteFramebuffers(1,&fbo); glDeleteTextures(1,&target);
    /* Projection and matrix overrides must not outlive this fixture. */
    if (hr && hr->meshes.cache_slot < num_programs &&
        program_cache[hr->meshes.cache_slot].program == hr->meshes.program)
        memset(&program_cache[hr->meshes.cache_slot].uniforms, 0,
               sizeof(program_cache[hr->meshes.cache_slot].uniforms));
    free(gpu);
    free(hr);
    return ok;
}
#undef SPOT_TEST_VAP
#endif
