/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_ramp.h Ramps between the surface and the underground. */

#ifndef UNDERGROUND_RAMP_H
#define UNDERGROUND_RAMP_H

#include "../command_type.h"
#include "../direction_type.h"
#include "../transport_type.h"
#include "../rail_type.h"
#include "../road_type.h"
#include "../road_func.h"
#include "../track_type.h"
#include "underground_type.h"

struct Train;

/**
 * A ramp carries rail, or road and tram. That of a mouth on ground of height h is h + 1 pieces on the underground level, the first below the mouth, each
 * falling one step; a piece's ramp_top is the height of its upper edge, so the first has h and the last 0.
 */
/** What building a ramp decides before anything changes. */
struct RampPlan {
	CommandCost result{ExpensesType::Construction}; ///< The cost, or the first reason why not.
	Money price = 0;                  ///< What the run would cost, also when something is in the way.
	std::vector<TileIndex> run;       ///< The tiles the ramp would take, the mouth first.
	TileIndex blocked = INVALID_TILE; ///< The first tile in the way.
	std::optional<bool> raise;        ///< On flat ground: \c true if the far edge rises, \c false if the near edge sinks.
	TileIndex street = INVALID_TILE;  ///< The road or track in front that goes down with the near edge.
	int height = 0;                   ///< Height of the way in.
};

CommandCost EnsureUndergroundTrackFree(TileIndex tile);

/* The removals leave it to their caller to extend the paths that ended in front of a signal taken away. A command
 * that takes several pieces does that once, at its end: a path that grew on the way could reach a piece still to be
 * taken, which would then be refused although the test run accepted it. */
CommandCost RemoveUndergroundSignals(DoCommandFlags flags, TileIndex tile, Track track, std::vector<Train *> &trains);
CommandCost RemoveUndergroundTrack(DoCommandFlags flags, TileIndex tile, Track track, std::vector<Train *> &trains);
void ExtendPaths(const std::vector<Train *> &trains);

RampPlan PreviewRamp(TileIndex tile, DiagDirection down, TransportType transport_type, RailType railtype, RoadType roadtype);

std::vector<TileIndex> GetRampTiles(TileIndex mouth);
TileIndex FindRampMouth(TileIndex tile);
const UndergroundPiece *GetRampPiece(TileIndex tile);
bool IsRampInTunnelWay(TileIndex tile, int z);
bool AreRampsWhole();

struct TileDesc;
void GetUndergroundTileDesc(TileIndex tile, TileDesc &td);

CommandCost ClearRamp(TileIndex mouth, DoCommandFlags flags);
CommandCost ConvertRamp(TileIndex mouth, DoCommandFlags flags, RailType totype);

RoadType GetRampRoadType(TileIndex tile, RoadTramType rtt);
CommandCost CheckUndergroundRoadOwnership(Owner owner, TileIndex tile);
CommandCost AddRoadToRamp(TileIndex mouth, DoCommandFlags flags, RoadType roadtype);
CommandCost RemoveRampRoad(TileIndex mouth, DoCommandFlags flags, RoadTramType rtt, RoadBits bits);
CommandCost ConvertRampRoad(TileIndex mouth, DoCommandFlags flags, RoadType totype);

#endif /* UNDERGROUND_RAMP_H */
