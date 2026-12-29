/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file follow_track.hpp Template function for track followers. */

#ifndef  FOLLOW_TRACK_HPP
#define  FOLLOW_TRACK_HPP

#include "../bridge.h"
#include "../pbs.h"
#include "../roadveh.h"
#include "../station_base.h"
#include "../train.h"
#include "../tunnelbridge.h"
#include "../tunnelbridge_map.h"
#include "../depot_map.h"
#include "../underground/rail_location.h"
#include "../underground/ramp_mouth_map.h"
#include "pathfinder_func.h"

/**
 * Track follower helper template class (can serve pathfinders and vehicle
 *  controllers). See 6 different typedefs below for 3 different transport
 *  types w/ or w/o 90-deg turns allowed
 *
 * With \c Tboth_levels the follower goes over the surface and the underground: a tile then has a level, and the
 * levels meet at the outer edge of a ramp mouth. Without it every tile is one of the surface.
 */
template <TransportType Ttr_type_, typename VehicleType, bool T90deg_turns_allowed_ = true, bool Tmask_reserved_tracks = false, bool Tboth_levels = false>
struct CFollowTrackT {
	/** Errors encountered when attempting to follow tracks. */
	enum class ErrorCode : uint8_t {
		None, ///< No error.
		Owner, ///< Wrong owner.
		RailRoadType, ///< Incompatible rail or road type.
		SharpTurn, ///< 90 degree turn.
		NoWay, ///< Tile cannot be entered.
		Reserved, ///< Path reserved track.
	};

	const VehicleType *veh; ///< moving vehicle
	Owner veh_owner; ///< owner of the vehicle
	TileIndex old_tile; ///< the origin (vehicle moved from) before move
	Trackdir old_td; ///< the trackdir (the vehicle was on) before move
	TileIndex new_tile; ///< the new tile (the vehicle has entered)
	TrackdirBits new_td_bits; ///< the new set of available trackdirs
	DiagDirection exitdir; ///< exit direction (leaving the old tile)
	bool is_tunnel; ///< last turn passed tunnel
	bool is_bridge; ///< last turn passed bridge ramp
	bool is_station; ///< last turn passed station
	int tiles_skipped; ///< number of skipped tunnel or station tiles
	ErrorCode err;
	RailTypes railtypes;
	MapLevel old_level = MapLevel::Surface; ///< Level of #old_tile; always the surface unless both levels are followed.
	MapLevel new_level = MapLevel::Surface; ///< Level of #new_tile.
	/** The last Follow stopped at the outer edge of a mouth whose ramp has track of the company. The rail type is not part of this: see CanUseRailTypeAt. */
	bool at_mouth = false;

	inline CFollowTrackT(const VehicleType *v = nullptr, RailTypes railtype_override = INVALID_RAILTYPES)
	{
		Init(v, railtype_override);
	}

	inline CFollowTrackT(Owner o, RailTypes railtype_override = INVALID_RAILTYPES)
	{
		assert(IsRailTT());
		this->veh = nullptr;
		Init(o, railtype_override);
	}

	inline void Init(const VehicleType *v, RailTypes railtype_override)
	{
		assert(!IsRailTT() || (v != nullptr && v->type == ::VehicleType::Train));
		this->veh = v;
		Init(v != nullptr ? v->owner : INVALID_OWNER, IsRailTT() && railtype_override == INVALID_RAILTYPES ? Train::From(v)->compatible_railtypes : railtype_override);
	}

	inline void Init(Owner o, RailTypes railtype_override)
	{
		assert(!IsRoadTT() || this->veh != nullptr);
		assert(!IsRailTT() || railtype_override != INVALID_RAILTYPES);
		this->veh_owner = o;
		/* don't worry, all is inlined so compiler should remove unnecessary initializations */
		this->old_tile = INVALID_TILE;
		this->old_td = Trackdir::Invalid;
		this->new_tile = INVALID_TILE;
		this->new_td_bits.Reset();
		this->exitdir = DiagDirection::Invalid;
		this->is_station = false;
		this->is_bridge = false;
		this->is_tunnel = false;
		this->tiles_skipped = 0;
		this->err = ErrorCode::None;
		this->railtypes = railtype_override;
	}

