/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_save_util.h Saving to memory, and loading as far as a test can. */

#ifndef UNDERGROUND_SAVE_UTIL_H
#define UNDERGROUND_SAVE_UTIL_H

#include "mock_environment.h"
#include "underground_test_util.h"

#include "../base_media_base.h"
#include "../base_media_music.h"
#include "../base_media_sounds.h"
#include "../fios.h"
#include "../gfx_func.h"
#include "../gfx_type.h"
#include "../table/sprites.h"
#include "../saveload/saveload_filter.h"
#include "../saveload/saveload_func.h"
#include "../strings_func.h"

#include <fstream>
#include <random>

struct MemorySaveFilter : SaveFilter {
	std::string &data;

	MemorySaveFilter(std::string &data) : SaveFilter(nullptr), data(data) {}

	void Write(const uint8_t *buf, size_t len) override
	{
		this->data.append(reinterpret_cast<const char *>(buf), len);
	}
};

struct MemoryLoadFilter : LoadFilter {
	const std::string data;
	size_t at = 0;

	MemoryLoadFilter(std::string data) : LoadFilter(nullptr), data(std::move(data)) {}

	size_t Read(uint8_t *buf, size_t len) override
	{
		len = std::min(len, this->data.size() - this->at);
		std::copy_n(this->data.data() + this->at, len, buf);
		this->at += len;
		return len;
	}

	void Reset() override
	{
		this->at = 0;
	}
};

/**
 * Load a savegame that the chunk handler refuses; one it accepts goes on to what needs the user interface.
 * @return The message of the refusal.
 */
inline std::string Refusal(const std::string &data)
{
	LoadEnglish();
	/* It also redoes what needs fonts and sprites. */
	MockEnvironment::Instance();
	/* Starting the load reads the sounds and the music of the chosen sets; sets without files have none. */
	static const SoundsSet silent{};
	static const MusicSet no_music{};
	BaseSounds::SetSet(&silent);
	BaseMusic::SetSet(&no_music);
	REQUIRE(LoadWithFilter(std::make_shared<MemoryLoadFilter>(data)) == SaveLoadResult::ReInit);
	return GetSaveLoadErrorMessage().GetDecodedString();
}

/** The message that the load dialog shows for a savegame before anything is loaded, empty if it finds nothing wrong. */
inline std::string PreviewError(const std::string &data)
{
	LoadEnglish();
	/* The preview reads files only, and no file is found without a search path. */
	AutoRestoreBackup search_paths(_valid_searchpaths, {Searchpath::WorkingDir});
	/* Test processes run side by side and start with the same game randomness, so the name is drawn from the system. */
	const std::filesystem::path path = std::filesystem::temp_directory_path() / fmt::format("ugpc-preview-{}.sav", std::random_device{}());
	std::ofstream(path, std::ios::binary) << data;
	SaveOrLoad(path.string(), SaveLoadOperation::Check, DetailedFileType::GameFile, Subdirectory::None, false);
	std::filesystem::remove(path);
	REQUIRE(_load_check_data.checkable);
	return _load_check_data.HasErrors() ? GetString(_load_check_data.error, _load_check_data.error_msg) : std::string{};
}

inline std::string Save()
{
	/* Saving shows the busy pointer, and there is none without the user interface. */
	AutoRestoreBackup cursor(_cursor.sprites, {CursorSprite{0, PAL_NONE, 0, 0}});

	std::string data;
	REQUIRE(SaveWithFilter(std::make_shared<MemorySaveFilter>(data), "none", false) == SaveLoadResult::Ok);
	return data;
}

/** Bytes written as numbers, most significant first. */
inline std::string Bytes(std::initializer_list<std::pair<uint32_t, int>> values)
{
	std::string bytes;
	for (const auto &[value, size] : values) {
		for (int shift = 8 * (size - 1); shift >= 0; shift -= 8) bytes += static_cast<char>(value >> shift);
	}
	return bytes;
}

/** The same savegame with an unknown chunk at its end, which stops a load with everything before it read. */
inline std::string WithUnknownChunk(std::string data)
{
	data.insert(data.size() - 4, "ZZZZ" + Bytes({{3, 1}, {0, 1}}));
	return data;
}

#endif /* UNDERGROUND_SAVE_UTIL_H */
