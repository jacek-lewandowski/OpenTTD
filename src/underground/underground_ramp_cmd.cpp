/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_ramp_cmd.cpp Building, removing and converting ramps. */

#include "../stdafx.h"
#include "underground_cmd.h"
#include "underground_company.h"
#include "underground_ramp.h"
#include "ramp_mouth_map.h"
#include "../command_func.h"
#include "../company_base.h"
#include "../company_func.h"
#include "../signal_func.h"
#include "../core/backup_type.hpp"
#include "../landscape.h"
#include "../landscape_cmd.h"
#include "../object_base.h"
#include "../pathfinder/yapf/yapf_cache.h"
#include "../rail.h"
#include "../rail_map.h"
#include "../road_cmd.h"
#include "../road_map.h"
#include "../settings_type.h"
#include "../slope_func.h"
#include "../terraform_cmd.h"
#include "../tile_map.h"
#include "../town.h"
#include "../vehicle_func.h"
#include "../viewport_func.h"
#include "../water_map.h"

#include "../table/strings.h"

#include "../safeguards.h"

/**
 * The ramp piece below a tile.
 * @param tile The tile.
 * @return The piece, or \c nullptr if no ramp runs there.
 */
const UndergroundPiece *GetRampPiece(TileIndex tile)
{
	const UndergroundPiece *piece = GetUndergroundPiece({MapLevel::Underground, tile});
	return piece == nullptr || piece->kind != UndergroundKind::Ramp ? nullptr : piece;
}

/** The next tile of a ramp that descends a way, or \c INVALID_TILE where no ramp can run. */
static TileIndex NextRampTile(TileIndex tile, DiagDirection down)
{
	const TileIndex next = AddTileIndexDiffCWrap(tile, TileIndexDiffCByDiagDir(down));
	if (next == INVALID_TILE || !IsValidTile(next) || TileX(next) == 0 || TileY(next) == 0) return INVALID_TILE;
	return next;
}

/**
 * The mouth of the ramp that runs below a tile.
 * @param tile A tile of a ramp.
 * @return The tile of its mouth.
 */
TileIndex FindRampMouth(TileIndex tile)
{
	const UndergroundPiece *piece = GetRampPiece(tile);
	assert(piece != nullptr);
	const DiagDirection down = piece->ramp_down;

	/* Only a piece of the same ramp can lie right before this one with its edge one step higher. */
	for (;;) {
		const TileIndex before = AddTileIndexDiffCWrap(tile, TileIndexDiffCByDiagDir(ReverseDiagDir(down)));
		if (before == INVALID_TILE) return tile;
		const UndergroundPiece *previous = GetRampPiece(before);
		if (previous == nullptr || previous->ramp_down != down || previous->ramp_top != piece->ramp_top + 1) return tile;
		tile = before;
		piece = previous;
	}
}

/**
 * The tiles of a ramp, from the one below its mouth to the one at the plane.
 * @param mouth The tile of the mouth.
 * @return The tiles; fewer than the height asks for only if a damaged file sends the ramp off the map.
 */
std::vector<TileIndex> GetRampTiles(TileIndex mouth)
{
	const UndergroundPiece *piece = GetRampPiece(mouth);
	assert(piece != nullptr);

	std::vector<TileIndex> tiles;
	for (TileIndex tile = mouth; tile != INVALID_TILE && tiles.size() <= piece->ramp_top; tile = NextRampTile(tile, piece->ramp_down)) {
		tiles.push_back(tile);
	}
	return tiles;
}

/**
 * Whether the two pieces carry the same: the track of a ramp, or its road and tramway, each of one type and owner.
 */