	[[debug_inline]] static inline TransportType TT() { return Ttr_type_; }
	[[debug_inline]] static inline bool IsWaterTT() { return TT() == TransportType::Water; }
	[[debug_inline]] static inline bool IsRailTT() { return TT() == TransportType::Rail; }
	inline bool IsTram() { return IsRoadTT() && RoadTypeIsTram(RoadVehicle::From(this->veh)->roadtype); }
	[[debug_inline]] static inline bool IsRoadTT() { return TT() == TransportType::Road; }
	static inline bool Allow90degTurns() { return T90deg_turns_allowed_; }
	static inline bool DoTrackMasking() { return Tmask_reserved_tracks; }

	/**
	 * Tests if a tile is a road tile with a single tramtrack (tram can reverse).
	 * @param tile The tile to get this for.
	 * @return The direction of the tram bit, or \c DiagDirection::Invalid when there are no or multiple tram bits.
	 */
	inline DiagDirection GetSingleTramBit(TileIndex tile)
	{
		assert(this->IsTram()); // this function shouldn't be called in other cases

		if (IsNormalRoadTile(tile)) {
			RoadBits rb = GetRoadBits(tile, RoadTramType::Tram);
			switch (rb.base()) {
				case RoadBits{RoadBit::NW}.base(): return DiagDirection::NW;
				case RoadBits{RoadBit::SW}.base(): return DiagDirection::SW;
				case RoadBits{RoadBit::SE}.base(): return DiagDirection::SE;
				case RoadBits{RoadBit::NE}.base(): return DiagDirection::NE;
				default: break;
			}
		}
		return DiagDirection::Invalid;
	}

	/**
	 * Main follower routine. Tries to follow the given track direction
	 * onto the next tile (\c new_tile), while updating the internal state.
	 * @param old_tile The previous tile.
	 * @param old_td The track direction on the previous tile.
	 * @return \c true iff there are one or more tracks to follow on the next tile (\c new_tile).
	 */
	inline bool Follow(MapLocation old, Trackdir old_td) requires Tboth_levels
	{
		this->old_level = old.level;
		return this->FollowFrom(old.tile, old_td);
	}

	/** Follow() on the surface. A follower over both levels takes no bare tile, so that no caller forgets the level. */
	inline bool Follow(TileIndex old_tile, Trackdir old_td) requires (!Tboth_levels)
	{
		return this->FollowFrom(old_tile, old_td);
	}

	/** Whether a level is not the surface; known to the compiler where only the surface is followed. */
	[[debug_inline]] static inline bool IsBelow(MapLevel level) { return Tboth_levels && level != MapLevel::Surface; }

private:
	/** The rail type of the track at a tile of a level. */
	inline RailType GetRailTypeOn(MapLevel level, TileIndex tile) const
	{
		return IsBelow(level) ? GetRailTypeAt({level, tile}) : GetTileRailType(tile);
	}

	inline bool FollowFrom(TileIndex old_tile, Trackdir old_td)
	{
		if constexpr (Tboth_levels) {
			this->new_level = MapLevel::Surface;
		} else if constexpr (Ttr_type_ == TransportType::Rail) {
			this->at_mouth = false;
		}
		this->old_tile = old_tile;
		this->old_td = old_td;
		this->err = ErrorCode::None;

		assert([&]() {
			if (this->IsTram() && this->GetSingleTramBit(this->old_tile) != DiagDirection::Invalid) return true; // Skip the check for single tram bits
			const RoadTramType sub_mode = (IsRoadTT() && this->veh != nullptr) ? (this->IsTram() ? RoadTramType::Tram : RoadTramType::Road) : RoadTramType::Invalid;
			const TrackdirBits old_tile_valid_dirs = IsBelow(this->old_level) ? GetRailTrackStatus({this->old_level, this->old_tile}).trackdirs : GetTileTrackStatus(this->old_tile, TT(), sub_mode).trackdirs;
			return old_tile_valid_dirs.Any(TrackdirToTrackdirBits(this->old_td));
		}());

		this->exitdir = TrackdirToExitdir(this->old_td);
		if (!IsBelow(this->old_level) && this->ForcedReverse()) return true;
		if (!this->CanExitOldTile()) return false;
		this->FollowTileExit();
		if (!this->QueryNewTileTrackStatus()) {
			if constexpr (!Tboth_levels && Ttr_type_ == TransportType::Rail) this->NoteMouth();
			return TryReverse();
		}
		this->new_td_bits &= DiagdirReachesTrackdirs(this->exitdir);
		if (this->new_td_bits.None() || !this->CanEnterNewTile()) {
			/* In case we can't enter the next tile, but are
			 * a normal road vehicle, then we can actually
			 * try to reverse as this is the end of the road.
			 * Trams can only turn on the appropriate bits in
			 * which case reaching this would mean a dead end
			 * near a building and in that case there would
			 * a "false" QueryNewTileTrackStatus result and
			 * as such reversing is already tried. The fact
			 * that function failed can have to do with a
			 * missing road bit, or inability to connect the
			 * different bits due to slopes. */
			if (IsRoadTT() && !this->IsTram() && this->TryReverse()) return true;

			/* CanEnterNewTile already set a reason.
			 * Do NOT overwrite it (important for example for ErrorCode::RailRoadType).
			 * Only set a reason if CanEnterNewTile was not called */
			if (this->new_td_bits.None()) this->err = ErrorCode::NoWay;

			return false;
		}
		if ((!IsRailTT() && !Allow90degTurns()) || (IsRailTT() && Rail90DegTurnDisallowed(this->GetRailTypeOn(this->old_level, this->old_tile), this->GetRailTypeOn(this->new_level, this->new_tile), !Allow90degTurns()))) {
			this->new_td_bits.Reset(TrackdirCrossesTrackdirs(this->old_td));
			if (this->new_td_bits.None()) {
				this->err = ErrorCode::SharpTurn;
				return false;
			}
		}
		return true;
	}

public:
	/**
	 * Whether the vehicle can use the rail type of the track at a location. A search asks this before it hands over
	 * at a mouth: the note in #at_mouth may come from the cache that all trains share, so it cannot hold the answer.
	 */
	inline bool CanUseRailTypeAt(MapLocation location) const
	{
		return this->railtypes.None() || this->railtypes.Test(GetRailTypeAt(location));
	}

