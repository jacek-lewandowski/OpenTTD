/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_level.cpp A vehicle is found only on the level it is on. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../landscape.h"
#include "../train.h"
#include "../vehicle_func.h"
#include "../table/strings.h"
#include "underground_test_util.h"
#include "../safeguards.h"

namespace {

constexpr MapLevels BOTH_LEVELS{MapLevel::Surface, MapLevel::Underground};

/** Flat ground at one height and, on the middle of one tile, the trains a test puts there. */
struct LevelFixture : UndergroundFixture {
	static constexpr int GROUND = 3;
	TileIndex tile = TileXY(10, 12);

	LevelFixture()
	{
		for (TileIndex t : Map::Iterate()) SetTileHeight(t, GROUND);
		ResetVehicleHash();
	}

	~LevelFixture() { ResetVehicleHash(); }

	int X() const { return TileX(this->tile) * TILE_SIZE + TILE_SIZE / 2; }
	int Y() const { return TileY(this->tile) * TILE_SIZE + TILE_SIZE / 2; }

	Train *Place(MapLevel level, int z)
	{
		REQUIRE(Train::CanAllocateItem());
		Train *v = Train::Create();
		v->tile = this->tile;
		v->level = level;
		v->x_pos = this->X();
		v->y_pos = this->Y();
		v->z_pos = z;
		v->track = Track::X;
		v->UpdatePosition();
		return v;
	}

	/** Everything the queries find at the tile of one level; they must agree. */
	std::vector<const Vehicle *> Found(MapLevel level) const
	{
		const MapLocation location{level, this->tile};
		std::vector<const Vehicle *> on_tile, near;
		for (const Vehicle *v : VehiclesOnTile(location)) on_tile.push_back(v);
		for (const Vehicle *v : VehiclesNearTileXY(level, this->X(), this->Y(), 4)) near.push_back(v);
		CHECK(on_tile == near);
		CHECK(HasVehicleOnTile(location, [](const Vehicle *) { return true; }) == !on_tile.empty());
		CHECK(HasVehicleNearTileXY(level, this->X(), this->Y(), 4, [](const Vehicle *) { return true; }) == !near.empty());
		return on_tile;
	}

	bool Blocked(MapLevel level) const { return EnsureNoVehicleOnGround({level, this->tile}).Failed(); }
	bool TrackBlocked(MapLevel level) const { return EnsureNoTrainOnTrackBits({level, this->tile}, Track::X).Failed(); }
};

} // namespace

TEST_CASE("A vehicle is found by the queries of its own level only", "[underground][level]")
{
	LevelFixture f;
	/* Below the ground, and above it as on a ramp that runs under lower land. */
	const int underground_z = GENERATE(0, (LevelFixture::GROUND + 2) * TILE_HEIGHT);
	const MapLevel level = GENERATE(from_range(std::array{MapLevel::Surface, MapLevel::Underground}));
	const MapLevel other = level == MapLevel::Surface ? MapLevel::Underground : MapLevel::Surface;

	for (MapLevel l : BOTH_LEVELS) {
		CHECK(f.Found(l).empty());
		CHECK_FALSE(f.Blocked(l));
		CHECK_FALSE(f.TrackBlocked(l));
	}

	const Train *train = f.Place(level, level == MapLevel::Surface ? LevelFixture::GROUND * TILE_HEIGHT : underground_z);
	CHECK(train->GetLocation() == MapLocation{level, f.tile});

	CHECK(f.Found(level) == std::vector<const Vehicle *>{train});
	CHECK(f.Blocked(level));
	CHECK(f.TrackBlocked(level));

	CHECK(f.Found(other).empty());
	CHECK_FALSE(f.Blocked(other));
	CHECK_FALSE(f.TrackBlocked(other));
}

TEST_CASE("Two vehicles of one tile are told apart by their level", "[underground][level]")
{
	LevelFixture f;
	const Train *surface = f.Place(MapLevel::Surface, LevelFixture::GROUND * TILE_HEIGHT);
	const Train *underground = f.Place(MapLevel::Underground, 0);

	CHECK(f.Found(MapLevel::Surface) == std::vector<const Vehicle *>{surface});
	CHECK(f.Found(MapLevel::Underground) == std::vector<const Vehicle *>{underground});
}

TEST_CASE("A vehicle above the ground still leaves the ground free", "[underground][level]")
{
	LevelFixture f;
	f.Place(MapLevel::Surface, (LevelFixture::GROUND + 1) * TILE_HEIGHT);
	CHECK_FALSE(f.Blocked(MapLevel::Surface));
}