static bool CarrySame(const UndergroundPiece &a, const UndergroundPiece &b)
{
	if (a.rail.tracks != b.rail.tracks) return false;
	if (a.rail.tracks.Any() && (a.rail.type != b.rail.type || a.rail.owner != b.rail.owner)) return false;
	for (RoadTramType rtt : ROADTRAMTYPES_ALL) {
		const UndergroundRoad &first = a.road[to_underlying(rtt)];
		const UndergroundRoad &second = b.road[to_underlying(rtt)];
		if (first.bits != second.bits) return false;
		if (first.bits.Any() && (first.type != second.type || first.owner != second.owner)) return false;
	}
	return true;
}

/** Whether what a piece carries runs straight along its ramp. */
static bool RunsStraight(const UndergroundPiece &piece)
{
	if (piece.rail.tracks.Any() && piece.rail.tracks != DiagDirToDiagTrack(piece.ramp_down)) return false;
	const RoadBits along = AxisToRoadBits(DiagDirToAxis(piece.ramp_down));
	bool carries = piece.rail.tracks.Any();
	for (const UndergroundRoad &road : piece.road) {
		if (road.bits.None()) continue;
		if (road.bits != along) return false;
		carries = true;
	}
	return carries;
}

/**
 * Whether the mouths on the map and the ramp pieces below make whole ramps, as every command leaves them: each mouth
 * heads a run that falls to the plane, and each ramp piece is in one run. Removal, conversion and drawing rely on it.
 * @return \c false if the savegame is damaged.
 */
bool AreRampsWhole()
{
	size_t in_runs = 0;
	for (TileIndex mouth : Map::Iterate()) {
		if (!IsRampMouthTile(mouth)) continue;

		/* No ramp starts on the border, and clearing such a mouth would stop the game: only void tiles belong there. */
		if (!IsInnerTile(mouth) || TileX(mouth) == 0 || TileY(mouth) == 0) return false;

		const UndergroundPiece *first = GetRampPiece(mouth);
		if (first == nullptr || first->ramp_down != GetRampMouthDirection(mouth)) return false;
		/* No signal stands in a mouth: a train must not have to stop where it is half underground. */
		if (first->rail.signals.Any()) return false;
		if (!RunsStraight(*first)) return false;

		const std::vector<TileIndex> tiles = GetRampTiles(mouth);
		if (tiles.size() != first->ramp_top + 1U) return false;
		for (size_t i = 1; i < tiles.size(); i++) {
			/* A mouth further along would head a part of this run a second time. */
			if (IsRampMouthTile(tiles[i])) return false;
			const UndergroundPiece *piece = GetRampPiece(tiles[i]);
			if (piece == nullptr || piece->ramp_down != first->ramp_down || piece->ramp_top + i != first->ramp_top) return false;
			if (!CarrySame(*piece, *first)) return false;
		}
		in_runs += tiles.size();
	}

	/* The runs do not overlap, so a piece that is in none makes the numbers differ. */
	return in_runs == static_cast<size_t>(std::ranges::count_if(GetUndergroundPieces(), [](const auto &entry) {
		return entry.second.kind == UndergroundKind::Ramp;
	}));
}

/**
 * Whether a ramp is where a tunnel would run: a ramp tile falls one step, and a tunnel at the height of either end of
 * that step meets it.
 * @param tile The tile the tunnel would pass.
 * @param z The height of the tunnel.
 */
bool IsRampInTunnelWay(TileIndex tile, int z)
{
	const UndergroundPiece *piece = GetRampPiece(tile);
	return piece != nullptr && (z == piece->ramp_top || z == piece->ramp_top - 1);
}

/** Why a ramp cannot run through a tile at the step whose upper edge is at a height. */
static CommandCost CheckRampRunTile(TileIndex tile, int top)
{
	const UndergroundPiece *piece = GetUndergroundPiece({MapLevel::Underground, tile});
	if (piece != nullptr) {
		return CommandCost(piece->kind == UndergroundKind::Ramp ? STR_ERROR_ANOTHER_RAMP_IN_THE_WAY : STR_ERROR_UNDERGROUND_IN_THE_WAY);
	}
	if (IsTunnelInWay(tile, top) || (top > 0 && IsTunnelInWay(tile, top - 1))) return CommandCost(STR_ERROR_ANOTHER_TUNNEL_IN_THE_WAY);
	return CommandCost();
}

