/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file rail_location.h Track at a location on either level. This is the one place that reads an underground piece as track.
 *
 * A location of the surface answers from the map arrays, as the game always has. A mouth has no track there: its
 * track is the ramp piece below it.
 */

#ifndef RAIL_LOCATION_H
#define RAIL_LOCATION_H

#include "../company_type.h"
#include "../direction_type.h"
#include "../rail_type.h"
#include "../signal_type.h"
#include "../station_type.h"
#include "../track_type.h"
#include "underground_type.h"

MapLocation RailStep(MapLocation from, DiagDirection dir);

TrackStatus GetRailTrackStatus(MapLocation location, DiagDirection side = DiagDirection::Invalid);
RailType GetRailTypeAt(MapLocation location);
Owner GetRailOwnerAt(MapLocation location);
int GetRailZ(MapLocation location, int x, int y);
bool IsRailUphill(MapLocation location, Trackdir trackdir);

bool HasSignalsAt(MapLocation location);
bool HasSignalOnTrackdirAt(MapLocation location, Trackdir trackdir);
bool HasOnewaySignalBlockingTrackdirAt(MapLocation location, Trackdir trackdir);
bool HasBlockSignalOnTrackdirAt(MapLocation location, Trackdir trackdir);
bool HasPbsSignalOnTrackdirAt(MapLocation location, Trackdir trackdir);
SignalType GetSignalTypeAt(MapLocation location, Track track);
SignalState GetSignalStateAt(MapLocation location, Trackdir trackdir);
void SetSignalStateAt(MapLocation location, Trackdir trackdir, SignalState state);

StationID GetStationIndexAt(MapLocation location);
StationID GetRailStationAt(MapLocation location);
bool IsRailStationPlatformAt(MapLocation location);
bool IsCompatiblePlatformAt(MapLocation location, MapLocation start);
bool HasPlatformReservationAt(MapLocation location);
void SetPlatformReservationAt(MapLocation location, bool reserved);
bool HasWholePlatformReservationAt(MapLocation location);
void SetWholePlatformReservationAt(MapLocation location, bool reserved);
uint GetRailPlatformLength(MapLocation location);
uint GetRailPlatformLength(MapLocation location, DiagDirection ahead);

#endif /* RAIL_LOCATION_H */
