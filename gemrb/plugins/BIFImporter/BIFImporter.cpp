// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "BIFImporter.h"

#include "SClassID.h"

#include "Logging/Logging.h"

using namespace GemRB;

// Neither the archive nor a compressed one's contents are read whole or copied into the cache
// directory: see core/Archive/BIFArchive.h.
int BIFImporter::OpenArchive(const path_t& path)
{
	archive.reset();
	auto file = OpenFileSource(path);
	if (!file) {
		return GEM_ERROR;
	}
	std::string error;
	archive = BIFArchive::Open(std::move(file), &error);
	if (!archive) {
		Log(ERROR, "BIFImporter", "{}: {}", path, error);
		return GEM_ERROR;
	}
	return GEM_OK;
}

DataStream* BIFImporter::GetStream(unsigned long Resource, unsigned long Type)
{
	if (!archive) return nullptr;
	return archive->GetStream(uint32_t(Resource), Type == IE_TIS_CLASS_ID);
}

#include "plugindef.h"

GEMRB_PLUGIN(0xC7F133C, "BIF File Importer")
PLUGIN_CLASS(IE_BIF_CLASS_ID, BIFImporter)
END_PLUGIN()
