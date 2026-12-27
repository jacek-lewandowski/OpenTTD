/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file signal.cpp Functions related to rail signals updating. */

#include "stdafx.h"
#include "debug.h"
#include "station_map.h"
#include "tunnelbridge_map.h"
#include "vehicle_func.h"
#include "viewport_func.h"
#include "train.h"
#include "company_base.h"
#include "pbs.h"
#include "underground/rail_location.h"
#include "underground/underground_map.h"

#include "table/signal_data.h"

#include "safeguards.h"


/** these are the maximums used for updating signal blocks */
static const uint SIG_TBU_SIZE    =  64; ///< number of signals entering to block
static const uint SIG_TBD_SIZE    = 256; ///< number of intersections - open nodes in current block
static const uint SIG_GLOB_SIZE   = 128; ///< number of open blocks (block can be opened more times until detected)
static const uint SIG_GLOB_UPDATE =  64; ///< how many items need to be in _globset to force update

static_assert(SIG_GLOB_UPDATE <= SIG_GLOB_SIZE);

/** Accessible TrackBits from a given enter direction. */
static constexpr DiagDirectionIndexArray<TrackBits> _enterdir_to_trackbits{
	TRACK_BIT_3WAY_NE,
	TRACK_BIT_3WAY_SE,
	TRACK_BIT_3WAY_SW,
	TRACK_BIT_3WAY_NW,
};

/** Accessible TrackdirBits from a given enter direction. */
static constexpr DiagDirectionIndexArray<TrackdirBits> _enterdir_to_trackdirbits{{{
	{Trackdir::X_SW, Trackdir::Upper_W, Trackdir::Right_S},
	{Trackdir::Y_NW, Trackdir::Lower_W, Trackdir::Right_N},
	{Trackdir::X_NE, Trackdir::Lower_E, Trackdir::Left_N},
	{Trackdir::Y_SE, Trackdir::Upper_E, Trackdir::Left_S},
}}};

/**
 * Set containing 'items' items of 'location and Tdir'
 * No tree structure is used because it would cause
 * slowdowns in most usual cases
 */
template <typename Tdir, uint items>
struct SmallSet {
private:
	uint n = 0; ///< Actual number of units.
	bool overflowed = false; ///< Did we try to overflow the set?
	const std::string_view name; ///< Name, used for debugging purposes...

	/** Element of set */
	struct SSdata {
		MapLocation location;
		Tdir dir;
	} data[items];

public:
	/**
	 * Constructor - just set default values and 'name'
	 * @param name The name of the set.
	 */
	SmallSet(std::string_view name) : name(name) { }

	/** Reset variables to default values */
	void Reset()
	{
		this->n = 0;
		this->overflowed = false;
	}

	/**
	 * Returns value of 'overflowed'
	 * @return did we try to overflow the set?
	 */
	bool Overflowed()
	{
		return this->overflowed;
	}

	/**
	 * Checks for empty set
	 * @return is the set empty?
	 */
	bool IsEmpty()
	{
		return this->n == 0;
	}

	/**
	 * Checks for full set
	 * @return is the set full?
	 */
	bool IsFull()
	{
		return this->n == lengthof(data);
	}

	/**
	 * Reads the number of items
	 * @return current number of items
	 */
	uint Items()
	{
		return this->n;
	}


	/**
	 * Tries to remove first instance of given location and dir
	 * @param location location
	 * @param dir and dir to remove
	 * @return element was found and removed
	 */
	bool Remove(MapLocation location, Tdir dir)
	{
		for (uint i = 0; i < this->n; i++) {
			if (this->data[i].location == location && this->data[i].dir == dir) {
				this->data[i] = this->data[--this->n];
				return true;
			}
		}

		return false;
	}

	/**
	 * Tries to find given location and dir in the set
	 * @param location location
	 * @param dir and dir to find
	 * @return true iff the location & dir element was found
	 */
	bool IsIn(MapLocation location, Tdir dir)
	{
		for (uint i = 0; i < this->n; i++) {
			if (this->data[i].location == location && this->data[i].dir == dir) return true;
		}

		return false;
	}

	/**
	 * Adds location & dir into the set, checks for full set
	 * Sets the 'overflowed' flag if the set was full
	 * @param location location
	 * @param dir and dir to add
	 * @return true iff the item could be added (set wasn't full)
	 */
	bool Add(MapLocation location, Tdir dir)
	{
		if (this->IsFull()) {
			overflowed = true;
			Debug(Facility::Misc, Severity::Critical, "SignalSegment too complex. Set {} is full (maximum {})", name, items);
			return false; // set is full
		}

		this->data[this->n].location = location;
		this->data[this->n].dir = dir;
		this->n++;

		return true;
	}

