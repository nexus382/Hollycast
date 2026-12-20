/*
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Hollycast.

    Hollycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Hollycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Hollycast.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "chdwriter_bridge.h"

#include "../deps/chdpsr/cdipsr.h"
#include "log/Log.h"
#include "oslib/storage.h"
#include "stdclass.h"
#include "util/cdrom.h"
#include "util/chd.h"
#include "util/corefile.h"
#include "util/worker_thread.h"
#include "upstream/src/osd/osdfile.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <system_error>
#include <tuple>
#include <vector>

namespace chdwriter_mame {
// MAME creates its queues synchronously without a caller context. Keep
// the worker budget local to the submitting thread, including nested calls.
extern thread_local unsigned compressionThreads;
namespace {

struct CompressionStack
{
	chd_codec_type codecs[4];
	const char *label;
};

static CompressionStack compressionStackForProfile(Mode mode, CompressionProfile profile)
{
	if (mode == Mode::CreateCd)
	{
#ifdef __ANDROID__
		// Android keeps real archive profiles through LZMA/ZSTD/ZLIB, but skips
		// CD FLAC. On the S25 Ultra, libFLAC can abort in Scudo while creating
		// its bitwriter even with a single compression worker, and including it
		// makes Fast much slower before the crash path is hit.
		switch (profile)
		{
		case CompressionProfile::Fast:
			return { { CHD_CODEC_CD_ZLIB, CHD_CODEC_NONE, CHD_CODEC_NONE, CHD_CODEC_NONE }, "cdzl" };
		case CompressionProfile::Balanced:
			return { { CHD_CODEC_CD_ZSTD, CHD_CODEC_NONE, CHD_CODEC_NONE, CHD_CODEC_NONE }, "cdzs" };
		case CompressionProfile::HighCompression:
			return { { CHD_CODEC_CD_LZMA, CHD_CODEC_CD_ZLIB, CHD_CODEC_NONE, CHD_CODEC_NONE }, "cdlz,cdzl" };
		case CompressionProfile::MaxArchive:
			return { { CHD_CODEC_CD_LZMA, CHD_CODEC_CD_ZSTD, CHD_CODEC_CD_ZLIB, CHD_CODEC_NONE }, "cdlz,cdzs,cdzl" };
		}
		return { { CHD_CODEC_CD_ZLIB, CHD_CODEC_NONE, CHD_CODEC_NONE, CHD_CODEC_NONE }, "cdzl" };
#else
		switch (profile)
		{
		case CompressionProfile::Fast:
			return { { CHD_CODEC_CD_ZLIB, CHD_CODEC_CD_FLAC, CHD_CODEC_NONE, CHD_CODEC_NONE }, "cdzl,cdfl" };
		case CompressionProfile::Balanced:
			return { { CHD_CODEC_CD_ZSTD, CHD_CODEC_CD_ZLIB, CHD_CODEC_CD_FLAC, CHD_CODEC_NONE }, "cdzs,cdzl,cdfl" };
		case CompressionProfile::HighCompression:
			return { { CHD_CODEC_CD_LZMA, CHD_CODEC_CD_ZLIB, CHD_CODEC_CD_FLAC, CHD_CODEC_NONE }, "cdlz,cdzl,cdfl" };
		case CompressionProfile::MaxArchive:
			return { { CHD_CODEC_CD_LZMA, CHD_CODEC_CD_ZSTD, CHD_CODEC_CD_ZLIB, CHD_CODEC_CD_FLAC }, "cdlz,cdzs,cdzl,cdfl" };
		}
		return { { CHD_CODEC_CD_ZSTD, CHD_CODEC_CD_ZLIB, CHD_CODEC_CD_FLAC, CHD_CODEC_NONE }, "cdzs,cdzl,cdfl" };
#endif
	}

#ifdef __ANDROID__
	// DVD/ISO data does not benefit from the CD-specific codecs. Use ZSTD as
	// the fast Android path, then add LZMA and fallbacks only for heavier
	// profiles so benchmark results reflect real speed/size tradeoffs.
	switch (profile)
	{
	case CompressionProfile::Fast:
		return { { CHD_CODEC_ZSTD, CHD_CODEC_NONE, CHD_CODEC_NONE, CHD_CODEC_NONE }, "zstd" };
	case CompressionProfile::Balanced:
		return { { CHD_CODEC_ZSTD, CHD_CODEC_ZLIB, CHD_CODEC_HUFFMAN, CHD_CODEC_NONE }, "zstd,zlib,huff" };
	case CompressionProfile::HighCompression:
		return { { CHD_CODEC_LZMA, CHD_CODEC_ZSTD, CHD_CODEC_ZLIB, CHD_CODEC_NONE }, "lzma,zstd,zlib" };
	case CompressionProfile::MaxArchive:
		return { { CHD_CODEC_LZMA, CHD_CODEC_ZSTD, CHD_CODEC_ZLIB, CHD_CODEC_HUFFMAN }, "lzma,zstd,zlib,huff" };
	}
	return { { CHD_CODEC_ZSTD, CHD_CODEC_NONE, CHD_CODEC_NONE, CHD_CODEC_NONE }, "zstd" };
#else
	switch (profile)
	{
	case CompressionProfile::Fast:
		return { { CHD_CODEC_ZLIB, CHD_CODEC_NONE, CHD_CODEC_NONE, CHD_CODEC_NONE }, "zlib" };
	case CompressionProfile::Balanced:
		return { { CHD_CODEC_ZLIB, CHD_CODEC_HUFFMAN, CHD_CODEC_NONE, CHD_CODEC_NONE }, "zlib,huff" };
	case CompressionProfile::HighCompression:
		return { { CHD_CODEC_ZSTD, CHD_CODEC_ZLIB, CHD_CODEC_HUFFMAN, CHD_CODEC_NONE }, "zstd,zlib,huff" };
	case CompressionProfile::MaxArchive:
		return { { CHD_CODEC_LZMA, CHD_CODEC_ZSTD, CHD_CODEC_ZLIB, CHD_CODEC_HUFFMAN }, "lzma,zstd,zlib,huff" };
	}
	return { { CHD_CODEC_ZLIB, CHD_CODEC_HUFFMAN, CHD_CODEC_NONE, CHD_CODEC_NONE }, "zlib,huff" };
#endif
}

// MAME's stdio adapter uses long offsets on Windows. Keep the 64-bit, seekable
// staging handle from hostfs open until all metadata and buffered writes finish.
class StagedOutput final : public util::random_read_write
{
public:
	enum class Access { Write, Verify };

	StagedOutput(hostfs::File& file, Access access) : file(file), access(access) {}

	std::error_condition seek(int64_t offset, int whence) noexcept override
	{
		// The writer seeks to EOF before every append. Verification seeks to
		// each hunk in turn. Avoid flushing/discarding stdio buffers when the
		// private staging handle is already at the requested position.
		const bool append = access == Access::Write && whence == SEEK_END && offset == 0;
		const bool read = access == Access::Verify && whence == SEEK_SET;
		if (sequentialOffset >= 0 && (append || (read && offset == sequentialOffset)))
			return {};
		sequentialOffset = -1;
		if (file.seek(offset, whence) != 0)
			return std::errc::io_error;
		if (append)
			sequentialOffset = file.tell();
		else if (read)
			sequentialOffset = offset;
		return {};
	}

	std::error_condition tell(uint64_t& result) noexcept override
	{
		if (sequentialOffset >= 0)
		{
			result = sequentialOffset;
			return {};
		}
		const auto pos = file.tell();
		if (pos < 0)
			return std::errc::io_error;
		result = pos;
		return {};
	}

	std::error_condition length(uint64_t& result) noexcept override
	{
		const auto size = file.size();
		if (size < 0)
			return std::errc::io_error;
		result = size;
		return {};
	}

	std::error_condition read_some(void *buffer, size_t length, size_t& actual) noexcept override
	{
		actual = file.read(buffer, 1, length);
		advance(Access::Verify, actual, length);
		return file.error() ? std::errc::io_error : std::error_condition{};
	}

	std::error_condition write_some(const void *buffer, size_t length, size_t& actual) noexcept override
	{
		actual = file.write(buffer, 1, length);
		advance(Access::Write, actual, length);
		return actual == length ? std::error_condition{} : std::errc::io_error;
	}

	std::error_condition read_some_at(uint64_t offset, void *buffer, size_t length, size_t& actual) noexcept override
	{
		return at(offset, actual, [&] { return read_some(buffer, length, actual); });
	}

	std::error_condition write_some_at(uint64_t offset, const void *buffer, size_t length, size_t& actual) noexcept override
	{
		return at(offset, actual, [&] { return write_some(buffer, length, actual); });
	}

	std::error_condition flush() noexcept override
	{
		return file.flush() ? std::error_condition{} : std::errc::io_error;
	}

	std::error_condition finalize() noexcept override { return flush(); }

private:
	void advance(Access operation, size_t actual, size_t requested) noexcept
	{
		if (operation == access && sequentialOffset >= 0 && actual == requested
				&& actual <= uint64_t(INT64_MAX - sequentialOffset))
			sequentialOffset += actual;
		else
			sequentialOffset = -1;
	}

	template<typename Operation>
	std::error_condition at(uint64_t offset, size_t& actual, Operation operation) noexcept
	{
		sequentialOffset = -1;
		actual = 0;
		const auto pos = file.tell();
		if (pos < 0 || offset > INT64_MAX || file.seek(offset, SEEK_SET) != 0)
			return std::errc::io_error;
		const auto error = operation();
		return file.seek(pos, SEEK_SET) == 0 ? error : std::errc::io_error;
	}

	hostfs::File& file;
	const Access access;
	int64_t sequentialOffset = -1;
};

class rawfile_compressor : public chd_file_compressor
{
public:
	rawfile_compressor(util::random_read &file,
		const std::function<bool()>& cancelCallback,
		std::uint64_t offset = 0,
		std::uint64_t maxoffset = std::numeric_limits<std::uint64_t>::max())
		: m_file(file)
		, m_cancelCallback(cancelCallback)
		, m_offset(offset)
	{
		std::uint64_t filelen = 0;
		if (!file.length(filelen))
			m_maxoffset = (std::min)(maxoffset, filelen);
		else
			m_maxoffset = maxoffset;
	}

	virtual std::uint32_t read_data(void *dest, std::uint64_t offset, std::uint32_t length) override
	{
		if (m_cancelCallback && m_cancelCallback())
			throw std::make_error_condition(std::errc::operation_canceled);
		offset += m_offset;
		if (offset >= m_maxoffset)
			return 0;
		if (offset + length > m_maxoffset)
			length = m_maxoffset - offset;
		if (m_file.seek(offset, SEEK_SET))
		{
			ERROR_LOG(COMMON, "CHD raw read seek failed: offset=%llu length=%u maxoffset=%llu",
				(unsigned long long)offset, length, (unsigned long long)m_maxoffset);
			throw std::make_error_condition(std::errc::io_error);
		}
		auto const [err, actual] = read(m_file, dest, length);
		if (err)
		{
			ERROR_LOG(COMMON, "CHD raw read failed: offset=%llu length=%u message='%s'",
				(unsigned long long)offset, length, err.message().c_str());
			throw err;
		}
		if (actual != length)
		{
			WARN_LOG(COMMON, "CHD raw short read: offset=%llu requested=%u actual=%u",
				(unsigned long long)offset, length, (unsigned)actual);
			throw std::make_error_condition(std::errc::io_error);
		}
		return actual;
	}

private:
	util::random_read& m_file;
	std::function<bool()> m_cancelCallback;
	std::uint64_t m_offset;
	std::uint64_t m_maxoffset;
};

class cd_compressor : public chd_file_compressor
{
public:
	cd_compressor(cdrom_file::toc &toc, cdrom_file::track_input_info &info,
		const std::function<bool()>& cancelCallback)
		: m_toc(toc)
		, m_info(info)
		, m_cancelCallback(cancelCallback)
	{
	}

	virtual uint32_t read_data(void *_dest, uint64_t offset, uint32_t length) override
	{
		if (m_cancelCallback && m_cancelCallback())
			throw std::make_error_condition(std::errc::operation_canceled);
		uint8_t *dest = reinterpret_cast<uint8_t *>(_dest);
		memset(dest, 0, length);
		uint32_t length_remaining = length;
		uint64_t startoffs = 0;

		for (uint32_t tracknum = 0; tracknum < m_toc.numtrks; tracknum++)
		{
			const cdrom_file::track_info& trackinfo = m_toc.tracks[tracknum];
			const uint64_t endoffs = startoffs + (uint64_t)(trackinfo.frames + trackinfo.extraframes) * cdrom_file::FRAME_SIZE;
			if (!(offset >= startoffs && offset < endoffs))
			{
				startoffs = endoffs;
				continue;
			}

			if (!m_file || m_lastfile != m_info.track[tracknum].fname)
			{
				m_file.reset();
				m_lastfile = m_info.track[tracknum].fname;
				const std::error_condition openErr = util::core_file::open(m_lastfile, OPEN_FLAG_READ, m_file);
				if (openErr)
				{
					ERROR_LOG(COMMON, "CHD CD track open failed: track=%u path='%s' message='%s'",
						tracknum, m_lastfile.c_str(), openErr.message().c_str());
					throw openErr;
				}
			}

			const uint64_t bytesperframe = trackinfo.datasize + trackinfo.subsize;
			const uint64_t src_track_start = m_info.track[tracknum].offset;
			const uint64_t src_track_end = src_track_start + bytesperframe * (uint64_t)trackinfo.frames;
			const uint64_t split_track_start = src_track_end - ((uint64_t)trackinfo.splitframes * bytesperframe);
			const uint64_t pad_track_start = split_track_start - ((uint64_t)trackinfo.padframes * bytesperframe);
			const uint64_t split_or_max = (uint64_t)trackinfo.splitframes == 0 ? UINT64_MAX : split_track_start;

			while (length_remaining != 0 && offset < endoffs)
			{
				if (m_cancelCallback && m_cancelCallback())
					throw std::make_error_condition(std::errc::operation_canceled);
				const uint64_t src_frame_start = src_track_start + ((offset - startoffs) / cdrom_file::FRAME_SIZE) * bytesperframe;
				if (src_frame_start >= split_or_max
					&& src_frame_start < src_track_end
					&& (tracknum + 1) < m_toc.numtrks
					&& m_lastfile != m_info.track[tracknum + 1].fname)
				{
					m_file.reset();
					m_lastfile = m_info.track[tracknum + 1].fname;
					const std::error_condition openErr = util::core_file::open(m_lastfile, OPEN_FLAG_READ, m_file);
					if (openErr)
					{
						ERROR_LOG(COMMON, "CHD CD split track open failed: track=%u path='%s' message='%s'",
							tracknum + 1, m_lastfile.c_str(), openErr.message().c_str());
						throw openErr;
					}
				}

				if (src_frame_start < src_track_end)
				{
					if (src_frame_start >= pad_track_start && src_frame_start < split_or_max)
					{
						memset(dest, 0, bytesperframe);
					}
					else
					{
						const std::uint64_t seekTo = src_frame_start >= split_or_max ? src_frame_start - split_or_max : src_frame_start;
						std::error_condition err = m_file->seek(seekTo, SEEK_SET);
						std::size_t count = 0;
						if (!err)
							std::tie(err, count) = read(*m_file, dest, bytesperframe);
						if (err || count != bytesperframe)
						{
							ERROR_LOG(COMMON, "CHD CD track read failed: track=%u file='%s' seek=%llu requested=%u actual=%u message='%s'",
								tracknum, m_lastfile.c_str(), (unsigned long long)seekTo, (unsigned)bytesperframe, (unsigned)count,
								err ? err.message().c_str() : "short read");
							throw err ? err : std::make_error_condition(std::errc::io_error);
						}
					}

					if (m_info.track[tracknum].swap)
					{
						for (uint32_t swapindex = 0; swapindex < 2352; swapindex += 2)
							std::swap(dest[swapindex], dest[swapindex + 1]);
					}
				}

				offset += cdrom_file::FRAME_SIZE;
				dest += cdrom_file::FRAME_SIZE;
				length_remaining -= cdrom_file::FRAME_SIZE;
			}

			startoffs = endoffs;
		}

		return length - length_remaining;
	}

private:
	std::string m_lastfile;
	util::core_file::ptr m_file;
	cdrom_file::toc& m_toc;
	cdrom_file::track_input_info& m_info;
	std::function<bool()> m_cancelCallback;
};

static std::error_condition compress(chd_file_compressor& writer,
	const std::function<void(double, double, const std::string&)>& progress,
	const std::function<bool()>& cancelled)
{
	// Join on every exit, including exceptions from a full output device. The
	// base destructor runs too late to protect the derived read callbacks.
	struct Drain
	{
		chd_file_compressor& writer;
		~Drain() { writer.drain_workers(); }
	} drain{writer};

	writer.compress_begin();
	double complete = 0, ratio = 0;
	auto nextProgress = std::chrono::steady_clock::now();
	if (progress)
		progress(0, 0, "Starting compression...");
	for (;;)
	{
		if (cancelled && cancelled())
			return std::errc::operation_canceled;
		const auto error = writer.compress_continue(complete, ratio);
		if (error != chd_file::error::WALKING_PARENT && error != chd_file::error::COMPRESSING)
			return error;
		const auto now = std::chrono::steady_clock::now();
		if (progress && now >= nextProgress)
		{
			progress(complete, ratio, "Compressing...");
			nextProgress = now + std::chrono::milliseconds(100);
		}
	}
}

// Verify the closed staging file before publishing it. Include only the logical
// data in the digest, never the zero padding in the final hunk.
static bool verifyStaged(hostfs::File& stream, uint64_t size, std::string& message,
	const std::function<void(double, double, const std::string&)>& progress,
	const std::function<bool()>& cancelled)
{
	chd_file reader;
	if (reader.open(std::make_unique<StagedOutput>(stream, StagedOutput::Access::Verify)) || reader.logical_bytes() != size)
	{
		message = "Cannot reopen the temporary CHD or its size changed.";
		return false;
	}
	util::sha1_creator digest;
	// Decompress the next batch while a single worker hashes the previous
	// one in disc order. Its destructor joins before either buffer or the
	// digest can be destroyed on cancellation or a failed read.
	const size_t hunk = reader.hunk_bytes();
	if (!hunk || reader.hunk_count() != (size - 1) / hunk + 1)
	{
		message = "Invalid CHD hunk count.";
		return false;
	}
	const size_t batchSize = std::max<size_t>(1, (512 * 1024) / hunk) * hunk;
	std::vector<uint8_t> data(batchSize), pending(batchSize);
	WorkerThread verifier("CHD verify");
	std::future<void> hashed;
	size_t used = 0;
	uint64_t remaining = size;
	auto next = std::chrono::steady_clock::now();
	for (uint32_t i = 0; i < reader.hunk_count(); ++i)
	{
		if (cancelled && cancelled())
		{
			message = "Verification cancelled.";
			return false;
		}
		if (const auto err = reader.read_hunk(i, data.data() + used))
		{
			message = "Verification failed at hunk " + std::to_string(i) + ": " + err.message();
			return false;
		}
		const auto count = std::min<uint64_t>(remaining, hunk);
		used += count;
		remaining -= count;
		if (used == batchSize && remaining != 0)
		{
			if (hashed.valid())
				hashed.get();
			data.swap(pending);
			hashed = verifier.runFuture([&digest, &pending] {
				digest.append(pending.data(), static_cast<uint32_t>(pending.size()));
			});
			used = 0;
		}
		const auto now = std::chrono::steady_clock::now();
		if (progress && now >= next)
		{
			progress(0.8 + 0.2 * (1.0 - double(remaining) / size), 0, "Verifying CHD...");
			next = now + std::chrono::milliseconds(100);
		}
	}
	if (hashed.valid())
		hashed.get();
	digest.append(data.data(), static_cast<uint32_t>(used));
	const auto raw = digest.finish();
	if (remaining || reader.raw_sha1() != raw || reader.compute_overall_sha1(raw) != reader.sha1())
	{
		message = "CHD data or metadata checksum mismatch. The output was discarded.";
		return false;
	}
	return true;
}

static std::error_condition parseCdi(const std::string& path, cdrom_file::toc& toc,
		cdrom_file::track_input_info& tracks, const std::function<bool()>& cancelled)
{
	const auto invalid = std::make_error_condition(std::errc::invalid_argument);
	std::unique_ptr<hostfs::File> file(hostfs::storage().openFile(path, "rb"));
	image_s image{};
	if (!file || hostfs::storage().getFileInfo(path).size > INT32_MAX
			|| !CDI_init(file.get(), &image, path.c_str()) || image.header_offset <= 0
			|| image.header_offset > image.length - 8 || !CDI_get_sessions(file.get(), &image)
			|| !image.sessions || image.sessions > 2)
		return invalid;

	const auto header = file->tell() - 2;
	uint64_t offset = 0;
	uint64_t nextFad = 150;
	for (unsigned session = 0; session < image.sessions; ++session)
	{
		if (!CDI_get_tracks(file.get(), &image) || !image.tracks
				|| image.tracks > cdrom_file::MAX_TRACKS - toc.numtrks || (session && image.tracks != 1))
			return invalid;
		for (unsigned i = 0; i < image.tracks; ++i)
		{
			if (cancelled && cancelled())
				return std::make_error_condition(std::errc::operation_canceled);
			track_s src{};
			if (!CDI_read_track(file.get(), &image, &src) || file->tell() > image.length - 8
					|| src.length <= 0 || src.pregap_length < 0 || src.total_length <= 0
					|| uint64_t(src.length) + src.pregap_length != uint64_t(src.total_length))
				return invalid;

			// CHD starts at FAD 150. Its reader reconstructs the MIL-CD session gap
			// before the final data track, so reject layouts that would shift sectors.
			const uint32_t gap = src.pregap_length;
			if (toc.numtrks)
				nextFad += session ? std::max(11400u, gap + 11250u) : gap;
			if (uint64_t(src.start_lba) + gap != nextFad)
				return invalid;
			nextFad += src.length;

			auto& track = toc.tracks[toc.numtrks];
			auto& input = tracks.track[toc.numtrks];
			if (src.mode == 0 && src.sector_size == 2352)
				track.trktype = cdrom_file::CD_TRACK_AUDIO;
			else if (src.mode == 1 && (src.sector_size == 2048 || src.sector_size == 2352))
				track.trktype = src.sector_size == 2048 ? cdrom_file::CD_TRACK_MODE1 : cdrom_file::CD_TRACK_MODE1_RAW;
			else if (src.mode == 2 && (src.sector_size == 2336 || src.sector_size == 2352))
				track.trktype = src.sector_size == 2336 ? cdrom_file::CD_TRACK_MODE2 : cdrom_file::CD_TRACK_MODE2_RAW;
			else
				return invalid;

			const uint64_t end = offset + uint64_t(src.total_length) * src.sector_size;
			if (end > uint64_t(header))
				return invalid;
			input.fname = path;
			input.swap = src.mode == 0;
			input.offset = offset + (toc.numtrks ? 0 : gap * src.sector_size);
			track.frames = toc.numtrks ? src.total_length : src.length;
			track.datasize = src.sector_size;
			track.subtype = track.pgsub = cdrom_file::CD_SUB_NONE;
			track.pregap = toc.numtrks ? gap : 0;
			track.pgtype = track.trktype;
			track.pgdatasize = track.pregap ? track.datasize : 0;
			offset = end;
			++toc.numtrks;
		}
		CDI_skip_next_session(file.get(), &image);
	}
	const bool milCd = toc.numtrks > 1 && toc.tracks[toc.numtrks - 1].trktype != cdrom_file::CD_TRACK_AUDIO;
	if (milCd != (image.sessions == 2) || offset != uint64_t(header))
		return invalid;
	return {};
}

static bool convert(Mode mode, const std::string& inputPath, const std::string& outputPath,
	std::string& message, CompressionProfile profile,
	const std::function<void(double, double, const std::string&)>& progress,
	const std::function<bool()>& cancelled, bool preview, bool verify)
{
	auto& storage = hostfs::storage();
	if (storage.exists(outputPath))
	{
		message = "Output file already exists.";
		return false;
	}

	util::core_file::ptr input;
	cdrom_file::track_input_info tracks;
	cdrom_file::toc toc{};
	uint64_t size = 0;
	uint32_t unitSize = 2048;
#ifdef __ANDROID__
	uint32_t hunkSize = 8 * 2048;
#else
	uint32_t hunkSize = 2 * 2048;
#endif
	const bool cd = mode == Mode::CreateCd;
	if (cd)
	{
		// A SAF document ID need not contain the display name or its extension.
		const auto ext = get_file_extension(storage.getFileInfo(inputPath).name);
		auto error = ext == "cdi" ? parseCdi(inputPath, toc, tracks, cancelled)
								: ext == "gdi" ? cdrom_file::parse_gdi(inputPath, toc, tracks, cancelled)
								: ext == "iso" ? cdrom_file::parse_iso(inputPath, toc, tracks)
								: cdrom_file::parse_cue(inputPath, toc, tracks, cancelled);
		if (error || !toc.numtrks || toc.numtrks > cdrom_file::MAX_TRACKS)
		{
			if (error == std::errc::operation_canceled)
			{
				message = "Scan cancelled.";
				return false;
			}
			if (ext == "cdi")
			{
				message = "Invalid CDI or unsupported session layout or sector size.";
				return false;
			}
			// A parser can fail before it finalizes the track count.
			for (const auto& source : tracks.track)
			{
				if (!source.fname.empty() && !storage.exists(source.fname))
				{
					message = "Missing track: " + source.fname;
					return false;
				}
			}
			message = "Invalid disc layout. Check track order, sector sizes and file lengths.";
			return false;
		}
		unitSize = cdrom_file::FRAME_SIZE;
		hunkSize = cdrom_file::FRAMES_PER_HUNK * unitSize;
		for (uint32_t i = 0; i < toc.numtrks; ++i)
		{
			if (cancelled && cancelled())
			{
				message = "Scan cancelled.";
				return false;
			}
			auto& track = toc.tracks[i];
			const uint64_t stride = uint64_t(track.datasize) + track.subsize;
			const uint64_t padding = uint64_t(track.padframes) + track.splitframes;
			if (!track.frames || padding >= track.frames || !stride || stride > unitSize
					|| track.frames > INT32_MAX || track.pregap > INT32_MAX)
			{
				message = "Invalid length or padding on track " + std::to_string(i + 1) + ".";
				return false;
			}
			const auto& source = tracks.track[i];
			const auto info = storage.getFileInfo(source.fname);
			if (info.isDirectory || info.size < source.offset + (track.frames - padding) * stride)
			{
				message = "Incomplete track: " + source.fname;
				return false;
			}
			track.extraframes = (cdrom_file::TRACK_PADDING - track.frames % cdrom_file::TRACK_PADDING)
					% cdrom_file::TRACK_PADDING;
			size += (uint64_t(track.frames) + track.extraframes) * unitSize;
		}
	}
	else
	{
		const auto error = util::core_file::open(inputPath, OPEN_FLAG_READ, input);
		if (error || !input || input->length(size) || !size || size % unitSize)
		{
			message = "DVD ISO must be readable, nonempty and contain complete 2048-byte sectors.";
			return false;
		}
	}

	// The v5 raw map has 12 bytes per hunk and uses 32-bit byte offsets.
	if (!size || (size - 1) / hunkSize >= UINT32_MAX / 12)
	{
		message = "Disc size exceeds the CHD writer's supported range.";
		return false;
	}
	if (cancelled && cancelled())
	{
		message = "Conversion cancelled.";
		return false;
	}
	hostfs::AtomicFile output(storage, outputPath);
	std::unique_ptr<hostfs::File> stream(output.takeFile());
	if (!stream)
	{
		message = "Cannot stage a CHD. Choose a writable folder with free space and rename support.";
		return false;
	}

	// Some document providers return pipes. CHD headers require random access.
	if (stream->seek(0, SEEK_SET) != 0 || stream->tell() != 0)
	{
		message = "This folder does not support seeking. Choose local storage.";
		return false;
	}
	if (preview)
		return true;

	std::unique_ptr<chd_file_compressor> writer;
	if (cd)
		writer = std::make_unique<cd_compressor>(toc, tracks, cancelled);
	else
		writer = std::make_unique<rawfile_compressor>(*input, cancelled, 0, size);
	const auto stack = compressionStackForProfile(mode, profile);
	auto error = writer->create(std::make_unique<StagedOutput>(*stream, StagedOutput::Access::Write), size, hunkSize, unitSize, stack.codecs);
	if (!error)
		error = cd ? cdrom_file::write_metadata(writer.get(), toc) : writer->write_metadata(DVD_METADATA_TAG, 0, "");
	if (!error)
	{
		auto scaled = [&](double fraction, double ratio, const std::string& phase) {
			if (progress)
				progress(verify ? fraction * 0.8 : fraction, ratio, phase);
		};
		error = compress(*writer, scaled, cancelled);
	}
	writer.reset();
	if (error || stream->error() || !stream->flush() || !stream->close())
	{
		message = error ? error.message() : "Failed to flush or close the CHD. Check free space and storage access.";
		if (error == std::errc::no_space_on_device || error == std::errc::io_error)
			message += " Check free space and read/write access.";
		return false;
	}
	if (verify)
	{
		std::unique_ptr<hostfs::File> staged(storage.openFile(output.temporaryPath(), "rb"));
		if (!staged)
		{
			message = "Cannot read the temporary CHD for verification.";
			return false;
		}
		if (!verifyStaged(*staged, size, message, progress, cancelled))
			return false;
	}
	if (progress)
		progress(1, 0, "Finalizing CHD...");
	if (cancelled && cancelled())
	{
		message = "Conversion cancelled.";
		return false;
	}
	if (!output.publishNew())
	{
		message = "Unable to publish CHD. Check free space, permissions and existing files.";
		return false;
	}
	return true;
}

} // namespace

const char *describeCompressionProfile(CompressionProfile profile)
{
	switch (profile)
	{
	case CompressionProfile::Fast:
		return "Fast";
	case CompressionProfile::Balanced:
#ifdef __ANDROID__
		return "Balanced";
#else
		return "Balanced / Recommended";
#endif
	case CompressionProfile::HighCompression:
		return "High Compression";
	case CompressionProfile::MaxArchive:
		return "Max / Archive";
	}
	return describeCompressionProfile(kDefaultCompressionProfile);
}

const char *describeCompressionStack(Mode mode, CompressionProfile profile)
{
	return compressionStackForProfile(mode, profile).label;
}

bool runConversion(Mode mode, const std::string& inputPath, const std::string& outputPath, std::string& errorMessage,
	const std::function<void(double complete, double ratio, const std::string& phase)>& progressCallback,
	CompressionProfile compressionProfile,
	const std::function<bool()>& cancelCallback, bool preview, bool verify, unsigned threadLimit)
{
	struct RestoreBudget
	{
		unsigned previous = compressionThreads;
		~RestoreBudget() { compressionThreads = previous; }
	} restore;
	compressionThreads = threadLimit;
	try
	{
		return convert(mode, inputPath, outputPath, errorMessage, compressionProfile, progressCallback, cancelCallback, preview, verify);
	}
	catch (const std::error_condition& e)
	{
		errorMessage = e.message();
		return false;
	}
	catch (const std::exception& e)
	{
		errorMessage = e.what();
		return false;
	}
	catch (...)
	{
		errorMessage = "Unknown conversion error.";
		return false;
	}
}

} // namespace chdwriter_mame
