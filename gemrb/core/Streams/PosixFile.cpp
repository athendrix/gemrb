// SPDX-FileCopyrightText: 2023 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PosixFile.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <sys/types.h>

namespace GemRB {

PosixFile::PosixFile(PosixFile&& other) noexcept
{
	this->file = other.file;
	other.file = nullptr;
}

PosixFile::~PosixFile()
{
	if (file) {
		fclose(file);
	}
}

PosixFile& PosixFile::operator=(PosixFile&& other) noexcept
{
	if (&other != this) {
		std::swap(file, other.file);
	}

	return *this;
}

// 64-bit offsets (fseeko/ftello: off_t is 64-bit also in wasm32, where long is not). A file too
// large for this platform's stream positions reports DataStream::InvalidPos (FileStream refuses it).
strpos_t PosixFile::Length()
{
	if (fseeko(file, 0, SEEK_END) != 0) return DataStream::InvalidPos;
	const off_t size = ftello(file);
	fseeko(file, 0, SEEK_SET);
	if (size < 0 || uint64_t(size) > uint64_t(std::numeric_limits<stroff_t>::max())) {
		return DataStream::InvalidPos;
	}
	return strpos_t(size);
}

bool PosixFile::OpenRO(const path_t& name)
{
	return (file = fopen(name.c_str(), "rb"));
}

bool PosixFile::OpenRW(const path_t& name)
{
	return (file = fopen(name.c_str(), "r+b"));
}

bool PosixFile::OpenNew(const path_t& name)
{
	return (file = fopen(name.c_str(), "wb"));
}

strret_t PosixFile::Read(void* ptr, size_t length)
{
	return fread(ptr, 1, length, file);
}

strret_t PosixFile::Write(const void* ptr, strpos_t length)
{
	return fwrite(ptr, 1, length, file);
}

bool PosixFile::SeekStart(stroff_t offset)
{
	return !fseeko(file, off_t(offset), SEEK_SET);
}

bool PosixFile::SeekCurrent(stroff_t offset)
{
	return !fseeko(file, off_t(offset), SEEK_CUR);
}

bool PosixFile::SeekEnd(stroff_t offset)
{
	return !fseeko(file, off_t(offset), SEEK_END);
}

}
