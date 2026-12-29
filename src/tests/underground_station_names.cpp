/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_station_names.cpp Station names by level: which carry a sign, how wide they are and which are shown. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_station_util.h"
#include "mock_environment.h"
#include "underground_view_util.h"
#include "../ini_type.h"
#include "../core/utf8.hpp"
#include "../settings_internal.h"
#include "../settings_table.h"
#include "../station_func.h"
#include "../strings_func.h"
#include "../table/control_codes.h"
#include "../transparency.h"
#include "../viewport_func.h"
#include "../waypoint_base.h"
#include "../waypoint_cmd.h"
#include "../window_func.h"
#include "../zoom_func.h"
#include "../safeguards.h"

namespace {

/** The sign a string holds, if any. */
char32_t SignIn(std::string_view str)
{
	for (char32_t c : Utf8View(str)) {
		if (c == SCC_SIGN_UNDERGROUND || c == SCC_SIGN_SURFACE) return c;
	}
	return 0;
}

/** The sign a view of a level puts before the name of a station, at both sizes of text. */
char32_t SignOf(StationID station, MapLevel level)
{
	const Station *st = Station::Get(station);
	const char32_t normal = SignIn(GetString(GetStationSignString(st, level, false), st->index, st->facilities));
	CHECK(SignIn(GetString(GetStationSignString(st, level, true), st->index, st->facilities)) == normal);
	return normal;
}

/** Which levels of a station's sign are wider than its name without a sign, at both sizes of text. */
MapLevels WiderLevels(StationID station)
{
	const Station *st = Station::Get(station);
	const auto measure = [](std::string_view str, FontSize size) {
		return WidgetDimensions::scaled.fullbevel.left + Align(GetStringBoundingBox(str, size).width, 2) + WidgetDimensions::scaled.fullbevel.right;
	};
	const uint normal = measure(GetString(STR_VIEWPORT_STATION, st->index, st->facilities), FontSize::Normal);
	const uint small = measure(GetString(STR_STATION_NAME, st->index), FontSize::Small);
	MapLevels wider;
	for (MapLevel level : {MapLevel::Surface, MapLevel::Underground}) {
		CHECK((st->sign.width[level].width_normal > normal) == (st->sign.width[level].width_small > small));
		if (st->sign.width[level].width_normal > normal) {
			wider.Set(level);
		} else {
			CHECK(st->sign.width[level].width_normal == normal);
			CHECK(st->sign.width[level].width_small == small);
		}
	}
	return wider;
}

struct NamesGame : StationGame {
	NamesGame()
	{
		MockEnvironment::Instance();
		LoadEnglish();
		/* A sign is measured after its station's last change, and every change measures it. */
	}
};

StationID BuildWaypoint(uint x, uint y)
{
	const TileIndex tile = TileXY(x, y);
	MakeRailNormal(tile, _current_company, TrackBits{Track::X}, RAILTYPE_RAIL);
	const CommandCost cost = Command<Commands::BuildRailWaypoint>::Do(STATION_EXECUTE, tile, Axis::X, 1, 1, STAT_CLASS_WAYP, 0, StationID::Invalid(), false);
	INFO(cost.GetErrorMessage().base());
	REQUIRE(cost.Succeeded());
	return GetStationIndex(tile);
}

/** One station of each sort the rule for names tells apart, far enough from each other that no name covers another. */
struct FiveStations {
	StationID above, below, both, mixed, ghost, waypoint;

	FiveStations()
	{
		this->above = BuildSurfaceRail(10, 8, 3, StationID::Invalid())->index;
		this->below = Platforms(TileXY(30, 8), TileXY(33, 8));
		this->both = BuildSurfaceRail(10, 24, 3, StationID::Invalid())->index;
		REQUIRE(Platforms(TileXY(10, 25), TileXY(13, 25), this->both) == this->both);
		MakeRoadNormal(TileXY(30, 24), ROAD_X, ROADTYPE_ROAD, INVALID_ROADTYPE, TownID{0}, _current_company, OWNER_NONE);
		REQUIRE(BuildBusStop(30, 24, StationID::Invalid()).Succeeded());
		this->mixed = Station::GetByTile(TileXY(30, 24))->index;
		REQUIRE(Platforms(TileXY(30, 25), TileXY(33, 25), this->mixed) == this->mixed);
		const StationID removed = BuildSurfaceRail(10, 40, 2, StationID::Invalid())->index;
		REQUIRE(Command<Commands::RemoveFromRailStation>::Do(STATION_EXECUTE, TileXY(10, 40), TileXY(11, 40), false).Succeeded());
		this->ghost = removed;
		this->waypoint = BuildWaypoint(30, 40);
	}
};

/** A viewport of 640x480 pixels of a level around a point of the map as a sign gives it. */
Viewport ViewAt(const ViewportSign &sign, MapLevel level, ZoomLevel zoom)
{
	Viewport vp{};
	vp.width = 640;
	vp.height = 480;
	vp.zoom = zoom;
	vp.level = level;
	vp.virtual_width = ScaleByZoom(vp.width, zoom);
	vp.virtual_height = ScaleByZoom(vp.height, zoom);
	vp.virtual_left = sign.center - vp.virtual_width / 2;
	vp.virtual_top = sign.top + LevelDrop(level, sign.ground_z) - vp.virtual_height / 2;
	return vp;
}

/**
 * Click the name of a station, some screen pixels right of the middle of its frame.
 * @return Whether its window opened.
 */
bool ClickName(StationID station, MapLevel level, ZoomLevel zoom, int dx = 0)
{
	const BaseStation *st = BaseStation::Get(station);
	const Viewport vp = ViewAt(st->sign, level, zoom);
	HandleViewportClicked(vp, vp.width / 2 + dx, vp.height / 2 + 2);
	const WindowClass window = Waypoint::IsExpected(st) ? WindowClass::WaypointView : WindowClass::StationView;
	const bool opened = FindWindowById(window, station) != nullptr;
	CloseWindowById(window, station);
	return opened;
}

} // namespace

