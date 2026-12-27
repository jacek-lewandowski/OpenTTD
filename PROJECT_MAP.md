# Project map

OpenTTD is a transport business simulation game written in C++, built with CMake.
Every peer in network play runs the same deterministic simulation; changes requested by players and scripts reach it as commands.
This file is an index: it says where things are, not how they behave.

## Top level

| Directory | Content |
|---|---|
| `src/` | All source code |
| `cmake/` | Build modules, find-scripts, packaging |
| `docs/` | Developer and format documentation |
| `regression/` | Script-API regression tests |
| `media/` | Icons and the bundled base set sources (`media/baseset/`) |
| `bin/` | Script API compatibility files for AI and GameScript, example console scripts |
| `os/` | Platform-specific packaging files |
| `fork/tools/` | This fork's own scripts: measurements (`bench.py`), end-to-end checks of joining and of equal simulation (`queuecheck.py`, `tailcheck.py`, `synccheck.py`, `statecmp.py`), long routes on an 8192 map (`longroute.py` with the company in `longroute_ai/`), releases (`publish.py`, `release.sh`, `releasecheck.py`); the underground's tables and pictures (`underground_tables.py`), how long the view takes to draw and whether two programs draw the same pixels (`draw_speed.py`), a sync check with building underground, or with trains running there, both players building stations while trains serve them (`underground_sync.py`, `--trains`), a line with stations built in a player's game and served by its add-on trains (`underground_family.py`, on the lab build's commands), what the underground costs the surface and how a line in use loads the game (`underground_lab.py`: a scratch patch from `underground_lab/`, never part of the game), and its refusals and pictures in the running game (`underground_oway.py`, `underground_pictures.py`, on the savegames of `underground_scenes.py`, which the hidden test case in `src/tests/underground_scenes.cpp` builds: the prototype's states, stations and trains among them, and the lines of the sync check), that the road and tram tools are off underground while what was built there loads and runs (`underground_road_off.py`, `underground_road_play.py`), the long Polish town-name add-on (`polish_towns.py`, checked by `polish_towns_check.py`); which code reads a vehicle's tile or position, as the compiler sees it (`vehicle_census.py`); see `fork/tools/README.md` |

## File naming in `src/`

| Pattern | Content | Example |
|---|---|---|
| `*_cmd.cpp` | Commands and the simulation code of a domain, including its tile procedures | `rail_cmd.cpp` |
| `*_cmd.h` | Command declarations and their `DEF_CMD_TRAIT` entries | `rail_cmd.h` |
| `*_gui.cpp`, `*_gui.h` | Windows of a domain | `rail_gui.cpp` |
| `*_map.h` | Accessors for the per-tile map bits of a tile type | `rail_map.h` |
| `*_base.h` | Core classes of a domain, often pool items; some domains put them in a header without the suffix (`town.h`, `industry.h`) | `depot_base.h` |
| `*_func.h` | Free function declarations | `company_func.h` |
| `*_type.h` | Types, enums and constants | `map_type.h` |
| `*_internal.h` | Declarations private to a subsystem | `settings_internal.h` |
| `widgets/*_widget.h` | Widget identifier enums of the windows | `widgets/smallmap_widget.h` |
| `saveload/*_sl.cpp` | Savegame chunk handlers of a domain | `saveload/town_sl.cpp` |
| `table/` | Static data tables | `table/sprites.h` |

## Subsystems (paths under `src/`)

- **Map and landscape**: `map_func.h` (`Tile`, `Map`), `map.cpp`, `landscape.cpp`, `tile_cmd.h` (`TileTypeProcs`, the per-tile-type dispatch table `_tile_type_procs`). World generation: `genworld.cpp`, `tgp.cpp`, `heightmap.cpp`.
- **Tile loop**: `RunTileLoop` in `landscape.cpp` calls each tile type's `tile_loop_proc`.
- **Vehicles**: `vehicle.cpp`, `vehicle_base.h`, `train_cmd.cpp`, `roadveh_cmd.cpp`, `ship_cmd.cpp`, `aircraft_cmd.cpp`, `order_cmd.cpp`.
- **Stations and cargo**: `station_cmd.cpp`, `station_base.h`, `cargopacket.cpp`, `cargoaction.cpp`.
- **Towns**: `town_cmd.cpp`, `town.h`. **Industries**: `industry_cmd.cpp`, `industry.h`.
- **Economy**: `economy.cpp`, `company_cmd.cpp`, `subsidy.cpp`.
- **Commands**: `command.cpp`, `command_func.h`, `command_type.h`; every change requested by a player or script is a command.
- **Pathfinder**: `pathfinder/yapf/` (rail, road, ship; the rail search of the surface hands over at a ramp mouth to the search over both levels in `yapf_rail_levels.{h,hpp}`, whose costs and path reservation repeat those of `yapf_costrail.hpp` and `CYapfReserveTrack` for a location, so a change to the one belongs in the other), `pathfinder/water_regions.cpp` (ship region graph), `pbs.cpp` (path reservation).
- **Link graph** (cargo distribution): `linkgraph/`; `LinkGraphSchedule` runs `LinkGraphJob`s.
- **Network**: `network/network.cpp` (main loop), `network_server.cpp`, `network_client.cpp`, `network_command.cpp`; packets and sockets in `network/core/`.
- **Saveload**: `saveload/saveload.cpp` (format, compression filters), `saveload/saveload.h` (`SaveLoadVersion`), `saveload/afterload.cpp` (`AfterLoadGame`, conversions), `saveload/compat/` (old field layouts).
- **NewGRF**: `newgrf.cpp` (`LoadNewGRF`), `newgrf/` (loading, split by action; action 0 also by feature), `newgrf_*.cpp` (runtime callbacks per feature).
- **Underground** (fork): `underground/`. Levels and the record (`underground_type.h`), pieces by location (`underground_map.h`), commands (`underground_cmd.h`, `underground_rail_cmd.cpp`, `underground_road_cmd.cpp`, `underground_signal_cmd.cpp`: signals on the plane and on ramps, on the same side bits as surface rail), track at a location of either level (`rail_location.h`: the step through a mouth, and the only place that reads a piece as track; the follower over both levels is `CFollowTrackRailLevels` in `pathfinder/follow_track.hpp`; platforms of either level are read there too, and the follower passes a platform below in one step, so the search over both levels in `pathfinder/yapf/yapf_rail_levels.hpp` and the reservations in `pbs.cpp` hold, free and find a platform as a whole), stations with platforms below (`underground_station.h`: the station's derived area `Station::underground_platforms`, `UpdateUndergroundStation` after platform pieces change, the rebuild and check after loading; `underground_station_cmd.cpp`: building and removing platforms at the surface's prices, joining by the surface's rules, which see platforms below in `GetStationAround`), what companies own underground (`underground_company.h`: the infrastructure counts, buy-out and bankruptcy; commands change a piece only through `ChangeUndergroundPiece`, which also empties the rail search's cache), console `underground` (`underground_console.cpp`), ramps for rail or for road and tram (`underground_ramp.h`) and their mouth, the tool (`underground_ramp_gui.h`: the way down, the preview by `PreviewRamp`, which is the command's own plan and changes nothing, and the click; the other toolbars post underground commands by `GetPlacementLevel` and name their levels in `GetPlacementLevels`; of the road and tram toolbars only dynamite works underground), the tile type `RampMouth` (`ramp_mouth_map.h`, `ramp_mouth_cmd.cpp`; `IsPortalTile` covers it and tunnel mouths; `DrawTunnelMouth` in `tunnelbridge_cmd.cpp` draws both), the view (`underground_view.h`: the only projection to and from the screen, the dark flat map, the buildings on it as glass and lines, underground track, road and tramway, `LevelDrop`: how much lower names, floating texts, the clicks on them and sounds lie there; a level per viewport in `viewport.cpp`; station names by level: `GetStationSignString` in `station_cmd.cpp` says which name carries a sign of the other level, `ViewportSign` keeps a width per level, `IsViewportSignShown` hides by the two settings for levels, and the signs are characters of the game's font in `openttd.grf`, made by `fork/tools/underground_tables.py`; going to a thing by `ScrollMainWindowToThing`, to a bare place by `ScrollMainWindowToTile`, which keeps the level), console `drawtest` (`draw_test.h`: how long the main view takes to draw). Savegame chunk `UGPC` (`saveload/underground_sl.cpp`), written only when something is underground; `IsUndergroundSupported` (`underground_map.h`) refuses a loaded game with what this build has no commands for, and `AreRampsWhole` (`underground_ramp.h`) one whose mouths and ramp pieces do not belong together. Which vehicles are below is in the chunk `UGVH` (`saveload/underground_sl.cpp`); a loaded game whose trains do not stand where their level says is refused (`AreVehiclesOnTheirLevel`). A vehicle's level is `Vehicle::level` beside its tile (`vehicle_base.h`) and the queries for vehicles on a tile take a location (`vehicle_func.h`); only trains leave the surface, and a viewport draws and clicks the vehicles of its own level.
- **Script, AI, GameScript**: `script/` (Squirrel host), `script/api/` (the API exposed to scripts), `ai/`, `game/`.
- **Windows and GUI**: `window.cpp`, `window_gui.h`, `widget.cpp`, `widgets/`, `*_gui.cpp`.
- **Viewport and blitters**: `viewport.cpp`, `gfx.cpp`, `spritecache.cpp`, `spriteloader/`, `blitter/`.
- **Video, sound, music drivers**: `video/`, `sound/`, `music/`; base class in `driver.h`.
- **Settings**: definitions in `table/settings/*.ini`, turned into `table/settings.h` at build time by `settingsgen/` and included by `settings_table.cpp`; value structs in `settings_type.h`, config file handling in `settings.cpp`, window in `settings_gui.cpp`.
- **Strings**: `lang/english.txt` is the master; `strgen/` generates the headers and compiled languages; `strings.cpp` (`GetString`) formats them.
- **Timers**: `timer/` (tick, calendar, economy, realtime, window timers).
- **Core utilities**: `core/` (pools, random, math, bitsets), `misc/`.
- **Tests**: `tests/` (Catch2 unit tests, target `openttd_test`), `regression/` at the repository root (runs scripted games).
- **Third party**: `3rdparty/`.

## To change X, look in Y

| X | Look in |
|---|---|
| Map size limits | `MIN_MAP_SIZE_BITS`, `MAX_MAP_SIZE_BITS` in `map_type.h`; `Map::IsValidSize` in `map.cpp`; `feedbacks` in `RunTileLoop`; `max_height` in `tgp.cpp`; `DecrementTreeCounter` in `tree_cmd.cpp`; `GetShipRegionNodeLimit` in `pathfinder/yapf/yapf_ship_regions.cpp`; `MaxRoadSegmentTiles` in `pathfinder/yapf/yapf_road.cpp`, the longer side of the map and never below 4096; `game_creation.map_x` / `map_y` in `table/settings/world_settings.ini`; `BuildMapsizeDropDown` in `genworld_gui.cpp`; `MAX_HEIGHTMAP_SIDE_LENGTH_IN_PIXELS` in `heightmap.cpp`; `map_width` in `network/core/network_game_info.h`; `CalculateCoverageLine` in `landscape.cpp`; `ScaleObjectAmount` in `object_cmd.cpp`; `INSPECT_INDEX_BITS` in `newgrf_debug_gui.cpp`; `SMALLMAP_SPARSE_ZOOM` in `smallmap_gui.h` |
| Main game loop, per-tick work | `GameLoop` and `StateGameLoop` in `openttd.cpp`; `CallVehicleTicks` in `vehicle.cpp`; `CallLandscapeTick` in `landscape.cpp` (`OnTick_Town`, `OnTick_Trees`, `OnTick_Station`, `OnTick_Industry`, `OnTick_Companies`, `OnTick_LinkGraph`; `OnTick_Trees` is in `tree_cmd.cpp`); `AnimateAnimatedTiles` in `animated_tile.cpp`; `timer/timer_game_tick.h` |
| Tile loop | `RunTileLoop` in `landscape.cpp`; `TileLoopProc` / `tile_loop_proc` in `tile_cmd.h`; implementations in the `*_cmd.cpp` files |
| Map array storage | `Tile::TileBase`, `Tile::TileExtended`, `base_tiles`, `extended_tiles` in `map_func.h`; `TileIndex` in `tile_type.h`; `Map::Allocate`; chunk handlers in `saveload/map_sl.cpp`; bit layout in `docs/landscape.html` |
| Viewport drawing | `ViewportDoDraw`, `ViewportAddLandscape`, `ViewportSortParentSprites`, `Window::DrawViewport`, `MarkAllViewportsDirty`, `RebuildViewportKdtree` in `viewport.cpp`; `draw_tile_proc` in `tile_cmd.h`; `AddDirtyBlock`, `DrawDirtyBlocks` in `gfx.cpp`; `UpdateWindows` in `window.cpp` |
| Minimap | `SmallMapWindow`, `DrawSmallMapColumn`, the `GetSmallMap*Pixels` functions in `smallmap_gui.cpp` |
| Savegame compression | `_saveload_formats`, `GetSavegameFormat`, `SaveFileToDisk`, `SaveWithFilter`, `LoadWithFilter` in `saveload/saveload.cpp`; filter interfaces in `saveload/saveload_filter.h` |
| Client join and map download | Server: `PacketWriter`, `SendMap`, `CheckNextClientToSendMap` in `network/network_server.cpp`. Client: `ReceiveServerMapBegin`, `ReceiveServerMapSize`, `ReceiveServerMapData`, `ReceiveServerMapDone` in `network/network_client.cpp`. Drop rules (`DownloadWatch`, `LoadingAllowance`, `CatchUpWatch`) in `network/network_join.cpp`, applied in `NetworkServer_Tick`; settings `network.join_min_rate` and `network.join_savegame_format` in `table/settings/network_settings.ini`. Catch-up after loading: `CatchUp` in `network/network_client.cpp`, the shared rule `HasCaughtUp`; the lost-connection message: `ShowClientConnectionLostError` |
| Making a release of this fork | `fork/tools/publish.py` (public copy, tag), `.github/workflows/bigmaps-build.yml` (packages), `fork/tools/release.sh` (local build); version string from `cmake/scripts/FindVersion.cmake` |
| Command distribution | `NetworkSendCommand`, `DistributeCommandPacket`, `NetworkDistributeCommands`, `NetworkSyncCommandQueue`, `NetworkExecuteLocalCommandQueue` in `network/network_command.cpp`; settings `commands_per_frame`, `commands_per_frame_server`, `frame_freq` in `table/settings/network_settings.ini` |
| Client catch-up | `NetworkGameLoop` in `network/network.cpp`; `ClientNetworkGameSocketHandler::GameLoop`, `ReceiveServerFrame` in `network/network_client.cpp`; lag checks in `NetworkServer_Tick` (`network/network_server.cpp`) |
| Desync checks | `_sync_seed_1` in `network/network.cpp`; `sync_freq` and `SendSync` in `network/network_server.cpp`; `ReceiveServerSync` and the comparison in `ClientNetworkGameSocketHandler::GameLoop` (`network/network_client.cpp`); `CheckCaches` in `cachecheck.cpp` |
| Performance measurement | `PerformanceElement`, `PerformanceMeasurer`, `PerformanceAccumulator` in `framerate_type.h`; window and `ConPrintFramerate` in `framerate_gui.cpp`; console commands `fps`, `fps_wnd` in `console_cmds.cpp` |

## Coupling register

What the tree cannot show: names and formats read outside this repository. At its definition each carries a comment starting `READ OUTSIDE:`.

| Name or format | Read by |
|---|---|
| Packets of the game protocol, `ClientMapProgress` included (`network/core/tcp_game.h`) | The other players' computers; only builds with the same version string connect |
| Settings `network.join_min_rate`, `network.join_savegame_format` | Each player's `openttd.cfg`; a renamed setting is silently back at its default |
| Savegames and the map sent to a joining client, lzma-compressed (`saveload/saveload.cpp`) | The unmodified game, up to 4096 |
| `OPENTTD_SPRITE_COUNT`, `PALETTE_SPRITE_COUNT` (`table/sprites.h`) | `media/baseset/openttd.grf`: an older file beside a newer program draws wrong colours and lacks pictures, so a release carries both. NewGRF sprites are numbered after them |
| Settings `underground_station_names`, `surface_station_names` (`table/settings/misc_settings.ini`) | Each player's `openttd.cfg`; a renamed setting is silently back at its default |
| Font characters U+E201 and U+E202 (`table/control_codes.h`) | `media/baseset/openttd.grf`, which defines them; a release carries both |
| Savegame chunk `UGPC`, its field names and types (`saveload/underground_sl.cpp`) | The releases on the other players' computers, older and newer; the unmodified game refuses a save that has it. A release refuses a field it does not know, so a later one writes a new field only while some piece uses it; the chunks of phases 2 and 3 follow the same rule |
| Savegame chunk `UGVH`, fields `vehicle` and `level` (`saveload/underground_sl.cpp`) | As `UGPC`. Written only while a train is underground; a vehicle without a record is on the surface. A release refuses a record of a level or a kind of vehicle it does not drive there |
| Tile type 11, the mouth of a ramp, and its bits (`underground/ramp_mouth_map.h`) | The releases on the other players' computers; a save that has one also has `UGPC` |
| The tile type add-ons are told, a mouth as a tunnel end (`GetNewGRFTileType` in `newgrf_commons.cpp`) | NewGRF add-ons, through nearby-tile variables and the ambient sound callback; on a road ramp's mouth also its road and tram types (`GetTrackTypes` in `newgrf_roadtype.cpp`) |
| Hotkey names `underground` (main toolbar) and `ramp` (rail, road and tram toolbars) | Each player's `hotkeys.cfg`; a renamed hotkey is silently back at its default |
| Variable 0x64 of objects: the count of a type in 16 bits (`GetObjectCountVariable` in `newgrf_object.cpp`) | NewGRF add-ons |
| Version string, the tag `bigmaps-<number>` (`cmake/scripts/FindVersion.cmake`) | The other players' builds; the pattern is also written in `publish.py`, `release.sh`, `bigmaps-build.yml` and `releasecheck.py` |
| GRF ID `BMP\01` and the lists of `polish_town_names.grf` (`fork/tools/polish_towns.py`) | Savegames that use it and the other players' computers; changed lists rename the towns of a saved game |

Nothing registers by convention in the fork's own code. The `fork/tools` checks read lines of the game's log, so a reworded debug or console message can fail them.

## Existing documentation

- Build and style: `COMPILING.md`, `CODINGSTYLE.md`, `CONTRIBUTING.md`.
- Map bits: `docs/landscape.html`, `docs/landscape_grid.html`.
- Savegames: `docs/savegame_format.md`.
- Multiplayer and desyncs: `docs/multiplayer.md`, `docs/desync.md`, `docs/debugging_desyncs.md`, `docs/game_coordinator.md`, `docs/admin_network.md`.
- Link graph: `docs/linkgraph.md`. Performance and logging: `docs/logging_and_performance_metrics.md`.
- `docs/directory_structure.md` describes the runtime data directories, not the source tree.

`AGENTS.md` at the root states that the upstream project does not accept AI-generated contributions.
