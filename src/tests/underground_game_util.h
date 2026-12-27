/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_game_util.h A game as a new one starts, with its standard vehicles, for tests that run it. */

#ifndef UNDERGROUND_GAME_UTIL_H
#define UNDERGROUND_GAME_UTIL_H

#include "underground_save_util.h"
#include "../cargotype.h"
#include "../engine_base.h"
#include "../genworld.h"
#include "../newgrf_house.h"
#include "../newgrf_object.h"
#include "../newgrf_roadstop.h"
#include "../newgrf_station.h"
#include "../settings_internal.h"
#include "../table/strings.h"
#include "../town.h"
#include "../town_kdtree.h"
#include "../void_map.h"

extern void InitializeGame(uint size_x, uint size_y, bool reset_date, bool reset_settings);
extern void StartupEconomy();
extern void SetupEngines();
extern void StartupEngines();

/**
 * An empty flat map with the settings a new game has and the player's company. It resets the pools and the global
 * game settings; a test keeps the latter with AutoRestoreBackup.
 */
inline Company *NewTestGame(uint size)
{
	LoadEnglish();
	MockEnvironment::Instance();
	static const SoundsSet silent{};
	static const MusicSet no_music{};
	BaseSounds::SetSet(&silent);
	BaseMusic::SetSet(&no_music);

	for (const SettingVariant &desc : GetSaveLoadSettingTable()) GetSettingDesc(desc)->ResetToDefault(&_settings_game);
	_settings_game.game_creation.starting_year = TimerGameCalendar::Year{1990};
	_settings_game.construction.map_height_limit = 60;
	/* Towns must not build while a test or a picture looks. */
	_settings_game.economy.town_growth_rate = 0;
	ResetRailTypes();
	ResetRoadTypes();
	InitializeGame(size, size, true, false);
	/* What generating a map does: the north edges of a map with free edges are void. */
	for (uint i = 0; i < size; i++) {
		MakeVoid(TileXY(i, 0));
		MakeVoid(TileXY(0, i));
	}
	StartupEconomy();
	/* The goods of the climate, without which no vehicle can be bought. */
	SetupCargoForClimate(_settings_game.game_creation.landscape);
	/* The standard vehicles, which decide what track and road a company may build. */
	SetupEngines();
	StartupEngines();
	/* Loading the add-ons, which gives each train the goods it carries, is left out here. */
	for (Engine *e : Engine::IterateType(VehicleType::Train)) {
		if (IsValidCargoType(e->info.cargo_type)) continue;
		if (const CargoLabel *label = std::get_if<CargoLabel>(&e->info.cargo_label)) e->info.cargo_type = GetCargoTypeByLabel(*label);
		if (!IsValidCargoType(e->info.cargo_type)) e->info.cargo_type = GetCargoTypeByLabel(CT_PASSENGERS);
	}
	ResetHouses();
	StationClass::Reset();
	RoadStopClass::Reset();
	ObjectClass::Reset();
	ResetObjects();

	REQUIRE(Company::CanAllocateItem());
	Company *company = Company::Create();
	company->money = 100000000;
	company->clear_limit = company->terraform_limit = company->tree_limit = UINT32_MAX;
	company->avail_railtypes = RailTypes{RAILTYPE_RAIL, RAILTYPE_ELECTRIC};
	company->avail_roadtypes = RoadTypes{ROADTYPE_ROAD, ROADTYPE_TRAM};
	_current_company = _local_company = company->index;
	return company;
}

/** A town, without which no station can be named. */
inline Town *NewTown(TileIndex tile, const std::string &name)
{
	REQUIRE(Town::CanAllocateItem());
	Town *town = Town::Create(tile);
	town->townnametype = SPECSTR_TOWNNAME_START;
	town->name = name;
	/* As the map generator founds a town: at a rating of zero it would not let its street sink into a mouth. */
	town->ratings.fill(RATING_INITIAL);
	RebuildTownKdtree();
	return town;
}

#endif /* UNDERGROUND_GAME_UTIL_H */
