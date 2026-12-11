// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "CacheDir.h"

#include "Interface.h"
#include "ResourceDesc.h"

#include "Logging/Logging.h"
#include "Streams/FileStream.h"
#if defined(SUPPORTS_MEMSTREAM)
	#include "Streams/MappedFileMemoryStream.h"
#endif

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>

namespace GemRB {

void CacheDir::Clear(bool onlySaved)
{
	for (const path_t& name : List()) {
		if (!onlySaved || core->SavedExtension(name)) {
			Remove(name);
		}
	}
}

// the classic cache: CachePath on disk, read and written as before (case resolved as configured)
class DiskCache : public CacheDir {
public:
	explicit DiskCache(path_t path)
		: path(std::move(path)) {}

	bool Exists(const path_t& name) const override
	{
		return !path.empty() && FileExists(PathJoin(path, name));
	}

	DataStream* OpenRead(const path_t& name, bool mapped) const override
	{
		if (path.empty()) return nullptr;
		const path_t file = PathJoin(path, name);
#if defined(SUPPORTS_MEMSTREAM)
		if (mapped) {
			auto stream = new MappedFileMemoryStream { file };
			if (stream->isOk()) return stream;
			delete stream; // e.g. an empty file, which cannot be mapped
		}
#else
		(void) mapped;
#endif
		return FileStream::OpenFile(file);
	}

	DataStream* Create(const path_t& name) override
	{
		if (path.empty()) return nullptr;
		auto stream = new FileStream();
		if (stream->Create(PathJoin(path, name))) return stream;
		delete stream;
		return nullptr;
	}

	DataStream* Modify(const path_t& name) override
	{
		if (path.empty()) return nullptr;
		auto stream = new FileStream();
		if (stream->Modify(PathJoin(path, name))) return stream;
		delete stream;
		return nullptr;
	}

	bool Remove(const path_t& name) override
	{
		return !path.empty() && UnlinkFile(PathJoin(path, name));
	}

	std::vector<path_t> List() const override
	{
		std::vector<path_t> names;
		if (path.empty()) return names; // don't list the root filesystem :)
		DirectoryIterator dir(path);
		dir.SetFlags(DirectoryIterator::Files);
		if (!dir) return names;
		do {
			names.push_back(dir.GetName());
		} while (++dir);
		return names;
	}

	bool InMemory() const noexcept override { return false; }
	path_t Describe(const path_t& name) const override { return PathJoin<false>(path, name); }

private:
	path_t path;
};

// what the memory cache's files share with their streams: the byte budget and its lock
struct MemoryCacheBudget {
	std::mutex lock;
	size_t used = 0;
	size_t limit = 0;

	bool Grow(size_t from, size_t to)
	{
		std::lock_guard<std::mutex> guard(lock);
		if (to < from || to - from > limit - used) return false;
		used += to - from;
		return true;
	}
	void Release(size_t bytes)
	{
		std::lock_guard<std::mutex> guard(lock);
		used -= std::min(used, bytes);
	}
};

struct MemoryCacheFile {
	std::vector<char> bytes;
	std::shared_ptr<MemoryCacheBudget> budget;

	explicit MemoryCacheFile(std::shared_ptr<MemoryCacheBudget> budget)
		: budget(std::move(budget)) {}
	MemoryCacheFile(const MemoryCacheFile&) = delete;
	MemoryCacheFile& operator=(const MemoryCacheFile&) = delete;
	~MemoryCacheFile() { budget->Release(bytes.size()); }
};

// a stream on a file of the memory cache, laid out like MemoryStream (an encrypted file's
// two-byte marker stays in front of the data)
class MemoryCacheStream : public DataStream {
public:
	MemoryCacheStream(std::shared_ptr<MemoryCacheFile> file, const path_t& name, bool writable)
		: file(std::move(file)), writable(writable)
	{
		size = this->file->bytes.size();
		originalfile = name;
		filename = name;
	}

	DataStream* Clone() const noexcept override
	{
		return new MemoryCacheStream(file, originalfile, false);
	}

	strret_t Read(void* dest, strpos_t length) override
	{
		const size_t offset = Encrypted ? 2 : 0;
		if (Pos > size || length > size - Pos || Pos + offset + length > file->bytes.size()) {
			return Error;
		}
		if (length) memcpy(dest, file->bytes.data() + Pos + offset, length);
		if (Encrypted) {
			ReadDecrypted(dest, length);
		}
		Pos += length;
		return strret_t(length);
	}

	strret_t Write(const void* src, strpos_t length) override
	{
		if (!writable || Pos > file->bytes.size()) return Error;
		const size_t end = Pos + length;
		if (end < Pos) return Error;
		if (end > file->bytes.size()) {
			if (!file->budget->Grow(file->bytes.size(), end)) {
				Log(ERROR, "CacheDir", "The memory cache is full, cannot write {}", filename);
				return Error;
			}
			file->bytes.resize(end);
		}
		if (length) memcpy(file->bytes.data() + Pos, src, length);
		Pos = end;
		size = std::max<strpos_t>(size, Pos);
		return strret_t(length);
	}

