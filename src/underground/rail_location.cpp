/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file rail_location.cpp Track at a location on either level. */

#include "../stdafx.h"
#include "rail_location.h"
#include "ramp_mouth_map.h"
#include "underground_map.h"
#include "../landscape.h"
#include "../rail.h"
#include "../rail_map.h"
#include "../slope_func.h"
#include "../station_base.h"
#include "../station_map.h"
#include "../tile_cmd.h"
#include "../track_func.h"
#include "../viewport_func.h"

#include "../safeguards.h"

/** The rail part of an underground piece, or \c nullptr where no track runs. */
static const UndergroundRail *GetRailPart(MapLocation location)
{
	const UndergroundPiece *piece = GetUndergroundPiece(location);
	return piece == nullptr || piece->rail.tracks.None() ? nullptr : &piece->rail;
}

/**
 * The location a step from a location leads to. A level is kept but at the outer edge of a mouth, the only place
 * where the two levels meet. A step that reaches that edge on the wrong level lands on the mouth on the surface,
 * which has no track.
 * @param from The location left.
 * @param dir The way of the step.
 * @return The location entered.
 */
MapLocation RailStep(MapLocation from, DiagDirection dir)
{
	const TileIndex next = TileAddByDiagDir(from.tile, dir);
	/* The level at the edge between the two tiles: a step out of a mouth passes it on the surface. */
	const bool below = from.level != MapLevel::Surface &&
			!(IsRampMouthTile(from.tile) && GetRampMouthDirection(from.tile) == ReverseDiagDir(dir));
	/* A step may leave the map, where there is no tile to ask: without free edges track may run on its outermost rows. */
	if (next.base() < Map::Size() && IsRampMouthTile(next) && GetRampMouthDirection(next) == dir) {
		return {below ? MapLevel::Surface : MapLevel::Underground, next};
	}
	return {below ? MapLevel::Underground : MapLevel::Surface, next};
}

/**
 * The track at a location.
 * @param location The location.
 * @param side On the surface, the side the tile is entered from, which a depot asks.
 * @return Its trackdirs and, of those, the ones with a red signal.
 */
TrackStatus GetRailTrackStatus(MapLocation location, DiagDirection side)
{
	if (location.level == MapLevel::Surface) return GetTileTrackStatus(location.tile, TransportType::Rail, RoadTramType::Invalid, side);

	const UndergroundRail *rail = GetRailPart(location);
	if (rail == nullptr) return {};

	TrackStatus status{TrackBitsToTrackdirBits(rail->tracks), {}};
	/* As on the surface: a signal that shows no green is red, and so is the back of a one-way signal. */
	for (Trackdir trackdir : status.trackdirs) {
		const Track track = TrackdirToTrack(trackdir);
		const bool red = rail->signals.Test(trackdir) ? !rail->green.Test(trackdir) :
				rail->signals.Test(ReverseTrackdir(trackdir)) && GetSignalTypeAt(location, track) != SignalType::Path;
		if (red) status.signals.Set(trackdir);
	}
	return status;
}

/**
 * The rail type of the track at a location.
 * @param location The location.
 * @return The type, or \c INVALID_RAILTYPE where no track runs. A mouth on the surface answers with the type of its
 * ramp, though it has no track there; ask GetRailTrackStatus whether there is any.
 */
RailType GetRailTypeAt(MapLocation location)
{
	if (location.level == MapLevel::Surface) return GetTileRailType(location.tile);
	const UndergroundRail *rail = GetRailPart(location);
	return rail == nullptr ? INVALID_RAILTYPE : rail->type;
}

/**
 * Who owns the track at a location.
 * @param location The location; on the surface one with track.
 * @return The owner, or \c INVALID_OWNER where no track runs underground.
 */
Owner GetRailOwnerAt(MapLocation location)
{
	if (location.level == MapLevel::Surface) return GetTileOwner(location.tile);
	const UndergroundRail *rail = GetRailPart(location);
	return rail == nullptr ? INVALID_OWNER : rail->owner;
}

