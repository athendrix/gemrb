// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "BIFImporter.h"

#include "CacheDir.h"
#include "Compressor.h"
#include "Interface.h"
#include "PluginMgr.h"

#include "Logging/Logging.h"
#include "Streams/FileCache.h"
#include "Streams/FileStream.h"
#include "Streams/SlicedStream.h"

#include <memory>
#if defined(SUPPORTS_MEMSTREAM)
	#include "Streams/MappedFileMemoryStream.h"
#endif

using namespace GemRB;

BIFImporter::~BIFImporter(void)
{
	delete stream;
}

DataStream* BIFImporter::DecompressBIFC(DataStream* compressed, const path_t& cacheName)
{
	Log(MESSAGE, "BIFImporter", "Decompressing {} ...", compressed->filename);
	PluginHolder<Compressor> comp = MakePluginHolder<Compressor>(PLUGIN_COMPRESSION_ZLIB);
	ieDword unCompBifSize;
	compressed->ReadDword(unCompBifSize);
#if !defined(SUPPORTS_MEMSTREAM)
	fflush(stdout);
#endif
	CacheDir& cache = core->GetCache();
	std::unique_ptr<DataStream> out { cache.Create(cacheName) };
	if (!out) {
		Log(ERROR, "BIFImporter", "Cannot write {}.", cache.Describe(cacheName));
		return NULL;
	}
	size_t finalsize = 0;
	while (finalsize < unCompBifSize) {
		ieDword complen;
		ieDword declen;
		if (compressed->ReadDword(declen) != 4 || compressed->ReadDword(complen) != 4 ||
		    comp->Decompress(out.get(), compressed, complen) != GEM_OK || out->GetPos() <= finalsize) {
			out.reset();
			cache.Remove(cacheName);
			return NULL;
		}
		finalsize = out->GetPos();
	}
	out.reset(); // This is necessary, since windows won't open the file otherwise.
	return cache.OpenRead(cacheName, true);
}

DataStream* BIFImporter::DecompressBIF(DataStream* compressed, const path_t& /*cacheName*/)
{
	ieDword fnlen;
	ieDword complen;
	ieDword declen;
	compressed->ReadDword(fnlen);
	compressed->Seek(fnlen, GEM_CURRENT_POS);
	compressed->ReadDword(declen);
	compressed->ReadDword(complen);
	Log(MESSAGE, "BIFImporter", "Decompressing {} ...", compressed->filename);
	return CacheCompressedStream(compressed, std::string(compressed->filename), complen);
}

int BIFImporter::OpenArchive(const path_t& path)
{
	delete stream;
	stream = nullptr;

	// an unpacked copy in the cache (CacheDir.h) is used if there is one
	const path_t cacheName = ExtractFileFromPath(path);
	char Signature[8];
	stream = core->GetCache().OpenRead(cacheName, true);
	if (!stream) {
#if defined(SUPPORTS_MEMSTREAM)
		DataStream* file = new MappedFileMemoryStream { path };
		if (!static_cast<MappedFileMemoryStream*>(file)->isOk()) {
			delete file;
#else
		DataStream* file = FileStream::OpenFile(path);
		if (!file) {
#endif
			return GEM_ERROR;
		}
		if (file->Read(Signature, 8) == GEM_ERROR) {
			delete file;
			return GEM_ERROR;
		}

		if (strncmp(Signature, "BIF V1.0", 8) == 0) {
			stream = DecompressBIF(file, cacheName);
			delete file;
		} else if (strncmp(Signature, "BIFCV1.0", 8) == 0) {
			stream = DecompressBIFC(file, cacheName);
			delete file;
		} else if (strncmp(Signature, "BIFFV1  ", 8) == 0) {
			file->Seek(0, GEM_STREAM_START);
			stream = file;
		} else {
			delete file;
			return GEM_ERROR;
		}
	}

	if (!stream)
		return GEM_ERROR;

	stream->Read(Signature, 8);

	if (strncmp(Signature, "BIFFV1  ", 8) != 0) {
		return GEM_ERROR;
	}

	return ReadBIF();
}

DataStream* BIFImporter::GetStream(unsigned long Resource, unsigned long Type)
{
	if (Type == IE_TIS_CLASS_ID) {
		unsigned int srcResLoc = Resource & 0xFC000;
		for (unsigned int i = 0; i < tentcount; i++) {
			if ((tentries[i].resLocator & 0xFC000) == srcResLoc) {
				return SliceStream(stream, tentries[i].dataOffset,
						   tentries[i].tileSize * tentries[i].tilesCount);
			}
		}
	} else {
		ieDword srcResLoc = Resource & 0x3FFF;
		for (ieDword i = 0; i < fentcount; i++) {
			if ((fentries[i].resLocator & 0x3FFF) == srcResLoc) {
				return SliceStream(stream, fentries[i].dataOffset,
						   fentries[i].fileSize);
			}
		}
	}
	return NULL;
}

int BIFImporter::ReadBIF()
{
	ieDword foffset;
	stream->ReadDword(fentcount);
	stream->ReadDword(tentcount);
	stream->ReadDword(foffset);
	stream->Seek(foffset, GEM_STREAM_START);
	fentries.resize(fentcount);
	tentries.resize(tentcount);
	if (fentries.empty() && tentries.empty()) {
		return GEM_ERROR;
	}

	for (unsigned int i = 0; i < fentcount; i++) {
		stream->ReadDword(fentries[i].resLocator);
		stream->ReadDword(fentries[i].dataOffset);
		stream->ReadDword(fentries[i].fileSize);
		stream->ReadWord(fentries[i].type);
		stream->ReadWord(fentries[i].u1);
	}
	for (unsigned int i = 0; i < tentcount; i++) {
		stream->ReadDword(tentries[i].resLocator);
		stream->ReadDword(tentries[i].dataOffset);
		stream->ReadDword(tentries[i].tilesCount);
		stream->ReadDword(tentries[i].tileSize);
		stream->ReadWord(tentries[i].type);
		stream->ReadWord(tentries[i].u1);
	}
	return GEM_OK;
}

#include "plugindef.h"

GEMRB_PLUGIN(0xC7F133C, "BIF File Importer")
PLUGIN_CLASS(IE_BIF_CLASS_ID, BIFImporter)
END_PLUGIN()
