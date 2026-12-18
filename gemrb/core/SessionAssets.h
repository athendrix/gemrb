// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// A player's own portrait and voice set, sent through the session (fork/VALHALLA.md, "Portraits
// and voice sets"): every machine of a session plays from the same game files, so a file only one
// player has (today a loose file of the game's portraits/, characters/ or sounds/ folder; with
// Valhalla request 29 a file the player picks) goes to the server in CharacterAsset commands. The
// server checks the bytes strictly, names them by their content and keeps them in the game's cache,
// whose saves keep them as BG's own saves keep portraits; the clients get them on the save channel.
// Every byte is a peer's, untrusted: sizes are capped and the formats checked before GemRB's image
// and sound importers ever see them.

#ifndef SESSIONASSETS_H
#define SESSIONASSETS_H

#include "exports.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace GemRB {

namespace SessionAssets {

	enum class Kind : int {
		LargePortrait = 0, // the record's and chargen's (BG2:EE's are 210x330)
		SmallPortrait = 1, // the portrait bar's (54x84)
		VoiceClip = 2, // one sound of a voice set
		CharacterFile = 3 // a character exported from another game (.chr), for an import
	};

	/** A portrait file, an uncompressed 4/8/24/32-bit BMP. */
	constexpr size_t MaxPortrait = 256 * 1024;
	/** One sound of a voice set (BG2:EE's are Ogg Vorbis, the largest about 95 KiB). */
	constexpr size_t MaxClip = 192 * 1024;
	/** The sounds of a voice set: one per suffix (ClipSuffixes). */
	constexpr size_t MaxClips = 37;
	/** All the sounds of a voice set (BG2:EE's are 450 KiB to 1 MiB). */
	constexpr size_t MaxVoiceSet = 2 * 1024 * 1024;
	/** A character file (BG2's exports are 2 to 20 KiB: the creature with its items, spells and effects). */
	constexpr size_t MaxCharacterFile = 64 * 1024;
	/** The bytes of one CharacterAsset command (Valhalla's command_max is 1024). */
	constexpr size_t ChunkSize = 896;
	/** What a voice set's file names end with: <set><suffix>.wav (bg2: Female1a, Female10, Male1_). */
	constexpr const char* ClipSuffixes = "0123456789_abcdefghijklmnopqrstuvwxyz";

	/** Checks a portrait's bytes: false (and why) for anything but a plain BMP of a portrait's size. */
	GEM_EXPORT bool CheckPortrait(const uint8_t* data, size_t size, bool large, std::string* why);
	/** Checks a voice clip's bytes: an Ogg Vorbis stream (as BG2:EE's) or a RIFF PCM WAV. */
	GEM_EXPORT bool CheckClip(const uint8_t* data, size_t size, std::string* why);

	/**
	 * Checks a character file's bytes: a BG CHR (V1.0, V2.0) whose creature (CRE V1.0) lies inside it,
	 * with every list of the creature inside the creature, before GemRB's creature importer reads it.
	 */
	GEM_EXPORT bool CheckCharacterFile(const uint8_t* data, size_t size, std::string* why);

	/** The name of an uploaded portrait: "#" and six hex digits of its content, then l or s. */
	GEM_EXPORT std::string PortraitName(const std::vector<uint8_t>& bytes, bool large);
	/** The name of an uploaded voice set (its files are <name><suffix>.wav): "#" and six hex digits. */
	GEM_EXPORT std::string VoiceSetName(const std::map<char, std::vector<uint8_t>>& clips);
	GEM_EXPORT bool IsPortraitName(const std::string& name);
	/** The name of an uploaded character file (an import's imp key): "#", six hex digits, c. */
	GEM_EXPORT std::string CharacterFileName(const std::vector<uint8_t>& bytes);
	GEM_EXPORT bool IsCharacterFileName(const std::string& name);
	GEM_EXPORT bool IsVoiceSetName(const std::string& name);
	/** A file of the cache that holds an upload (#xxxxxxl.bmp, #xxxxxxs.bmp, #xxxxxx<suffix>.wav). */
	GEM_EXPORT bool IsAssetFile(const std::string& file);
	/** An asset file's bytes are what its name says (the kind of file, and for a portrait its size). */
	GEM_EXPORT bool CheckAssetFile(const std::string& file, const std::vector<uint8_t>& bytes, std::string* why);

