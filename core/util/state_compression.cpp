// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 The Hollycast Authors
#include "util/state_compression.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>

#ifdef HOLLYCAST_STATE_ZSTD
#include <zstd.h>
#else
#include <zlib.h>
#endif

namespace state_compression
{
Bytes compress(const std::uint8_t *data, std::size_t size, int level)
{
	// Both backends can represent a full 1 GiB state on 32-bit hosts.
	if (data == nullptr || size == 0 || size > (1U << 30))
		throw std::invalid_argument("Invalid memory snapshot size");
#ifdef HOLLYCAST_STATE_ZSTD
	const auto bound = ZSTD_compressBound(size);
	std::unique_ptr<std::uint8_t[]> output(new std::uint8_t[bound]);
	const auto length = ZSTD_compress(output.get(), bound, data, size, level);
	if (ZSTD_isError(length))
		throw std::runtime_error(ZSTD_getErrorName(length));
#else
	const auto bound = compressBound(static_cast<uLong>(size));
	std::unique_ptr<std::uint8_t[]> output(new std::uint8_t[bound]);
	uLongf length = bound;
	if (compress2(output.get(), &length, data, static_cast<uLong>(size), level) != Z_OK)
		throw std::runtime_error("Failed to compress memory snapshot");
#endif
	// Avoid zero-filling the work area and retain only the bytes produced.
	return {output.get(), output.get() + length};
}

void decompress(const Bytes& payload, std::uint8_t *output, std::size_t size)
{
	if (output == nullptr || size == 0 || size > (1U << 30) || payload.empty())
		throw std::invalid_argument("Invalid memory snapshot size");
#ifdef HOLLYCAST_STATE_ZSTD
	if (ZSTD_decompress(output, size, payload.data(), payload.size()) != size)
		throw std::runtime_error("Failed to decompress memory snapshot");
#else
	uLongf actual = static_cast<uLongf>(size);
	if (payload.size() > std::numeric_limits<uLong>::max()
			|| uncompress(output, &actual, payload.data(), static_cast<uLong>(payload.size())) != Z_OK || actual != size)
		throw std::runtime_error("Failed to decompress memory snapshot");
#endif
}

void decompress(const Chunks& chunks, std::uint8_t *output, std::size_t size, std::size_t chunkSize)
{
	if (output == nullptr || size == 0 || chunkSize == 0 || chunks.size() != 1 + (size - 1) / chunkSize)
		throw std::invalid_argument("Incomplete memory snapshot");
	for (const auto& chunk : chunks)
	{
		const auto length = std::min(size, chunkSize);
		decompress(chunk, output, length);
		output += length;
		size -= length;
	}
}
}