/**
 * The height of a vehicle at a point of a location.
 * @param location The location; underground one with a piece.
 * @param x World x coordinate of a point of its tile.
 * @param y World y coordinate of a point of its tile.
 * @return The world z coordinate.
 */
int GetRailZ(MapLocation location, int x, int y)
{
	if (location.level == MapLevel::Surface) return GetSlopePixelZ(x, y, true);

	const UndergroundPiece *piece = GetUndergroundPiece(location);
	assert(piece != nullptr);
	if (piece->kind != UndergroundKind::Ramp) return UNDERGROUND_PLANE_Z;
	/* A ramp piece falls one step from its upper edge, as a slope of the surface does. */
	const int lower = (piece->ramp_top - 1) * static_cast<int>(TILE_HEIGHT);
	return lower + GetPartialPixelZ(x & TILE_UNIT_MASK, y & TILE_UNIT_MASK, InclinedSlope(ReverseDiagDir(piece->ramp_down)));
}

/**
 * Whether a train going along a trackdir of an underground location climbs there. Only the pieces of a ramp slope.
 * @param location A location below the surface with a piece.
 * @param trackdir The way of the train.
 * @return \c true iff it goes uphill.
 */
bool IsRailUphill(MapLocation location, Trackdir trackdir)
{
	const UndergroundPiece *piece = GetUndergroundPiece(location);
	assert(location.level != MapLevel::Surface && piece != nullptr);
	return piece->kind == UndergroundKind::Ramp && TrackdirToExitdir(trackdir) == ReverseDiagDir(piece->ramp_down);
}

/**
 * Whether there is a signal on any track of a location.
 * @param location The location.
 * @return \c true iff there is one.
 */
bool HasSignalsAt(MapLocation location)
{
	if (location.level == MapLevel::Surface) return IsTileType(location.tile, TileType::Railway) && GetRailTileType(location.tile) == RailTileType::Signals;
	const UndergroundRail *rail = GetRailPart(location);
	return rail != nullptr && rail->signals.Any();
}

/**
 * Whether a signal faces the traffic along a trackdir.
 * @param location The location.
 * @param trackdir The trackdir.
 * @return \c true iff there is such a signal.
 */
bool HasSignalOnTrackdirAt(MapLocation location, Trackdir trackdir)
{
	if (location.level == MapLevel::Surface) return IsTileType(location.tile, TileType::Railway) && HasSignalOnTrackdir(location.tile, trackdir);
	const UndergroundRail *rail = GetRailPart(location);
	return rail != nullptr && rail->signals.Test(trackdir);
}

/**
 * Whether a one-way signal keeps the traffic along a trackdir out, which no waiting changes.
 * @param location The location.
 * @param trackdir The trackdir.
 * @return \c true iff there is such a signal.
 */
bool HasOnewaySignalBlockingTrackdirAt(MapLocation location, Trackdir trackdir)
{
	return HasSignalOnTrackdirAt(location, ReverseTrackdir(trackdir)) && !HasSignalOnTrackdirAt(location, trackdir) &&
			GetSignalTypeAt(location, TrackdirToTrack(trackdir)) != SignalType::Path;
}

/**
 * Whether a block signal or presignal faces the traffic along a trackdir, where a reserved path ends.
 * @param location The location.
 * @param trackdir The trackdir.
 * @return \c true iff there is such a signal.
 */
bool HasBlockSignalOnTrackdirAt(MapLocation location, Trackdir trackdir)
{
	return HasSignalOnTrackdirAt(location, trackdir) && !IsPbsSignal(GetSignalTypeAt(location, TrackdirToTrack(trackdir)));
}

/**
 * Whether a path signal faces the traffic along a trackdir.
 * @param location The location.
 * @param trackdir The trackdir.
 * @return \c true iff there is such a signal.
 */
bool HasPbsSignalOnTrackdirAt(MapLocation location, Trackdir trackdir)
{
	return HasSignalOnTrackdirAt(location, trackdir) && IsPbsSignal(GetSignalTypeAt(location, TrackdirToTrack(trackdir)));
}

/**
 * The type of the signals on a track.
 * @param location A location with signals on the track.
 * @param track The track.
 * @return The type.
 */
