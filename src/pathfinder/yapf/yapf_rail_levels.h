/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file yapf_rail_levels.h The rail searches over both levels, the surface and the underground.
 *
 * The game asks the searches of yapf.h, which search the surface only and hand over to these when they meet a ramp
 * mouth the train can enter, or start here where an end of the train or of its reserved path is below. They are
 * declared for those, and for a test to ask them directly.
 */

#ifndef YAPF_RAIL_LEVELS_H
#define YAPF_RAIL_LEVELS_H

#include "../../track_type.h"
#include "../../underground/underground_type.h"
#include "../../vehicle_type.h"
#include "../pathfinder_type.h"

Trackdir YapfLevelsChooseRailTrack(const Train *v, bool &path_found, bool reserve_track = false, struct PBSTileInfo *target = nullptr, TileIndex *dest = nullptr);
bool YapfLevelsCheckReverse(const Train *v, MapLocation forward, Trackdir forward_td, MapLocation reverse, Trackdir reverse_td, int reverse_penalty);
FindDepotData YapfLevelsFindNearestDepot(const Train *v, MapLocation forward, Trackdir forward_td, MapLocation reverse, Trackdir reverse_td, int max_penalty, int reverse_penalty);
bool YapfLevelsFindNearestSafeTile(const Train *v, MapLocation location, Trackdir td, bool override_railtype);

#endif /* YAPF_RAIL_LEVELS_H */
