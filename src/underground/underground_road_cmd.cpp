/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_road_cmd.cpp Building, removing and converting underground roads and tramways. */

#include "../stdafx.h"
#include "underground_cmd.h"
#include "underground_company.h"
#include "underground_ramp.h"
#include "../command_func.h"
#include "../company_base.h"
#include "../company_func.h"
#include "../road.h"
#include "../road_func.h"
#include "../tile_map.h"
#include "../tilearea_type.h"
#include "../viewport_func.h"

#include "../table/strings.h"

#include "../safeguards.h"

namespace {

MapLocation Below(TileIndex tile)
{
	return {MapLevel::Underground, tile};
}

const UndergroundRoad *GetUndergroundRoad(TileIndex tile, RoadTramType rtt)
{
	const UndergroundPiece *piece = GetUndergroundPiece(Below(tile));
	return piece == nullptr || piece->road[to_underlying(rtt)].bits.None() ? nullptr : &piece->road[to_underlying(rtt)];
}

StringID NoRoadMessage(RoadTramType rtt)
{
	return rtt == RoadTramType::Tram ? STR_ERROR_THERE_IS_NO_TRAMWAY : STR_ERROR_THERE_IS_NO_ROAD;
}

} // namespace

/** Build underground road or tramway on one tile; the underground twin of CmdBuildRoad. */
CommandCost CmdBuildUndergroundRoad(DoCommandFlags flags, TileIndex tile, RoadType roadtype, RoadBits bits)
{
	if (!Company::IsValidID(_current_company) || !ValParamRoadType(roadtype) || bits.None() || !IsValidRoadBits(bits) || !IsUndergroundCoordinate(tile)) return CMD_ERROR;
	const RoadTramType rtt = GetRoadTramType(roadtype);

	if (const UndergroundPiece *ramp = GetRampPiece(tile); ramp != nullptr) {
		/* Only along the ramp can the second of road and tram join it, and then it joins all of it. */
		if (ramp->rail.tracks.Any() || !AxisToRoadBits(DiagDirToAxis(ramp->ramp_down)).All(bits)) return CommandCost(STR_ERROR_MUST_REMOVE_RAMP_FIRST);
		return AddRoadToRamp(FindRampMouth(tile), flags, roadtype);
	}

	const UndergroundPiece *piece = GetUndergroundPiece(Below(tile));
	if (piece != nullptr && piece->kind == UndergroundKind::Platform) return CommandCost(STR_ERROR_MUST_DEMOLISH_RAILROAD);
	if (piece != nullptr && piece->rail.tracks.Any()) return CommandCost(STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);

	CommandCost cost(ExpensesType::Construction);
	RoadBits existing{};
	const UndergroundRoad *road = GetUndergroundRoad(tile, rtt);
	if (road != nullptr) {
		CommandCost ownership = CheckUndergroundRoadOwnership(road->owner, tile);
		if (ownership.Failed()) return ownership;
		existing = road->bits;
		if (existing.All(bits)) return CommandCost(STR_ERROR_ALREADY_BUILT);
		/* As on the surface, a piece keeps its type if the new one's vehicles run on it, and is upgraded otherwise. */
		if (road->type != roadtype) {
			if (HasPowerOnRoad(roadtype, road->type)) {
				roadtype = road->type;
			} else {
				if (!HasPowerOnRoad(road->type, roadtype)) return CMD_ERROR;
				CommandCost ret = Command<Commands::ConvertUndergroundRoad>::Do(flags, tile, tile, roadtype, false);
				if (ret.Failed()) return ret;
				cost.AddCost(ret.GetCost());
			}
		}
	}

	RoadBits added = bits;
	added.Reset(existing);
	cost.AddCost((RoadBuildCost(roadtype) + _price[Price::BuildTunnel] / 2) * added.Count());
	if (flags.Test(DoCommandFlag::Execute)) {
		ChangeUndergroundPiece(Below(tile), [&](UndergroundPiece &piece) {
			UndergroundRoad &target = piece.road[to_underlying(rtt)];
			if (target.bits.None()) target.owner = _current_company;
			target.type = roadtype;
			target.bits.Set(added);
		});
		MarkTileDirtyByTile(tile);
	}
	return cost;
}

