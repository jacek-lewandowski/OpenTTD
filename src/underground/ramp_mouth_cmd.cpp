/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file ramp_mouth_cmd.cpp The mouth of a ramp on the surface: a tile of its own, drawn as a tunnel mouth. */

#include "../stdafx.h"
#include "underground_ramp.h"
#include "ramp_mouth_map.h"
#include "underground_map.h"
#include "../base_station_base.h"
#include "../command_func.h"
#include "../landscape.h"
#include "../rail.h"
#include "../road.h"
#include "../track_func.h"
#include "../tile_cmd.h"
#include "../tunnelbridge.h"
#include "../viewport_func.h"
#include "../settings_type.h"

#include "../table/strings.h"

#include "../safeguards.h"

static void DrawTile_RampMouth(TileInfo *ti)
{
	const bool rail = GetRampPiece(ti->tile)->rail.tracks.Any();
	DrawTunnelMouth(ti, GetRampMouthDirection(ti->tile), rail ? TransportType::Rail : TransportType::Road, GetTileRailType(ti->tile),
			GetRampRoadType(ti->tile, RoadTramType::Road), GetRampRoadType(ti->tile, RoadTramType::Tram), HasRampMouthSnowOrDesert(ti->tile), false);
}

static int GetSlopePixelZ_RampMouth(TileIndex tile, uint x, uint y, bool ground_vehicle)
{
	auto [tileh, z] = GetTilePixelSlope(tile);
	/* As in a tunnel mouth, vehicles stay level. */
	if (ground_vehicle) return z;
	return z + GetPartialPixelZ(x & 0xF, y & 0xF, tileh);
}

static CommandCost ClearTile_RampMouth(TileIndex tile, DoCommandFlags flags)
{
	/* What builds over things asks with Auto; only dynamite takes the ramp away. */
	if (flags.Test(DoCommandFlag::Auto)) return CommandCost(STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	return ClearRamp(tile, flags);
}

/** What a piece carries, for land information. */
static void DescribePiece(const UndergroundPiece &underground, TileDesc &td)
{
	const UndergroundPiece *piece = &underground;
	const bool ramp = piece->kind == UndergroundKind::Ramp;
	if (piece->rail.tracks.Any()) {
		const RailTypeInfo *rti = GetRailTypeInfo(piece->rail.type);
		td.str = ramp ? STR_LAI_RAMP_DESCRIPTION_RAILROAD : STR_LAI_UNDERGROUND_RAILROAD;
		/* Signals are named as on the surface, those of the first two tracks that have them. */
		std::optional<SignalType> first;
		for (Track track : piece->rail.tracks) {
			if (!piece->rail.signals.Any(TrackToTrackdirBits(track))) continue;
			const SignalType type = static_cast<SignalType>(GB(piece->rail.signal_types, to_underlying(track) * 3, 3));
			td.str = GetSignalDescription(first.value_or(type), type);
			if (!first.has_value()) first = type;
		}
		/* A platform is described as one above: the description, the owner and the day its station was built. */
		if (piece->kind == UndergroundKind::Platform) {
			td.str = STR_LAI_UNDERGROUND_STATION;
			td.build_date = BaseStation::Get(piece->station)->build_date;
		}
		td.owner[0] = piece->rail.owner;
		td.rail_speed = rti->max_speed;
		td.railtype = rti->strings.name;
		return;
	}

	/* As at a road tunnel: one owner, or one line each where road and tram differ. */
	const UndergroundRoad &road = piece->road[to_underlying(RoadTramType::Road)];
	const UndergroundRoad &tram = piece->road[to_underlying(RoadTramType::Tram)];
	td.str = ramp ? STR_LAI_RAMP_DESCRIPTION_ROAD : road.bits.Any() ? STR_LAI_UNDERGROUND_ROAD : STR_LAI_UNDERGROUND_TRAMWAY;
	td.owner[0] = road.bits.Any() ? road.owner : tram.owner;
	if (road.bits.Any()) {
		const RoadTypeInfo *rti = GetRoadTypeInfo(road.type);
		td.roadtype = rti->strings.name;
		td.road_speed = rti->max_speed / 2;
	}
	if (tram.bits.Any()) {
		const RoadTypeInfo *rti = GetRoadTypeInfo(tram.type);
		td.tramtype = rti->strings.name;
		td.tram_speed = rti->max_speed / 2;
	}
	if (road.bits.Any() && tram.bits.Any() && road.owner != tram.owner) {
		td.owner_type[1] = STR_LAND_AREA_INFORMATION_ROAD_OWNER;
		td.owner[1] = road.owner;
		td.owner_type[2] = STR_LAND_AREA_INFORMATION_TRAM_OWNER;
		td.owner[2] = tram.owner;
	}
}

static void GetTileDesc_RampMouth(TileIndex tile, TileDesc &td)
{
	DescribePiece(*GetRampPiece(tile), td);
}

/** Land information about what lies below a tile. */
void GetUndergroundTileDesc(TileIndex tile, TileDesc &td)
{
	const UndergroundPiece *piece = GetUndergroundPiece({MapLevel::Underground, tile});
	if (piece == nullptr) {
		td.str = STR_LAI_UNDERGROUND_NOTHING;
		td.owner[0] = OWNER_NONE;
		return;
	}
	DescribePiece(*piece, td);
}

/* Snow and desert as at a tunnel mouth, from the height of the way in. */
static void TileLoop_RampMouth(TileIndex tile)
{
	const bool snow_or_desert = HasRampMouthSnowOrDesert(tile);
	bool now = snow_or_desert;
	switch (_settings_game.game_creation.landscape) {
		case LandscapeType::Arctic: now = GetTileZ(tile) > GetSnowLine(); break;
		case LandscapeType::Tropic: now = snow_or_desert || GetTropicZone(tile) == TropicZone::Desert; break;
		default: break;
	}
	if (now == snow_or_desert) return;
	SetRampMouthSnowOrDesert(tile, now);
	MarkTileDirtyByTile(tile);
}

static CommandCost TerraformTile_RampMouth(TileIndex, DoCommandFlags, int, Slope)
{
	return CommandCost(STR_ERROR_MUST_REMOVE_RAMP_FIRST);
}

/* Bridges may pass over a mouth, as over a tunnel mouth. */
static CommandCost CheckBuildAbove_RampMouth(TileIndex, DoCommandFlags, Axis, int)
{
	return CommandCost();
}

/** TileTypeProcs definitions for TileType::RampMouth tiles. The track of a ramp, its mouth included, lies on its pieces below (RailStep leads there), so the tile itself has no track status. */
extern const TileTypeProcs _tile_type_rampmouth_procs = {
	.draw_tile_proc = DrawTile_RampMouth,
	.get_slope_pixel_z_proc = GetSlopePixelZ_RampMouth,
	.clear_tile_proc = ClearTile_RampMouth,
	.get_tile_desc_proc = GetTileDesc_RampMouth,
	.tile_loop_proc = TileLoop_RampMouth,
	.terraform_tile_proc = TerraformTile_RampMouth,
	.check_build_above_proc = CheckBuildAbove_RampMouth,
};