	/**
	 * Reads the last added element into the set
	 * @param location pointer where the location is written to
	 * @param dir pointer where dir is written to
	 * @return false iff the set was empty
	 */
	bool Get(MapLocation *location, Tdir *dir)
	{
		if (this->n == 0) return false;

		this->n--;
		*location = this->data[this->n].location;
		*dir = this->data[this->n].dir;

		return true;
	}
};

static SmallSet<Trackdir, SIG_TBU_SIZE> _tbuset("_tbuset");         ///< set of signals that will be updated
static SmallSet<DiagDirection, SIG_TBD_SIZE> _tbdset("_tbdset");    ///< set of open nodes in current signal block
static SmallSet<DiagDirection, SIG_GLOB_SIZE> _globset("_globset"); ///< set of places to be updated in following runs


/**
 * Check whether there is a train on rail, not in a depot.
 * @param v The vehicle to check.
 * @return \c true when the vehicle is a train that's not in a depot.
 */
static bool IsTrainAndNotInDepot(const Vehicle *v)
{
	return v->type == VehicleType::Train && Train::From(v)->track != Track::Depot;
}


/**
 * Perform some operations before adding data into Todo set
 * The new and reverse direction is removed from _globset, because we are sure
 * it doesn't need to be checked again
 * Also, remove reverse direction from _tbdset
 * This is the 'core' part so the graph searching won't enter any tile twice
 *
 * @param t1 location we are entering
 * @param d1 direction (tile side) we are entering
 * @param t2 location we are leaving
 * @param d2 direction (tile side) we are leaving
 * @return false iff reverse direction was in Todo set
 */
static inline bool CheckAddToTodoSet(MapLocation t1, DiagDirection d1, MapLocation t2, DiagDirection d2)
{
	_globset.Remove(t1, d1); // it can be in Global but not in Todo
	_globset.Remove(t2, d2); // remove in all cases

	assert(!_tbdset.IsIn(t1, d1)); // it really shouldn't be there already

	return !_tbdset.Remove(t2, d2);
}


/**
 * Perform some operations before adding data into Todo set
 * The new and reverse direction is removed from Global set, because we are sure
 * it doesn't need to be checked again
 * Also, remove reverse direction from Todo set
 * This is the 'core' part so the graph searching won't enter any tile twice
 *
 * @param t1 location we are entering
 * @param d1 direction (tile side) we are entering
 * @param t2 location we are leaving
 * @param d2 direction (tile side) we are leaving
 * @return false iff the Todo buffer would be overrun
 */
static inline bool MaybeAddToTodoSet(MapLocation t1, DiagDirection d1, MapLocation t2, DiagDirection d2)
{
	if (!CheckAddToTodoSet(t1, d1, t2, d2)) return true;

	return _tbdset.Add(t1, d1);
}


/** Current signal block state flags */
enum class SigFlag : uint8_t {
	Train, ///< train found in segment
	Exit, ///< exitsignal found
	MultiExit, ///< two or more exits found
	Green, ///< green exitsignal found
	MultiGreen, ///< two or more green exits found
	Full, ///< some of buffers was full, do not continue
	Pbs, ///< pbs signal found
	Split, ///< track merge/split found
	Enter, ///< signal entering the block found
	MultiEnter, ///< two or more signals entering the block found
};

/** Bitset of \c SigFlag elements. */
using SigFlags = EnumBitSet<SigFlag, uint16_t>;

static bool IsPresignalEntryType(SignalType type)
{
	return type == SignalType::Entry || type == SignalType::Combo;
}

static bool IsPresignalExitType(SignalType type)
{
	return type == SignalType::Exit || type == SignalType::Combo;
}


/**
 * Search the plain track of a location, on either level: look for a train, note its signals and, where it has none,
 * add the locations its track leads on to.
 *
 * @param location The location, with track of the owner asked about.
 * @param enterdir Side of the tile the block is entered from.
 * @param tracks All track of the location.
 * @param has_signals Whether the location has any signal.
 * @param flags Info about the segment, added to.
 * @return false iff some buffer was full
 */
