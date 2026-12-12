// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Read-only data read by position (fork/VALHALLA.md, "Large installs").
//
// A ByteSource is a file, or a decompressed view of a compressed archive, that is read with
// ReadAt(offset, ...) and never as a whole: a BIF of hundreds of MB costs one file descriptor
// and the bytes actually asked for. Offsets are 64-bit everywhere, also in wasm32, where
// DataStream positions (size_t) are 32-bit: a SourceStream is a window of at most 4 GiB
// (a resource) at any 64-bit offset of its source.
//
// All the streams sliced from one source share it (and its one descriptor): under Valhalla a
// module may hold at most 64 open files (SPEC §19.2), and the old SlicedStream reopened the file
// for every resource larger than 16 KiB.

#ifndef BYTESOURCE_H
#define BYTESOURCE_H

#include "exports.h"

#include "DataStream.h"

#include "System/VFS.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace GemRB {

class GEM_EXPORT ByteSource {
public:
	virtual ~ByteSource() noexcept = default;
	/** The size in bytes. */
	virtual uint64_t Size() const noexcept = 0;
	/**
	 * Reads exactly n bytes at offset. False if the range is not inside the source or cannot be
	 * read (dst is then undefined). Safe to call from several threads.
	 */
	virtual bool ReadAt(uint64_t offset, void* dst, size_t n) = 0;
	/** Whether [offset, offset + n) lies inside the source (overflow-safe). */
	bool Contains(uint64_t offset, uint64_t n) const noexcept
	{
		const uint64_t size = Size();
		return offset <= size && n <= size - offset;
	}

	path_t path; // for messages and DataStream::originalfile
};

/**
 * Opens a file for positional reads (pread; one descriptor for the source's lifetime).
 * nullptr if it does not exist or cannot be opened.
 */
GEM_EXPORT std::shared_ptr<ByteSource> OpenFileSource(const path_t& path);

/**
 * What file sources read, for tests and measurements (off by default: then nothing is counted).
 * Chunks are 64 KiB, the unit Valhalla verifies and caches (SPEC §3.4): a host reads exactly the
 * chunks the ranges asked for touch.
 */
struct FileSourceStats {
	uint64_t opened = 0; // files opened as sources
	uint64_t openNow = 0; // of which still open
	uint64_t maxOpen = 0; // most open at once
	uint64_t reads = 0;
	uint64_t bytesRead = 0;
	uint64_t chunksTouched = 0; // distinct 64 KiB chunks read, over all files
	uint64_t bytesOfFiles = 0; // the sizes of the distinct files opened
};
GEM_EXPORT void EnableFileSourceStats(bool on);
GEM_EXPORT FileSourceStats GetFileSourceStats();

/** A source over bytes in memory (tests, small archives). */
GEM_EXPORT std::shared_ptr<ByteSource> MakeMemorySource(std::vector<uint8_t> bytes, path_t name = "<memory>");

/**
 * A read-only stream over [offset, offset + size) of a source. Clone() shares the source.
 */
class GEM_EXPORT SourceStream : public DataStream {
public:
	SourceStream(std::shared_ptr<ByteSource> source, uint64_t offset, strpos_t size);

	DataStream* Clone() const noexcept override;
	strret_t Read(void* dest, strpos_t length) override;
	strret_t Write(const void* src, strpos_t length) override;
	stroff_t Seek(stroff_t pos, strpos_t startpos) override;

private:
	std::shared_ptr<ByteSource> source;
	uint64_t offset;
};

/**
 * A stream over a resource of a source: small ones (16 KiB or less) are read into memory at
 * once, larger ones read on demand. nullptr if the range is not inside the source or a small
 * one cannot be read.
 */
GEM_EXPORT DataStream* SliceSource(const std::shared_ptr<ByteSource>& source, uint64_t offset, uint64_t size);

}

#endif