	inline bool MaskReservedTracks()
	{
		if (!DoTrackMasking()) return true;

		if (this->is_station) {
			/* Check skipped station tiles as well. */
			TileIndexDiff diff = TileOffsByDiagDir(this->exitdir);
			for (TileIndex tile = this->new_tile - diff * this->tiles_skipped; tile != this->new_tile; tile += diff) {
				if (IsBelow(this->new_level) ? HasPlatformReservationAt({this->new_level, tile}) : HasStationReservation(tile)) {
					this->new_td_bits.Reset();
					this->err = ErrorCode::Reserved;
					return false;
				}
			}
		}

		TrackBits reserved = IsBelow(this->new_level) ? GetReservedTrackbits(MapLocation{this->new_level, this->new_tile}) : GetReservedTrackbits(this->new_tile);
		/* Mask already reserved trackdirs. */
		this->new_td_bits.Reset(TrackBitsToTrackdirBits(reserved));
		/* Mask out all trackdirs that conflict with the reservation. */
		for (Track t : TrackdirBitsToTrackBits(this->new_td_bits)) {
			if (TracksOverlap(reserved | t)) this->new_td_bits.Reset(TrackToTrackdirBits(t));
		}
		if (this->new_td_bits.None()) {
			this->err = ErrorCode::Reserved;
			return false;
		}
		return true;
	}

protected:
	/** Follow the exitdir from old_tile and fill new_tile and tiles_skipped */
	inline void FollowTileExit()
	{
		this->is_station = false;
		this->is_bridge = false;
		this->is_tunnel = false;
		this->tiles_skipped = 0;

		/* extra handling for tunnels and bridges in our direction */
		if (!IsBelow(this->old_level) && IsTileType(this->old_tile, TileType::TunnelBridge)) {
			DiagDirection enterdir = GetTunnelBridgeDirection(this->old_tile);
			if (enterdir == this->exitdir) {
				/* we are entering the tunnel / bridge */
				if (IsTunnel(this->old_tile)) {
					this->is_tunnel = true;
					this->new_tile = GetOtherTunnelEnd(this->old_tile);
				} else { // IsBridge(old_tile)
					this->is_bridge = true;
					this->new_tile = GetOtherBridgeEnd(this->old_tile);
				}
				this->tiles_skipped = GetTunnelBridgeLength(this->new_tile, this->old_tile);
				return;
			}
			assert(ReverseDiagDir(enterdir) == this->exitdir);
		}

		/* normal or station tile, do one step */
		if constexpr (Tboth_levels) {
			const MapLocation next = RailStep({this->old_level, this->old_tile}, this->exitdir);
			this->new_tile = next.tile;
			this->new_level = next.level;
			if (IsBelow(this->new_level)) {
				/* Underground only rail has stations, and a follower over both levels is one for rail. */
				this->is_station = GetRailStationAt(next) != StationID::Invalid();
				return;
			}
		} else {
			this->new_tile = TileAddByDiagDir(this->old_tile, this->exitdir);
		}

		/* special handling for stations */
		if (IsRailTT() && HasStationTileRail(this->new_tile)) {
			this->is_station = true;
		} else if (IsRoadTT() && IsStationRoadStopTile(this->new_tile)) {
			this->is_station = true;
		}
	}

