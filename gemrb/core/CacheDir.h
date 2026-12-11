// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The cache directory: the files GemRB keeps while a game runs (fork/ARCHITECTURE.md, S5). It
// holds the unpacked BIFF archives and the "save cache": the areas and stores swapped out of
// memory, the files of the loaded savegame, the TLK override (default.toh/.tot) and the area blob
// kept when overwriting the running save. Saving a game packs it into the save's SAV file.
//
// Everything reads and writes it through CacheDir, which keeps it either on disk under CachePath
// (the classic behaviour) or in memory (CacheInMemory=1, the default for SIM_ONLY builds), so
// that a headless server keeps all of its mutable state in its own memory, where snapshots and
// rollback cover it.

#ifndef CACHEDIR_H
#define CACHEDIR_H

#include "exports.h"

#include "Plugin.h"
#include "ResourceSource.h"

#include "Streams/DataStream.h"
#include "System/VFS.h"

#include <memory>
#include <vector>

namespace GemRB {

class GEM_EXPORT CacheDir {
public:
	virtual ~CacheDir() noexcept = default;

	/** A file name in the cache (no directory part), e.g. "ar0100.are". Case-insensitive. */
	virtual bool Exists(const path_t& name) const = 0;
	/**
	 * Opens an existing file for reading (nullptr if there is none). A file that is
	 * replaced later (Create()) does not change under a stream opened before.
	 * `mapped` asks the disk cache for a memory-mapped stream where the platform has one.
	 */
	virtual DataStream* OpenRead(const path_t& name, bool mapped = false) const = 0;
	/** Creates or truncates a file and opens it for writing (and reading back). */
	virtual DataStream* Create(const path_t& name) = 0;
	/** Opens an existing file for reading and writing in place (nullptr if there is none). */
	virtual DataStream* Modify(const path_t& name) = 0;
	virtual bool Remove(const path_t& name) = 0;
	/** The names of the files in it. */
	virtual std::vector<path_t> List() const = 0;
	virtual bool InMemory() const noexcept = 0;
	/** Where name lives, for messages. */
	virtual path_t Describe(const path_t& name) const = 0;

	/** Removes the files, or with onlySaved only those a save keeps (Interface::SavedExtension()). */
	void Clear(bool onlySaved);
	/** Total size of the files held in memory (0 on disk). */
	virtual size_t MemoryUsed() const noexcept { return 0; }
};

/** The classic cache: files under a directory (CachePath). */
GEM_EXPORT std::unique_ptr<CacheDir> MakeDiskCache(path_t path);
/**
 * The cache as an in-memory virtual directory. It holds at most limit bytes: writes beyond that
 * fail like those to a full disk (a decompression bomb in a save from another machine must not
 * take the process down).
 */
GEM_EXPORT std::unique_ptr<CacheDir> MakeMemoryCache(size_t limit);

/** The cache as a resource source, first in the search path: what was swapped out wins. */
class GEM_EXPORT CacheSource : public ResourceSource {
public:
	explicit CacheSource(const CacheDir& cache);
	bool Open(const path_t& filename, std::string description) override;
	bool HasResource(StringView resname, SClass_ID type) override;
	bool HasResource(StringView resname, const ResourceDesc& type) override;
	DataStream* GetResource(StringView resname, SClass_ID type) override;
	DataStream* GetResource(StringView resname, const ResourceDesc& type) override;

private:
	const CacheDir& cache;
};

}

#endif
