/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file pbs.cpp PBS support routines. */

#include "stdafx.h"
#include "viewport_func.h"
#include "vehicle_func.h"
#include "newgrf_station.h"
#include "pathfinder/follow_track.hpp"
#include "underground/rail_location.h"
#include "underground/underground_map.h"

#include "safeguards.h"

/**
 * Get the reserved trackbits for any tile, regardless of type.
 * @param t the tile
 * @return the reserved trackbits, or empty on nothing reserved or
 *     a tile without rail.
 */
TrackBits GetReservedTrackbits(TileIndex t)
{
	switch (GetTileType(t)) {
		case TileType::Railway:
			if (IsRailDepot(t)) return GetDepotReservationTrackBits(t);
			if (IsPlainRail(t)) return GetRailReservationTrackBits(t);
			break;

		case TileType::Road:
			if (IsLevelCrossing(t)) return GetCrossingReservationTrackBits(t);
			break;

		case TileType::Station:
			if (HasStationRail(t)) return GetStationReservationTrackBits(t);
			break;

		case TileType::TunnelBridge:
			if (GetTunnelBridgeTransportType(t) == TransportType::Rail) return GetTunnelBridgeReservationTrackBits(t);
			break;

		default:
			break;
	}
	return {};
}

/**
 * Get the reserved trackbits at a location of either level.
 * @param location The location.
 * @return The reserved track, none where no track runs.
 */
TrackBits GetReservedTrackbits(MapLocation location)
{
	if (location.level == MapLevel::Surface) return GetReservedTrackbits(location.tile);
	const UndergroundPiece *piece = GetUndergroundPiece(location);
	return piece == nullptr ? TrackBits{} : piece->rail.reservation;
}

/**
 * Set the reservation for a complete station platform.
 * @pre IsRailStationTile(start)
 * @param start starting tile of the platform
 * @param dir the direction in which to follow the platform
 * @param b the state the reservation should be set to
 */
void SetRailStationPlatformReservation(TileIndex start, DiagDirection dir, bool b)
{
	TileIndex     tile = start;
	TileIndexDiff diff = TileOffsByDiagDir(dir);

	assert(IsRailStationTile(start));
	assert(GetRailStationAxis(start) == DiagDirToAxis(dir));

	do {
		SetRailStationReservation(tile, b);
		MarkTileDirtyByTile(tile);
		tile = TileAdd(tile, diff);
	} while (IsCompatibleTrainStationTile(tile, start));
}

/**
 * Set the reservation of a station platform of either level, from a tile of it to its end one way.
 * @param start A location of a platform of a rail station.
 * @param dir The direction in which to follow the platform.
 * @param b The state the reservation should be set to.
 */
void SetRailStationPlatformReservation(MapLocation start, DiagDirection dir, bool b)
{
	if (start.level == MapLevel::Surface) {
		SetRailStationPlatformReservation(start.tile, dir, b);
		return;
	}

	MapLocation location = start;
	do {
		SetPlatformReservationAt(location, b);
		MarkTileDirtyByTile(location.tile);
		location.tile += TileOffsByDiagDir(dir);
	} while (IsCompatiblePlatformAt(location, start));
}

/**
 * Try to reserve a specific track at a location
 * @param location the location, with the track
 * @param t the track
 * @param trigger_stations whether to call station randomisation trigger
 * @return \c true if reservation was successful, i.e. the track was
 *     free and didn't cross any other reserved tracks.
 */