	/**
	 * Stores track status (available trackdirs) for the new tile into new_td_bits.
	 * @return \c true when at least one trackdir bit exists on the new tile.
	 */
	inline bool QueryNewTileTrackStatus()
	{
		if (IsBelow(this->new_level)) {
			this->new_td_bits = GetRailTrackStatus({this->new_level, this->new_tile}).trackdirs;
		} else if (IsRailTT() && IsPlainRailTile(this->new_tile)) {
			this->new_td_bits = TrackBitsToTrackdirBits(GetTrackBits(this->new_tile));
		} else if (IsRoadTT()) {
			this->new_td_bits = GetTrackdirBitsForRoad(this->new_tile, this->IsTram() ? RoadTramType::Tram : RoadTramType::Road);
		} else {
			this->new_td_bits = GetTileTrackStatus(this->new_tile, TT(), RoadTramType::Invalid).trackdirs;
		}
		return this->new_td_bits.Any();
	}

	/**
	 * Check whether we can leave the old tile.
	 * @return \c true iff we can leave old_tile in exitdir.
	 */
	inline bool CanExitOldTile()
	{
		/* road stop can be left at one direction only unless it's a drive-through stop */
		if (IsRoadTT() && IsBayRoadStopTile(this->old_tile)) {
			DiagDirection exitdir = GetBayRoadStopDir(this->old_tile);
			if (exitdir != this->exitdir) {
				this->err = ErrorCode::NoWay;
				return false;
			}
		}

		/* single tram bits can only be left in one direction */
		if (this->IsTram()) {
			DiagDirection single_tram = GetSingleTramBit(this->old_tile);
			if (single_tram != DiagDirection::Invalid && single_tram != this->exitdir) {
				this->err = ErrorCode::NoWay;
				return false;
			}
		}

		/* road depots can be also left in one direction only */
		if (IsRoadTT() && IsDepotTypeTile(this->old_tile, TT())) {
			DiagDirection exitdir = GetRoadDepotDirection(this->old_tile);
			if (exitdir != this->exitdir) {
				this->err = ErrorCode::NoWay;
				return false;
			}
		}
		return true;
	}

