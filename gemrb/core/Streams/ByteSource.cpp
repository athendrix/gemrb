// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ByteSource.h"

#include "MemoryStream.h"

#include "Logging/Logging.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#ifdef WIN32
	#include "Strings/StringConversion.h"

	#include <windows.h>
#else
	#include <cerrno>
	#include <fcntl.h>
	#include <sys/stat.h>
	#include <unistd.h>
#endif

namespace GemRB {

namespace {

	struct StatsState {
		std::mutex lock;
		bool on = false;
		FileSourceStats stats;
		std::map<path_t, std::pair<uint64_t, std::set<uint64_t>>> files; // size, chunks read
	};

	StatsState& Stats()
	{
		// never destroyed: sources held by other statics may close after any static here
		static StatsState* state = new StatsState();
		return *state;
	}

	void CountOpen(const path_t& path, uint64_t size)
	{
		StatsState& st = Stats();
		std::lock_guard<std::mutex> guard(st.lock);
		if (!st.on) return;
		++st.stats.opened;
		++st.stats.openNow;
		st.stats.maxOpen = std::max(st.stats.maxOpen, st.stats.openNow);
		st.files[path].first = size;
	}

	void CountClose()
	{
		StatsState& st = Stats();
		std::lock_guard<std::mutex> guard(st.lock);
		if (!st.on || !st.stats.openNow) return;
		--st.stats.openNow;
	}

	void CountRead(const path_t& path, uint64_t offset, size_t n)
	{
		StatsState& st = Stats();
		std::lock_guard<std::mutex> guard(st.lock);
		if (!st.on) return;
		++st.stats.reads;
		st.stats.bytesRead += n;
		if (n == 0) return;
		auto& chunks = st.files[path].second;
		for (uint64_t c = offset >> 16; c <= (offset + n - 1) >> 16; ++c) {
			chunks.insert(c);
		}
	}

#ifdef WIN32
	class FileSource : public ByteSource {
	public:
		FileSource(HANDLE handle, uint64_t size)
			: handle(handle), size(size) {}
		~FileSource() noexcept override
		{
			CloseHandle(handle);
			CountClose();
		}

		uint64_t Size() const noexcept override { return size; }

		bool ReadAt(uint64_t offset, void* dst, size_t n) override
		{
			if (!Contains(offset, n)) return false;
			CountRead(path, offset, n);
			auto out = static_cast<char*>(dst);
			while (n > 0) {
				OVERLAPPED at {};
				at.Offset = DWORD(offset & 0xFFFFFFFFu);
				at.OffsetHigh = DWORD(offset >> 32);
				const DWORD chunk = DWORD(std::min<size_t>(n, 1u << 30));
				DWORD got = 0;
				if (!ReadFile(handle, out, chunk, &got, &at) || got == 0) return false;
				out += got;
				offset += got;
				n -= got;
			}
			return true;
		}

	private:
		HANDLE handle;
		uint64_t size;
	};
#else
	class FileSource : public ByteSource {
	public:
		FileSource(int fd, uint64_t size)
			: fd(fd), size(size) {}
		~FileSource() noexcept override
		{
			close(fd);
			CountClose();
		}

		uint64_t Size() const noexcept override { return size; }

		bool ReadAt(uint64_t offset, void* dst, size_t n) override
		{
			if (!Contains(offset, n)) return false;
			if (offset + n > uint64_t(std::numeric_limits<off_t>::max())) return false;
			CountRead(path, offset, n);
			auto out = static_cast<char*>(dst);
			while (n > 0) {
				// pread: no shared file position, so streams on the same descriptor never disturb
				// each other (and several threads may read at once)
				const ssize_t got = pread(fd, out, std::min<size_t>(n, 1u << 30), off_t(offset));
				if (got < 0 && errno == EINTR) continue;
				if (got <= 0) return false; // an error, or the file shrank
				out += got;
				offset += uint64_t(got);
				n -= size_t(got);
			}
			return true;
		}

	private:
		int fd;
		uint64_t size;
	};
#endif

	class MemorySource : public ByteSource {
	public:
		explicit MemorySource(std::vector<uint8_t> bytes)
			: bytes(std::move(bytes)) {}

		uint64_t Size() const noexcept override { return bytes.size(); }

