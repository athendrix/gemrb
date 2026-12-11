// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "SAVImporter.h"

#include "Compressor.h"
#include "Interface.h"
#include "PluginMgr.h"

#include "Logging/Logging.h"

#include <cstring>

using namespace GemRB;

int SAVImporter::DecompressSaveGame(DataStream* compressed, SaveGameAREExtractor& areExtractor)
{
	char Signature[8];
	if (!compressed || compressed->Read(Signature, 8) != 8 || strncmp(Signature, "SAV V1.0", 8) != 0) {
		return GEM_ERROR;
	}
	strpos_t All = compressed->Remains();
	strpos_t Current;
	size_t percent;
	size_t last_percent = 20;
	if (!All) return GEM_ERROR;

	do {
		ieDword fnlen = 0, complen = 0, declen = 0;
		// saves come from other machines too: every length is checked against what is left
		// (a file name is a resref and an extension, 8+1+3 and the zero; be generous)
		constexpr ieDword MaxNameLength = 64;
		if (compressed->ReadDword(fnlen) != 4 || !fnlen || fnlen > MaxNameLength || fnlen > compressed->Remains()) {
			Log(ERROR, "SAVImporter", "Corrupt Save Detected");
			return GEM_ERROR;
		}
		std::string fname(fnlen, '\0');
		if (compressed->Read(&fname[0], fnlen) != strret_t(fnlen)) {
			Log(ERROR, "SAVImporter", "Corrupt Save Detected");
			return GEM_ERROR;
		}

		// fnlen includes a terminating zero
		fname.resize(fnlen - 1);
		fname.resize(strnlen(fname.c_str(), fname.size()));
		StringToLower(fname);
		// a bare file name: it becomes a file in the cache
		if (fname.empty() || fname.find_first_of("/\\:") != std::string::npos || fname == "." || fname == "..") {
			Log(ERROR, "SAVImporter", "Corrupt Save Detected: bad file name");
			return GEM_ERROR;
		}

		auto position = compressed->GetPos();
		if (compressed->ReadDword(declen) != 4 || compressed->ReadDword(complen) != 4 || complen > compressed->Remains()) {
			Log(ERROR, "SAVImporter", "Corrupt Save Detected: {} is truncated", fname);
			return GEM_ERROR;
		}

		strpos_t pos = fname.find(".are");
		if (pos != std::string::npos && pos == fname.length() - 4) {
			areExtractor.registerLocation(fname.substr(0, pos), position);
			compressed->Seek(complen, GEM_CURRENT_POS);
		} else {
			Log(MESSAGE, "SAVImporter", "Decompressing {}", fname);
			DataStream* cached = CacheCompressedStream(compressed, fname, complen, true);

			if (!cached)
				return GEM_ERROR;
			delete cached;
		}

		Current = compressed->Remains();
		//starting at 20% going up to 70%
		percent = (20 + (All - Current) * 50 / All);
		if (percent - last_percent > 5) {
			core->LoadProgress(static_cast<int>(percent));
			last_percent = percent;
		}
	} while (Current);

	return GEM_OK;
}

//this one can create .sav files only
int SAVImporter::CreateArchive(DataStream* compressed)
{
	if (!compressed) {
		return GEM_ERROR;
	}

	compressed->Write("SAV V1.0", 8);

	return GEM_OK;
}

int SAVImporter::AddToSaveGame(DataStream* str, DataStream* uncompressed)
{
	size_t fnlen = uncompressed->filename.length() + 1;
	strpos_t declen = uncompressed->Size();
	str->WriteScalar<size_t, ieDword>(fnlen);
	str->Write(uncompressed->filename.begin(), fnlen);
	str->WriteScalar<strpos_t, ieDword>(declen);
	//baaah, we dump output right in the stream, we get the compressed length
	//only after the compressed data was written
	ieDword complen = 0xcdcdcdcd; //placeholder
	strpos_t Pos = str->GetPos(); //storing the stream position
	str->WriteDword(complen);

	PluginHolder<Compressor> comp = MakePluginHolder<Compressor>(PLUGIN_COMPRESSION_ZLIB);
	comp->Compress(str, uncompressed);

	//writing compressed length (calculated)
	strpos_t Pos2 = str->GetPos();
	complen = ieDword(Pos2 - Pos - sizeof(ieDword)); //calculating the compressed stream size
	str->Seek(Pos, GEM_STREAM_START); //going back to the placeholder
	str->WriteDword(complen); //updating size
	str->Seek(Pos2, GEM_STREAM_START); //resuming work
	return GEM_OK;
}

int SAVImporter::AddToSaveGameCompressed(DataStream* str, DataStream* compressed)
{
	using BufferT = std::array<uint8_t, 4096>;
	BufferT buffer {};

	BufferT::size_type remaining = compressed->Size();
	while (remaining > 0) {
		auto copySize = std::min(buffer.size(), remaining);
		compressed->Read(buffer.data(), copySize);
		str->Write(buffer.data(), copySize);
		remaining -= copySize;
	}

	return GEM_OK;
}

#include "plugindef.h"

GEMRB_PLUGIN(0xCDF132C, "SAV File Importer")
PLUGIN_CLASS(IE_SAV_CLASS_ID, SAVImporter)
END_PLUGIN()