bool TryReserveRailTrack(MapLocation location, Track t, bool trigger_stations)
{
	assert(TrackdirBitsToTrackBits(GetRailTrackStatus(location).trackdirs).Test(t));
	const TileIndex tile = location.tile;

	if (location.level != MapLevel::Surface) {
		/* As on plain rail of the surface: not twice, and not across another reservation. */
		TrackBits reserved = GetReservedTrackbits(location);
		if (reserved.Test(t)) return false;
		reserved.Set(t);
		if (TracksOverlap(reserved)) return false;
		/* No part of what the owner is counted and charged for, so this needs no ChangeUndergroundPiece. */
		MakeUndergroundPiece(location).rail.reservation = reserved;
		if (_settings_client.gui.show_track_reservation) MarkTileDirtyByTile(tile);
		return true;
	}

	if (_settings_client.gui.show_track_reservation) {
		/* show the reserved rail if needed */
		if (IsBridgeTile(tile)) {
			MarkBridgeDirty(tile);
		} else {
			MarkTileDirtyByTile(tile);
		}
	}

	switch (GetTileType(tile)) {
		case TileType::Railway:
			if (IsPlainRail(tile)) return TryReserveTrack(tile, t);
			if (IsRailDepot(tile)) {
				if (!HasDepotReservation(tile)) {
					SetDepotReservation(tile, true);
					MarkTileDirtyByTile(tile); // some GRFs change their appearance when tile is reserved
					return true;
				}
			}
			break;

		case TileType::Road:
			if (IsLevelCrossing(tile) && !HasCrossingReservation(tile)) {
				SetCrossingReservation(tile, true);
				UpdateLevelCrossing(tile, false);
				return true;
			}
			break;

		case TileType::Station:
			if (HasStationRail(tile) && !HasStationReservation(tile)) {
				SetRailStationReservation(tile, true);
				if (trigger_stations) {
					auto *st = BaseStation::GetByTile(tile);
					TriggerStationRandomisation(st, tile, StationRandomTrigger::PathReservation);
					TriggerStationAnimation(st, tile, StationAnimationTrigger::PathReservation);
				}
				MarkTileDirtyByTile(tile); // some GRFs need redraw after reserving track
				return true;
			}
			break;

		case TileType::TunnelBridge:
			if (GetTunnelBridgeTransportType(tile) == TransportType::Rail && GetTunnelBridgeReservationTrackBits(tile).None()) {
				SetTunnelBridgeReservation(tile, true);
				return true;
			}
			break;

		default:
			break;
	}
	return false;
}

/**
 * Lift the reservation of a specific track at a location
 * @param location the location, with the track
 * @param t the track
 */
void UnreserveRailTrack(MapLocation location, Track t)
{
	assert(TrackdirBitsToTrackBits(GetRailTrackStatus(location).trackdirs).Test(t));
	const TileIndex tile = location.tile;

	if (location.level != MapLevel::Surface) {
		MakeUndergroundPiece(location).rail.reservation.Reset(t);
		if (_settings_client.gui.show_track_reservation) MarkTileDirtyByTile(tile);
		return;
	}

	if (_settings_client.gui.show_track_reservation) {
		if (IsBridgeTile(tile)) {
			MarkBridgeDirty(tile);
		} else {
			MarkTileDirtyByTile(tile);
		}
	}

	switch (GetTileType(tile)) {
		case TileType::Railway:
			if (IsRailDepot(tile)) {
				SetDepotReservation(tile, false);
				MarkTileDirtyByTile(tile);
				break;
			}
			if (IsPlainRail(tile)) UnreserveTrack(tile, t);
			break;

		case TileType::Road:
			if (IsLevelCrossing(tile)) {
				SetCrossingReservation(tile, false);
				UpdateLevelCrossing(tile);
			}
			break;

		case TileType::Station:
			if (HasStationRail(tile)) {
				SetRailStationReservation(tile, false);
				MarkTileDirtyByTile(tile);
			}
			break;

		case TileType::TunnelBridge:
			if (GetTunnelBridgeTransportType(tile) == TransportType::Rail) SetTunnelBridgeReservation(tile, false);
			break;

		default:
			break;
	}
}


/** A track that a walk along a reservation looks out for. */
struct SoughtTrack {
	MapLocation location; ///< Where.
	Track track; ///< Which track there.
	bool found = false; ///< Whether the walk came over it.
};

/**
 * Whether what is sought lies on a platform underground that a step of the follower passed, its far end included.
 * A platform is one reservation, so a path that leads onto it holds all of it.
 * @param ft The follower after the step.
 * @param sought The track looked for.
 */