SignalType GetSignalTypeAt(MapLocation location, Track track)
{
	if (location.level == MapLevel::Surface) return GetSignalType(location.tile, track);
	const UndergroundRail *rail = GetRailPart(location);
	assert(rail != nullptr);
	return static_cast<SignalType>(GB(rail->signal_types, to_underlying(track) * 3, 3));
}

/**
 * What the signal along a trackdir shows.
 * @param location A location with signals on the track.
 * @param trackdir The trackdir.
 * @return The state.
 */
SignalState GetSignalStateAt(MapLocation location, Trackdir trackdir)
{
	if (location.level == MapLevel::Surface) return GetSignalStateByTrackdir(location.tile, trackdir);
	const UndergroundRail *rail = GetRailPart(location);
	assert(rail != nullptr && rail->signals.Any(TrackToTrackdirBits(TrackdirToTrack(trackdir))));
	return rail->green.Test(trackdir) ? SignalState::Green : SignalState::Red;
}

/**
 * Set what the signal along a trackdir shows. The caller redraws.
 * @param location A location with signals on the track.
 * @param trackdir The trackdir.
 * @param state The state.
 */
void SetSignalStateAt(MapLocation location, Trackdir trackdir, SignalState state)
{
	if (location.level == MapLevel::Surface) {
		SetSignalStateByTrackdir(location.tile, trackdir, state);
		return;
	}
	/* Green where no signal faces would make a savegame that is refused on load. */
	assert(GetRailPart(location) != nullptr && GetRailPart(location)->signals.Test(trackdir));
	/* The state is no part of what the owner is counted and charged for, so this needs no ChangeUndergroundPiece. */
	MakeUndergroundPiece(location).rail.green.Set(trackdir, state == SignalState::Green);
	MarkTileDirtyByTile(location.tile);
}

/** The platform piece of a location below the surface, or \c nullptr where there is none. */
static const UndergroundPiece *GetPlatformPiece(MapLocation location)
{
	const UndergroundPiece *piece = GetUndergroundPiece(location);
	return piece == nullptr || piece->kind != UndergroundKind::Platform ? nullptr : piece;
}

/**
 * The station a vehicle at a location is at: on the surface the station of the tile, of whatever kind, below it
 * that of the platform. What stands over a location below the surface does not count.
 * @param location The location.
 * @return The station or waypoint, or \c StationID::Invalid() where there is none.
 */
StationID GetStationIndexAt(MapLocation location)
{
	if (location.level != MapLevel::Surface) return GetRailStationAt(location);
	return IsTileType(location.tile, TileType::Station) ? GetStationIndex(location.tile) : StationID::Invalid();
}

/**
 * The station whose platform is at a location.
 * @param location The location.
 * @return The station or waypoint, or \c StationID::Invalid() where no rail platform is.
 */
StationID GetRailStationAt(MapLocation location)
{
	if (location.level == MapLevel::Surface) return HasStationTileRail(location.tile) ? GetStationIndex(location.tile) : StationID::Invalid();
	const UndergroundPiece *piece = GetPlatformPiece(location);
	return piece == nullptr ? StationID::Invalid() : piece->station;
}

/**
 * Whether a location is a platform of a rail station, where trains stop and whose reservation is that of the whole
 * platform. A waypoint is none; underground there are no waypoints.
 * @param location The location.
 * @return \c true iff it is one.
 */
bool IsRailStationPlatformAt(MapLocation location)
{
	if (location.level == MapLevel::Surface) return IsRailStationTile(location.tile);
	return GetPlatformPiece(location) != nullptr;
}

/**
 * Whether a location belongs to the same platform as another one, if nothing lies between them: the same station,
 * level and axis, and a rail type a train of the start may run on. See IsCompatibleTrainStationTile.
 * @param location The location asked about.
 * @param start A location of a station's platform.
 * @return \c true iff it continues that platform.
 */