static bool ExploreTrack(MapLocation location, DiagDirection enterdir, TrackBits tracks, bool has_signals, SigFlags &flags)
{
	assert(IsValidDiagDirection(enterdir));
	TrackBits tracks_masked = tracks & _enterdir_to_trackbits[enterdir]; // only accessible trackbits

	if (tracks == TRACK_BIT_HORZ || tracks == TRACK_BIT_VERT) { // there is exactly one accessible track, no need to check
		tracks = tracks_masked;
		/* If no train detected yet, and there is not no train -> there is a train -> set the flag */
		if (!flags.Test(SigFlag::Train) && EnsureNoTrainOnTrackBits(location, tracks).Failed()) flags. Set(SigFlag::Train);
	} else {
		if (tracks_masked.None()) return true; // no accessible track
		if (!flags.Test(SigFlag::Train) && HasVehicleOnTile(location, IsTrainAndNotInDepot)) flags.Set(SigFlag::Train);
	}

	/* Is this a track merge or split? */
	if (tracks.Count() > 1) flags.Set(SigFlag::Split);

	if (has_signals) { // there is exactly one track - not zero, because there is exit from this tile
		const Track track = TrackBitsToTrack(tracks_masked); // mask TRACK_BIT_X and Y too
		const Trackdir trackdir = (TrackBitsToTrackdirBits(tracks) & _enterdir_to_trackdirbits[enterdir]).GetNthSetBit(0).value();
		const Trackdir reversedir = ReverseTrackdir(trackdir);
		const bool along = HasSignalOnTrackdirAt(location, trackdir);
		const bool against = HasSignalOnTrackdirAt(location, reversedir);
		if (along || against) { // now check whole track, not trackdir
			const SignalType sig = GetSignalTypeAt(location, track);
			/* add (location, reversetrackdir) to 'to-be-updated' set when there is
			 * ANY conventional signal in REVERSE direction
			 * (if it is a presignal EXIT and it changes, it will be added to 'to-be-done' set later) */
			if (against) {
				if (IsPbsSignal(sig)) flags.Set(SigFlag::Pbs);
				if (flags.Test(SigFlag::Enter)) flags.Set(SigFlag::MultiEnter);
				flags.Set(SigFlag::Enter);

				if (!_tbuset.Add(location, reversedir)) return false;
			}
			/* A signal that is not one way can be passed from behind. */
			if (along && sig == SignalType::Path) flags.Set(SigFlag::Pbs);

			/* if it is a presignal EXIT in OUR direction and we haven't found 2 green exits yes, do special check */
			if (!flags.Test(SigFlag::MultiGreen) && along && IsPresignalExitType(sig)) { // found presignal exit
				if (flags.Test(SigFlag::Exit)) flags.Set(SigFlag::MultiExit); // found two (or more) exits
				flags.Set(SigFlag::Exit); // found at least one exit - allow for compiler optimizations
				if (GetSignalStateAt(location, trackdir) == SignalState::Green) { // found green presignal exit
					if (flags.Test(SigFlag::Green)) flags.Set(SigFlag::MultiGreen);
					flags.Set(SigFlag::Green);
				}
			}

			return true;
		}
	}

	for (DiagDirection dir : EnumRange(DiagDirection::End)) { // test all possible exit directions
		if (dir != enterdir && tracks.Any(_enterdir_to_trackbits[dir])) { // any accessible track?
			if (!MaybeAddToTodoSet(RailStep(location, dir), ReverseDiagDir(dir), location, dir)) return false;
		}
	}

	return true;
}


/**
 * Search signal block
 *
 * @param owner owner whose signals we are updating
 * @return SigFlags
 */