static bool IsOnPassedPlatform(const CFollowTrackRailLevels &ft, const SoughtTrack &sought)
{
	if (!ft.is_station || ft.new_level == MapLevel::Surface || sought.location.level != ft.new_level) return false;

	const TileIndexDiff diff = TileOffsByDiagDir(ft.exitdir);
	for (int i = 0; i <= ft.tiles_skipped; i++) {
		if (sought.location.tile == ft.new_tile - diff * i) {
			return HasReservedTracks(sought.location, sought.track);
		}
	}
	return false;
}

/**
 * Follow a reservation starting from a specific location to the end.
 * @param o The owner of the track to follow; tracks of other owners are excluded.
 * @param rts The rail types to follow the reservation for; rail types not in the mask are excluded.
 * @param location The start location.
 * @param trackdir The start trackdir there.
 * @param ignore_oneway Whether one way signals are to be ignored.
 * @param sought Set as found if the path comes over it; surface platforms, tunnels and bridges passed over are not looked at.
 * @return The end of the path.
 */
static PBSTileInfo FollowReservation(Owner o, RailTypes rts, MapLocation location, Trackdir trackdir, bool ignore_oneway = false, SoughtTrack *sought = nullptr)
{
	MapLocation start = location;
	Trackdir  start_trackdir = trackdir;
	bool      first_loop = true;

	/* Start track not reserved? This can happen if two trains
	 * are on the same tile. The reservation on the next tile
	 * is not ours in this case, so exit. */
	if (!HasReservedTracks(location, TrackdirToTrack(trackdir))) return PBSTileInfo(location, trackdir, false);

	/* Do not disallow 90 deg turns as the setting might have changed between reserving and now. */
	CFollowTrackRailLevels ft(o, rts);
	while (ft.Follow(location, trackdir)) {
		const MapLocation next{ft.new_level, ft.new_tile};
		TrackdirBits reserved = ft.new_td_bits & TrackBitsToTrackdirBits(GetReservedTrackbits(next));
		if (sought != nullptr && IsOnPassedPlatform(ft, *sought)) sought->found = true;

		/* No reservation --> path end found */
		if (reserved.None()) {
			if (ft.is_station) {
				/* Check skipped station tiles as well, maybe our reservation ends inside the station. */
				TileIndexDiff diff = TileOffsByDiagDir(ft.exitdir);
				while (ft.tiles_skipped-- > 0) {
					ft.new_tile -= diff;
					if (HasPlatformReservationAt({ft.new_level, ft.new_tile})) {
						location = {ft.new_level, ft.new_tile};
						trackdir = DiagDirToDiagTrackdir(ft.exitdir);
						break;
					}
				}
			}
			break;
		}

		/* Can't have more than one reserved trackdir */
		Trackdir new_trackdir = FindFirstTrackdir(reserved);

		/* One-way signal against us. The reservation can't be ours as it is not
		 * a safe position from our direction and we can never pass the signal. */
		if (!ignore_oneway && HasOnewaySignalBlockingTrackdirAt(next, new_trackdir)) break;

		location = next;
		trackdir = new_trackdir;
		if (sought != nullptr && sought->location == location && sought->track == TrackdirToTrack(trackdir)) sought->found = true;

		if (first_loop) {
			/* Update the start tile after we followed the track the first
			 * time. This is necessary because the track follower can skip
			 * tiles (in stations for example) which means that we might
			 * never visit our original starting tile again. */
			start = location;
			start_trackdir = trackdir;
			first_loop = false;
		} else {
			/* Loop encountered? */
			if (location == start && trackdir == start_trackdir) break;
		}
		/* Depot tile? Can't continue. Depots stand on the surface only. */
		if (location.level == MapLevel::Surface && IsRailDepotTile(location.tile)) break;
		/* Non-pbs signal? Reservation can't continue. */
		if (HasBlockSignalOnTrackdirAt(location, trackdir)) break;
	}

	return PBSTileInfo(location, trackdir, false);
}

