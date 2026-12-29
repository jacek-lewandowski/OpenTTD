/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_signal_cmd.cpp Building and removing underground signals, on the plane and on ramps.
 *
 * The commands take what their surface twins take and behave as they do. In particular the signals of a track are
 * worked on as the same bits that surface rail keeps (SignalOnTrack), so that sides cycle and copy alike.
 */

#include "../stdafx.h"
#include "underground_cmd.h"
#include "rail_location.h"
#include "ramp_mouth_map.h"
#include "underground_company.h"
#include "underground_map.h"
#include "underground_ramp.h"
#include "../command_func.h"
#include "../company_base.h"
#include "../company_func.h"
#include "../economy_func.h"
#include "../pbs.h"
#include "../rail_cmd.h"
#include "../rail_map.h"
#include "../signal_func.h"
#include "../track_func.h"
#include "../train.h"
#include "../vehicle_base.h"
#include "../viewport_func.h"
#include "../core/container_func.hpp"

#include "../table/strings.h"

#include "../safeguards.h"

static SignalType GetTypeOfSignals(const UndergroundRail &rail, Track track)
{
	return static_cast<SignalType>(GB(rail.signal_types, to_underlying(track) * 3, 3));
}

static SignalVariant GetVariantOfSignals(const UndergroundRail &rail, Track track)
{
	return rail.semaphores.Test(track) ? SignalVariant::Semaphore : SignalVariant::Electric;
}

/**
 * Give a track of a piece its signals. Block signals and presignals show green and path signals red, as new
 * signals on the surface do while nothing is reserved; without signals the track keeps nothing of them.
 */
static void SetSignals(UndergroundRail &rail, Track track, uint8_t present, SignalType type, SignalVariant variant)
{
	for (Trackdir trackdir : TrackToTrackdirBits(track)) {
		const bool signal = (present & SignalAlongTrackdir(trackdir)) != 0;
		rail.signals.Set(trackdir, signal);
		rail.green.Set(trackdir, signal && !IsPbsSignal(type));
	}
	SB(rail.signal_types, to_underlying(track) * 3, 3, present == 0 ? 0 : to_underlying(type));
	rail.semaphores.Set(track, present != 0 && variant == SignalVariant::Semaphore);
}

/** The piece below a tile that has this track and can carry signals, which a platform cannot, or \c nullptr. */
static const UndergroundPiece *GetPieceWithTrack(TileIndex tile, Track track)
{
	const UndergroundPiece *piece = GetUndergroundPiece({MapLevel::Underground, tile});
	return piece == nullptr || piece->kind == UndergroundKind::Platform || !piece->rail.tracks.Test(track) ? nullptr : piece;
}

/** Cycle the side of the signals as CycleSignalSide does on the surface: both, one, the other. */
static uint8_t CycleSide(uint8_t present, Track track, SignalType type)
{
	const uint8_t pos = (track == Track::Lower || track == Track::Right) ? 0 : 2;
	uint8_t sig = GB(present, pos, 2);
	if (--sig == 0) sig = IsPbsSignal(type) ? 2 : 3;
	SB(present, pos, 2, sig);
	return present;
}

/** Path signals face one way; of two signals on a track the first goes, as on the surface. */
static uint8_t KeepOneWayForPath(uint8_t present, Track track, SignalType type)
{
	if (IsPbsSignal(type) && (present & SignalOnTrack(track)) == SignalOnTrack(track)) return KillFirstBit(SignalOnTrack(track));
	return present;
}

/**
 * Build, cycle or convert signals underground; the underground twin of CmdBuildSingleSignal.
 * Refused while a train is on the track or has a path reserved through it, and in the mouth of a ramp.
 */