static SigFlags ExploreSegment(Owner owner)
{
	SigFlags flags{};

	MapLocation location{MapLevel::Surface, INVALID_TILE}; // Stop GCC from complaining about a possibly uninitialized variable (issue #8280).
	DiagDirection enterdir = DiagDirection::Invalid;

	while (_tbdset.Get(&location, &enterdir)) { // location and enterdir are initialized here, unless I'm mistaken.
		if (location.level != MapLevel::Surface) { // below there is only plain track
			const UndergroundPiece *piece = GetUndergroundPiece(location);
			if (piece == nullptr || piece->rail.tracks.None() || piece->rail.owner != owner) continue;
			if (!ExploreTrack(location, enterdir, piece->rail.tracks, piece->rail.signals.Any(), flags)) return flags | SigFlag::Full;
			continue;
		}

		TileIndex tile = location.tile;
		const TileIndex oldtile = tile; // tile we are leaving
		DiagDirection exitdir = enterdir == DiagDirection::Invalid ? DiagDirection::Invalid : ReverseDiagDir(enterdir); // expected new exit direction (for straight line)
		MapLocation next{MapLevel::Surface, INVALID_TILE}; // where the block goes on

		switch (GetTileType(tile)) {
			case TileType::Railway: {
				if (GetTileOwner(tile) != owner) continue; // do not propagate signals on others' tiles (remove for tracksharing)

				if (IsRailDepot(tile)) {
					if (enterdir == DiagDirection::Invalid) { // from 'inside' - train just entered or left the depot
						if (!flags.Test(SigFlag::Train) && HasVehicleOnTile(OnSurface(tile), IsTrainAndNotInDepot)) flags.Set(SigFlag::Train);
						exitdir = GetRailDepotDirection(tile);
						next = RailStep(location, exitdir);
						enterdir = ReverseDiagDir(exitdir);
						break;
					} else if (enterdir == GetRailDepotDirection(tile)) { // entered a depot
						if (!flags.Test(SigFlag::Train) && HasVehicleOnTile(OnSurface(tile), IsTrainAndNotInDepot)) flags.Set(SigFlag::Train);
						continue;
					} else {
						continue;
					}
				}

				if (!ExploreTrack(location, enterdir, GetTrackBits(tile), HasSignals(tile), flags)) return flags | SigFlag::Full;
				continue; // continue the while() loop
				}

			case TileType::Station:
				if (!HasStationRail(tile)) continue;
				if (GetTileOwner(tile) != owner) continue;
				if (DiagDirToAxis(enterdir) != GetRailStationAxis(tile)) continue; // different axis
				if (IsStationTileBlocked(tile)) continue; // 'eye-candy' station tile

				if (!flags.Test(SigFlag::Train) && HasVehicleOnTile(OnSurface(tile), IsTrainAndNotInDepot)) flags.Set(SigFlag::Train);
				next = RailStep(location, exitdir);
				break;

			case TileType::Road:
				if (!IsLevelCrossing(tile)) continue;
				if (GetTileOwner(tile) != owner) continue;
				if (DiagDirToAxis(enterdir) == GetCrossingRoadAxis(tile)) continue; // different axis

				if (!flags.Test(SigFlag::Train) && HasVehicleOnTile(OnSurface(tile), IsTrainAndNotInDepot)) flags.Set(SigFlag::Train);
				next = RailStep(location, exitdir);
				break;

			case TileType::TunnelBridge: {
				if (GetTileOwner(tile) != owner) continue;
				if (GetTunnelBridgeTransportType(tile) != TransportType::Rail) continue;
				DiagDirection dir = GetTunnelBridgeDirection(tile);

				if (enterdir == DiagDirection::Invalid) { // incoming from the wormhole
					if (!flags.Test(SigFlag::Train) && HasVehicleOnTile(OnSurface(tile), IsTrainAndNotInDepot)) flags.Set(SigFlag::Train);
					enterdir = dir;
					exitdir = ReverseDiagDir(dir);
					next = RailStep(location, exitdir); // just skip to next tile
				} else { // NOT incoming from the wormhole!
					if (ReverseDiagDir(enterdir) != dir) continue;
					if (!flags.Test(SigFlag::Train) && HasVehicleOnTile(OnSurface(tile), IsTrainAndNotInDepot)) flags.Set(SigFlag::Train);
					next = OnSurface(GetOtherTunnelBridgeEnd(tile)); // just skip to exit tile
					enterdir = DiagDirection::Invalid;
					exitdir = DiagDirection::Invalid;
				}
				}
				break;

			default:
				continue; // continue the while() loop
		}

		if (!MaybeAddToTodoSet(next, enterdir, OnSurface(oldtile), exitdir)) return flags | SigFlag::Full;
	}

	return flags;
}


/**
 * Update signals around segment in _tbuset
 *
 * @param flags info about segment
 */
