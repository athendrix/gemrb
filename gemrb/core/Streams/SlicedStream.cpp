// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "SlicedStream.h"

#include "MemoryStream.h"

#include "Logging/Logging.h"

namespace GemRB {

SlicedStream::SlicedStream(const DataStream* cfs, strpos_t startPos, strpos_t streamSize)
{
	str = cfs->Clone();
	assert(str);
	size = streamSize;
	startpos = startPos;
	originalfile = cfs->originalfile;
	filename = cfs->filename;
	str->Seek(startpos, GEM_STREAM_START);
}

SlicedStream::~SlicedStream()
{
	delete str;
}

DataStream* SlicedStream::Clone() const noexcept
{
	return new SlicedStream(str, startpos, size);
}

strret_t SlicedStream::Read(void* dest, strpos_t length)
{
	//we don't allow partial reads anyway, so it isn't a problem that
	//i don't adjust length here (partial reads are evil)
	if (Pos + length > size) {
		return Error;
	}

	//str->Seek(startpos + Pos + (Encrypted ? 2 : 0), GEM_STREAM_START);
	unsigned int c = (unsigned int) str->Read(dest, length);
	if (c != length) {
		return Error;
	}
	if (Encrypted) {
		ReadDecrypted(dest, c);
	}
	Pos += c;
	return c;
}

strret_t SlicedStream::Write(const void* /*src*/, strpos_t /*length*/)
{
	error("SlicedStream", "Attempted to use unimplemented SlicedStream::Write method!");
}

stroff_t SlicedStream::Seek(stroff_t newpos, strpos_t type)
{
	switch (type) {
		case GEM_CURRENT_POS:
			Pos += newpos;
			break;

		case GEM_STREAM_START:
			Pos = newpos;
			break;

		default:
			return Error;
	}
	str->Seek(startpos + Pos /*+ (Encrypted ? 2 : 0)*/, GEM_STREAM_START);
	//we went past the buffer
	if (Pos > size) {
		Log(ERROR, "Streams", "Invalid seek position: {} (limit: {})", Pos, size);
		return Error;
	}
	return 0;
}

DataStream* SliceStream(DataStream* str, strpos_t startpos, strpos_t size, bool preservepos)
{
	// offsets and sizes come from files (an ARE's or GAM's embedded creatures): untrusted
	if (!str || startpos > str->Size() || size > str->Size() - startpos) {
		Log(ERROR, "Streams", "Slice {}+{} lies outside {} ({} bytes)", startpos, size, str ? str->filename : "nothing", str ? str->Size() : 0);
		return nullptr;
	}
	if (size <= 16384) {
		// small (or empty) substream, just read it into a buffer instead of expensive file I/O
		strpos_t oldpos = str->GetPos();
		char* data = (char*) malloc(size ? size : 1);
		const bool ok = data && str->Seek(startpos, GEM_STREAM_START) == 0 && str->Read(data, size) == strret_t(size);
		if (preservepos)
			str->Seek(oldpos, GEM_STREAM_START);
		if (!ok) {
			free(data);
			return nullptr;
		}

		DataStream* mem = new MemoryStream(str->originalfile, data, size);
		return mem;
	} else
		return new SlicedStream(str, startpos, size);
}

}