/**
 * Helper struct for finding the best matching vehicle on a specific track.
 */
struct FindTrainOnTrackInfo {
	PBSTileInfo res; ///< Information about the track.
	Train *best;     ///< The currently "best" vehicle we have found.

	/** Init the best location to nullptr always! */
	FindTrainOnTrackInfo() : best(nullptr) {}
};

/**
 * Find the best matching vehicle at a location.
 * @param[in,out] info State of the finding a vehicle on a reservation.
 * @param location The location to search.
 */
static void CheckTrainsOnTrack(FindTrainOnTrackInfo &info, MapLocation location)
{
	for (Vehicle *v : VehiclesOnTile(location)) {
		if (v->type != VehicleType::Train || v->vehstatus.Test(VehState::Crashed)) continue;

		Train *t = Train::From(v);
		if (t->track == Track::Wormhole || t->track.Test(TrackdirToTrack(info.res.trackdir))) {
			t = t->First();

			/* ALWAYS return the lowest ID (anti-desync!) */
			if (info.best == nullptr || t->index < info.best->index) info.best = t;
		}
	}
}

/**
 * Follow a train reservation to the last tile.
 *
 * @param consist the vehicle
 * @param train_on_res Is set to a train we might encounter
 * @returns The last tile of the reservation or the current train tile if no reservation present.
 */
PBSTileInfo FollowTrainReservation(const Train *consist, Vehicle **train_on_res)
{
	assert(consist->type == VehicleType::Train);

	const Train *moving_front = consist->GetMovingFront();

	const MapLocation location = moving_front->GetLocation();
	Trackdir trackdir = moving_front->GetVehicleTrackdir();

	if (location.level == MapLevel::Surface && IsRailDepotTile(location.tile) && GetDepotReservationTrackBits(location.tile).None()) return PBSTileInfo(location, trackdir, false);

	FindTrainOnTrackInfo ftoti;
	ftoti.res = FollowReservation(consist->owner, GetAllCompatibleRailTypes(consist->railtypes), location, trackdir);
	ftoti.res.okay = IsSafeWaitingPosition(consist, ftoti.res.GetLocation(), ftoti.res.trackdir, true, _settings_game.pf.forbid_90_deg);
	if (train_on_res != nullptr) {
		CheckTrainsOnTrack(ftoti, ftoti.res.GetLocation());
		if (ftoti.best != nullptr) *train_on_res = ftoti.best->First();
		/* Tunnels and bridges stand on the surface only. */
		const bool above = ftoti.res.level == MapLevel::Surface;
		const MapLocation end = ftoti.res.GetLocation();
		if (*train_on_res == nullptr && IsRailStationPlatformAt(end)) {
			/* The target tile is a rail station. The track follower
			 * has stopped on the last platform tile where we haven't
			 * found a train. Also check all previous platform tiles
			 * for a possible train. */
			TileIndexDiff diff = TileOffsByDiagDir(TrackdirToExitdir(ReverseTrackdir(ftoti.res.trackdir)));
			for (MapLocation at{end.level, end.tile + diff}; *train_on_res == nullptr && IsCompatiblePlatformAt(at, end); at.tile += diff) {
				CheckTrainsOnTrack(ftoti, at);
				if (ftoti.best != nullptr) *train_on_res = ftoti.best->First();
			}
		}
		if (above && *train_on_res == nullptr && IsTileType(ftoti.res.tile, TileType::TunnelBridge)) {
			/* The target tile is a bridge/tunnel, also check the other end tile. */
			CheckTrainsOnTrack(ftoti, OnSurface(GetOtherTunnelBridgeEnd(ftoti.res.tile)));
			if (ftoti.best != nullptr) *train_on_res = ftoti.best->First();
		}
	}
	return ftoti.res;
}

/**
 * Whether a train that is no wreck stands on the platform through a location below. It holds all of the platform, the
 * tiles behind it too, over which no path of it runs.
 * @param location A location of a platform.
 * @param track The track there.
 */
