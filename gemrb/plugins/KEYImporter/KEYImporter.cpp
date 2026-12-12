// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "KEYImporter.h"

#include "Interface.h"
#include "ResourceDesc.h"

#include "Archive/BIFArchive.h"
#include "Logging/Logging.h"
#include "Streams/FileStream.h"
#include "System/FileFilters.h"

#include <memory>

using namespace GemRB;

static path_t AddCBF(path_t file)
{
	size_t pos = file.find_last_of('.');
	if (pos != path_t::npos) {
		file.replace(pos, 4, ".cbf");
	} else {
		file += ".cbf";
	}
	return file;
}

static bool PathExists(BIFEntry* entry, const path_t& path)
{
	for (const path_t& name : { entry->name, AddCBF(entry->name) }) {
		entry->path = PathJoin(path, name);
		if (FileExists(entry->path)) {
			return true;
		}
		// the key and the folder may disagree on case (ResolveCase only looks when they do)
		if (core->config.CaseSensitive && FileExists(ResolveCase(entry->path))) {
			return true;
		}
	}
	return false;
}

static bool PathExists(BIFEntry* entry, const std::vector<std::string>& pathlist)
{
	for (const auto& path : pathlist) {
		if (PathExists(entry, path)) {
			return true;
		}
	}

	return false;
}

static void FindBIF(BIFEntry* entry)
{
	entry->cd = 0;
	if (entry->name.empty()) { // refused by KEYFile::Parse
		entry->found = false;
		return;
	}
	entry->found = PathExists(entry, core->config.GamePath);
	if (entry->found) {
		return;
	}
	// also check the data/Data path for gog
	path_t path = PathJoin(core->config.GamePath, core->config.GameDataPath);
	entry->found = PathExists(entry, path);
	if (entry->found) {
		return;
	}

	for (int i = 0; i < MAX_CD; i++) {
		if (PathExists(entry, core->config.CD[i])) {
			entry->found = true;
			entry->cd = i;
			return;
		}
	}

	Log(ERROR, "KEYImporter", "Cannot find {}...", entry->name);
}

bool KEYImporter::Open(const path_t& resfile, std::string desc)
{
	description = std::move(desc);
	if (!core->IsAvailable(IE_BIF_CLASS_ID)) {
		Log(ERROR, "KEYImporter", "An Archive Plug-in is not Available");
		return false;
	}

	// NOTE: Interface::Init has already resolved resfile.
	Log(MESSAGE, "KEYImporter", "Opening {}...", resfile);
	std::unique_ptr<FileStream> f { FileStream::OpenFile(resfile) };
	if (!f) {
		// Check for backslashes (false escape characters)
		// this check probably belongs elsewhere (e.g. ResolveFilePath)
		if (resfile.find("\\ ") != path_t::npos) {
			Log(MESSAGE, "KEYImporter", "Escaped space(s) detected in path!. Do not escape spaces in your GamePath!");
		}
		Log(ERROR, "KEYImporter", "Cannot open Chitin.key");
		Log(ERROR, "KeyImporter", "This means you set the GamePath config variable incorrectly.");
		Log(ERROR, "KeyImporter", "It must point to the directory that holds a readable Chitin.key");
		return false;
	}
	// every count and offset is checked against the file (untrusted input)
	KEYFile key;
	std::string error;
	if (!key.Parse(*f, &error)) {
		Log(ERROR, "KEYImporter", "{}: {}", resfile, error);
		return false;
	}
	Log(MESSAGE, "KEYImporter", "BIF Files Count: {}, RES Count: {}", key.bifs.size(), key.resources.size());

	biffiles.clear();
	biffiles.reserve(key.bifs.size());
	for (KEYBif& bif : key.bifs) {
		BIFEntry be;
		be.name = std::move(bif.name);
		be.BIFLocator = bif.location;
		FindBIF(&be);
		biffiles.push_back(std::move(be));
	}

	resources.clear();
	resources.reserve(key.resources.size());
	for (const KEYResource& res : key.resources) {
		resources.emplace(MapKey(res.ref, res.type), res.locator);
	}

	Log(MESSAGE, "KEYImporter", "Resources Loaded...");
	return true;
}