static void UpdateSignalsAroundSegment(SigFlags flags)
{
	MapLocation location{MapLevel::Surface, INVALID_TILE}; // Stop GCC from complaining about a possibly uninitialized variable (issue #8280).
	Trackdir trackdir = Trackdir::Invalid;

	while (_tbuset.Get(&location, &trackdir)) {
		assert(HasSignalOnTrackdirAt(location, trackdir));

		Track track = TrackdirToTrack(trackdir);
		SignalType sig = GetSignalTypeAt(location, track);
		SignalState newstate = SignalState::Green;

		/* Signal state of reserved path signals is handled by the reserve/unreserve process. */
		if (IsPbsSignal(sig) && GetReservedTrackbits(location).Test(track)) continue;

		/* determine whether the new state is red */
		if (flags.Test(SigFlag::Train)) {
			/* train in the segment */
			newstate = SignalState::Red;
		} else if (IsPbsSignal(sig) && flags.Any({SigFlag::Split, SigFlag::MultiEnter})) {
			/* Turn path signals red if the segment has a junction or more than one way in. */
			newstate = SignalState::Red;
		} else {
			/* is it a bidir combo? - then do not count its other signal direction as exit */
			if (sig == SignalType::Combo && HasSignalOnTrackdirAt(location, ReverseTrackdir(trackdir))) {
				/* at least one more exit */
				if (flags.Test(SigFlag::MultiExit) &&
						/* no green exit */
						(!flags.Test(SigFlag::Green) ||
						/* only one green exit, and it is this one - so all other exits are red */
						(!flags.Test(SigFlag::MultiGreen) && GetSignalStateAt(location, ReverseTrackdir(trackdir)) == SignalState::Green))) {
					newstate = SignalState::Red;
				}
			} else { // entry, at least one exit, no green exit
				if (IsPresignalEntryType(sig) && flags.Test(SigFlag::Exit) && !flags.Test(SigFlag::Green)) newstate = SignalState::Red;
			}
		}

		/* only when the state changes */
		if (newstate != GetSignalStateAt(location, trackdir)) {
			if (IsPresignalExitType(sig)) {
				/* for pre-signal exits, add block to the global set */
				DiagDirection exitdir = TrackdirToExitdir(ReverseTrackdir(trackdir));
				_globset.Add(location, exitdir); // do not check for full global set, first update all signals
			}
			SetSignalStateAt(location, trackdir, newstate);
			MarkTileDirtyByTile(location.tile);
		}
	}

}


/** Reset all sets after one set overflowed */
static inline void ResetSets()
{
	_tbuset.Reset();
	_tbdset.Reset();
	_globset.Reset();
}


/**
 * Updates blocks in _globset buffer
 *
 * @param owner company whose signals we are updating
 * @return state of the first block from _globset
 * @pre Company::IsValidID(owner)
 */
static SigSegState UpdateSignalsInBuffer(Owner owner)
{
	assert(Company::IsValidID(owner));

	bool first = true;  // first block?
	SigSegState state = SigSegState::Free; // value to return

	MapLocation location{MapLevel::Surface, INVALID_TILE}; // Stop GCC from complaining about a possibly uninitialized variable (issue #8280).
	DiagDirection dir = DiagDirection::Invalid;

	while (_globset.Get(&location, &dir)) {
		assert(_tbuset.IsEmpty());
		assert(_tbdset.IsEmpty());

		/* After updating signal, data stored are always TileType::Railway with signals.
		 * Other situations happen when data are from outside functions -
		 * modification of railbits (including both rail building and removal),
		 * train entering/leaving block, train leaving depot...
		 */
		/* Below there is only track, so a location there is taken for plain rail. */
		const bool above = location.level == MapLevel::Surface;
		const TileIndex tile = location.tile;
		switch (above ? GetTileType(tile) : TileType::Railway) {
			case TileType::TunnelBridge:
				/* 'optimization assert' - do not try to update signals when it is not needed */
				assert(GetTunnelBridgeTransportType(tile) == TransportType::Rail);
				assert(dir == DiagDirection::Invalid || dir == ReverseDiagDir(GetTunnelBridgeDirection(tile)));
				_tbdset.Add(location, DiagDirection::Invalid);  // we can safely start from wormhole centre
				_tbdset.Add(OnSurface(GetOtherTunnelBridgeEnd(tile)), DiagDirection::Invalid);
				break;

			case TileType::Railway:
				if (above && IsRailDepot(tile)) {
					/* 'optimization assert' do not try to update signals in other cases */
					assert(dir == DiagDirection::Invalid || dir == GetRailDepotDirection(tile));
					_tbdset.Add(location, DiagDirection::Invalid); // start from depot inside
					break;
				}
				[[fallthrough]];

			case TileType::Station:
			case TileType::Road:
				if (TrackdirBitsToTrackBits(GetRailTrackStatus(location).trackdirs).Any(_enterdir_to_trackbits[dir])) {
					/* only add to set when there is some 'interesting' track */
					_tbdset.Add(location, dir);
					_tbdset.Add(RailStep(location, dir), ReverseDiagDir(dir));
					break;
				}
				[[fallthrough]];

			default:
				/* jump to next tile */
				location = RailStep(location, dir);
				dir = ReverseDiagDir(dir);
				if (TrackdirBitsToTrackBits(GetRailTrackStatus(location).trackdirs).Any(_enterdir_to_trackbits[dir])) {
					_tbdset.Add(location, dir);
					break;
				}
				/* happens when removing a rail that wasn't connected at one or both sides */
				continue; // continue the while() loop
		}

		assert(!_tbdset.Overflowed()); // it really shouldn't overflow by these one or two items
		assert(!_tbdset.IsEmpty()); // it wouldn't hurt anyone, but shouldn't happen too

		SigFlags flags = ExploreSegment(owner);

		if (first) {
			first = false;
			/* SigSegState::Free is set by default */
			if (flags.Test(SigFlag::Pbs)) {
				state = SigSegState::Path;
			} else if (flags.Test(SigFlag::Train) || (flags.Test(SigFlag::Exit) && !flags.Test(SigFlag::Green)) || flags.Test(SigFlag::Full)) {
				state = SigSegState::Full;
			}
		}

		/* do not do anything when some buffer was full */
		if (flags.Test(SigFlag::Full)) {
			ResetSets(); // free all sets
			break;
		}

		UpdateSignalsAroundSegment(flags);
	}

	return state;
}