CommandCost CmdBuildUndergroundSignal(DoCommandFlags flags, TileIndex tile, Track track, SignalType sigtype, SignalVariant sigvar, bool convert_signal, bool skip_existing_signals, bool ctrl_pressed, SignalType cycle_start, SignalType cycle_stop, uint8_t num_dir_cycle, uint8_t signals_copy)
{
	if (!Company::IsValidID(_current_company) || !IsValidTrack(track) || !IsValidTile(tile)) return CMD_ERROR;
	if (sigtype >= SignalType::End || sigvar >= SignalVariant::End) return CMD_ERROR;
	if (cycle_start > cycle_stop || cycle_stop >= SignalType::End) return CMD_ERROR;

	if (ctrl_pressed) sigvar = (sigvar == SignalVariant::Electric ? SignalVariant::Semaphore : SignalVariant::Electric);

	const UndergroundPiece *piece = GetPieceWithTrack(tile, track);
	if (piece == nullptr) return CommandCost(STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	/* Protect against invalid signal copying */
	if (signals_copy != 0 && (signals_copy & SignalOnTrack(track)) == 0) return CMD_ERROR;

	CommandCost ret = CheckOwnership(piece->rail.owner);
	if (ret.Failed()) return ret;

	if (TracksOverlap(piece->rail.tracks)) return CommandCost(STR_ERROR_NO_SUITABLE_RAILROAD_TRACK);
	/* A train must not have to stop where it is half underground. */
	if (piece->kind == UndergroundKind::Ramp && IsRampMouthTile(tile)) return CommandCost(STR_ERROR_NO_SUITABLE_RAILROAD_TRACK);

	const uint8_t old_present = GetSignalBits(track, piece->rail.signals);
	const bool has_signal = old_present != 0;

	/* In case we don't want to change an existing signal, return without error. */
	if (skip_existing_signals && has_signal) return CommandCost();

	/* you can not convert a signal if no signal is on track */
	if (convert_signal && !has_signal) return CommandCost(STR_ERROR_THERE_ARE_NO_SIGNALS);

	ret = EnsureUndergroundTrackFree(tile);
	if (ret.Failed()) return ret;

	CommandCost cost;
	if (!has_signal) {
		cost = CommandCost(ExpensesType::Construction, _price[Price::BuildSignals]);
	} else if (signals_copy != 0 && sigvar != GetVariantOfSignals(piece->rail, track)) {
		cost = CommandCost(ExpensesType::Construction, _price[Price::BuildSignals] + _price[Price::ClearSignals]);
	} else if (signals_copy == 0 && convert_signal && (ctrl_pressed || GetVariantOfSignals(piece->rail, track) != sigvar)) {
		/* It costs money to change between lights and semaphores; type and direction changes are free. */
		cost = CommandCost(ExpensesType::Construction, _price[Price::BuildSignals] + _price[Price::ClearSignals]);
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		uint8_t present = old_present;
		SignalType type = has_signal ? GetTypeOfSignals(piece->rail, track) : sigtype;
		SignalVariant variant = has_signal ? GetVariantOfSignals(piece->rail, track) : sigvar;

		if (signals_copy != 0) {
			/* A drag copies the sides of its first signal. */
			present = signals_copy & SignalOnTrack(track);
			type = sigtype;
			variant = sigvar;
		} else if (!has_signal) {
			present = IsPbsSignal(type) ? KillFirstBit(SignalOnTrack(track)) : SignalOnTrack(track);
			while (num_dir_cycle-- > 0) present = CycleSide(present, track, type);
		} else if (convert_signal) {
			if (ctrl_pressed) {
				variant = variant == SignalVariant::Electric ? SignalVariant::Semaphore : SignalVariant::Electric;
			} else {
				type = sigtype;
				variant = sigvar;
				present = KeepOneWayForPath(present, track, type);
			}
		} else if (ctrl_pressed) {
			type = static_cast<SignalType>(to_underlying(type) + 1);
			if (type < cycle_start || type > cycle_stop) type = cycle_start;
			present = KeepOneWayForPath(present, track, type);
		} else {
			present = CycleSide(present, track, type);
		}

		ChangeUndergroundPiece({MapLevel::Underground, tile}, [&](UndergroundPiece &target) {
			target.rail.reservation = {}; // no train holds what is reserved here
			SetSignals(target.rail, track, present, type, variant);
		});
		MarkTileDirtyByTile(tile);
		AddTrackToSignalBuffer({MapLevel::Underground, tile}, track, _current_company);
	}
	return cost;
}

/** The train whose path ends in front of a path signal of this track, or \c nullptr; as CmdRemoveSingleSignal looks. */
static Train *GetTrainEndingAtSignals(MapLocation location, Track track)
{
	if (!IsPbsSignal(GetSignalTypeAt(location, track))) return nullptr;

	for (Trackdir trackdir : TrackToTrackdirBits(track)) {
		/* Only test the active signal side. */
		if (!HasSignalOnTrackdirAt(location, ReverseTrackdir(trackdir))) continue;
		const MapLocation next = RailStep(location, TrackdirToExitdir(trackdir));
		const TrackBits tracks = TrackdirBitsToTrackBits(TrackdirReachesTrackdirs(trackdir));
		if (!HasReservedTracks(next, tracks)) continue;
		Train *train = GetTrainForReservation(next, TrackBitsToTrack(GetReservedTrackbits(next) & tracks));
		if (train != nullptr) return train;
	}
	return nullptr;
}

/**
 * Remove the signals of a track underground.
 * @param flags Operation to perform.
 * @param tile Tile of the piece.
 * @param track Track with the signals.
 * @param[out] trains Gets the train whose path ended in front of them, for ExtendPaths; only when executing.
 * @return The cost, or the reason why not.
 */
CommandCost RemoveUndergroundSignals(DoCommandFlags flags, TileIndex tile, Track track, std::vector<Train *> &trains)
{
	if (!Company::IsValidID(_current_company) || !IsValidTrack(track) || !IsValidTile(tile)) return CMD_ERROR;
	const UndergroundPiece *piece = GetPieceWithTrack(tile, track);
	if (piece == nullptr) return CommandCost(STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	if (GetSignalBits(track, piece->rail.signals) == 0) return CommandCost(STR_ERROR_THERE_ARE_NO_SIGNALS);
	CommandCost ret = CheckOwnership(piece->rail.owner);
	if (ret.Failed()) return ret;
	ret = EnsureUndergroundTrackFree(tile);
	if (ret.Failed()) return ret;

	if (flags.Test(DoCommandFlag::Execute)) {
		/* Looked for while the signals still say where a path may end. */
		Train *train = GetTrainEndingAtSignals({MapLevel::Underground, tile}, track);
		if (train != nullptr) include(trains, train);
		ChangeUndergroundPiece({MapLevel::Underground, tile}, [&](UndergroundPiece &target) {
			target.rail.reservation = {}; // no train holds what is reserved here
			SetSignals(target.rail, track, 0, SignalType::Block, SignalVariant::Electric);
		});
		MarkTileDirtyByTile(tile);
		AddTrackToSignalBuffer({MapLevel::Underground, tile}, track, _current_company);
	}
	return CommandCost(ExpensesType::Construction, _price[Price::ClearSignals]);
}

/** Let the trains whose paths ended in front of removed signals reserve further. */
void ExtendPaths(const std::vector<Train *> &trains)
{
	for (Train *train : trains) TryPathReserve(train, false);
}

/** Remove the signals of a track underground; the underground twin of CmdRemoveSingleSignal. */
CommandCost CmdRemoveUndergroundSignal(DoCommandFlags flags, TileIndex tile, Track track)
{
	std::vector<Train *> trains;
	CommandCost cost = RemoveUndergroundSignals(flags, tile, track, trains);
	ExtendPaths(trains);
	return cost;
}

/**
 * The next location signal autofill goes to: along the track, up and down ramps, but never through a mouth, which the
 * tools of the other level serve. It stops at a junction and, when building, at a signal.
 */
static bool AdvanceSignalAutoFill(TileIndex &tile, Trackdir &trackdir, bool remove)
{
	const MapLocation next = RailStep({MapLevel::Underground, tile}, TrackdirToExitdir(trackdir));
	if (next.level != MapLevel::Underground || !IsValidTile(next.tile)) return false;

	const UndergroundPiece *piece = GetUndergroundPiece(next);
	if (piece == nullptr || TracksOverlap(piece->rail.tracks)) return false;

	TrackdirBits trackdirs = TrackBitsToTrackdirBits(piece->rail.tracks) & TrackdirReachesTrackdirs(trackdir);
	if (trackdirs.None()) return false;
	const Trackdir following = RemoveFirstTrackdir(trackdirs);
	if (trackdirs.Any()) return false;
	if (!remove && GetSignalBits(TrackdirToTrack(following), piece->rail.signals) != 0) return false;

	tile = next.tile;
	trackdir = following;
	return true;
}

/** Build or remove signals along a dragged stretch underground, spaced and copied as CmdSignalTrackHelper does. */
static CommandCost SignalTrackHelper(DoCommandFlags flags, TileIndex tile, TileIndex end_tile, Track track, SignalType sigtype, SignalVariant sigvar, bool mode, bool remove, bool autofill, bool minimise_gaps, int signal_density)
{
	CommandCost total_cost(ExpensesType::Construction);

	if (!IsValidTile(tile) || !IsValidTile(end_tile) || !IsValidTrack(track)) return CMD_ERROR;
	if (signal_density == 0 || signal_density > 20) return CMD_ERROR;
	if (!remove && (sigtype >= SignalType::End || sigvar >= SignalVariant::End)) return CMD_ERROR;

	const UndergroundPiece *first = GetUndergroundPiece({MapLevel::Underground, tile});
	if (first == nullptr || first->rail.tracks.None()) return CommandCost(STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	const TileIndex start_tile = tile;

	/* Interpret signal_density as the logical length of said amount of tiles in X/Y direction. */
	signal_density *= TILE_AXIAL_DISTANCE;

	Trackdir trackdir = TrackToTrackdir(track);
	CommandCost ret = ValidateAutoDrag(&trackdir, tile, end_tile);
	if (ret.Failed()) return ret;

	track = TrackdirToTrack(trackdir); // trackdir might have changed, keep track in sync
	const Trackdir start_trackdir = trackdir;

	/* Must start on a valid track to be able to avoid loops */
	if (!first->rail.tracks.Test(track)) return CMD_ERROR;

	uint8_t signals = GetSignalBits(track, first->rail.signals);
	/* copy the signal-style of the first rail-piece if existing */
	if (signals != 0) {
		sigvar = GetVariantOfSignals(first->rail, track);
		sigtype = GetTypeOfSignals(first->rail, track);
		/* Don't but copy entry or exit-signal type */
		if (sigtype == SignalType::Entry || sigtype == SignalType::Exit) sigtype = SignalType::Block;
	} else { // no signals exist, drag a two-way signal stretch
		signals = IsPbsSignal(sigtype) ? SignalAlongTrackdir(trackdir) : SignalOnTrack(track);
	}

	uint8_t signal_dir = 0;
	if (signals & SignalAlongTrackdir(trackdir))   SetBit(signal_dir, 0);
	if (signals & SignalAgainstTrackdir(trackdir)) SetBit(signal_dir, 1);

	int signal_ctr = 0;
	int last_used_ctr = -signal_density; // to force signal at first tile
	int last_suitable_ctr = 0;
	TileIndex last_suitable_tile = INVALID_TILE;
	Trackdir last_suitable_trackdir = Trackdir::Invalid;
	CommandCost last_error = CMD_ERROR;
	bool had_success = false;
	std::vector<Train *> trains; // of the paths to extend when all signals are gone
	auto build_signal = [&](TileIndex at, Trackdir td, bool test_only) {
		/* Pick the correct orientation for the track direction */
		uint8_t sides = 0;
		if (HasBit(signal_dir, 0)) sides |= SignalAlongTrackdir(td);
		if (HasBit(signal_dir, 1)) sides |= SignalAgainstTrackdir(td);

		DoCommandFlags do_flags = test_only ? DoCommandFlags{flags}.Reset(DoCommandFlag::Execute) : flags;
		CommandCost result = remove ? RemoveUndergroundSignals(do_flags, at, TrackdirToTrack(td), trains) :
				Command<Commands::BuildUndergroundSignal>::Do(do_flags, at, TrackdirToTrack(td), sigtype, sigvar, false, signal_ctr == 0, mode, SignalType::Block, SignalType::Block, 0, sides);

		if (test_only) return result.Succeeded();

		if (result.Succeeded()) {
			had_success = true;
			total_cost.AddCost(result.GetCost());
		} else {
			/* The "No railway" error is the least important one. */
			if (result.GetErrorMessage() != STR_ERROR_THERE_IS_NO_RAILROAD_TRACK ||
					last_error.GetErrorMessage() == INVALID_STRING_ID) {
				last_error = result;
			}
		}
		return result.Succeeded();
	};

	for (;;) {
		if (remove) {
			build_signal(tile, trackdir, false);
		} else if (minimise_gaps) {
			if (signal_ctr > last_used_ctr + signal_density && last_suitable_tile != INVALID_TILE) {
				/* We overshot so build a signal in last good location. */
				if (build_signal(last_suitable_tile, last_suitable_trackdir, false)) {
					last_suitable_tile = INVALID_TILE;
					last_used_ctr = last_suitable_ctr;
				}
			}

			if (signal_ctr == last_used_ctr + signal_density) {
				if (build_signal(tile, trackdir, false)) {
					last_used_ctr = signal_ctr;
					last_suitable_tile = INVALID_TILE;
				}
			} else if (build_signal(tile, trackdir, true)) {
				last_suitable_tile = tile;
				last_suitable_ctr = signal_ctr;
				last_suitable_trackdir = trackdir;
			}
		} else if (signal_ctr >= last_used_ctr + signal_density) {
			build_signal(tile, trackdir, false);
			last_used_ctr = signal_ctr;
		}

		if (autofill) {
			signal_ctr += (IsDiagonalTrackdir(trackdir) ? TILE_AXIAL_DISTANCE : TILE_CORNER_DISTANCE);

			if (!AdvanceSignalAutoFill(tile, trackdir, remove)) break;

			/* Prevent possible loops */
			if (tile == start_tile && trackdir == start_trackdir) break;
		} else {
			if (tile == end_tile) break;

			signal_ctr += (IsDiagonalTrackdir(trackdir) ? TILE_AXIAL_DISTANCE : TILE_CORNER_DISTANCE);
			/* toggle railbit for the non-diagonal tracks (|, -- tracks) */

			tile = AddTileIndexDiffCWrap(tile, _trackdelta[trackdir]);
			if (!IsValidTile(tile)) break;
			if (!IsDiagonalTrackdir(trackdir)) trackdir = GetOtherTrackdir(trackdir);
		}
	}

	/* We may end up with the current gap exceeding the signal density so fix that if needed. */
	if (!remove && minimise_gaps && signal_ctr > last_used_ctr + signal_density && last_suitable_tile != INVALID_TILE) {
		build_signal(last_suitable_tile, last_suitable_trackdir, false);
	}
	ExtendPaths(trains);

	return had_success ? total_cost : last_error;
}

/** Build signals on a dragged stretch underground. */
CommandCost CmdBuildUndergroundSignalLong(DoCommandFlags flags, TileIndex tile, TileIndex end_tile, Track track, SignalType sigtype, SignalVariant sigvar, bool mode, bool autofill, bool minimise_gaps, uint8_t signal_density)
{
	return SignalTrackHelper(flags, tile, end_tile, track, sigtype, sigvar, mode, false, autofill, minimise_gaps, signal_density);
}

/** Remove the signals of a dragged stretch underground. */
CommandCost CmdRemoveUndergroundSignalLong(DoCommandFlags flags, TileIndex tile, TileIndex end_tile, Track track, bool autofill)
{
	return SignalTrackHelper(flags, tile, end_tile, track, SignalType::Block, SignalVariant::Electric, false, true, autofill, false, 1);
}