	stroff_t Seek(stroff_t newpos, strpos_t type) override
	{
		strpos_t target;
		switch (type) {
			case GEM_CURRENT_POS:
				target = Pos + newpos;
				break;
			case GEM_STREAM_START:
				target = strpos_t(newpos);
				break;
			case GEM_STREAM_END:
				target = size - newpos;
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

private:
	std::shared_ptr<MemoryCacheFile> file;
	bool writable;
};

// the cache as a virtual directory in memory: file names case-insensitive, listed in name order
class MemoryCache : public CacheDir {
public:
	explicit MemoryCache(size_t limit)
		: budget(std::make_shared<MemoryCacheBudget>())
	{
		budget->limit = limit;
	}

	bool Exists(const path_t& name) const override
	{
		std::lock_guard<std::mutex> guard(budget->lock);
		return files.count(Key(name)) != 0;
	}

	DataStream* OpenRead(const path_t& name, bool /*mapped*/) const override
	{
		std::lock_guard<std::mutex> guard(budget->lock);
		auto it = files.find(Key(name));
		if (it == files.end()) return nullptr;
		return new MemoryCacheStream(it->second.file, it->second.name, false);
	}

	DataStream* Create(const path_t& name) override
	{
		auto file = std::make_shared<MemoryCacheFile>(budget);
		std::shared_ptr<MemoryCacheFile> replaced; // released outside the lock
		std::lock_guard<std::mutex> guard(budget->lock);
		// a new file each time: streams still open on the old one keep what they read
		Entry& entry = files[Key(name)];
		if (entry.name.empty()) entry.name = name;
		replaced = std::move(entry.file);
		entry.file = file;
		return new MemoryCacheStream(std::move(file), entry.name, true);
	}

	DataStream* Modify(const path_t& name) override
	{
		std::lock_guard<std::mutex> guard(budget->lock);
		auto it = files.find(Key(name));
		if (it == files.end()) return nullptr;
		return new MemoryCacheStream(it->second.file, it->second.name, true);
	}

	bool Remove(const path_t& name) override
	{
		std::shared_ptr<MemoryCacheFile> removed; // released outside the lock
		std::lock_guard<std::mutex> guard(budget->lock);
		auto it = files.find(Key(name));
		if (it == files.end()) return false;
		removed = std::move(it->second.file);
		files.erase(it);
		return true;
	}

	std::vector<path_t> List() const override
	{
		std::lock_guard<std::mutex> guard(budget->lock);
		std::vector<path_t> names;
		names.reserve(files.size());
		for (const auto& entry : files) {
			names.push_back(entry.second.name);
		}
		return names;
	}

	bool InMemory() const noexcept override { return true; }
	path_t Describe(const path_t& name) const override { return "<memory cache>/" + name; }

	size_t MemoryUsed() const noexcept override
	{
		std::lock_guard<std::mutex> guard(budget->lock);
		return budget->used;
	}

private:
	struct Entry {
		path_t name; // as first created
		std::shared_ptr<MemoryCacheFile> file;
	};

	static path_t Key(const path_t& name)
	{
		path_t key = name;
		std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) {
			return char(std::tolower(c));
		});
		return key;
	}

	std::shared_ptr<MemoryCacheBudget> budget;
	std::map<path_t, Entry> files;
};

std::unique_ptr<CacheDir> MakeDiskCache(path_t path)
{
	return std::make_unique<DiskCache>(std::move(path));
}

std::unique_ptr<CacheDir> MakeMemoryCache(size_t limit)
{
	return std::make_unique<MemoryCache>(limit);
}

CacheSource::CacheSource(const CacheDir& cache)
	: cache(cache)
{
	description = "Cache";
}

bool CacheSource::Open(const path_t&, std::string desc)
{
	description = std::move(desc);
	return true;
}

static path_t CacheFileName(StringView resname, const path_t& ext)
{
	path_t name(resname.c_str(), resname.length());
	name.push_back('.');
	name += ext;
	return name;
}

bool CacheSource::HasResource(StringView resname, SClass_ID type)
{
	return cache.Exists(CacheFileName(resname, TypeExt(type)));
}

bool CacheSource::HasResource(StringView resname, const ResourceDesc& type)
{
	return cache.Exists(CacheFileName(resname, type.GetExt()));
}

DataStream* CacheSource::GetResource(StringView resname, SClass_ID type)
{
	return cache.OpenRead(CacheFileName(resname, TypeExt(type)));
}

DataStream* CacheSource::GetResource(StringView resname, const ResourceDesc& type)
{
	return cache.OpenRead(CacheFileName(resname, type.GetExt()));
}

}
