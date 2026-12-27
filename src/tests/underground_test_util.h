/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_test_util.h A small map with a company that can build underground. */

#ifndef UNDERGROUND_TEST_UTIL_H
#define UNDERGROUND_TEST_UTIL_H

#include "../company_base.h"
#include "../company_func.h"
#include "../core/backup_type.hpp"
#include "../core/pool_func.hpp"
#include "../economy_type.h"
#include "../fileio_func.h"
#include "../landscape.h"
#include "../language.h"
#include "../map_func.h"
#include "../rail.h"
#include "../road_func.h"
#include "../signal_func.h"
#include "../underground/underground_map.h"

/**
 * Run the signal updates that commands run with Command::Do leave waiting; the game runs them after each command.
 * A test that leaves them lets the next one work them off against its own map, so call this before a map goes.
 */
inline void FlushSignalUpdates()
{
	UpdateSignalsInBuffer();
}

struct UndergroundFixture {
	AutoRestoreBackup<CompanyID> company_backup{_current_company};
	AutoRestoreBackup<bool> edge_backup{_settings_game.construction.freeform_edges};
	AutoRestoreBackup<Money> build_rail{_price[Price::BuildRail], Money{100}};
	AutoRestoreBackup<Money> build_tunnel{_price[Price::BuildTunnel], Money{200}};
	AutoRestoreBackup<Money> clear_rail{_price[Price::ClearRail], Money{-20}};
	AutoRestoreBackup<Money> clear_tunnel{_price[Price::ClearTunnel], Money{50}};
	AutoRestoreBackup<Money> build_road{_price[Price::BuildRoad], Money{80}};
	AutoRestoreBackup<Money> clear_road{_price[Price::ClearRoad], Money{30}};

	UndergroundFixture()
	{
		ResetRailTypes();
		ResetRoadTypes();
		Map::Allocate(64, 64);
		InitializeLandscape();
		_current_company = this->MakeCompany()->index;
	}

	~UndergroundFixture()
	{
		FlushSignalUpdates();
		ResetUnderground();
		PoolBase::Clean(PoolType::Normal);
	}

	Company *MakeCompany()
	{
		REQUIRE(Company::CanAllocateItem());
		Company *company = Company::Create();
		company->money = 1000000;
		/* What a running game gives each company to clear, shape and plant. */
		company->clear_limit = company->terraform_limit = company->tree_limit = UINT32_MAX;
		company->avail_railtypes = RailTypes{RAILTYPE_RAIL, RAILTYPE_ELECTRIC};
		company->avail_roadtypes = RoadTypes{ROADTYPE_ROAD, ROADTYPE_TRAM};
		return company;
	}
};

/** For what shows a game string, such as the price of a posted command. */
inline void LoadEnglish()
{
	if (_current_language != nullptr) return;
	static LanguageMetadata english;
	/* ctest runs in the build directory, a direct run may start in the tree's root. */
	english.file = std::filesystem::exists("lang/english.lng") ? "lang/english.lng" : "build/lang/english.lng";
	auto file = FileHandle::Open(english.file.string(), "rb");
	REQUIRE(file.has_value());
	REQUIRE(fread(static_cast<LanguagePackHeader *>(&english), sizeof(LanguagePackHeader), 1, *file) == 1);
	REQUIRE(ReadLanguagePack(&english));
}

/** All ten values the map arrays hold for every tile. */
inline auto MapArrays()
{
	std::vector<std::array<uint32_t, 10>> arrays;
	arrays.reserve(Map::Size());
	for (TileIndex index : Map::Iterate()) {
		Tile tile{index};
		arrays.push_back({tile.type(), tile.height(), tile.m1(), tile.m2(), tile.m3(), tile.m4(), tile.m5(), tile.m6(), tile.m7(), tile.m8()});
	}
	return arrays;
}

#endif /* UNDERGROUND_TEST_UTIL_H */