TEST_CASE("A name carries the sign of the level its station is on only", "[underground][names]")
{
	NamesGame game;
	const FiveStations five;

	struct Expected { StationID station; char32_t surface; char32_t underground; };
	const Expected expected[] = {
		{five.above, 0, SCC_SIGN_SURFACE},
		{five.below, SCC_SIGN_UNDERGROUND, 0},
		{five.both, 0, 0},
		{five.mixed, 0, 0},
		{five.ghost, 0, 0},
	};
	for (const auto &[station, surface, underground] : expected) {
		CAPTURE(station.base());
		CHECK(SignOf(station, MapLevel::Surface) == surface);
		CHECK(SignOf(station, MapLevel::Underground) == underground);
		MapLevels wider;
		if (surface != 0) wider.Set(MapLevel::Surface);
		if (underground != 0) wider.Set(MapLevel::Underground);
		CHECK(WiderLevels(station) == wider);
	}

	/* A waypoint has one name for both levels. */
	const BaseStation *wp = BaseStation::Get(five.waypoint);
	CHECK(wp->sign.width[MapLevel::Surface] == wp->sign.width[MapLevel::Underground]);
}

TEST_CASE("The sign on a name changes with the parts of its station", "[underground][names]")
{
	NamesGame game;
	/* The platforms lie under one another, so the name stays where it is and nothing else measures it anew. */
	const TileIndex first = TileXY(10, 20);
	const StationID station = BuildSurfaceRail(10, 20, 3, StationID::Invalid())->index;
	const auto below = [&] {
		REQUIRE(Platforms(TileXY(10, 20), TileXY(13, 20), station) == station);
	};
	const auto no_longer_below = [&] {
		REQUIRE(Command<Commands::RemoveFromUndergroundRailStation>::Do(STATION_EXECUTE, TileXY(10, 20), TileXY(13, 20), false).Succeeded());
	};
	const auto no_longer_above = [&] {
		REQUIRE(Command<Commands::RemoveFromRailStation>::Do(STATION_EXECUTE, TileXY(10, 20), TileXY(12, 20), false).Succeeded());
	};
	CHECK(WiderLevels(station) == MapLevels{MapLevel::Underground});

	below();
	CHECK(WiderLevels(station) == MapLevels{});
	no_longer_below();
	CHECK(WiderLevels(station) == MapLevels{MapLevel::Underground});
	below();
	/* The platforms above go while those below keep the station a railway station. */
	no_longer_above();
	CHECK(Station::Get(station)->xy == first);
	CHECK(WiderLevels(station) == MapLevels{MapLevel::Surface});

	MakeRoadNormal(TileXY(16, 21), ROAD_X, ROADTYPE_ROAD, INVALID_ROADTYPE, TownID{0}, _current_company, OWNER_NONE);
	REQUIRE(BuildBusStop(16, 21, station).Succeeded());
	CHECK(WiderLevels(station) == MapLevels{});
	REQUIRE(Command<Commands::RemoveRoadStop>::Do(STATION_EXECUTE, TileXY(16, 21), 1, 1, RoadStopType::Bus, false).Succeeded());
	CHECK(WiderLevels(station) == MapLevels{MapLevel::Surface});

	no_longer_below();
	CHECK(Station::Get(station)->GetPartLevels() == MapLevels{});
	CHECK(WiderLevels(station) == MapLevels{});
}

