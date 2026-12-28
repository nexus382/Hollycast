/*
	Copyright 2020 flyinghead
	Portions Copyright 2026 The Hollycast Authors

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
#include "rzip.h"
#include "util/worker_thread.h"
#include <array>
#include <zlib.h>

#include <cstring>
#include <limits>

namespace
{
constexpr u32 MaxPlausibleChunkSize = 64 * RZipFile::WriterChunkSize;

constexpr u64 maxCompressedChunkSize(u32 chunkSize)
{
	return chunkSize + chunkSize / 1000 + 12;
}

// Regular savestates consist of independent 1 MiB zlib streams. Read on
// the calling thread and inflate directly into disjoint output ranges.
bool unpackSnapshot(hostfs::File *file, u8 *dst, size_t length)
{
	constexpr u32 block = RZipFile::WriterChunkSize;
	struct Lane
	{
		std::unique_ptr<u8[]> bytes{new u8[compressBound(RZipFile::WriterChunkSize)]};
		std::future<bool> result;
		WorkerThread worker{"State inflate"}; // joins before bytes are freed

		bool finish() { return !result.valid() || result.get(); }
	};
	std::array<Lane, 3> lanes;

	unsigned next = 0;
	while (length != 0)
	{
		auto& lane = lanes[next++ % lanes.size()];
		if (!lane.finish())
			return false;
		u32 packed;
		if (file->read(&packed, sizeof(packed), 1) != 1 || packed == 0
				|| packed > compressBound(block) || file->read(lane.bytes.get(), packed, 1) != 1)
			return false;
		const auto count = static_cast<u32>(std::min<size_t>(length, block));
		auto inflatePart = [src = lane.bytes.get(), packed, dst, count] {
			uLongf n = count;
			return uncompress(dst, &n, src, packed) == Z_OK && n == count;
		};
		if (&lane == &lanes.back())
		{
			if (!inflatePart())
				return false;
		}
		else
			lane.result = lane.worker.runFuture(inflatePart);
		length -= count;
		dst += count;
	}
	return lanes[0].finish() && lanes[1].finish();
}
}

const u8 RZipHeader[8] = { '#', 'R', 'Z', 'I', 'P', 'v', 1, '#' };

bool RZipFile::Open(hostfs::File *file, bool write)
{
	verify(this->file == nullptr);
	verify(file != nullptr);
	writeFailed = false;
	completionSucceeded = true;
	startOffset = file->tell();
	if (!write)
	{
		u8 header[sizeof(RZipHeader)];
		if (file->read(header, sizeof(header), 1) != 1
			|| memcmp(header, RZipHeader, sizeof(header))
			|| file->read(&maxChunkSize, sizeof(maxChunkSize), 1) != 1
			|| file->read(&size, sizeof(size), 1) != 1)
		{
			file->seek(startOffset, SEEK_SET);
			return false;
		}
		// savestates created on 32-bit platforms used to have a 32-bit size
		if (size >> 32 != 0)
		{
			size &= 0xffffffff;
			file->seek(-4, SEEK_CUR);
		}
		if (maxChunkSize == 0 || maxChunkSize > MaxPlausibleChunkSize || size > MaxStateSize)
		{
			file->seek(startOffset, SEEK_SET);
			return false;
		}
		chunkIndex = 0;
		chunkSize = 0;
	}
	else
	{
		constexpr s64 headerPrefixSize = sizeof(RZipHeader) + sizeof(maxChunkSize);
		if (startOffset < 0 || startOffset > std::numeric_limits<s64>::max() - headerPrefixSize)
			return completionSucceeded = false;
		size = 0;
		maxChunkSize = WriterChunkSize;
		if (file->write(RZipHeader, sizeof(RZipHeader), 1) != 1
			|| file->write(&maxChunkSize, sizeof(maxChunkSize), 1) != 1
			|| file->write(&size, sizeof(size), 1) != 1)
		{
			file->seek(startOffset, SEEK_SET);
			return completionSucceeded = false;
		}
	}
	this->write = write;
	this->file = file;
	return true;
}

bool RZipFile::Open(const std::string& path, bool write)
{
	hostfs::File *f = hostfs::storage().openFile(path.c_str(), write ? "wb" : "rb");
	if (f == nullptr)
		return false;
	if (!Open(f, write)) {
		delete f;
		return false;
	}
	return true;
}

void RZipFile::Close()
{
	Finish();
}

bool RZipFile::Finish()
{
	if (file == nullptr)
		return completionSucceeded;
	// A subsequent Open can advertise larger chunks than this stream.
	chunk.reset();
	compressed.reset();
	compressedCapacity = 0;
	if (!write)
	{
		delete file;
		file = nullptr;
		return completionSucceeded;
	}

	hostfs::File *closing = file;
	file = nullptr;
	bool success = !writeFailed;
	const s64 lengthOffset = startOffset + sizeof(RZipHeader) + sizeof(maxChunkSize);
	if (closing->seek(lengthOffset, SEEK_SET) != 0
		|| closing->write(&size, sizeof(size), 1) != 1)
		success = false;
	if (!closing->flush())
		success = false;
	if (!closing->close())
		success = false;
	delete closing;
	write = false;
	completionSucceeded = success;
	return success;
}

size_t RZipFile::Read(void *data, size_t length)
{
	verify(file != nullptr);
	verify(!write);

	u8 *p = (u8 *)data;
	if (maxChunkSize == WriterChunkSize && length >= 4_MB && length == size && chunkSize == 0)
	{
		const s64 start = file->tell();
		if (start >= 0 && file->seek(start, SEEK_SET) == 0)
		{
			try {
				if (unpackSnapshot(file, p, length))
					return length;
			} catch (const std::system_error&) {
				// Worker threads unavailable.
			} catch (const std::bad_alloc&) {
				// Retry with only the original one-block buffer.
			}
			// A valid stream may also contain short interior chunks.
			if (file->seek(start, SEEK_SET) != 0 || file->tell() != start)
			{
				completionSucceeded = false;
				return 0;
			}
		}
	}
	size_t rv = 0;
	const s64 fileSize = file->size();
	while (rv < length)
	{
		if (chunkIndex == chunkSize)
		{
			chunkSize = 0;
			chunkIndex = 0;
			u32 zippedSize;
			if (file->read(&zippedSize, sizeof(zippedSize), 1) != 1)
				break;
			if (zippedSize == 0)
				continue;
			if (zippedSize > maxCompressedChunkSize(maxChunkSize))
			{
				completionSucceeded = false;
				break;
			}
			const s64 position = file->tell();
			if (fileSize >= 0 && (position < 0 || position > fileSize || zippedSize > (u64)(fileSize - position)))
			{
				completionSucceeded = false;
				break;
			}
			if (compressedCapacity < zippedSize)
			{
				compressed.reset(new u8[zippedSize]);
				compressedCapacity = zippedSize;
			}
			if (file->read(compressed.get(), zippedSize, 1) != 1)
			{
				completionSucceeded = false;
				break;
			}
			// Full-state loads have room for whole chunks in the destination.
			// Keep a staging buffer only for reads ending inside a chunk.
			const bool direct = length - rv >= maxChunkSize;
			if (!direct && !chunk)
				chunk.reset(new u8[maxChunkSize]);
			uLongf actual = maxChunkSize;
			if (uncompress(direct ? p : chunk.get(), &actual, compressed.get(), zippedSize) != Z_OK)
			{
				completionSucceeded = false;
				break;
			}
			if (direct)
			{
				p += actual;
				rv += actual;
				continue;
			}
			chunkSize = static_cast<u32>(actual);
		}
		const size_t l = std::min<size_t>(chunkSize - chunkIndex, length - rv);
		memcpy(p, chunk.get() + chunkIndex, l);
		p += l;
		chunkIndex += l;
		rv += l;
	}

	return rv;
}

size_t RZipFile::Write(const void *data, size_t length)
{
	verify(file != nullptr);
	verify(write);

	if (length == 0)
		return 0;
	const u8 *p = (const u8 *)data;
	// compression output buffer must be 0.1% larger + 12 bytes
	uLongf maxZippedSize = maxCompressedChunkSize(maxChunkSize);
	if (compressedCapacity < maxZippedSize)
	{
		compressed.reset(new u8[maxZippedSize]);
		compressedCapacity = maxZippedSize;
	}
	size_t rv = 0;
	while (rv < length)
	{
		uLongf zippedSize = maxZippedSize;
		const uLong uncompressedSize = static_cast<uLong>(std::min<size_t>(maxChunkSize, length - rv));
		int rc = compress(compressed.get(), &zippedSize, p, uncompressedSize);
		if (rc != Z_OK)
		{
			WARN_LOG(SAVESTATE, "Compression error: %d", rc);
			writeFailed = true;
			break;
		}
		u32 sz = (u32)zippedSize;
		if (file->write(&sz, sizeof(sz), 1) != 1
			|| file->write(compressed.get(), zippedSize, 1) != 1)
		{
			writeFailed = true;
			break;
		}
		p += uncompressedSize;
		rv += uncompressedSize;
		size += uncompressedSize;
	}

	if (rv != length)
		writeFailed = true;
	return rv;
}
