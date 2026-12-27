/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_rail_cmd.cpp Building, removing and converting underground track. */

#include "../stdafx.h"
#include "underground_cmd.h"
#include "../landscape_cmd.h"
#include "underground_company.h"
#include "underground_ramp.h"
#include "rail_location.h"
#include "underground_station.h"
#include "../command_func.h"
#include "../company_base.h"
#include "../company_func.h"
#include "../pbs.h"
#include "../signal_func.h"
#include "../station_base.h"
#include "../rail.h"
#include "../rail_cmd.h"
#include "../road_func.h"
#include "../settings_type.h"
#include "../tile_map.h"
#include "../tilearea_type.h"
#include "../track_func.h"
#include "../vehicle_func.h"
#include "../viewport_func.h"

#include "../table/strings.h"

#include "../safeguards.h"

namespace {

MapLocation Below(TileIndex tile)
{
	return {MapLevel::Underground, tile};
}

/** The piece at the tile, if it has track. */
const UndergroundPiece *GetUndergroundTrack(TileIndex tile)
{
	const UndergroundPiece *piece = GetUndergroundPiece(Below(tile));
	return piece == nullptr || piece->rail.tracks.None() ? nullptr : piece;
}

bool HasUndergroundRoad(const UndergroundPiece &piece)
{
	return std::ranges::any_of(piece.road, [](const UndergroundRoad &road) { return road.bits.Any(); });
}

/**
 * Whether a train holds a path through the piece below a tile. Reserved track that no train is found for holds
 * nothing up: a game can leave such, and on the surface it does not keep the player from the track. A command drops
 * the reservation of what it changes, so the trains' own paths are followed before track counts as held by none.
 * @param tile The tile.
 * @param tracks The tracks of the piece that are asked about.
 * @return \c true if such a train is found.
 */
bool HasUndergroundPath(TileIndex tile, TrackBits tracks = TRACK_BIT_ALL)
{
	for (Track track : GetReservedTrackbits(Below(tile)) & tracks) {
		/* The second asks every train, so only for track the first finds none for. */
		if (GetTrainForReservation(Below(tile), track) != nullptr || IsOnTrainPath(Below(tile), track)) return true;
	}
	return false;
}

} // namespace

/**
 * Whether what lies below a tile may be taken away or changed: no vehicle is on it and no train has a path through it.
 * A command that then changes the piece drops what is still reserved there.
 * @param tile The tile, with a piece below.
 * @return Success, or that something is in the way.
 */
CommandCost EnsureUndergroundTrackFree(TileIndex tile)
{
	CommandCost ret = EnsureNoVehicleOnGround(Below(tile));
	if (ret.Failed()) return ret;
	return HasUndergroundPath(tile) ? CommandCost(STR_ERROR_TRAIN_IN_THE_WAY) : CommandCost();
}

