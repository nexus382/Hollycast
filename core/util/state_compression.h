// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 The Hollycast Authors
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Process-local snapshots only. Persistent states always use the RZIP format.
namespace state_compression
{
using Bytes = std::vector<std::uint8_t>;
using Chunks = std::vector<Bytes>;
Bytes compress(const std::uint8_t *data, std::size_t size, int level);
void decompress(const Bytes& payload, std::uint8_t *output, std::size_t size);
void decompress(const Chunks& chunks, std::uint8_t *output, std::size_t size, std::size_t chunkSize);
}
