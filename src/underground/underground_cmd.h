/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_cmd.h Commands that build underground, named after their surface twins. */

#ifndef UNDERGROUND_CMD_H
#define UNDERGROUND_CMD_H

#include "../command_type.h"
#include "../direction_type.h"
#include "../road_func.h"
#include "../rail_type.h"
#include "../signal_type.h"
#include "../station_type.h"
#include "../road_type.h"
#include "../track_type.h"
#include "../transport_type.h"

CommandCost CmdBuildUndergroundRail(DoCommandFlags flags, TileIndex tile, RailType railtype, Track track);
CommandCost CmdRemoveUndergroundRail(DoCommandFlags flags, TileIndex tile, Track track);
CommandCost CmdBuildUndergroundRailLong(DoCommandFlags flags, TileIndex end_tile, TileIndex start_tile, RailType railtype, Track track);
CommandCost CmdRemoveUndergroundRailLong(DoCommandFlags flags, TileIndex end_tile, TileIndex start_tile, Track track);
CommandCost CmdConvertUndergroundRail(DoCommandFlags flags, TileIndex tile, TileIndex area_start, RailType totype, bool diagonal);
CommandCost CmdBuildUndergroundRoad(DoCommandFlags flags, TileIndex tile, RoadType roadtype, RoadBits bits);
CommandCost CmdRemoveUndergroundRoad(DoCommandFlags flags, TileIndex tile, RoadTramType rtt, RoadBits bits);
CommandCost CmdBuildUndergroundRoadLong(DoCommandFlags flags, TileIndex end_tile, TileIndex start_tile, RoadType roadtype, Axis axis, bool start_half, bool end_half);
CommandCost CmdRemoveUndergroundRoadLong(DoCommandFlags flags, TileIndex end_tile, TileIndex start_tile, RoadType roadtype, Axis axis, bool start_half, bool end_half);
CommandCost CmdConvertUndergroundRoad(DoCommandFlags flags, TileIndex tile, TileIndex area_start, RoadType totype, bool diagonal);
CommandCost CmdClearUndergroundArea(DoCommandFlags flags, TileIndex tile, TileIndex start_tile, bool diagonal);
CommandCost CmdBuildUndergroundSignal(DoCommandFlags flags, TileIndex tile, Track track, SignalType sigtype, SignalVariant sigvar, bool convert_signal, bool skip_existing_signals, bool ctrl_pressed, SignalType cycle_start, SignalType cycle_stop, uint8_t num_dir_cycle, uint8_t signals_copy);
CommandCost CmdRemoveUndergroundSignal(DoCommandFlags flags, TileIndex tile, Track track);
CommandCost CmdBuildUndergroundSignalLong(DoCommandFlags flags, TileIndex tile, TileIndex end_tile, Track track, SignalType sigtype, SignalVariant sigvar, bool mode, bool autofill, bool minimise_gaps, uint8_t signal_density);
CommandCost CmdRemoveUndergroundSignalLong(DoCommandFlags flags, TileIndex tile, TileIndex end_tile, Track track, bool autofill);
CommandCost CmdBuildUndergroundRailStation(DoCommandFlags flags, TileIndex tile_org, RailType railtype, Axis axis, uint8_t numtracks, uint8_t plat_len, StationID station_to_join, bool adjacent);
CommandCost CmdRemoveFromUndergroundRailStation(DoCommandFlags flags, TileIndex start, TileIndex end, bool keep_rail);
CommandCost CmdBuildRamp(DoCommandFlags flags, TileIndex tile, DiagDirection down, TransportType transport_type, RailType railtype, RoadType roadtype);

DEF_CMD_TRAIT(Commands::BuildUndergroundRail, CmdBuildUndergroundRail, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::RemoveUndergroundRail, CmdRemoveUndergroundRail, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::BuildUndergroundRailLong, CmdBuildUndergroundRailLong, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::RemoveUndergroundRailLong, CmdRemoveUndergroundRailLong, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::ConvertUndergroundRail, CmdConvertUndergroundRail, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::ClearUndergroundArea, CmdClearUndergroundArea, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::BuildUndergroundRailStation, CmdBuildUndergroundRailStation, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::RemoveFromUndergroundRailStation, CmdRemoveFromUndergroundRailStation, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::BuildRamp, CmdBuildRamp, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::BuildUndergroundRoad, CmdBuildUndergroundRoad, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::RemoveUndergroundRoad, CmdRemoveUndergroundRoad, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::BuildUndergroundRoadLong, CmdBuildUndergroundRoadLong, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::RemoveUndergroundRoadLong, CmdRemoveUndergroundRoadLong, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::ConvertUndergroundRoad, CmdConvertUndergroundRoad, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::BuildUndergroundSignal, CmdBuildUndergroundSignal, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::RemoveUndergroundSignal, CmdRemoveUndergroundSignal, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::BuildUndergroundSignalLong, CmdBuildUndergroundSignalLong, CommandFlags{}, CommandType::LandscapeConstruction)
DEF_CMD_TRAIT(Commands::RemoveUndergroundSignalLong, CmdRemoveUndergroundSignalLong, CommandFlags{}, CommandType::LandscapeConstruction)

#endif /* UNDERGROUND_CMD_H */
