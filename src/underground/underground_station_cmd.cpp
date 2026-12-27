/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_station_cmd.cpp Building and removing platforms of rail stations underground, at what they cost on
 * the surface. A platform is one straight track of a station, without signals.
 */

#include "../stdafx.h"
#include "underground_cmd.h"
#include "rail_location.h"
#include "underground_company.h"
#include "underground_ramp.h"
#include "underground_station.h"
#include "../command_func.h"
#include "../company_base.h"
#include "../company_func.h"
#include "../rail.h"
#include "../settings_type.h"
#include "../signal_func.h"
#include "../station_base.h"
#include "../station_func.h"
#include "../town.h"
#include "../track_func.h"
#include "../viewport_func.h"
#include "../core/container_func.hpp"

#include "../table/strings.h"

#include "../safeguards.h"

/** The platform piece below a tile, or \c nullptr. */
static const UndergroundPiece *GetPlatform(TileIndex tile)
{
	const UndergroundPiece *piece = GetUndergroundPiece({MapLevel::Underground, tile});
	return piece == nullptr || piece->kind != UndergroundKind::Platform ? nullptr : piece;
}

/** Whether the platform that is below a tile is already what a command would build there. */
static bool IsSamePlatform(const UndergroundPiece *piece, Track track, RailType railtype)
{
	return piece != nullptr && piece->kind == UndergroundKind::Platform && piece->rail.tracks == TrackBits{track} && piece->rail.type == railtype;
}

/**
 * Whether a platform can be built below a tile, and what its tile costs: what a tile of a platform costs on the
 * surface, and the tunnel and track where there is none. A platform of the builder's own may be built over, which
 * costs only if it turns.
 * @param tile The tile.
 * @param railtype Rail type of the platform.
 * @param track Track of the platform.
 * @param[in,out] existing_station The station whose platform is built over, or StationID::Invalid().
 * @param[in,out] length_price When the price for the length is due.
 * @return The cost, or the reason why not.
 */
