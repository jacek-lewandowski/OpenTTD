/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file pbs.h PBS support routines. */

#ifndef PBS_H
#define PBS_H

#include "tile_type.h"
#include "direction_type.h"
#include "track_type.h"
#include "vehicle_type.h"
#include "underground/underground_type.h"

TrackBits GetReservedTrackbits(TileIndex t);
TrackBits GetReservedTrackbits(MapLocation location);

void SetRailStationPlatformReservation(TileIndex start, DiagDirection dir, bool b);
void SetRailStationPlatformReservation(MapLocation start, DiagDirection dir, bool b);

/*
 * The functions below take a location of either level. Their forms that take a tile are of the surface, for what
 * only ever stands there.
 */
bool TryReserveRailTrack(MapLocation location, Track t, bool trigger_stations = true);
void UnreserveRailTrack(MapLocation location, Track t);

inline bool TryReserveRailTrack(TileIndex tile, Track t, bool trigger_stations = true)
{
	return TryReserveRailTrack(OnSurface(tile), t, trigger_stations);
}

inline void UnreserveRailTrack(TileIndex tile, Track t)
{
	UnreserveRailTrack(OnSurface(tile), t);
}

/** This struct contains information about the end of a reserved path. */
struct PBSTileInfo {
	TileIndex tile;      ///< Tile the path ends, INVALID_TILE if no valid path was found.
	Trackdir  trackdir;  ///< The reserved trackdir on the tile.
	bool      okay;      ///< True if tile is a safe waiting position, false otherwise.
	MapLevel  level = MapLevel::Surface; ///< Level the path ends on.

	/**
	 * Create an empty PBSTileInfo.
	 */
	PBSTileInfo() : tile(INVALID_TILE), trackdir(Trackdir::Invalid), okay(false) {}

	/**
	 * Create a PBSTileInfo with given tile, track direction and safe waiting position information.
	 * @param _t The tile where the path ends.
	 * @param _td The reserved track dir on the tile.
	 * @param _okay Whether the tile is a safe waiting point or not.
	 */
	PBSTileInfo(TileIndex _t, Trackdir _td, bool _okay) : tile(_t), trackdir(_td), okay(_okay) {}

	/** The same for a location of either level. */
	PBSTileInfo(MapLocation location, Trackdir _td, bool _okay) : tile(location.tile), trackdir(_td), okay(_okay), level(location.level) {}

	MapLocation GetLocation() const { return {this->level, this->tile}; }
};

PBSTileInfo FollowTrainReservation(const Train *v, Vehicle **train_on_res = nullptr);
bool IsSafeWaitingPosition(const Train *v, MapLocation location, Trackdir trackdir, bool include_line_end, bool forbid_90deg = false);
bool IsWaitingPositionFree(const Train *v, MapLocation location, Trackdir trackdir, bool forbid_90deg = false);

Train *GetTrainForReservation(MapLocation location, Track track);
bool IsOnTrainPath(MapLocation location, Track track);

inline bool IsSafeWaitingPosition(const Train *v, TileIndex tile, Trackdir trackdir, bool include_line_end, bool forbid_90deg = false)
{
	return IsSafeWaitingPosition(v, OnSurface(tile), trackdir, include_line_end, forbid_90deg);
}

inline bool IsWaitingPositionFree(const Train *v, TileIndex tile, Trackdir trackdir, bool forbid_90deg = false)
{
	return IsWaitingPositionFree(v, OnSurface(tile), trackdir, forbid_90deg);
}

inline Train *GetTrainForReservation(TileIndex tile, Track track)
{
	return GetTrainForReservation(OnSurface(tile), track);
}

/**
 * Check whether some of tracks is reserved on a tile.
 *
 * @param tile the tile
 * @param tracks the tracks to test
 * @return true if at least on of tracks is reserved
 */
inline bool HasReservedTracks(TileIndex tile, TrackBits tracks)
{
	return GetReservedTrackbits(tile).Any(tracks);
}

/** The same at a location of either level. */
inline bool HasReservedTracks(MapLocation location, TrackBits tracks)
{
	return GetReservedTrackbits(location).Any(tracks);
}

#endif /* PBS_H */