static bool IsTrainOnPlatformOf(MapLocation location, Track track)
{
	for (DiagDirection dir : {TrackdirToExitdir(TrackToTrackdir(track)), TrackdirToExitdir(ReverseTrackdir(TrackToTrackdir(track)))}) {
		for (MapLocation at = location; IsCompatiblePlatformAt(at, location); at.tile += TileOffsByDiagDir(dir)) {
			if (HasVehicleOnTile(at, [](const Vehicle *v) { return v->type == VehicleType::Train && !v->vehstatus.Test(VehState::Crashed); })) return true;
		}
	}
	return false;
}

/**
 * Whether the path of some train runs over a track, followed from each train, or a train stands on the platform the
 * track is of. GetTrainForReservation looks only at the two ends of what is reserved together, and misses a train right
 * in front of a tile left reserved by nobody.
 * Reads the game only, and the answer does not depend on the order of the trains, so a command may ask.
 * @param location The location, below, where no tunnel and no bridge is.
 * @param track The track there.
 * @return \c true if such a path is found.
 */
bool IsOnTrainPath(MapLocation location, Track track)
{
	assert(location.level != MapLevel::Surface);
	if (IsRailStationPlatformAt(location) && IsTrainOnPlatformOf(location, track)) return true;
	SoughtTrack sought{location, track};
	const Owner owner = GetRailOwnerAt(location);
	for (const Train *consist : Train::Iterate()) {
		if (!consist->IsFrontEngine() || consist->owner != owner || consist->vehstatus.Test(VehState::Crashed)) continue;
		const Train *moving_front = consist->GetMovingFront();
		if (moving_front->track == Track::Depot) continue;
		FollowReservation(owner, GetAllCompatibleRailTypes(consist->railtypes), moving_front->GetLocation(), moving_front->GetVehicleTrackdir(), false, &sought);
		if (sought.found) return true;
	}
	return false;
}

/**
 * Find the train which has reserved a specific path.
 *
 * @param location A location on the path.
 * @param track A reserved track there.
 * @return The vehicle holding the reservation or nullptr if the path is stray.
 */
Train *GetTrainForReservation(MapLocation location, Track track)
{
	assert(HasReservedTracks(location, track));
	Trackdir  trackdir = TrackToTrackdir(track);

	RailTypes rts = GetRailTypeInfo(GetRailTypeAt(location))->compatible_railtypes;

	/* Follow the path from tile to both ends, one of the end tiles should
	 * have a train on it. We need FollowReservation to ignore one-way signals
	 * here, as one of the two search directions will be the "wrong" way. */
	for (int i = 0; i < 2; ++i, trackdir = ReverseTrackdir(trackdir)) {
		/* If the tile has a one-way block signal in the current trackdir, skip the
		 * search in this direction as the reservation can't come from this side.*/
		if (HasOnewaySignalBlockingTrackdirAt(location, ReverseTrackdir(trackdir)) && !HasPbsSignalOnTrackdirAt(location, trackdir)) continue;

		FindTrainOnTrackInfo ftoti;
		ftoti.res = FollowReservation(GetRailOwnerAt(location), rts, location, trackdir, true);

		const MapLocation end = ftoti.res.GetLocation();
		CheckTrainsOnTrack(ftoti, end);
		if (ftoti.best != nullptr) return ftoti.best;

		/* Special case for stations: check the whole platform for a vehicle. */
		if (IsRailStationPlatformAt(end)) {
			TileIndexDiff diff = TileOffsByDiagDir(TrackdirToExitdir(ReverseTrackdir(ftoti.res.trackdir)));
			for (MapLocation at{end.level, end.tile + diff}; IsCompatiblePlatformAt(at, end); at.tile += diff) {
				CheckTrainsOnTrack(ftoti, at);
				if (ftoti.best != nullptr) return ftoti.best;
			}
		}
		if (end.level != MapLevel::Surface) continue;

		/* Special case for bridges/tunnels: check the other end as well. */
		if (IsTileType(ftoti.res.tile, TileType::TunnelBridge)) {
			CheckTrainsOnTrack(ftoti, OnSurface(GetOtherTunnelBridgeEnd(ftoti.res.tile)));
			if (ftoti.best != nullptr) return ftoti.best;
		}
	}

	return nullptr;
}