static CommandCost CheckPlatformTile(TileIndex tile, RailType railtype, Track track, StationID &existing_station, RailStationLengthPrice &length_price)
{
	if (GetRampPiece(tile) != nullptr) return CommandCost(STR_ERROR_MUST_REMOVE_RAMP_FIRST);

	const UndergroundPiece *piece = GetUndergroundPiece({MapLevel::Underground, tile});
	if (piece != nullptr && std::ranges::any_of(piece->road, [](const UndergroundRoad &road) { return road.bits.Any(); })) {
		return CommandCost(STR_ERROR_MUST_REMOVE_ROAD_FIRST);
	}

	CommandCost cost(ExpensesType::Construction);
	Money track_price = RailBuildCost(railtype) + _price[Price::BuildTunnel];
	if (piece != nullptr && piece->rail.tracks.Any()) {
		CommandCost ownership = CheckOwnership(piece->rail.owner);
		if (ownership.Failed()) return ownership;

		const bool platform = piece->kind == UndergroundKind::Platform;
		if (platform) {
			if (existing_station == StationID::Invalid()) {
				existing_station = piece->station;
			} else if (existing_station != piece->station) {
				return CommandCost(STR_ERROR_ADJOINS_MORE_THAN_ONE_EXISTING);
			}
			if (IsSamePlatform(piece, track, railtype)) return cost;
		} else {
			if (piece->rail.tracks != TrackBits{track}) return CommandCost(STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
			if (piece->rail.signals.Any()) return CommandCost(STR_ERROR_MUST_REMOVE_SIGNALS_FIRST);
			/* The trains that run on the track must run on the platform, as on the surface. */
			if (!HasPowerOnRail(piece->rail.type, railtype)) return CommandCost(STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
		}
		CommandCost free = EnsureUndergroundTrackFree(tile);
		if (free.Failed()) return free;

		if (platform) {
			/* As on the surface, turning a platform is paid for and a change of type alone is not. */
			if (piece->rail.tracks == TrackBits{track}) return cost;
			track_price = RailBuildCost(railtype); // the tunnel is there
		} else {
			track_price = piece->rail.type == railtype ? Money{0} : RailConvertCost(piece->rail.type, railtype);
		}
	}

	cost.AddCost(_price[Price::BuildStationRail]);
	cost.AddCost(track_price);
	if (length_price.Take()) cost.AddCost(_price[Price::BuildStationRailLength]);
	return cost;
}

/**
 * Build platforms of a rail station underground, over straight track of the same direction or over nothing. They join a
 * station on or next to them by the rules of the surface tool, whichever level its parts are on.
 * @param flags Operation to perform.
 * @param tile_org Northern tile of the platforms.
 * @param railtype Rail type of the platforms.
 * @param axis Direction of the platforms.
 * @param numtracks Number of platforms.
 * @param plat_len Length of the platforms.
 * @param station_to_join Station picked to join, NEW_STATION to build a separate one, or StationID::Invalid() to join what is near.
 * @param adjacent Build a separate station even next to an existing one.
 * @return The cost, or the reason why not.
 */
CommandCost CmdBuildUndergroundRailStation(DoCommandFlags flags, TileIndex tile_org, RailType railtype, Axis axis, uint8_t numtracks, uint8_t plat_len, StationID station_to_join, bool adjacent)
{
	if (!Company::IsValidID(_current_company) || !IsValidTile(tile_org)) return CMD_ERROR;
	CommandCost ret = CheckIfAuthorityAllowsNewStation(tile_org, flags);
	if (ret.Failed()) return ret;
	if (!ValParamRailType(railtype) || !IsValidAxis(axis) || plat_len == 0 || numtracks == 0) return CMD_ERROR;

	const uint width = axis == Axis::X ? plat_len : numtracks;
	const uint height = axis == Axis::X ? numtracks : plat_len;
	if (TileAddWrap(tile_org, width - 1, height - 1) == INVALID_TILE) return CMD_ERROR;

	const StationID picked = station_to_join == NEW_STATION ? StationID::Invalid() : station_to_join;
	if (picked != StationID::Invalid() && (!_settings_game.station.distant_join_stations || !Station::IsValidID(picked))) return CMD_ERROR;
	if (width > _settings_game.station.station_spread || height > _settings_game.station.station_spread) return CMD_ERROR;

	const TileArea area(tile_org, width, height);
	ret = CheckStationSpread({}, area);
	if (ret.Failed()) return ret;

	const Track track = AxisToTrack(axis);
	CommandCost cost(ExpensesType::Construction);
	StationID existing_station = StationID::Invalid();
	RailStationLengthPrice length_price{numtracks};
	for (TileIndex tile : area) {
		if (!IsUndergroundCoordinate(tile)) return CMD_ERROR;
		length_price.NextTile();
		ret = CheckPlatformTile(tile, railtype, track, existing_station, length_price);
		if (ret.Failed()) return ret;
		cost.AddCost(ret.GetCost());
	}

	Station *st = nullptr;
	ret = FindOrCreateRailStation(&st, flags, existing_station, station_to_join, adjacent, area);
	if (ret.Failed()) return ret;

	if (flags.Test(DoCommandFlag::Execute)) {
		st->AddFacility(StationFacility::Train, area.tile);
		for (TileIndex tile : area) {
			const MapLocation location{MapLevel::Underground, tile};
			const UndergroundPiece *piece = GetUndergroundPiece(location);
			if (IsSamePlatform(piece, track, railtype)) continue;
			/* What a platform built over kept reserved on its other tiles is held by no one: none of its trains is there. */
			if (GetPlatform(tile) != nullptr && HasPlatformReservationAt(location)) SetWholePlatformReservationAt(location, false);
			ChangeUndergroundPiece(location, [&](UndergroundPiece &target) {
				target.kind = UndergroundKind::Platform;
				target.station = st->index;
				target.rail = {track, railtype, _current_company};
			});
			MarkTileDirtyByTile(tile);
			AddTrackToSignalBuffer(location, track, _current_company);
		}
		/* A platform built longer while a path holds it is held over its whole new length. */
		for (TileIndex tile : area) {
			const MapLocation location{MapLevel::Underground, tile};
			if (HasWholePlatformReservationAt(location)) SetWholePlatformReservationAt(location, true);
		}
		UpdateUndergroundStation(st, true);
	}
	return cost;
}

/** Whether the current company may take away the platform below a tile: its own, with no train on it or on its way. */
static CommandCost CheckPlatformRemoval(TileIndex tile)
{
	CommandCost ret = CheckOwnership(GetPlatform(tile)->rail.owner);
	if (ret.Failed()) return ret;
	return EnsureUndergroundTrackFree(tile);
}

/** Take away the platform below a tile, its track too unless it is kept. The caller updates the station. */
static void RemovePlatformTile(TileIndex tile, bool keep_rail)
{
	const MapLocation location{MapLevel::Underground, tile};
	const Track track = FindFirstTrack(GetPlatform(tile)->rail.tracks);
	const Owner owner = GetPlatform(tile)->rail.owner;
	if (HasPlatformReservationAt(location)) SetWholePlatformReservationAt(location, false);
	ChangeUndergroundPiece(location, [&](UndergroundPiece &piece) {
		piece.kind = UndergroundKind::Plain;
		piece.station = StationID::Invalid();
		if (!keep_rail) piece.rail = {};
	});
	MarkTileDirtyByTile(tile);
	AddTrackToSignalBuffer(location, track, owner);
}

/**
 * Remove platforms of rail stations underground in an area, at what removing them costs on the surface. Those that
 * cannot be taken stay.
 * @param flags Operation to perform.
 * @param start One corner of the area.
 * @param end The other corner.
 * @param keep_rail Leave the track of the platforms.
 * @return The cost, or the reason why nothing is removed.
 */
CommandCost CmdRemoveFromUndergroundRailStation(DoCommandFlags flags, TileIndex start, TileIndex end, bool keep_rail)
{
	if (end == 0) end = start;
	if (!Company::IsValidID(_current_company) || start >= Map::Size() || end >= Map::Size()) return CMD_ERROR;

	CommandCost cost(ExpensesType::Construction);
	CommandCost error(STR_ERROR_THERE_IS_NO_STATION);
	uint removed = 0;
	std::vector<Station *> stations;
	for (TileIndex tile : TileArea(start, end)) {
		const UndergroundPiece *piece = GetPlatform(tile);
		if (piece == nullptr) continue;
		Station *st = Station::Get(piece->station);
		CommandCost ret = CheckPlatformRemoval(tile);
		if (ret.Failed()) {
			error = std::move(ret);
			continue;
		}
		removed++;
		cost.AddCost(_price[Price::ClearStationRail]);
		if (keep_rail) cost.AddCost(-_price[Price::ClearRail]); // no refund for the steel that stays
		if (flags.Test(DoCommandFlag::Execute)) {
			RemovePlatformTile(tile, keep_rail);
			include(stations, st);
		}
	}
	if (removed == 0) return error;

	for (Station *st : stations) UpdateUndergroundStation(st, false);
	return cost;
}

/**
 * Remove every platform underground of a station at once, as dynamite takes a whole rail station on the surface.
 * @param flags Operation to perform.
 * @param st The station.
 * @return The cost, or the reason why none of them goes.
 */
CommandCost RemoveUndergroundStationPlatforms(DoCommandFlags flags, Station *st)
{
	std::vector<TileIndex> tiles;
	for (TileIndex tile : st->underground_platforms) {
		const UndergroundPiece *piece = GetPlatform(tile);
		if (piece == nullptr || piece->station != st->index) continue;
		CommandCost ret = CheckPlatformRemoval(tile);
		if (ret.Failed()) return ret;
		tiles.push_back(tile);
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		for (TileIndex tile : tiles) RemovePlatformTile(tile, false);
		UpdateUndergroundStation(st, false);
	}
	return CommandCost(ExpensesType::Construction, _price[Price::ClearStationRail] * static_cast<int>(tiles.size()));
}
