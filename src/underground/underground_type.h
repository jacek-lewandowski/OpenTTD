/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_type.h Levels of the map, locations on them and what lies underground. */

#ifndef UNDERGROUND_TYPE_H
#define UNDERGROUND_TYPE_H

#include "../company_type.h"
#include "../core/enum_type.hpp"
#include "../direction_type.h"
#include "../map_type.h"
#include "../rail_type.h"
#include "../road_type.h"
#include "../station_type.h"
#include "../tile_type.h"
#include "../track_type.h"

static constexpr uint MAP_LEVEL_BITS = 2; ///< Levels 0..3.

/** The height of the plane of the underground, one step below the surface height 0. */
static constexpr int UNDERGROUND_PLANE_Z = -static_cast<int>(TILE_HEIGHT);

/** A level of the map. */
enum class MapLevel : uint8_t {
	Surface = 0,
	Underground = 1,
};
using MapLevels = EnumBitSet<MapLevel, uint8_t>;

/** One value of a type for each level of the map. */
template <typename T>
using MapLevelArray = EnumClassIndexContainer<std::array<T, 2>, MapLevel>;

/** A tile on a level. It has no conversion to TileIndex, so the compiler finds code that forgets the level. */
struct MapLocation {
	MapLevel level;
	TileIndex tile;

	auto operator<=>(const MapLocation &) const = default;
};

/** The location of a tile of the surface, for code that reads the surface map. */
constexpr MapLocation OnSurface(TileIndex tile)
{
	return {MapLevel::Surface, tile};
}

static_assert(2 * MAX_MAP_SIZE_BITS + 4 /* trackdir */ + MAP_LEVEL_BITS <= 32); // the search key of route finding

/** What an underground piece is. */
enum class UndergroundKind : uint8_t {
	Plain,
	Ramp,
	Platform,
	Stop,
	Depot,
};

/** The rail part of a piece; absent when it has no tracks. */
struct UndergroundRail {
	TrackBits tracks{};
	RailType type = INVALID_RAILTYPE;
	Owner owner = INVALID_OWNER;
	TrackBits reservation{};
	TrackdirBits signals{};  ///< Directions with a signal facing the traffic along them.
	TrackdirBits green{};    ///< Signals showing green.
	uint32_t signal_types = 0; ///< SignalType of the signals on each track, three bits per track.
	TrackBits semaphores{};  ///< Tracks whose signals are semaphores.

	bool operator==(const UndergroundRail &) const = default;
};

/** The road or tram part of a piece; absent when it has no bits. */
struct UndergroundRoad {
	RoadBits bits{};
	RoadType type = INVALID_ROADTYPE;
	Owner owner = INVALID_OWNER;

	bool operator==(const UndergroundRoad &) const = default;
};

/** Everything built at one underground location. */
struct UndergroundPiece {
	UndergroundKind kind = UndergroundKind::Plain;
	UndergroundRail rail;
	std::array<UndergroundRoad, 2> road; ///< By RoadTramType.
	StationID station = StationID::Invalid();
	RoadStopType stop_type{};
	DiagDirection ramp_down = DiagDirection::Invalid; ///< Invalid unless the piece is a ramp.
	uint8_t ramp_top = 0; ///< Height of this ramp piece's upper edge.

	bool operator==(const UndergroundPiece &) const = default;
};

#endif /* UNDERGROUND_TYPE_H */