	/** A seat's uploads on the server, between its CharacterAsset commands and its character. */
	struct Staging {
		std::map<std::string, std::vector<uint8_t>> portraits; // complete, checked: name -> BMP
		std::map<std::string, std::map<char, std::vector<uint8_t>>> voiceSets; // complete, checked
		std::map<std::string, std::vector<uint8_t>> characters; // complete, checked: name -> CHR
		// the file arriving: kind, the declared size, the bytes so far
		int kind = -1;
		char suffix = 0;
		size_t clipCount = 0;
		size_t total = 0;
		std::vector<uint8_t> bytes;
		std::map<char, std::vector<uint8_t>> clips; // the voice set arriving
		/** A digest of everything taken (the session's hash). */
		uint64_t digest = 0xCBF29CE484222325ULL;
	};

	/** Portraits and voice sets a seat keeps complete at once (the oldest go first). */
	constexpr size_t MaxStagedPortraits = 2;
	constexpr size_t MaxStagedVoiceSets = 1;
	constexpr size_t MaxStagedCharacters = 1;

	/**
	 * One CharacterAsset command: kind, the chunk's offset, the file's size, for a clip the index of
	 * its suffix and the number of clips of its set, and the chunk. Chunks come in order; an offset
	 * 0 starts a file (and a clip whose suffix the arriving set has already starts a new set).
	 * False (and why) when the command is refused; the file arriving is dropped then. `done` names
	 * the portrait or voice set it completed, if any.
	 */
	GEM_EXPORT bool TakeChunk(Staging& staging, int kind, int offset, int total, int clip, const std::string& chunk, std::string* done, std::string* why);

	/** The fields of a CharacterAsset command that need no staging (CheckSessionCommand). */
	GEM_EXPORT bool CheckChunkFields(int kind, int offset, int total, int clip, size_t chunkSize);

	/** The commands' fields of one file: chunks of at most ChunkSize; clip packs suffix and count. */
	struct Chunk {
		int kind = 0;
		int offset = 0;
		int total = 0;
		int clip = 0;
		std::string bytes;
	};
	GEM_EXPORT std::vector<Chunk> Chunks(Kind kind, const std::vector<uint8_t>& bytes, char suffix = 0, size_t clipCount = 0);

	// --- the client's side of a file the player picked (Valhalla's players' own files) ----------

	/** A voice set as one .zip (Valhalla's picker gives one file): at most this many bytes. */
	constexpr size_t MaxVoiceSetZip = 4 * 1024 * 1024;
	/**
	 * The voice set in a zip archive: its <set><suffix>.wav (or .ogg) files, wherever in the archive
	 * (the set with the most clips if there are several), stored or deflated, each a clip CheckClip
	 * takes. Untrusted: sizes, counts and offsets are checked and inflating stops at the limits.
	 * False and why when there is no such set or a clip of it is no sound the server takes.
	 */
	GEM_EXPORT bool ReadVoiceSetZip(const std::vector<uint8_t>& zip, std::map<char, std::vector<uint8_t>>& clips, std::string* setName, std::string* why);
	/**
	 * A picture scaled to a portrait's size (w x h): the middle of the picture with the portrait's
	 * shape, averaged down (or stretched up), as an uncompressed 24-bit BMP that CheckPortrait
	 * takes. rgba holds width x height pixels, rows top first.
	 */
	GEM_EXPORT std::vector<uint8_t> PortraitBmp(const std::vector<uint32_t>& rgba, int width, int height, int w, int h);
}
}

#endif
