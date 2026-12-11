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

}