/** Build one piece of underground track; the underground twin of CmdBuildSingleRail. */
CommandCost CmdBuildUndergroundRail(DoCommandFlags flags, TileIndex tile, RailType railtype, Track track)
{
	if (!Company::IsValidID(_current_company) || !ValParamRailType(railtype) || !IsValidTrack(track) || !IsUndergroundCoordinate(tile)) return CMD_ERROR;

	const UndergroundPiece *piece = GetUndergroundPiece(Below(tile));
	if (GetRampPiece(tile) != nullptr) return CommandCost(STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	/* As the surface tool says on a station. */
	if (piece != nullptr && piece->kind == UndergroundKind::Platform) return CommandCost(STR_ERROR_MUST_DEMOLISH_RAILROAD);
	if (piece != nullptr && HasUndergroundRoad(*piece)) return CommandCost(STR_ERROR_MUST_REMOVE_ROAD_FIRST);

	TrackBits tracks{};
	TrackBits met{}; // of the tracks there, those that the new one meets
	CommandCost cost(ExpensesType::Construction, RailBuildCost(railtype) + _price[Price::BuildTunnel]);
	if (piece != nullptr && piece->rail.tracks.Any()) {
		const UndergroundRail &rail = piece->rail;
		CommandCost ownership = CheckOwnership(rail.owner);
		if (ownership.Failed()) return ownership;
		tracks = rail.tracks;
		if (tracks.Test(track)) return CommandCost(STR_ERROR_ALREADY_BUILT);
		/* Only what the new track would meet is in its way, as on the surface: not the parallel track beside it. */
		for (Track other : rail.tracks) {
			if (TracksOverlap(TrackBits{other, track})) met.Set(other);
		}
		if (HasUndergroundPath(tile, met)) return CommandCost(STR_ERROR_TRAIN_IN_THE_WAY);
		/* A train holds no reservation under it in every game. */
		CommandCost train = EnsureNoTrainOnTrackBits(Below(tile), track);
		if (train.Failed()) return train;
		/* Tracks that cross leave no room for signals. */
		if (rail.signals.Any() && TracksOverlap(tracks | TrackBits{track})) return CommandCost(STR_ERROR_MUST_REMOVE_SIGNALS_FIRST);
		if (!IsCompatibleRail(rail.type, railtype)) return CommandCost(STR_ERROR_IMPOSSIBLE_TRACK_COMBINATION);
		/* As on the surface, upgrade the piece when engines for the present type also run on the new one. */
		if (rail.type != railtype && !HasPowerOnRail(railtype, rail.type)) {
			if (!HasPowerOnRail(rail.type, railtype)) return CMD_ERROR;
			CommandCost ret = Command<Commands::ConvertUndergroundRail>::Do(flags, tile, tile, railtype, false);
			if (ret.Failed()) return ret;
			cost.AddCost(ret.GetCost());
		}
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		ChangeUndergroundPiece(Below(tile), [&](UndergroundPiece &target) {
			if (target.rail.tracks.None()) {
				target.rail.type = railtype;
				target.rail.owner = _current_company;
			}
			target.rail.tracks.Set(track);
			target.rail.reservation.Reset(met); // no train holds what is reserved there
		});
		MarkTileDirtyByTile(tile);
		AddTrackToSignalBuffer(Below(tile), track, _current_company);
	}
	return cost;
}

/**
 * Remove one piece of underground track.
 * @param flags Operation to perform.
 * @param tile Tile of the piece.
 * @param track Track to remove.
 * @param[out] trains Gets the trains for ExtendPaths, as RemoveUndergroundSignals fills it.
 * @return The cost, or the reason why not.
 */
CommandCost RemoveUndergroundTrack(DoCommandFlags flags, TileIndex tile, Track track, std::vector<Train *> &trains)
{
	if (!Company::IsValidID(_current_company) || !IsValidTrack(track) || !IsUndergroundCoordinate(tile)) return CMD_ERROR;
	if (GetRampPiece(tile) != nullptr) return CommandCost(STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	const UndergroundPiece *piece = GetUndergroundTrack(tile);
	/* The track of a platform goes only with the platform. */
	if (piece == nullptr || piece->kind == UndergroundKind::Platform || !piece->rail.tracks.Test(track)) return CommandCost(STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	CommandCost ownership = CheckOwnership(piece->rail.owner);
	if (ownership.Failed()) return ownership;
	CommandCost free = EnsureUndergroundTrackFree(tile);
	if (free.Failed()) return free;

	const RailType railtype = piece->rail.type;
	CommandCost cost(ExpensesType::Construction, RailClearCost(railtype) + _price[Price::ClearTunnel]);
	/* Charge extra to remove signals on the track, if they are there */
	if (piece->rail.signals.Any(TrackToTrackdirBits(track))) {
		cost.AddCost(RemoveUndergroundSignals(flags, tile, track, trains).GetCost());
	}
	if (flags.Test(DoCommandFlag::Execute)) {
		ChangeUndergroundPiece(Below(tile), [&](UndergroundPiece &target) {
			target.rail.reservation = {}; // no train holds what is reserved here
			target.rail.tracks.Reset(track);
			if (target.rail.tracks.None()) target.rail = {};
		});
		MarkTileDirtyByTile(tile);
		AddTrackToSignalBuffer(Below(tile), track, _current_company);
	}
	return cost;
}

/** Remove one piece of underground track; the paths grow only once the track is gone. */
CommandCost CmdRemoveUndergroundRail(DoCommandFlags flags, TileIndex tile, Track track)
{
	std::vector<Train *> trains;
	CommandCost cost = RemoveUndergroundTrack(flags, tile, track, trains);
	ExtendPaths(trains);
	return cost;
}

/**
 * Build or remove a dragged stretch of underground track, with the path and the stops of surface autorail.
 */
static CommandCost UndergroundTrackHelper(DoCommandFlags flags, TileIndex start_tile, TileIndex end_tile, RailType railtype, Track track, bool remove)
{
	if (!IsValidTrack(track) || !IsValidTile(start_tile) || !IsValidTile(end_tile)) return CMD_ERROR;
	Trackdir trackdir = TrackToTrackdir(track);
	CommandCost ret = ValidateAutoDrag(&trackdir, start_tile, end_tile);
	if (ret.Failed()) return ret;

	CommandCost total(ExpensesType::Construction);
	CommandCost last_error = CMD_ERROR;
	bool had_success = false;
	std::vector<Train *> trains; // of the paths to extend when all pieces are gone
	TileIndex tile = start_tile;
	for (;;) {
		ret = remove ? RemoveUndergroundTrack(flags, tile, TrackdirToTrack(trackdir), trains) :
				Command<Commands::BuildUndergroundRail>::Do(flags, tile, railtype, TrackdirToTrack(trackdir));
		/* Existing track counts only when the drag goes on past it, so a click on it is an error. */
		if (!remove && last_error.GetErrorMessage() == STR_ERROR_ALREADY_BUILT) had_success = true;
		if (ret.Succeeded()) {
			had_success = true;
			total.AddCost(ret.GetCost());
		} else {
			last_error = std::move(ret);
			if (remove) {
				/* Ownership errors are more important. */
				if (last_error.GetErrorMessage() == STR_ERROR_OWNED_BY) break;
			} else if (last_error.GetErrorMessage() != STR_ERROR_ALREADY_BUILT && had_success) {
				break; // Stop at the first obstacle, unless nothing has been built yet.
			}
		}
		if (tile == end_tile) break;
		tile = AddTileIndexDiffCWrap(tile, _trackdelta[trackdir]);
		if (!IsValidTile(tile)) break;
		if (!IsDiagonalTrackdir(trackdir)) trackdir = GetOtherTrackdir(trackdir);
	}
	ExtendPaths(trains);
	return had_success ? total : last_error;
}

/** Build a dragged stretch of underground track. */
CommandCost CmdBuildUndergroundRailLong(DoCommandFlags flags, TileIndex end_tile, TileIndex start_tile, RailType railtype, Track track)
{
	if (!ValParamRailType(railtype)) return CMD_ERROR;
	return UndergroundTrackHelper(flags, start_tile, end_tile, railtype, track, false);
}

/** Remove a dragged stretch of underground track. */
CommandCost CmdRemoveUndergroundRailLong(DoCommandFlags flags, TileIndex end_tile, TileIndex start_tile, Track track)
{
	return UndergroundTrackHelper(flags, start_tile, end_tile, INVALID_RAILTYPE, track, true);
}

/**
 * Convert underground rail in an area to another rail type, as CmdConvertRail does on the surface.
 * Track that a train has a path through is left alone.
 */
CommandCost CmdConvertUndergroundRail(DoCommandFlags flags, TileIndex tile, TileIndex area_start, RailType totype, bool diagonal)
{
	if (!Company::IsValidID(_current_company) || !ValParamRailType(totype) || !IsValidTile(tile) || !IsValidTile(area_start)) return CMD_ERROR;

	CommandCost cost(ExpensesType::Construction);
	CommandCost error(STR_ERROR_NO_SUITABLE_RAILROAD_TRACK);
	bool converted = false;
	std::set<TileIndex> ramps; // the mouths of the ramps in the area, each ramp converted once
	for (TileIndex cur_tile : CreateOrthoDiagonalArea(tile, area_start, diagonal)) {
		const UndergroundPiece *piece = GetUndergroundTrack(cur_tile);
		if (piece != nullptr && piece->kind == UndergroundKind::Ramp) {
			ramps.insert(FindRampMouth(cur_tile));
			continue;
		}
		if (piece == nullptr || piece->rail.type == totype) continue;
		/* Electric track passes for plain rail while it is switched off. */
		if (_settings_game.vehicle.disable_elrails && totype == RAILTYPE_RAIL && piece->rail.type == RAILTYPE_ELECTRIC) continue;
		if (piece->rail.owner != _current_company) {
			error = CheckOwnership(piece->rail.owner);
			continue;
		}
		CommandCost free = EnsureUndergroundTrackFree(cur_tile);
		if (free.Failed()) {
			error = std::move(free);
			continue;
		}

		converted = true;
		cost.AddCost(RailConvertCost(piece->rail.type, totype) * piece->rail.tracks.Count());
		if (flags.Test(DoCommandFlag::Execute)) {
			/* While the platform is still of one type and so is found as a whole. */
			if (piece->kind == UndergroundKind::Platform && HasPlatformReservationAt(Below(cur_tile))) SetWholePlatformReservationAt(Below(cur_tile), false);
			ChangeUndergroundPiece(Below(cur_tile), [&](UndergroundPiece &target) {
				target.rail.type = totype;
				target.rail.reservation = {}; // no train holds what is reserved here
			});
			MarkTileDirtyByTile(cur_tile);
		}
	}
	for (TileIndex mouth : ramps) {
		CommandCost ret = ConvertRamp(mouth, flags, totype);
		if (ret.Succeeded()) {
			converted = true;
			cost.AddCost(ret.GetCost());
		} else if (ret.GetErrorMessage() != STR_ERROR_NO_SUITABLE_RAILROAD_TRACK) {
			error = std::move(ret);
		}
	}
	return converted ? cost : error;
}

/**
 * Remove what is underground in an area, as dynamite does on the surface.
 */
CommandCost CmdClearUndergroundArea(DoCommandFlags flags, TileIndex tile, TileIndex start_tile, bool diagonal)
{
	if (!Company::IsValidID(_current_company) || !IsValidTile(tile) || !IsValidTile(start_tile)) return CMD_ERROR;

	CommandCost cost(ExpensesType::Construction);
	CommandCost error(STR_ERROR_NOTHING_UNDERGROUND_HERE);
	bool removed = false;
	std::set<TileIndex> ramps; // the mouths of the ramps in the area, each ramp removed once
	std::set<StationID> stations; // those with a platform in the area, each removed once
	std::vector<Train *> trains; // of the paths to extend when everything is gone
	for (TileIndex cur_tile : CreateOrthoDiagonalArea(tile, start_tile, diagonal)) {
		const UndergroundPiece *piece = GetUndergroundPiece(Below(cur_tile));
		if (piece == nullptr) continue;
		if (piece->kind == UndergroundKind::Ramp) {
			ramps.insert(FindRampMouth(cur_tile));
			continue;
		}

		if (piece->kind == UndergroundKind::Platform) {
			stations.insert(piece->station);
			continue;
		}

		/* As dynamite on a surface road, both of road and tram go or neither. */
		CommandCost roads(ExpensesType::Construction);
		bool refused = false;
		const std::array<UndergroundRoad, 2> road = piece->road; // a copy: the piece goes away with its last part
		for (RoadTramType rtt : ROADTRAMTYPES_ALL) {
			if (road[to_underlying(rtt)].bits.None()) continue;
			CommandCost ret = Command<Commands::RemoveUndergroundRoad>::Do(DoCommandFlags{flags}.Reset(DoCommandFlag::Execute), cur_tile, rtt, road[to_underlying(rtt)].bits);
			if (ret.Failed()) {
				error = std::move(ret);
				refused = true;
			} else {
				roads.AddCost(ret.GetCost());
			}
		}
		if (!refused && std::ranges::any_of(road, [](const UndergroundRoad &part) { return part.bits.Any(); })) {
			removed = true;
			cost.AddCost(roads.GetCost());
			if (flags.Test(DoCommandFlag::Execute)) {
				for (RoadTramType rtt : ROADTRAMTYPES_ALL) {
					if (road[to_underlying(rtt)].bits.Any()) Command<Commands::RemoveUndergroundRoad>::Do(flags, cur_tile, rtt, road[to_underlying(rtt)].bits);
				}
			}
		}
		piece = GetUndergroundTrack(cur_tile);
		if (piece == nullptr) continue;
		/* A copy: the piece goes away with its last track. */
		for (Track track : TrackBits{piece->rail.tracks}) {
			CommandCost ret = RemoveUndergroundTrack(flags, cur_tile, track, trains);
			if (ret.Succeeded()) {
				removed = true;
				cost.AddCost(ret.GetCost());
			} else {
				error = std::move(ret);
			}
		}
	}
	/* As dynamite on a rail station of the surface, which takes all of it and not the tile alone. */
	for (StationID station : stations) {
		CommandCost ret = RemoveUndergroundStationPlatforms(flags, Station::Get(station));
		if (ret.Succeeded()) {
			removed = true;
			cost.AddCost(ret.GetCost());
		} else {
			error = std::move(ret);
		}
	}
	/* Each ramp counts against the company's clearing limit, which only the execution uses up. So the count is kept here,
	 * and both runs stop at the same ramp, as the surface's dynamite does at the tiles the limit allows. */
	uint limit = GB(Company::Get(_current_company)->clear_limit, 16, 16);
	for (TileIndex mouth : ramps) {
		if (limit == 0) {
			error = CommandCost(STR_ERROR_CLEARING_LIMIT_REACHED);
			break;
		}
		/* As dynamite on the mouth. Asked first, as an execution that is refused uses up the limit too. */
		CommandCost ret = Command<Commands::LandscapeClear>::Do(DoCommandFlags{flags}.Reset(DoCommandFlag::Execute), mouth);
		if (ret.Succeeded()) {
			if (flags.Test(DoCommandFlag::Execute)) Command<Commands::LandscapeClear>::Do(flags, mouth);
			limit--;
			removed = true;
			cost.AddCost(ret.GetCost());
		} else {
			error = std::move(ret);
		}
	}
	ExtendPaths(trains);
	return removed ? cost : error;
}
