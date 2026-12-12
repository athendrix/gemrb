// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DirectoryImporter.h"

#include "Interface.h"
#include "ResourceDesc.h"

#include "Logging/Logging.h"
#include "Streams/FileStream.h"
#include "System/VFS.h"

using namespace GemRB;

bool DirectoryImporter::Open(const path_t& dir, std::string desc)
{
	path_t p = dir;
	ResolveCase(p);
	if (!DirExists(p))
		return false;

	description = std::move(desc);
	path.swap(p);
	return true;
}

path_t DirectoryImporter::Find(StringView resRef, const path_t& ext)
{
	if (!core->config.ImmutableGameData) {
		path_t file = PathJoinExt(path, resRef, ext);
		return FileExists(file) ? file : path_t();
	}
	// the name may hold a folder ("sub/name")
	path_t name(resRef.c_str(), resRef.length());
	name += '.';
	name += ext;
	path_t dir = path;
	const size_t slash = name.find_last_of(PathDelimiter);
	if (slash != path_t::npos) {
		dir = PathJoin(path, name.substr(0, slash)); // with its case resolved
		name.erase(0, slash + 1);
	}

	std::lock_guard<std::mutex> guard(listingLock);
	auto it = listings.find(dir);
	if (it == listings.end()) {
		it = listings.emplace(dir, std::set<path_t, CstrLessCI>()).first;
		DirectoryIterator dirIt(dir);
		dirIt.SetFlags(DirectoryIterator::Files, true);
		if (dirIt) {
			do {
				it->second.insert(dirIt.GetName());
			} while (++dirIt);
		}
	}
	const auto found = it->second.find(name);
	if (found == it->second.end()) return path_t();
	return PathJoin<false>(dir, *found);
}

bool DirectoryImporter::HasResource(StringView resname, SClass_ID type)
{
	return !Find(resname, TypeExt(type)).empty();
}

bool DirectoryImporter::HasResource(StringView resname, const ResourceDesc& type)
{
	return !Find(resname, type.GetExt()).empty();
}

DataStream* DirectoryImporter::GetResource(StringView resname, SClass_ID type)
{
	const path_t file = Find(resname, TypeExt(type));
	return file.empty() ? nullptr : FileStream::OpenFile(file);
}

DataStream* DirectoryImporter::GetResource(StringView resname, const ResourceDesc& type)
{
	const path_t file = Find(resname, type.GetExt());
	return file.empty() ? nullptr : FileStream::OpenFile(file);
}

bool CachedDirectoryImporter::Open(const path_t& dir, std::string desc)
{
	if (!DirectoryImporter::Open(dir, std::move(desc)))
		return false;

	Refresh();

	return true;
}

void CachedDirectoryImporter::Refresh()
{
	cache.clear();

	DirectoryIterator it(path);
	it.SetFlags(DirectoryIterator::Files, true);
	if (!it)
		return;

	do {
		const path_t name = it.GetName();
		auto emplaceResult = cache.emplace(name);
		if (!emplaceResult.second) {
			Log(ERROR, "CachedDirectoryImporter", "Duplicate '{}' files in '{}' directory", name, path);
		}
	} while (++it);
}

static path_t ConstructFilename(StringView resname, const path_t& ext)
{
	path_t buf(resname.c_str(), resname.length());
	buf.push_back('.');
	buf += ext;
	return buf;
}

bool CachedDirectoryImporter::HasResource(StringView resname, SClass_ID type)
{
	const path_t& filename = ConstructFilename(resname, TypeExt(type));
	return cache.find(filename) != cache.cend();
}

bool CachedDirectoryImporter::HasResource(StringView resname, const ResourceDesc& type)
{
	const path_t& filename = ConstructFilename(resname, type.GetExt());
	return cache.find(filename) != cache.cend();
}

DataStream* CachedDirectoryImporter::GetResource(StringView resname, SClass_ID type)
{
	const path_t& filename = ConstructFilename(resname, TypeExt(type));
	const auto lookup = cache.find(filename);

	if (lookup == cache.cend())
		return nullptr;

	path_t buf = path;
	PathAppend(buf, *lookup);
	return FileStream::OpenFile(buf);
}

DataStream* CachedDirectoryImporter::GetResource(StringView resname, const ResourceDesc& type)
{
	const path_t& filename = ConstructFilename(resname, type.GetExt());
	const auto lookup = cache.find(filename);

	if (lookup == cache.cend())
		return nullptr;

	path_t buf = path;
	PathAppend(buf, *lookup);
	return FileStream::OpenFile(buf);
}

#include "plugindef.h"

GEMRB_PLUGIN(0xAB4534, "Directory Importer")
PLUGIN_CLASS(PLUGIN_RESOURCE_DIRECTORY, DirectoryImporter)
PLUGIN_CLASS(PLUGIN_RESOURCE_CACHEDDIRECTORY, CachedDirectoryImporter)
END_PLUGIN()
