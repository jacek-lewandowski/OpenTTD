/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_station.h Rail stations with platforms underground: what a station derives from its pieces. */

#ifndef UNDERGROUND_STATION_H
#define UNDERGROUND_STATION_H

#include "../command_type.h"

struct Station;

CommandCost RemoveUndergroundStationPlatforms(DoCommandFlags flags, Station *st);
void UpdateUndergroundStation(Station *st, bool adding);
void RebuildUndergroundStationAreas();
bool AreUndergroundStationsSound();

#endif /* UNDERGROUND_STATION_H */