/** Remove underground road or tramway from one tile. */
CommandCost CmdRemoveUndergroundRoad(DoCommandFlags flags, TileIndex tile, RoadTramType rtt, RoadBits bits)
{
	if (!Company::IsValidID(_current_company) || (rtt != RoadTramType::Road && rtt != RoadTramType::Tram) || bits.None() || !IsValidRoadBits(bits) || !IsUndergroundCoordinate(tile)) return CMD_ERROR;
	if (const UndergroundPiece *ramp = GetRampPiece(tile); ramp != nullptr) return RemoveRampRoad(FindRampMouth(tile), flags, rtt, bits);

	const UndergroundRoad *road = GetUndergroundRoad(tile, rtt);
	if (road == nullptr || !road->bits.Any(bits)) return CommandCost(NoRoadMessage(rtt));
	CommandCost ownership = CheckUndergroundRoadOwnership(road->owner, tile);
	if (ownership.Failed()) return ownership;

	const RoadBits removed = road->bits & bits;
	const RoadType roadtype = road->type;
	if (flags.Test(DoCommandFlag::Execute)) {
		ChangeUndergroundPiece(Below(tile), [&](UndergroundPiece &piece) {
			UndergroundRoad &target = piece.road[to_underlying(rtt)];
			target.bits.Reset(removed);
			if (target.bits.None()) target = {};
		});
		MarkTileDirtyByTile(tile);
	}
	return {ExpensesType::Construction, (RoadClearCost(roadtype) + _price[Price::ClearTunnel] / 2) * removed.Count()};
}

/** Whether underground road can join what lies on the neighbouring tile, as CanConnectToRoad asks above. */
static bool CanConnectUnderground(TileIndex tile, RoadType roadtype, DiagDirection dir)
{
	const TileIndex next = AddTileIndexDiffCWrap(tile, TileIndexDiffCByDiagDir(dir));
	if (next == INVALID_TILE) return false;
	const UndergroundRoad *road = GetUndergroundRoad(next, GetRoadTramType(roadtype));
	if (road == nullptr || (!HasPowerOnRoad(road->type, roadtype) && !HasPowerOnRoad(roadtype, road->type))) return false;
	/* Only the lower end of a ramp joins the plane. */
	if (const UndergroundPiece *ramp = GetRampPiece(next); ramp != nullptr) return ramp->ramp_top == 0 && ramp->ramp_down == ReverseDiagDir(dir);
	return road->bits.Any(DiagDirToRoadBits(ReverseDiagDir(dir)));
}

/** Build or remove a dragged stretch of underground road, as CmdBuildLongRoad does on the surface. */
static CommandCost UndergroundRoadHelper(DoCommandFlags flags, TileIndex end_tile, TileIndex start_tile, RoadType roadtype, Axis axis, bool start_half, bool end_half, bool remove)
{
	if (!IsValidTile(start_tile) || !IsValidTile(end_tile) || !ValParamRoadType(roadtype) || !IsValidAxis(axis)) return CMD_ERROR;
	if (axis == Axis::X && TileY(start_tile) != TileY(end_tile)) return CMD_ERROR;
	if (axis == Axis::Y && TileX(start_tile) != TileX(end_tile)) return CMD_ERROR;

	DiagDirection dir = AxisToDiagDir(axis);
	if (start_tile > end_tile || (start_tile == end_tile && start_half)) {
		dir = ReverseDiagDir(dir);
		start_half = !start_half;
		end_half = !end_half;
	}

	CommandCost total(ExpensesType::Construction);
	CommandCost last_error = CMD_ERROR;
	bool had_success = false;
	std::set<TileIndex> ramps; // the mouths of the ramps the drag has changed, as one tile changes all of a ramp
	for (TileIndex tile = start_tile;; tile = AddTileIndexDiffCWrap(tile, TileIndexDiffCByDiagDir(dir))) {
		RoadBits bits = AxisToRoadBits(axis);
		if (!remove && start_tile != end_tile) {
			/* As on the surface, the first and last pieces only reach out if they meet something. */
			if (tile == end_tile && !CanConnectUnderground(tile, roadtype, dir)) {
				bits = DiagDirToRoadBits(ReverseDiagDir(dir));
			} else if (tile == start_tile && !CanConnectUnderground(tile, roadtype, ReverseDiagDir(dir))) {
				bits = DiagDirToRoadBits(dir);
			}
		} else {
			if (tile == end_tile && !end_half) bits &= DiagDirToRoadBits(ReverseDiagDir(dir));
			if (tile == start_tile && start_half) bits &= DiagDirToRoadBits(dir);
		}

		const TileIndex mouth = bits.Any() && GetRampPiece(tile) != nullptr ? FindRampMouth(tile) : INVALID_TILE;
		if (bits.Any() && !ramps.contains(mouth)) {
			CommandCost ret = remove ? Command<Commands::RemoveUndergroundRoad>::Do(flags, tile, GetRoadTramType(roadtype), bits) :
					Command<Commands::BuildUndergroundRoad>::Do(flags, tile, roadtype, bits);
			if (ret.Succeeded()) {
				had_success = true;
				total.AddCost(ret.GetCost());
				if (mouth != INVALID_TILE) ramps.insert(mouth);
			} else if (remove) {
				/* What stands in the way says more than that another tile has no road. */
				if (last_error.GetErrorMessage() != STR_ERROR_OWNED_BY && last_error.GetErrorMessage() != STR_ERROR_MUST_REMOVE_RAMP_FIRST) last_error = std::move(ret);
			} else {
				last_error = std::move(ret);
				if (last_error.GetErrorMessage() == STR_ERROR_ALREADY_BUILT) {
					had_success = true;
				} else if (had_success) {
					break; // Stop at the first obstacle, unless nothing has been built yet.
				}
			}
		}
		if (tile == end_tile || AddTileIndexDiffCWrap(tile, TileIndexDiffCByDiagDir(dir)) == INVALID_TILE) break;
	}
	return had_success ? total : last_error;
}

