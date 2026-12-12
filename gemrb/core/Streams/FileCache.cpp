// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "FileCache.h"

#include "CacheDir.h"
#include "Compressor.h"
#include "Interface.h"
#include "PluginMgr.h"

#include "Logging/Logging.h"
#include "System/VFS.h"

#include <memory>

namespace GemRB {

DataStream* CacheCompressedStream(DataStream* stream, const path_t& filename, int length, bool overwrite)
{
	CacheDir& cache = core->GetCache();
	path_t fname = ExtractFileFromPath(filename);

	if (overwrite || !cache.Exists(fname)) {
		std::unique_ptr<DataStream> out { cache.Create(fname) };
		if (!out) {
			Log(ERROR, "FileCache", "Cannot write {}.", cache.Describe(fname));
			return NULL;
		}

		PluginHolder<Compressor> comp = MakePluginHolder<Compressor>(PLUGIN_COMPRESSION_ZLIB);
		if (comp->Decompress(out.get(), stream, length) != GEM_OK) {
			out.reset();
			cache.Remove(fname); // not a half file in the cache
			return NULL;
		}
	} else {
		stream->Seek(length, GEM_CURRENT_POS);
	}
	return cache.OpenRead(fname, true);
}

DataStream* DecompressToMemory(DataStream* stream, const path_t& filename, size_t limit)
{
	// a private in-memory directory: its budget bounds a decompression bomb, and the stream
	// returned keeps its file alive after the directory is gone
	const path_t fname = ExtractFileFromPath(filename);
	auto scratch = MakeMemoryCache(limit);
	std::unique_ptr<DataStream> out { scratch->Create(fname) };
	if (!out) return nullptr;
	PluginHolder<Compressor> comp = MakePluginHolder<Compressor>(PLUGIN_COMPRESSION_ZLIB);
	if (!comp || comp->Decompress(out.get(), stream, 0) != GEM_OK) {
		Log(ERROR, "FileCache", "Cannot decompress {}.", fname);
		return nullptr;
	}
	out.reset();
	return scratch->OpenRead(fname);
}
}