	/**
	 * Checks whether we can enter the next tile.
	 * @return \c true iff we can enter new_tile from exitdir.
	 */
	inline bool CanEnterNewTile()
	{
		if (IsBelow(this->new_level)) {
			if (!this->CanEnterPiece({this->new_level, this->new_tile})) return false;
			if (this->is_station) this->SkipToPlatformEnd(GetRailPlatformLength({this->new_level, this->new_tile}, this->exitdir));
			return true;
		}

		if (IsRoadTT() && IsBayRoadStopTile(this->new_tile)) {
			/* road stop can be entered from one direction only unless it's a drive-through stop */
			DiagDirection exitdir = GetBayRoadStopDir(this->new_tile);
			if (ReverseDiagDir(exitdir) != this->exitdir) {
				this->err = ErrorCode::NoWay;
				return false;
			}
		}

		/* single tram bits can only be entered from one direction */
		if (this->IsTram()) {
			DiagDirection single_tram = this->GetSingleTramBit(this->new_tile);
			if (single_tram != DiagDirection::Invalid && single_tram != ReverseDiagDir(this->exitdir)) {
				this->err = ErrorCode::NoWay;
				return false;
			}
		}

		/* road and rail depots can also be entered from one direction only */
		if (IsRoadTT() && IsDepotTypeTile(this->new_tile, TT())) {
			DiagDirection exitdir = GetRoadDepotDirection(this->new_tile);
			if (ReverseDiagDir(exitdir) != this->exitdir) {
				this->err = ErrorCode::NoWay;
				return false;
			}
			/* don't try to enter other company's depots */
			if (GetTileOwner(this->new_tile) != this->veh_owner) {
				this->err = ErrorCode::Owner;
				return false;
			}
		}
		if (IsRailTT() && IsDepotTypeTile(this->new_tile, TT())) {
			DiagDirection exitdir = GetRailDepotDirection(this->new_tile);
			if (ReverseDiagDir(exitdir) != this->exitdir) {
				this->err = ErrorCode::NoWay;
				return false;
			}
		}

		/* rail transport is possible only on tiles with the same owner as vehicle */
		if (IsRailTT() && GetTileOwner(this->new_tile) != this->veh_owner) {
			/* different owner */
			this->err = ErrorCode::NoWay;
			return false;
		}

		/* rail transport is possible only on compatible rail types */
		if (IsRailTT() && this->railtypes.Any()) {
			RailType rail_type = GetTileRailType(this->new_tile);
			if (!this->railtypes.Test(rail_type)) {
				/* incompatible rail type */
				this->err = ErrorCode::RailRoadType;
				return false;
			}
		}

		/* road transport is possible only on compatible road types */
		if (IsRoadTT()) {
			const RoadVehicle *v = RoadVehicle::From(this->veh);
			RoadType roadtype = GetRoadType(this->new_tile, GetRoadTramType(v->roadtype));
			if (!v->compatible_roadtypes.Test(roadtype)) {
				/* incompatible road type */
				this->err = ErrorCode::RailRoadType;
				return false;
			}
		}

		/* tunnel holes and bridge ramps can be entered only from proper direction */
		if (IsTileType(this->new_tile, TileType::TunnelBridge)) {
			if (IsTunnel(this->new_tile)) {
				if (!this->is_tunnel) {
					DiagDirection tunnel_enterdir = GetTunnelBridgeDirection(this->new_tile);
					if (tunnel_enterdir != this->exitdir) {
						this->err = ErrorCode::NoWay;
						return false;
					}
				}
			} else { // IsBridge(new_tile)
				if (!this->is_bridge) {
					DiagDirection ramp_enderdir = GetTunnelBridgeDirection(this->new_tile);
					if (ramp_enderdir != this->exitdir) {
						this->err = ErrorCode::NoWay;
						return false;
					}
				}
			}
		}

		/* special handling for rail stations - get to the end of platform */
		if (IsRailTT() && this->is_station) {
			/* entered railway station
			 * get platform length */
			uint length = BaseStation::GetByTile(this->new_tile)->GetPlatformLength(this->new_tile, TrackdirToExitdir(this->old_td));
			/* how big step we must do to get to the last platform tile? */
			this->tiles_skipped = length - 1;
			/* move to the platform end */
			TileIndexDiff diff = TileOffsByDiagDir(this->exitdir);
			diff *= this->tiles_skipped;
			this->new_tile = TileAdd(this->new_tile, diff);
			return true;
		}

		return true;
	}

	/**
	 * A platform underground is passed in one step, as one on the surface is.
	 * @param length The tiles of the platform from the one entered on.
	 */
	inline void SkipToPlatformEnd(uint length)
	{
		this->tiles_skipped = length - 1;
		this->new_tile = TileAdd(this->new_tile, TileOffsByDiagDir(this->exitdir) * this->tiles_skipped);
	}

	/** Whether the owner and the rail type of an underground piece let us in; else #err says why not. */
	inline bool CanEnterPiece(MapLocation location)
	{
		if (GetRailOwnerAt(location) != this->veh_owner) {
			this->err = ErrorCode::NoWay;
			return false;
		}
		if (!this->CanUseRailTypeAt(location)) {
			this->err = ErrorCode::RailRoadType;
			return false;
		}
		return true;
	}

	/**
	 * The surface has no track at a mouth, so the surface follower ends there. Note whether track of the company goes on
	 * below. The route search keeps the note with a stretch of track for every train that comes to it, so it says only
	 * what the map says.
	 */
	inline void NoteMouth()
	{
		if (!IsRampMouthTile(this->new_tile) || GetRampMouthDirection(this->new_tile) != this->exitdir) return;
		this->at_mouth = GetRailOwnerAt({MapLevel::Underground, this->new_tile}) == this->veh_owner;
	}