TEST_CASE("The two entries for levels choose the names shown, the same in both views", "[underground][names]")
{
	NamesGame game;
	WindowCleanup cleanup;
	AutoRestoreBackup<GameMode> mode(_game_mode, GameMode::Normal);
	AutoRestoreBackup<DisplayOptions> display(_display_opt, DisplayOptions{DisplayOption::ShowStationNames, DisplayOption::ShowWaypointNames, DisplayOption::ShowCompetitorSigns});
	AutoRestoreBackup<StationFacilities> kinds(_facility_display_opt, StationFacilities{});
	AutoRestoreBackup<bool> underground_names(_underground_station_names, true);
	AutoRestoreBackup<bool> surface_names(_surface_station_names, true);
	const FiveStations five;

	const StationID all[] = {five.above, five.below, five.both, five.mixed, five.ghost, five.waypoint};
	struct Row {
		bool underground, surface, trains;
		std::array<bool, 6> shown; ///< above, below, both, mixed, ghost, waypoint
	};
	const Row rows[] = {
		{true,  true,  true,  {true,  true,  true,  true,  true, true}},
		{false, true,  true,  {true,  false, true,  true,  true, true}},
		{true,  false, true,  {false, true,  true,  true,  true, true}},
		{false, false, true,  {false, false, false, false, true, true}},
		{true,  true,  false, {false, false, false, true,  true, true}},
		{false, true,  false, {false, false, false, true,  true, true}},
		{true,  false, false, {false, false, false, true,  true, true}},
		{false, false, false, {false, false, false, false, true, true}},
	};
	for (const Row &row : rows) {
		CAPTURE(row.underground, row.surface, row.trains);
		_underground_station_names = row.underground;
		_surface_station_names = row.surface;
		_facility_display_opt = {StationFacility::TruckStop, StationFacility::BusStop, StationFacility::Airport, StationFacility::Dock, STATION_FACILITY_GHOST};
		if (row.trains) _facility_display_opt.Set(StationFacility::Train);
		for (size_t i = 0; i < std::size(all); i++) {
			for (MapLevel level : {MapLevel::Surface, MapLevel::Underground}) {
				for (ZoomLevel zoom : {ZoomLevel::Normal, ZoomLevel::Out4x}) {
					CAPTURE(i, to_underlying(level), to_underlying(zoom));
					CHECK(ClickName(all[i], level, zoom) == row.shown[i]);
				}
			}
		}
	}
}

TEST_CASE("A name is clicked over the width its view draws it", "[underground][names]")
{
	NamesGame game;
	WindowCleanup cleanup;
	AutoRestoreBackup<GameMode> mode(_game_mode, GameMode::Normal);
	AutoRestoreBackup<DisplayOptions> display(_display_opt, DisplayOptions{DisplayOption::ShowStationNames});
	AutoRestoreBackup<StationFacilities> kinds(_facility_display_opt, StationFacilities{StationFacility::Train});
	AutoRestoreBackup<bool> underground_names(_underground_station_names, true);
	AutoRestoreBackup<bool> surface_names(_surface_station_names, true);
	const StationID below = Platforms(TileXY(30, 8), TileXY(33, 8));

	for (ZoomLevel zoom : {ZoomLevel::Normal, ZoomLevel::Out4x}) {
		CAPTURE(to_underlying(zoom));
		const bool small = zoom >= ZoomLevel::Out4x;
		const ViewportSign &sign = Station::Get(below)->sign;
		const int wide = (small ? sign.width[MapLevel::Surface].width_small : sign.width[MapLevel::Surface].width_normal) / 2;
		const int narrow = (small ? sign.width[MapLevel::Underground].width_small : sign.width[MapLevel::Underground].width_normal) / 2;
		REQUIRE(wide > narrow);

		CHECK(ClickName(below, MapLevel::Surface, zoom, wide - 1));
		CHECK(ClickName(below, MapLevel::Surface, zoom, -wide));
		CHECK_FALSE(ClickName(below, MapLevel::Surface, zoom, wide + 1));
		CHECK(ClickName(below, MapLevel::Underground, zoom, narrow - 1));
		CHECK_FALSE(ClickName(below, MapLevel::Underground, zoom, narrow + 1));
	}
}

TEST_CASE("The two entries for levels are settings of their own, on unless the file says off", "[underground][names]")
{
	for (std::string_view name : {"underground_station_names", "surface_station_names"}) {
		CAPTURE(name);
		const auto it = std::ranges::find_if(_misc_settings, [&](const auto &desc) { return GetSettingDesc(desc)->GetName() == name; });
		REQUIRE(it != std::end(_misc_settings));
		const SettingDesc *sd = GetSettingDesc(*it);
		bool &var = name.starts_with("underground") ? _underground_station_names : _surface_station_names;
		AutoRestoreBackup<bool> restore(var, var);

		var = false;
		CHECK(sd->FormatValue(nullptr) == "false");
		sd->ParseValue(nullptr, nullptr);
		CHECK(var);
		IniFile ini;
		IniItem &item = ini.GetOrCreateGroup("misc").GetOrCreateItem(name);
		item.SetValue("false");
		sd->ParseValue(&item, nullptr);
		CHECK_FALSE(var);
	}
}