bool IsCompatiblePlatformAt(MapLocation location, MapLocation start)
{
	if (location.level != start.level) return false;
	if (location.level == MapLevel::Surface) return IsCompatibleTrainStationTile(location.tile, start.tile);

	const UndergroundPiece *piece = GetPlatformPiece(location);
	const UndergroundPiece *first = GetPlatformPiece(start);
	assert(first != nullptr);
	return piece != nullptr && piece->station == first->station && piece->rail.tracks == first->rail.tracks &&
			IsCompatibleRail(piece->rail.type, first->rail.type);
}

/**
 * Whether a tile of a platform is reserved.
 * @param location A location of a platform.
 */
bool HasPlatformReservationAt(MapLocation location)
{
	if (location.level == MapLevel::Surface) return HasStationReservation(location.tile);
	const UndergroundPiece *piece = GetPlatformPiece(location);
	assert(piece != nullptr);
	return piece->rail.reservation.Any();
}

/**
 * Reserve one tile of a platform or lift its reservation. The caller redraws.
 * @param location A location of a platform.
 * @param reserved The new state.
 */
void SetPlatformReservationAt(MapLocation location, bool reserved)
{
	if (location.level == MapLevel::Surface) {
		SetRailStationReservation(location.tile, reserved);
		return;
	}
	assert(GetPlatformPiece(location) != nullptr);
	/* No part of what the owner is counted and charged for, so this needs no ChangeUndergroundPiece. */
	UndergroundRail &rail = MakeUndergroundPiece(location).rail;
	rail.reservation = reserved ? rail.tracks : TrackBits{};
}

/** Call a function for each location of the platform that runs through a location, on the axis of its track. */
template <typename Function>
static void ForEachPlatformLocation(MapLocation location, Function function)
{
	const DiagDirection dir = location.level == MapLevel::Surface ? AxisToDiagDir(GetRailStationAxis(location.tile)) :
			AxisToDiagDir(GetPlatformPiece(location)->rail.tracks.Test(Track::X) ? Axis::X : Axis::Y);
	function(location);
	for (DiagDirection way : {dir, ReverseDiagDir(dir)}) {
		for (MapLocation next{location.level, location.tile + TileOffsByDiagDir(way)}; IsCompatiblePlatformAt(next, location);
				next.tile += TileOffsByDiagDir(way)) {
			function(next);
		}
	}
}

/**
 * Whether any tile of the platform through a location is reserved.
 * @param location A location of a platform.
 */
bool HasWholePlatformReservationAt(MapLocation location)
{
	bool reserved = false;
	ForEachPlatformLocation(location, [&](MapLocation at) { reserved |= HasPlatformReservationAt(at); });
	return reserved;
}

/**
 * Reserve the whole platform through a location or lift the reservation of all of it: a platform is reserved as a whole.
 * The caller redraws.
 * @param location A location of a platform.
 * @param reserved The new state.
 */
void SetWholePlatformReservationAt(MapLocation location, bool reserved)
{
	ForEachPlatformLocation(location, [&](MapLocation at) { SetPlatformReservationAt(at, reserved); });
}

/**
 * The length of the platform that starts at a location and runs one way, the location included.
 * @param location A location of a platform.
 * @param ahead The way to count.
 * @return The number of tiles.
 */
uint GetRailPlatformLength(MapLocation location, DiagDirection ahead)
{
	if (location.level == MapLevel::Surface) return BaseStation::GetByTile(location.tile)->GetPlatformLength(location.tile, ahead);

	uint length = 0;
	MapLocation next = location;
	do {
		length++;
		next.tile += TileOffsByDiagDir(ahead);
	} while (IsCompatiblePlatformAt(next, location));
	return length;
}

/**
 * The length of the whole platform of a location.
 * @param location A location of a platform.
 * @return The number of tiles.
 */
uint GetRailPlatformLength(MapLocation location)
{
	if (location.level == MapLevel::Surface) return BaseStation::GetByTile(location.tile)->GetPlatformLength(location.tile);

	const UndergroundPiece *piece = GetPlatformPiece(location);
	assert(piece != nullptr);
	const DiagDirection dir = AxisToDiagDir(piece->rail.tracks.Test(Track::X) ? Axis::X : Axis::Y);
	return GetRailPlatformLength(location, dir) + GetRailPlatformLength(location, ReverseDiagDir(dir)) - 1;
}