/**
 * Determine whether a certain track at a location is a safe position to end a path.
 *
 * @param v the vehicle to test for
 * @param location The location
 * @param trackdir The trackdir to test
 * @param include_line_end Should end-of-line tiles be considered safe?
 * @param forbid_90deg Don't allow trains to make 90 degree turns
 * @return True if it is a safe position
 */
bool IsSafeWaitingPosition(const Train *v, MapLocation location, Trackdir trackdir, bool include_line_end, bool forbid_90deg)
{
	if (location.level == MapLevel::Surface && IsRailDepotTile(location.tile)) return true;

	/* For non-pbs signals, stop on the signal tile. */
	if (HasBlockSignalOnTrackdirAt(location, trackdir)) return true;

	/* Check next tile. For performance reasons, we check for 90 degree turns ourself. */
	CFollowTrackRailLevels ft(v, GetAllCompatibleRailTypes(v->railtypes));

	/* End of track? */
	if (!ft.Follow(location, trackdir)) {
		/* Last tile of a terminus station is a safe position. */
		if (include_line_end) return true;
	}

	/* Check for reachable tracks. */
	ft.new_td_bits &= DiagdirReachesTrackdirs(ft.exitdir);
	if (Rail90DegTurnDisallowed(GetRailTypeAt(location), GetRailTypeAt({ft.new_level, ft.new_tile}), forbid_90deg)) ft.new_td_bits.Reset(TrackdirCrossesTrackdirs(trackdir));
	if (ft.new_td_bits.None()) return include_line_end;

	if (ft.new_td_bits.Count() == 1) {
		Trackdir td = FindFirstTrackdir(ft.new_td_bits);
		const MapLocation next{ft.new_level, ft.new_tile};
		/* PBS signal on next trackdir? Safe position. */
		if (HasPbsSignalOnTrackdirAt(next, td)) return true;
		/* One-way PBS signal against us? Safe if end-of-line is allowed. */
		if (HasSignalOnTrackdirAt(next, ReverseTrackdir(td)) && GetSignalTypeAt(next, TrackdirToTrack(td)) == SignalType::PathOneWay) {
			return include_line_end;
		}
	}

	return false;
}

/**
 * Check if a safe position is free.
 *
 * @param v the vehicle to test for
 * @param location The location
 * @param trackdir The trackdir to test
 * @param forbid_90deg Don't allow trains to make 90 degree turns
 * @return True if the position is free
 */
bool IsWaitingPositionFree(const Train *v, MapLocation location, Trackdir trackdir, bool forbid_90deg)
{
	Track     track = TrackdirToTrack(trackdir);
	TrackBits reserved = GetReservedTrackbits(location);

	/* Tile reserved? Can never be a free waiting position. */
	if (TrackOverlapsTracks(reserved, track)) return false;

	/* Not reserved and depot or not a pbs signal -> free. */
	if (location.level == MapLevel::Surface && IsRailDepotTile(location.tile)) return true;
	if (HasBlockSignalOnTrackdirAt(location, trackdir)) return true;

	/* Check the next tile, it has to be free as well. Do not filter for compatible railtypes
	 * to make sure we never accidentally join up reservations. */
	CFollowTrackRailLevels ft(v, RailTypes{});

	if (!ft.Follow(location, trackdir)) return true;

	/* Check for reachable tracks. */
	ft.new_td_bits &= DiagdirReachesTrackdirs(ft.exitdir);
	const MapLocation next{ft.new_level, ft.new_tile};
	if (Rail90DegTurnDisallowed(GetRailTypeAt(location), GetRailTypeAt(next), forbid_90deg)) ft.new_td_bits.Reset(TrackdirCrossesTrackdirs(trackdir));

	return !HasReservedTracks(next, TrackdirBitsToTrackBits(ft.new_td_bits));
}