		bool ReadAt(uint64_t offset, void* dst, size_t n) override
		{
			if (!Contains(offset, n)) return false;
			if (n) memcpy(dst, bytes.data() + offset, n);
			return true;
		}

	private:
		std::vector<uint8_t> bytes;
	};

}

std::shared_ptr<ByteSource> OpenFileSource(const path_t& path)
{
	std::shared_ptr<ByteSource> source;
#ifdef WIN32
	auto wide = StringFromUtf8(path.c_str());
	HANDLE handle = CreateFile(reinterpret_cast<const wchar_t*>(wide.c_str()), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
				   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (handle == INVALID_HANDLE_VALUE) return nullptr;
	LARGE_INTEGER size;
	if (!GetFileSizeEx(handle, &size) || size.QuadPart < 0) {
		CloseHandle(handle);
		return nullptr;
	}
	source = std::make_shared<FileSource>(handle, uint64_t(size.QuadPart));
#else
	int flags = O_RDONLY;
	#ifdef O_CLOEXEC
	flags |= O_CLOEXEC;
	#endif
	const int fd = open(path.c_str(), flags);
	if (fd < 0) return nullptr;
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
		close(fd);
		return nullptr;
	}
	source = std::make_shared<FileSource>(fd, uint64_t(st.st_size));
#endif
	source->path = path;
	CountOpen(path, source->Size());
	return source;
}

void EnableFileSourceStats(bool on)
{
	StatsState& st = Stats();
	std::lock_guard<std::mutex> guard(st.lock);
	st.on = on;
}

FileSourceStats GetFileSourceStats()
{
	StatsState& st = Stats();
	std::lock_guard<std::mutex> guard(st.lock);
	FileSourceStats stats = st.stats;
	stats.chunksTouched = 0;
	stats.bytesOfFiles = 0;
	for (const auto& file : st.files) {
		stats.chunksTouched += file.second.second.size();
		stats.bytesOfFiles += file.second.first;
	}
	return stats;
}

std::shared_ptr<ByteSource> MakeMemorySource(std::vector<uint8_t> bytes, path_t name)
{
	auto source = std::make_shared<MemorySource>(std::move(bytes));
	source->path = std::move(name);
	return source;
}

SourceStream::SourceStream(std::shared_ptr<ByteSource> src, uint64_t offset, strpos_t streamSize)
	: source(std::move(src)), offset(offset)
{
	size = streamSize;
	originalfile = source->path;
	filename = ExtractFileFromPath(source->path);
}

DataStream* SourceStream::Clone() const noexcept
{
	auto copy = new SourceStream(source, offset, size);
	copy->filename = filename;
	return copy;
}

strret_t SourceStream::Read(void* dest, strpos_t length)
{
	// no partial reads (as every DataStream)
	if (Pos > size || length > size - Pos) {
		return Error;
	}
	if (!source->ReadAt(offset + Pos + (Encrypted ? 2 : 0), dest, length)) {
		return Error;
	}
	if (Encrypted) {
		ReadDecrypted(dest, length);
	}
	Pos += length;
	return strret_t(length);
}

strret_t SourceStream::Write(const void*, strpos_t)
{
	return Error;
}

stroff_t SourceStream::Seek(stroff_t newpos, strpos_t type)
{
	strpos_t target;
	switch (type) {
		case GEM_CURRENT_POS:
			target = Pos + strpos_t(newpos);
			break;
		case GEM_STREAM_START:
			target = strpos_t(newpos);
			break;
		case GEM_STREAM_END:
			target = size - strpos_t(newpos);
			break;
		default:
			return Error;
	}
	if (target > size) {
		Log(ERROR, "Streams", "Invalid seek position {} in {} (limit: {})", target, filename, size);
		return Error;
	}
	Pos = target;
	return 0;
}

DataStream* SliceSource(const std::shared_ptr<ByteSource>& source, uint64_t offset, uint64_t size)
{
	if (!source || !source->Contains(offset, size) || size > std::numeric_limits<strpos_t>::max() / 2) {
		return nullptr;
	}
	if (size <= 16384) {
		// small: one read now instead of many small ones later
		void* data = malloc(size ? size : 1);
		if (!data) return nullptr;
		if (!source->ReadAt(offset, data, size)) {
			free(data);
			return nullptr;
		}
		return new MemoryStream(source->path, data, strpos_t(size));
	}
	return new SourceStream(source, offset, strpos_t(size));
}

}
