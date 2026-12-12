// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef FILECACHE_H
#define FILECACHE_H

#include "Streams/DataStream.h"

namespace GemRB {

GEM_EXPORT DataStream* CacheCompressedStream(DataStream* stream, const path_t& filename, int length = 0, bool overwrite = false);

/**
 * Inflates the rest of stream (a zlib stream: BAMC, MOSC, PVRZ) into a stream of its own in
 * memory, at most limit bytes; nullptr if it does not inflate or is larger. Unlike
 * CacheCompressedStream nothing goes into the cache directory, where an in-memory cache
 * (CacheInMemory) would keep every texture a session ever decompressed.
 */
GEM_EXPORT DataStream* DecompressToMemory(DataStream* stream, const path_t& filename, size_t limit = size_t(128) << 20);
}

#endif
