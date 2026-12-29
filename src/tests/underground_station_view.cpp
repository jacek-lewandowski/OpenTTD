/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_station_view.cpp How a player sees a station with platforms underground: highlight, click, land information and going there. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_station_util.h"
#include "mock_environment.h"
#include "../gfx_func.h"
#include "../order_base.h"
#include "../tile_cmd.h"
#include "../transparency.h"
#include "../underground/underground_ramp.h"
#include "../underground/underground_view.h"
#include "../viewport_func.h"
#include "../window_func.h"
#include "../zoom_func.h"
#include "../safeguards.h"

namespace {

/** A viewport of 640x480 pixels of a level with the middle of a tile in its middle. The ground is flat at height 0. */
Viewport ViewOf(TileIndex tile, MapLevel level)
{
	Viewport vp{};
	vp.width = 640;
	vp.height = 480;
	vp.zoom = ZoomLevel::Normal;
	vp.level = level;
	vp.virtual_width = ScaleByZoom(vp.width, vp.zoom);
	vp.virtual_height = ScaleByZoom(vp.height, vp.zoom);
	const Point middle = MapToViewport(vp, TileX(tile) * TILE_SIZE + TILE_SIZE / 2, TileY(tile) * TILE_SIZE + TILE_SIZE / 2, 0);
	vp.virtual_left = middle.x - vp.virtual_width / 2;
	vp.virtual_top = middle.y - vp.virtual_height / 2;
	return vp;
}

void ClickMiddle(TileIndex tile, MapLevel level)
{
	HandleViewportClicked(ViewOf(tile, level), 320, 240);
}

bool IsStationWindowOpen(StationID station)
{
	return FindWindowById(WindowClass::StationView, station) != nullptr;
}

/** Stations of each kind of parts: below only, above only, both, and one with no part left. */
struct Stations {
	StationID below, above, both, ghost;

	Stations()
	{
		this->below = Platforms(TileXY(10, 10), TileXY(14, 10));
		this->above = BuildSurfaceRail(10, 20, 3, StationID::Invalid())->index;
		this->both = BuildSurfaceRail(10, 30, 3, StationID::Invalid())->index;
		REQUIRE(Platforms(TileXY(10, 31), TileXY(14, 31), this->both) == this->both);
		this->ghost = NewStation(TileXY(40, 40))->index;
	}
};

} // namespace

TEST_CASE("Each view marks a station where it shows its parts", "[underground][view][station]")
{
	StationGame game;
	const Stations stations;

	/* A platform underground is not seen from the surface, where the tile is in the catchment only. */
	CHECK(IsStationShownAt(MapLevel::Underground, TileXY(12, 10), stations.below));
	CHECK_FALSE(IsStationShownAt(MapLevel::Surface, TileXY(12, 10), stations.below));
	CHECK_FALSE(IsStationShownAt(MapLevel::Underground, TileXY(12, 11), stations.below));
	CHECK_FALSE(IsStationShownAt(MapLevel::Underground, TileXY(12, 10), stations.both));
	/* A part above is seen from below as well, as a shape on the map. */
	CHECK(IsStationShownAt(MapLevel::Surface, TileXY(11, 30), stations.both));
	CHECK(IsStationShownAt(MapLevel::Underground, TileXY(11, 30), stations.both));
	CHECK(IsStationShownAt(MapLevel::Underground, TileXY(11, 31), stations.both));
	CHECK_FALSE(IsStationShownAt(MapLevel::Surface, TileXY(11, 31), stations.both));
}

TEST_CASE("A click on a platform underground opens its station", "[underground][view][station]")
{
	MockEnvironment::Instance();
	LoadEnglish();
	StationGame game;
	AutoRestoreBackup<GameMode> mode(_game_mode, GameMode::Normal);
	/* No name is shown, so a click meets the ground. */
	AutoRestoreBackup<DisplayOptions> display(_display_opt, DisplayOptions{});
	const StationID station = Platforms(TileXY(10, 10), TileXY(14, 10));

	ClickMiddle(TileXY(12, 11), MapLevel::Underground);
	CHECK_FALSE(IsStationWindowOpen(station));
	/* The surface above the platform opens nothing of it. */
	ClickMiddle(TileXY(12, 10), MapLevel::Surface);
	CHECK_FALSE(IsStationWindowOpen(station));

	ClickMiddle(TileXY(12, 10), MapLevel::Underground);
	CHECK(IsStationWindowOpen(station));
}

TEST_CASE("Land information names a platform underground", "[underground][view][station]")
{
	StationGame game;
	const StationID station = Platforms(TileXY(10, 10), TileXY(14, 10));

	TileDesc td{};
	GetUndergroundTileDesc(TileXY(12, 10), td);
	CHECK(td.str == STR_LAI_UNDERGROUND_STATION);
	CHECK(td.owner[0] == _current_company);
	CHECK(td.railtype == GetRailTypeInfo(RAILTYPE_RAIL)->strings.name);
	CHECK(td.rail_speed == GetRailTypeInfo(RAILTYPE_RAIL)->max_speed);
	CHECK(td.build_date == Station::Get(station)->build_date);
}

TEST_CASE("Going to a station shows its level, and keeps the view's where it has both", "[underground][view][station][scroll]")
{
	StationGame game;
	const Stations stations;
	Window *main = GetMainWindow();
	const MapLevel looked_at = GENERATE(MapLevel::Surface, MapLevel::Underground);
	CAPTURE(looked_at);

	const std::array<std::pair<StationID, MapLevel>, 4> expected{{
		{stations.below, MapLevel::Underground},
		{stations.above, MapLevel::Surface},
		{stations.both, looked_at},
		{stations.ghost, looked_at},
	}};
	for (const auto &[station, level] : expected) {
		CAPTURE(station.base());
		SetViewportLevel(main, looked_at);
		const Station *st = Station::Get(station);
		CHECK(GetThingLevel(st) == level);
		Order order;
		order.MakeGoToStation(station);
		CHECK(GetThingLevel(order) == level);
		ScrollMainWindowToThing(st);
		CHECK(main->viewport->level == level);
	}

	/* Depots and waypoints are on the surface. */
	SetViewportLevel(main, MapLevel::Underground);
	Order order;
	order.MakeGoToDepot(DepotID{0}, {});
	CHECK(GetThingLevel(order) == MapLevel::Surface);
}