/** Whether a tile is a road or a track that runs straight along an axis, and so can lead into a mouth. */
static bool IsStraightWay(TileIndex tile, Axis axis)
{
	if (IsNormalRoadTile(tile)) return !GetAllRoadBits(tile).Any(AxisToRoadBits(OtherAxis(axis)));
	return IsPlainRailTile(tile) && GetTrackBits(tile) == AxisToTrack(axis);
}

/**
 * Whether the road or track in front of a mouth may go down with the near edge of the mouth's flat tile.
 * The company's own may, and so may road that is nobody's, or a town's if the town would let the company remove it.
 * Nothing is taken away, so owners and ratings stay.
 * @param street The tile in front, a straight way to the mouth.
 * @param down The way the ramp descends.
 * @param flags Operation to perform.
 * @return Success, or why not.
 */
static CommandCost CheckStreetMaySink(TileIndex street, DiagDirection down, DoCommandFlags flags)
{
	const bool road = IsNormalRoadTile(street);
	if (road) {
		for (RoadTramType rtt : ROADTRAMTYPES_ALL) {
			if (!HasTileRoadType(street, rtt)) continue;
			const Owner owner = GetRoadOwner(street, rtt);
			CommandCost ret = owner == OWNER_TOWN && rtt == RoadTramType::Road ?
					CheckforTownRating(flags, ClosestTownFromTile(street, UINT_MAX), TownRatingCheckType::RoadRemove) :
					CheckUndergroundRoadOwnership(owner, street);
			if (ret.Failed()) return ret;
		}
		if (HasRoadWorks(street)) return CommandCost(STR_ERROR_ROAD_WORKS_IN_PROGRESS);
	} else {
		CommandCost ret = CheckTileOwnership(street);
		if (ret.Failed()) return ret;
	}
	CommandCost ret = EnsureNoVehicleOnGround(OnSurface(street));
	if (ret.Failed()) return ret;

	/* The far end stays, so it must be level with the mouth's tile or one step below it. */
	const Slope slope = GetTileSlope(street);
	if (slope != SLOPE_FLAT && slope != InclinedSlope(down)) {
		return CommandCost(road ? STR_ERROR_MUST_REMOVE_ROAD_FIRST : STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	}
	return CommandCost();
}

/**
 * Make flat ground into the slope a mouth needs, in one of two ways: the far edge rises, or the near edge sinks and
 * takes a straight road or track in front down with it. All other land changes only as the game allows it.
 * @param flags Operation to perform.
 * @param tile The flat tile of the mouth, already cleared.
 * @param down The way the ramp descends.
 * @param raise Whether to raise the far edge rather than sink the near one.
 * @param[out] blocked The tile in the way, if the reason names one.
 * @param[out] sinking_street The road or track in front that goes down with the mouth, if one does.
 * @return The cost, or the reason why not.
 */
static CommandCost ShapeFlatMouth(DoCommandFlags flags, TileIndex tile, DiagDirection down, bool raise, TileIndex &blocked, TileIndex &sinking_street)
{
	const TileIndex street = tile - TileOffsByDiagDir(down);
	const Axis axis = DiagDirToAxis(down);
	const bool takes_street = !raise && IsValidTile(street) && IsStraightWay(street, axis);
	bool slopes_street = false;
	sinking_street = INVALID_TILE;
	if (takes_street) {
		CommandCost ret = CheckStreetMaySink(street, down, flags);
		if (ret.Failed()) {
			blocked = street;
			return ret;
		}
		slopes_street = GetTileSlope(street) == SLOPE_FLAT;
		sinking_street = street;
	}

	CommandCost cost(ExpensesType::Construction);
	{
		/* Terraforming takes a tile listed as cleared for empty land, as for the far end of a tunnel: the mouth's
		 * tile is paid for already, and the game would not tilt a road. The list is left as it was. */
		AutoRestoreBackup<std::vector<ClearedObjectArea>> cleared(_cleared_object_areas);
		auto hide = [](TileIndex hidden) {
			ClearedObjectArea *area = FindClearedObject(hidden);
			if (area == nullptr) area = &_cleared_object_areas.emplace_back(hidden, TileArea(hidden, 1, 1));
			area->first_tile = INVALID_TILE;
		};
		hide(tile);
		if (takes_street) hide(street);

		auto [ret, money, err_tile] = Command<Commands::TerraformLand>::Do(flags, tile, InclinedSlope(raise ? down : ReverseDiagDir(down)), raise);
		if (ret.Failed()) {
			blocked = err_tile == INVALID_TILE ? tile : err_tile;
			return ret;
		}
		cost.AddCost(ret.GetCost());
	}
	/* The route search keeps the cost of slopes, and track in front now has another one, sloped or flat. */
	if (takes_street && IsPlainRailTile(street) && flags.Test(DoCommandFlag::Execute)) YapfNotifyTrackLayoutChange(street, AxisToTrack(axis));
	if (!slopes_street || !IsNormalRoadTile(street)) return cost;

	/* A road on a slope runs the whole tile, so the end of a street gets its other half. */
	for (RoadTramType rtt : ROADTRAMTYPES_ALL) {
		if (!HasTileRoadType(street, rtt)) continue;
		RoadBits missing = AxisToRoadBits(axis);
		missing.Reset(GetRoadBits(street, rtt));
		if (missing.None()) continue;
		const RoadType type = GetRoadType(street, rtt);
		cost.AddCost(missing.Count() * RoadBuildCost(type));
		if (flags.Test(DoCommandFlag::Execute)) {
			SetRoadBits(street, AxisToRoadBits(axis), rtt);
			UpdateCompanyRoadInfrastructure(type, GetRoadOwner(street, rtt), missing.Count());
			MarkTileDirtyByTile(street);
		}
	}
	return cost;
}

/**
 * Everything the building of a ramp decides before anything changes. Every check is made even after one has failed,
 * so that a preview shows the whole run; the result is the first failure.
 * @param flags Operation to perform; nothing is executed.
 * @return The plan.
 */
static RampPlan PlanRamp(DoCommandFlags flags, TileIndex tile, DiagDirection down, TransportType transport_type, RailType railtype, RoadType roadtype)
{
	RampPlan plan;
	auto fail = [&plan](CommandCost why, TileIndex where) {
		if (plan.result.Failed()) return;
		plan.result = std::move(why);
		plan.blocked = where;
	};

	if (!Company::IsValidID(_current_company) || !IsValidTile(tile) || TileX(tile) == 0 || TileY(tile) == 0 || !IsValidDiagDirection(down)) {
		fail(CMD_ERROR, tile);
		return plan;
	}
	const bool rail = transport_type == TransportType::Rail;
	if (rail ? !ValParamRailType(railtype) : (transport_type != TransportType::Road || !ValParamRoadType(roadtype))) {
		fail(CMD_ERROR, tile);
		return plan;
	}

	/* What stands on the tile is not cleared for a ramp, but trees, fields and rough land are. */
	CommandCost clear(ExpensesType::Construction);
	if (IsRampMouthTile(tile)) {
		fail(CommandCost(STR_ERROR_ANOTHER_RAMP_IN_THE_WAY), tile);
	} else if (HasTileWaterGround(tile)) {
		fail(CommandCost(STR_ERROR_CAN_T_BUILD_ON_WATER), tile);
	} else {
		clear = Command<Commands::LandscapeClear>::Do(DoCommandFlags{flags}.Set(DoCommandFlag::Auto).Reset(DoCommandFlag::Execute), tile);
		if (clear.Failed()) fail(clear, tile);
	}

	auto [tileh, height] = GetTileSlopeZ(tile);
	const bool flat = tileh == SLOPE_FLAT;
	if (!flat && GetInclinedSlopeDirection(tileh) != down) {
		/* Such a slope leads nowhere, so there is no run to show. */
		fail(CommandCost(STR_ERROR_SITE_UNSUITABLE_FOR_RAMP), tile);
		plan.run.push_back(tile);
		return plan;
	}

	/* On flat ground the far edge rises, or if the land does not let it, the near edge sinks. */
	CommandCost shaping(ExpensesType::Construction);
	if (flat && plan.result.Succeeded()) {
		const DoCommandFlags test = DoCommandFlags{flags}.Reset(DoCommandFlag::Execute);
		TileIndex blocked = tile;
		TileIndex street = INVALID_TILE;
		shaping = ShapeFlatMouth(test, tile, down, true, blocked, street);
		if (shaping.Succeeded()) {
			plan.raise = true;
		} else if (height == 0) {
			/* Nothing sinks below the sea. */
			fail(shaping, blocked);
		} else {
			shaping = ShapeFlatMouth(test, tile, down, false, blocked, street);
			if (shaping.Failed()) {
				fail(shaping, blocked);
			} else {
				plan.raise = false;
				plan.street = street;
				height--;
			}
		}
	}

	/* The land itself needs no check: it cannot fall faster than the ramp. */
	TileIndex cur = tile;
	for (int i = 0; i <= height; i++) {
		if (i > 0) cur = NextRampTile(cur, down);
		if (cur == INVALID_TILE) {
			fail(CommandCost(STR_ERROR_RAMP_THROUGH_MAP_BORDER), plan.run.back());
			break;
		}
		CommandCost ret = CheckRampRunTile(cur, height - i);
		if (ret.Failed()) fail(std::move(ret), cur);
		plan.run.push_back(cur);
	}
	plan.height = height;

	/* A tile of a road ramp is a full road tile, which has two road bits. */
	const Money tile_price = _price[Price::BuildTunnel] + (rail ? RailBuildCost(railtype) : 2 * RoadBuildCost(roadtype));
	CommandCost cost(ExpensesType::Construction, tile_price * static_cast<int>(plan.run.size()) + _price[Price::BuildTunnel]);
	if (clear.Succeeded()) cost.AddCost(clear.GetCost());
	if (shaping.Succeeded()) cost.AddCost(shaping.GetCost());
	plan.price = cost.GetCost();
	if (plan.result.Succeeded()) plan.result = std::move(cost);
	return plan;
}

/**
 * What building a ramp would come to, for the tool that shows it before the click. It runs the checks of the command
 * itself, as within a command, and changes nothing. A lack of money does not stop it: the price is what is asked for.
 */
RampPlan PreviewRamp(TileIndex tile, DiagDirection down, TransportType transport_type, RailType railtype, RoadType roadtype)
{
	/* The checks ask other commands, which expect to be part of one. */
	RecursiveCommandCounter nested{};
	AutoRestoreBackup<std::vector<ClearedObjectArea>> cleared(_cleared_object_areas);
	_cleared_object_areas.clear();
	return PlanRamp({}, tile, down, transport_type, railtype, roadtype);
}

/**
 * Build a ramp: a mouth on a slope, which flat ground is first shaped into, and below it and further into the hill
 * one piece for each step down to the plane.
 * @param flags Operation to perform.
 * @param tile The tile of the mouth.
 * @param down The way the ramp descends, which is up the slope of the tile.
 * @param transport_type Rail or road.
 * @param railtype The type of the rail, for a rail ramp.
 * @param roadtype The type of the road or tram, for a road ramp; the other of the two is added by the road commands.
 * @return The cost, or the reason why not.
 */
CommandCost CmdBuildRamp(DoCommandFlags flags, TileIndex tile, DiagDirection down, TransportType transport_type, RailType railtype, RoadType roadtype)
{
	/* Everything is checked before anything changes. */
	RampPlan plan = PlanRamp(flags, tile, down, transport_type, railtype, roadtype);
	if (plan.result.Failed() || !flags.Test(DoCommandFlag::Execute)) return plan.result;

	const bool rail = transport_type == TransportType::Rail;
	Command<Commands::LandscapeClear>::Do(DoCommandFlags{flags}.Set(DoCommandFlag::Auto), tile);
	if (plan.raise.has_value()) {
		TileIndex blocked, street;
		ShapeFlatMouth(flags, tile, down, *plan.raise, blocked, street);
	}
	MakeRampMouth(tile, down);
	int top = plan.height;
	for (TileIndex piece_tile : plan.run) {
		ChangeUndergroundPiece({MapLevel::Underground, piece_tile}, [&](UndergroundPiece &piece) {
			piece.kind = UndergroundKind::Ramp;
			piece.ramp_down = down;
			piece.ramp_top = top--;
			if (rail) {
				piece.rail = {DiagDirToDiagTrack(down), railtype, _current_company};
			} else {
				piece.road[to_underlying(GetRoadTramType(roadtype))] = {AxisToRoadBits(DiagDirToAxis(down)), roadtype, _current_company};
			}
		});
		MarkTileDirtyByTile(piece_tile);
	}
	/* The ramp joins the track in front of its mouth to what lies at its lower end. */
	if (rail) AddTrackToSignalBuffer({MapLevel::Underground, plan.run.back()}, DiagDirToDiagTrack(down), _current_company);
	return plan.result;
}

/**
 * Remove the whole ramp of a mouth.
 * @param mouth The tile of the mouth.
 * @param flags Operation to perform.
 * @return The cost, or the reason why not.
 */
CommandCost ClearRamp(TileIndex mouth, DoCommandFlags flags)
{
	const UndergroundPiece *piece = GetRampPiece(mouth);
	assert(piece != nullptr);
	/* Dynamite takes all a ramp carries, so all of it must be the company's to take. */
	if (piece->rail.tracks.Any()) {
		CommandCost ownership = CheckOwnership(piece->rail.owner);
		if (ownership.Failed()) return ownership;
	}
	for (const UndergroundRoad &road : piece->road) {
		if (road.bits.None()) continue;
		CommandCost ownership = CheckUndergroundRoadOwnership(road.owner, mouth);
		if (ownership.Failed()) return ownership;
	}

	const std::vector<TileIndex> tiles = GetRampTiles(mouth);
	/* A company that goes has taken its trains with it, and what they left reserved goes with the ramp. */
	if (!flags.Test(DoCommandFlag::Bankrupt)) {
		for (TileIndex tile : tiles) {
			CommandCost ret = EnsureUndergroundTrackFree(tile);
			if (ret.Failed()) return ret;
		}
	}
	CommandCost cost(ExpensesType::Construction, _price[Price::ClearTunnel] * static_cast<int>(tiles.size() + 1));
	/* Signals go with the ramp, at what removing them costs. */
	for (TileIndex tile : tiles) {
		if (GetUndergroundPiece({MapLevel::Underground, tile})->rail.signals.Any()) cost.AddCost(_price[Price::ClearSignals]);
	}
	if (flags.Test(DoCommandFlag::Execute)) {
		const bool rail = piece->rail.tracks.Any();
		const DiagDirection down = piece->ramp_down;
		for (TileIndex tile : tiles) {
			ChangeUndergroundPiece({MapLevel::Underground, tile}, [](UndergroundPiece &target) { target = {}; });
			MarkTileDirtyByTile(tile);
		}
		DoClearSquare(mouth);
		/* The blocks the ramp joined part here; a company that goes leaves none of its own behind. */
		if (rail && !flags.Test(DoCommandFlag::Bankrupt)) {
			AddSideToSignalBuffer(OnSurface(TileAddByDiagDir(mouth, ReverseDiagDir(down))), down, _current_company);
			AddSideToSignalBuffer({MapLevel::Underground, TileAddByDiagDir(tiles.back(), down)}, ReverseDiagDir(down), _current_company);
		}
	}
	return cost;
}

/**
 * Convert the whole ramp of a mouth to another rail type.
 * @param mouth The tile of the mouth.
 * @param flags Operation to perform.
 * @param totype The new type.
 * @return The cost, or the reason why not.
 */
CommandCost ConvertRamp(TileIndex mouth, DoCommandFlags flags, RailType totype)
{
	const UndergroundPiece *piece = GetRampPiece(mouth);
	assert(piece != nullptr);
	const RailType type = piece->rail.type;
	if (piece->rail.tracks.None()) return CommandCost(STR_ERROR_NO_SUITABLE_RAILROAD_TRACK);
	/* Electric track passes for plain rail while it is switched off. */
	if (type == totype || (_settings_game.vehicle.disable_elrails && totype == RAILTYPE_RAIL && type == RAILTYPE_ELECTRIC)) {
		return CommandCost(STR_ERROR_NO_SUITABLE_RAILROAD_TRACK);
	}
	CommandCost ownership = CheckOwnership(piece->rail.owner);
	if (ownership.Failed()) return ownership;

	const std::vector<TileIndex> tiles = GetRampTiles(mouth);
	for (TileIndex tile : tiles) {
		CommandCost ret = EnsureUndergroundTrackFree(tile);
		if (ret.Failed()) return ret;
	}
	CommandCost cost(ExpensesType::Construction, RailConvertCost(type, totype) * static_cast<int>(tiles.size()));
	if (flags.Test(DoCommandFlag::Execute)) {
		for (TileIndex tile : tiles) {
			ChangeUndergroundPiece({MapLevel::Underground, tile}, [&](UndergroundPiece &target) {
				target.rail.type = totype;
				target.rail.reservation = {}; // no train holds what is reserved here
			});
			MarkTileDirtyByTile(tile);
		}
	}
	return cost;
}

/**
 * The road or tram type of the ramp that runs below a tile; a mouth shows the types of its ramp.
 * @param tile A tile of the map.
 * @param rtt Road or tram.
 * @return The type, or INVALID_ROADTYPE if no ramp there carries that one.
 */
RoadType GetRampRoadType(TileIndex tile, RoadTramType rtt)
{
	const UndergroundPiece *piece = GetRampPiece(tile);
	if (piece == nullptr || piece->road[to_underlying(rtt)].bits.None()) return INVALID_ROADTYPE;
	return piece->road[to_underlying(rtt)].type;
}

/** As for surface road, anyone may change underground road that belongs to nobody. */
CommandCost CheckUndergroundRoadOwnership(Owner owner, TileIndex tile)
{
	/* The tile names the town in the message, and a town's road without it stops the game. */
	return owner == OWNER_NONE ? CommandCost() : CheckOwnership(owner, tile);
}

/**
 * Add the second of road and tram to a ramp. As in a tunnel, the owner of the first has no say in it.
 * @param mouth The tile of the mouth.
 * @param flags Operation to perform.
 * @param roadtype The type to add.
 * @return The cost, or the reason why not.
 */
CommandCost AddRoadToRamp(TileIndex mouth, DoCommandFlags flags, RoadType roadtype)
{
	const UndergroundPiece *piece = GetRampPiece(mouth);
	assert(piece != nullptr);
	if (piece->rail.tracks.Any()) return CommandCost(STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	const size_t kind = to_underlying(GetRoadTramType(roadtype));
	if (piece->road[kind].bits.Any()) return CommandCost(STR_ERROR_ALREADY_BUILT);

	const RoadBits along = AxisToRoadBits(DiagDirToAxis(piece->ramp_down));
	const std::vector<TileIndex> tiles = GetRampTiles(mouth);
	CommandCost cost(ExpensesType::Construction, (2 * RoadBuildCost(roadtype) + _price[Price::BuildTunnel]) * static_cast<int>(tiles.size()));
	if (flags.Test(DoCommandFlag::Execute)) {
		for (TileIndex tile : tiles) {
			ChangeUndergroundPiece({MapLevel::Underground, tile}, [&](UndergroundPiece &target) { target.road[kind] = {along, roadtype, _current_company}; });
			MarkTileDirtyByTile(tile);
		}
	}
	return cost;
}

/**
 * Take the road or the tramway off a whole ramp that keeps the other one.
 * @param mouth The tile of the mouth.
 * @param flags Operation to perform.
 * @param rtt Road or tram.
 * @param bits The road bits the tool is used on; any along the ramp takes all of it.
 * @return The cost, or the reason why not.
 */
CommandCost RemoveRampRoad(TileIndex mouth, DoCommandFlags flags, RoadTramType rtt, RoadBits bits)
{
	const UndergroundPiece *piece = GetRampPiece(mouth);
	assert(piece != nullptr);
	const UndergroundRoad &road = piece->road[to_underlying(rtt)];
	if (!road.bits.Any(bits)) return CommandCost(rtt == RoadTramType::Tram ? STR_ERROR_THERE_IS_NO_TRAMWAY : STR_ERROR_THERE_IS_NO_ROAD);
	CommandCost ownership = CheckUndergroundRoadOwnership(road.owner, mouth);
	if (ownership.Failed()) return ownership;
	/* The last one goes only with the ramp. */
	if (piece->road[to_underlying(OtherRoadTramType(rtt))].bits.None()) return CommandCost(STR_ERROR_MUST_REMOVE_RAMP_FIRST);

	const std::vector<TileIndex> tiles = GetRampTiles(mouth);
	CommandCost cost(ExpensesType::Construction, (2 * RoadClearCost(road.type) + _price[Price::ClearTunnel]) * static_cast<int>(tiles.size()));
	if (flags.Test(DoCommandFlag::Execute)) {
		for (TileIndex tile : tiles) {
			ChangeUndergroundPiece({MapLevel::Underground, tile}, [&](UndergroundPiece &target) { target.road[to_underlying(rtt)] = {}; });
			MarkTileDirtyByTile(tile);
		}
	}
	return cost;
}

/**
 * Convert the road or the tramway of a whole ramp to another type.
 * @param mouth The tile of the mouth.
 * @param flags Operation to perform.
 * @param totype The new type, which says whether the road or the tramway is meant.
 * @return The cost, or the reason why not.
 */
CommandCost ConvertRampRoad(TileIndex mouth, DoCommandFlags flags, RoadType totype)
{
	const UndergroundPiece *piece = GetRampPiece(mouth);
	assert(piece != nullptr);
	const RoadTramType rtt = GetRoadTramType(totype);
	const UndergroundRoad &road = piece->road[to_underlying(rtt)];
	if (road.bits.None() || road.type == totype) {
		return CommandCost(rtt == RoadTramType::Tram ? STR_ERROR_NO_SUITABLE_TRAMWAY : STR_ERROR_NO_SUITABLE_ROAD);
	}
	CommandCost ownership = CheckUndergroundRoadOwnership(road.owner, mouth);
	if (ownership.Failed()) return ownership;

	const std::vector<TileIndex> tiles = GetRampTiles(mouth);
	CommandCost cost(ExpensesType::Construction, 2 * RoadConvertCost(road.type, totype) * static_cast<int>(tiles.size()));
	if (flags.Test(DoCommandFlag::Execute)) {
		for (TileIndex tile : tiles) {
			ChangeUndergroundPiece({MapLevel::Underground, tile}, [&](UndergroundPiece &target) { target.road[to_underlying(rtt)].type = totype; });
			MarkTileDirtyByTile(tile);
		}
	}
	return cost;
}
