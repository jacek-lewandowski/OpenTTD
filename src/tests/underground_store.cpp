/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_store.cpp The store of underground pieces. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_test_util.h"
#include "../safeguards.h"

namespace {

std::vector<MapLocation> Locations()
{
	std::vector<MapLocation> locations;
	for (const auto &[location, piece] : GetUndergroundPieces()) locations.push_back(location);
	return locations;
}

} // namespace

TEST_CASE("Underground pieces are walked in the same order however they were built", "[underground][store]")
{
	UndergroundFixture fixture;
	const std::vector<MapLocation> order{
		{MapLevel::Underground, TileXY(3, 1)}, {MapLevel::Underground, TileXY(9, 9)}, {MapLevel::Underground, TileXY(1, 3)},
	};
	for (const MapLocation &location : order) MakeUndergroundPiece(location);
	const auto forward = Locations();
	ResetUnderground();
	for (auto it = order.rbegin(); it != order.rend(); ++it) MakeUndergroundPiece(*it);

	CHECK(Locations() == forward);
	CHECK(forward == std::vector<MapLocation>{order[0], order[2], order[1]});
}

TEST_CASE("Underground pieces exist only where something was made, and a new map has none", "[underground][store]")
{
	UndergroundFixture fixture;
	const MapLocation here{MapLevel::Underground, TileXY(5, 5)};
	CHECK(GetUndergroundPiece(here) == nullptr);
	CHECK(GetUndergroundPieces().empty());

	MakeUndergroundPiece(here);
	CHECK(GetUndergroundPiece(here) != nullptr);
	CHECK(GetUndergroundPiece({MapLevel::Underground, TileXY(5, 6)}) == nullptr);
	RemoveUndergroundPiece(here);
	CHECK(GetUndergroundPiece(here) == nullptr);

	MakeUndergroundPiece(here);
	Map::Allocate(64, 64);
	CHECK(GetUndergroundPieces().empty());
}

TEST_CASE("One underground record holds rail with road, and a depot", "[underground][store]")
{
	UndergroundFixture fixture;
	const MapLocation here{MapLevel::Underground, TileXY(5, 5)};
	UndergroundPiece &piece = MakeUndergroundPiece(here);
	piece.kind = UndergroundKind::Depot;
	piece.rail = {Track::X, RAILTYPE_RAIL, _current_company};
	piece.road[to_underlying(RoadTramType::Road)] = {ROAD_Y, ROADTYPE_ROAD, _current_company};
	const UndergroundPiece written = piece;

	REQUIRE(GetUndergroundPiece(here) != nullptr);
	CHECK(*GetUndergroundPiece(here) == written);
}