static Owner _last_owner = INVALID_OWNER; ///< last owner whose track was put into _globset


/**
 * Update signals in buffer
 * Called from 'outside'
 */
void UpdateSignalsInBuffer()
{
	if (!_globset.IsEmpty()) {
		UpdateSignalsInBuffer(_last_owner);
		_last_owner = INVALID_OWNER; // invalidate
	}
}


/**
 * Add track to signal update buffer
 *
 * @param location location where we start
 * @param track track at which ends we will update signals
 * @param owner owner whose signals we will update
 */
void AddTrackToSignalBuffer(MapLocation location, Track track, Owner owner)
{
	static const DiagDirection _search_dir_1[] = {
		DiagDirection::NE, DiagDirection::SE, DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::SE
	};
	static const DiagDirection _search_dir_2[] = {
		DiagDirection::SW, DiagDirection::NW, DiagDirection::NW, DiagDirection::SW, DiagDirection::NW, DiagDirection::NE
	};

	/* do not allow signal updates for two companies in one run */
	assert(_globset.IsEmpty() || owner == _last_owner);

	_last_owner = owner;

	_globset.Add(location, _search_dir_1[to_underlying(track)]);
	_globset.Add(location, _search_dir_2[to_underlying(track)]);

	if (_globset.Items() >= SIG_GLOB_UPDATE) {
		/* too many items, force update */
		UpdateSignalsInBuffer(_last_owner);
		_last_owner = INVALID_OWNER;
	}
}


/**
 * Add side of tile to signal update buffer
 *
 * @param location location where we start
 * @param side side of tile
 * @param owner owner whose signals we will update
 */
void AddSideToSignalBuffer(MapLocation location, DiagDirection side, Owner owner)
{
	/* do not allow signal updates for two companies in one run */
	assert(_globset.IsEmpty() || owner == _last_owner);

	_last_owner = owner;

	_globset.Add(location, side);

	if (_globset.Items() >= SIG_GLOB_UPDATE) {
		/* too many items, force update */
		UpdateSignalsInBuffer(_last_owner);
		_last_owner = INVALID_OWNER;
	}
}

/**
 * Update signals, starting at one side of a tile
 * Will check tile next to this at opposite side too
 *
 * @see UpdateSignalsInBuffer()
 * @param location location where we start
 * @param side side of tile
 * @param owner owner whose signals we will update
 * @return the state of the signal segment
 */
SigSegState UpdateSignalsOnSegment(MapLocation location, DiagDirection side, Owner owner)
{
	assert(_globset.IsEmpty());
	_globset.Add(location, side);

	return UpdateSignalsInBuffer(owner);
}


/**
 * Update signals at segments that are at both ends of
 * given (existent or non-existent) track
 *
 * @see UpdateSignalsInBuffer()
 * @param location location where we start
 * @param track track at which ends we will update signals
 * @param owner owner whose signals we will update
 */
void SetSignalsOnBothDir(MapLocation location, Track track, Owner owner)
{
	assert(_globset.IsEmpty());

	AddTrackToSignalBuffer(location, track, owner);
	UpdateSignalsInBuffer(owner);
}