/** Build a dragged stretch of underground road or tramway. */
CommandCost CmdBuildUndergroundRoadLong(DoCommandFlags flags, TileIndex end_tile, TileIndex start_tile, RoadType roadtype, Axis axis, bool start_half, bool end_half)
{
	return UndergroundRoadHelper(flags, end_tile, start_tile, roadtype, axis, start_half, end_half, false);
}

/** Remove a dragged stretch of underground road or tramway. */
CommandCost CmdRemoveUndergroundRoadLong(DoCommandFlags flags, TileIndex end_tile, TileIndex start_tile, RoadType roadtype, Axis axis, bool start_half, bool end_half)
{
	return UndergroundRoadHelper(flags, end_tile, start_tile, roadtype, axis, start_half, end_half, true);
}

/** Convert the underground road or tramway in an area to another type, as CmdConvertRoad does on the surface. */
CommandCost CmdConvertUndergroundRoad(DoCommandFlags flags, TileIndex tile, TileIndex area_start, RoadType totype, bool diagonal)
{
	if (!Company::IsValidID(_current_company) || !ValParamRoadType(totype) || !IsValidTile(tile) || !IsValidTile(area_start)) return CMD_ERROR;

	const RoadTramType rtt = GetRoadTramType(totype);
	CommandCost cost(ExpensesType::Construction);
	CommandCost error(rtt == RoadTramType::Tram ? STR_ERROR_NO_SUITABLE_TRAMWAY : STR_ERROR_NO_SUITABLE_ROAD);
	bool converted = false;
	std::set<TileIndex> ramps; // the mouths of the ramps in the area, each ramp converted once
	for (TileIndex cur_tile : CreateOrthoDiagonalArea(tile, area_start, diagonal)) {
		const UndergroundRoad *road = GetUndergroundRoad(cur_tile, rtt);
		if (road == nullptr) continue;
		if (GetRampPiece(cur_tile) != nullptr) {
			ramps.insert(FindRampMouth(cur_tile));
			continue;
		}
		const RoadType from = road->type;
		if (from == totype) continue;
		CommandCost ownership = CheckUndergroundRoadOwnership(road->owner, cur_tile);
		if (ownership.Failed()) {
			error = std::move(ownership);
			continue;
		}

		converted = true;
		cost.AddCost(RoadConvertCost(from, totype) * road->bits.Count());
		if (flags.Test(DoCommandFlag::Execute)) {
			ChangeUndergroundPiece(Below(cur_tile), [&](UndergroundPiece &piece) { piece.road[to_underlying(rtt)].type = totype; });
			MarkTileDirtyByTile(cur_tile);
		}
	}
	for (TileIndex mouth : ramps) {
		CommandCost ret = ConvertRampRoad(mouth, flags, totype);
		if (ret.Succeeded()) {
			converted = true;
			cost.AddCost(ret.GetCost());
		} else if (ret.GetErrorMessage() != STR_ERROR_NO_SUITABLE_ROAD && ret.GetErrorMessage() != STR_ERROR_NO_SUITABLE_TRAMWAY) {
			error = std::move(ret);
		}
	}
	return converted ? cost : error;
}