	/**
	 * Are we forced to reverse the vehicle?
	 * @return \c true iff we must reverse (in depots and single tram bits).
	 */
	inline bool ForcedReverse()
	{
		/* rail and road depots cause reversing */
		if (!IsWaterTT() && IsDepotTypeTile(this->old_tile, TT())) {
			DiagDirection exitdir = IsRailTT() ? GetRailDepotDirection(this->old_tile) : GetRoadDepotDirection(this->old_tile);
			if (exitdir != this->exitdir) {
				/* reverse */
				this->new_tile = this->old_tile;
				this->new_td_bits = TrackdirToTrackdirBits(ReverseTrackdir(this->old_td));
				this->exitdir = exitdir;
				this->tiles_skipped = 0;
				this->is_tunnel = false;
				this->is_bridge = false;
				this->is_station = false;
				return true;
			}
		}

		/* Single tram bits and standard road stops cause reversing. */
		if (IsRoadTT() && ((this->IsTram() && GetSingleTramBit(this->old_tile) == ReverseDiagDir(this->exitdir)) ||
				(IsBayRoadStopTile(this->old_tile) && GetBayRoadStopDir(this->old_tile) == ReverseDiagDir(this->exitdir)))) {
			/* reverse */
			this->new_tile = this->old_tile;
			this->new_td_bits = TrackdirToTrackdirBits(ReverseTrackdir(this->old_td));
			this->exitdir = ReverseDiagDir(this->exitdir);
			this->tiles_skipped = 0;
			this->is_tunnel = false;
			this->is_bridge = false;
			this->is_station = false;
			return true;
		}

		return false;
	}

	/**
	 * Try whether we can reverse our road vehicle.
	 * @return \c true iff we successfully reversed at end of road/track.
	 */
	inline bool TryReverse()
	{
		if (IsRoadTT() && !this->IsTram()) {
			/* if we reached the end of road, we can reverse the RV and continue moving */
			this->exitdir = ReverseDiagDir(this->exitdir);
			/* new tile will be the same as old one */
			this->new_tile = this->old_tile;
			/* set new trackdir bits to all reachable trackdirs */
			QueryNewTileTrackStatus();
			this->new_td_bits &= DiagdirReachesTrackdirs(this->exitdir);
			if (this->new_td_bits.Any()) {
				/* we have some trackdirs reachable after reversal */
				return true;
			}
		}
		this->err = ErrorCode::NoWay;
		return false;
	}

public:
	/**
	 * Helper for pathfinders - get min/max speed on the old_tile/old_td.
	 * @param[out] pmin_speed Optional pointer to location to store the minimum speed to.
	 * @return The speed limit.
	 */
	int GetSpeedLimit(int *pmin_speed = nullptr) const
	{
		int min_speed = 0;
		int max_speed = INT_MAX; // no limit

		/* Check for on-bridge speed limit */
		if (!IsWaterTT() && !IsBelow(this->old_level) && IsBridgeTile(this->old_tile)) {
			int spd = GetBridgeSpec(GetBridgeType(this->old_tile))->speed;
			if (IsRoadTT()) spd *= 2;
			max_speed = std::min(max_speed, spd);
		}
		/* Check for speed limit imposed by railtype */
		if (IsRailTT()) {
			uint16_t rail_speed = GetRailTypeInfo(IsBelow(this->old_level) ? GetRailTypeAt({this->old_level, this->old_tile}) : GetRailType(this->old_tile))->max_speed;
			if (rail_speed > 0) max_speed = std::min<int>(max_speed, rail_speed);
		}
		if (IsRoadTT()) {
			/* max_speed is already in roadvehicle units, no need to further modify (divide by 2) */
			uint16_t road_speed = GetRoadTypeInfo(GetRoadType(this->old_tile, GetRoadTramType(RoadVehicle::From(this->veh)->roadtype)))->max_speed;
			if (road_speed > 0) max_speed = std::min<int>(max_speed, road_speed);
		}

		/* if min speed was requested, return it */
		if (pmin_speed != nullptr) *pmin_speed = min_speed;
		return max_speed;
	}
};

typedef CFollowTrackT<TransportType::Water, Ship, true> CFollowTrackWater;
typedef CFollowTrackT<TransportType::Road, RoadVehicle, true> CFollowTrackRoad;
typedef CFollowTrackT<TransportType::Rail, Train, true> CFollowTrackRail;

typedef CFollowTrackT<TransportType::Rail, Train, false> CFollowTrackRailNo90;

typedef CFollowTrackT<TransportType::Rail, Train, true, true> CFollowTrackFreeRail;
typedef CFollowTrackT<TransportType::Rail, Train, false, true> CFollowTrackFreeRailNo90;

/* The same followers over both levels. */
typedef CFollowTrackT<TransportType::Rail, Train, true, false, true> CFollowTrackRailLevels;
typedef CFollowTrackT<TransportType::Rail, Train, false, false, true> CFollowTrackRailLevelsNo90;
typedef CFollowTrackT<TransportType::Rail, Train, true, true, true> CFollowTrackFreeRailLevels;
typedef CFollowTrackT<TransportType::Rail, Train, false, true, true> CFollowTrackFreeRailLevelsNo90;

#endif /* FOLLOW_TRACK_HPP */
