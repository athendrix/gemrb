// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef BIFIMPORTER_H
#define BIFIMPORTER_H

#include "Archive/BIFArchive.h"
#include "Plugins/IndexedArchive.h"
#include "Streams/DataStream.h"

#include <memory>

namespace GemRB {

// A BIF (plain, BIFC or BIF V1.0) read by position: core/Archive/BIFArchive.h
class BIFImporter : public IndexedArchive {
private:
	std::unique_ptr<BIFArchive> archive;

public:
	BIFImporter() noexcept = default;
	int OpenArchive(const path_t& filename) override;
	DataStream* GetStream(unsigned long Resource, unsigned long Type) override;
};

}

#endif