void KEYImporter::MergeBifsFromPath(const path_t& path)
{
	DirectoryIterator dirIt { path };
	dirIt.SetFilterPredicate(std::make_shared<ExtFilter>("bif"));
	if (!dirIt) return;

	std::lock_guard<std::mutex> guard(archiveLock);
	do {
		BIFEntry bifEntry;
		const path_t& name = dirIt.GetName();
		bifEntry.found = true;
		bifEntry.name = name;
		bifEntry.path = PathJoin(path, name);

		auto checkName = fmt::format("data/{}", name);
		auto lookup =
			std::find_if(biffiles.begin(), biffiles.end(), [&checkName](const BIFEntry& bif) {
				return bif.name.size() == checkName.size() && stricmp(bif.name.c_str(), checkName.c_str()) == 0;
			});

		if (lookup != biffiles.end()) {
			*lookup = std::move(bifEntry);
		}
	} while (++dirIt);
	openArchives.clear(); // a replaced BIF must be opened anew
}

bool KEYImporter::HasResource(StringView resname, SClass_ID type)
{
	return resources.find({ ResRef(resname), type }) != resources.cend();
}

bool KEYImporter::HasResource(StringView resname, const ResourceDesc& type)
{
	return HasResource(resname, type.GetKeyType());
}

PluginHolder<IndexedArchive> KEYImporter::OpenBIF(unsigned int bifnum)
{
	std::lock_guard<std::mutex> guard(archiveLock);
	for (auto it = openArchives.begin(); it != openArchives.end(); ++it) {
		if (it->first == bifnum) {
			openArchives.splice(openArchives.begin(), openArchives, it);
			return it->second;
		}
	}

	PluginHolder<IndexedArchive> ai = MakePluginHolder<IndexedArchive>(IE_BIF_CLASS_ID);
	if (!ai || ai->OpenArchive(biffiles[bifnum].path) == GEM_ERROR) {
		Log(ERROR, "KEYImporter", "Cannot open archive {}", biffiles[bifnum].path);
		return nullptr;
	}
	openArchives.emplace_front(bifnum, ai);
	if (openArchives.size() > OpenArchiveCount) {
		openArchives.pop_back(); // streams still open on it keep its file until they close
	}
	return ai;
}

DataStream* KEYImporter::GetStream(const ResRef& resname, ieWord type)
{
	if (type == 0)
		return nullptr;

	const auto lookup = resources.find({ resname, type });
	if (lookup == resources.cend())
		return 0;

	auto ResLocator = lookup->second;
	unsigned int bifnum = (ResLocator & 0xFFF00000) >> 20;

	// supports BIFF-less, KEY'd games (demo)
	if (bifnum >= biffiles.size()) {
		return nullptr;
	}

	if (!biffiles[bifnum].found) {
		Log(ERROR, "KEYImporter", "Cannot find {}... Resource unavailable.",
		    biffiles[bifnum].name);
		return nullptr;
	}

	PluginHolder<IndexedArchive> ai = OpenBIF(bifnum);
	if (!ai) {
		return nullptr;
	}

	DataStream* ret = ai->GetStream(ResLocator, type);
	if (ret) {
		ret->filename.Format("{}.{}", resname, TypeExt(type));
		StringToLower(ret->filename);
		return ret;
	}

	return nullptr;
}

DataStream* KEYImporter::GetResource(StringView resname, SClass_ID type)
{
	//the word masking is a hack for synonyms, currently used for bcs==bs
	return GetStream(ResRef(resname), type & 0xFFFF);
}

DataStream* KEYImporter::GetResource(StringView resname, const ResourceDesc& type)
{
	return GetStream(ResRef(resname), type.GetKeyType());
}

#include "plugindef.h"

GEMRB_PLUGIN(0x1DFDEF80, "KEY File Importer")
PLUGIN_CLASS(PLUGIN_RESOURCE_KEY, KEYImporter)
END_PLUGIN()
