# bigmaps: releases, installing, checks

## Which builds play together

Players only get builds of a `bigmaps-<number>` tag, and all use the same number: the version string is the tag, and the game refuses any other in network play. The original game and this one refuse each other. Savegames up to 4096 load in both.

## Making a release

1. `fork/tools/publish.py <number> --private <name> --private <name>` makes the public copy: one commit on top of the original project's, without `docs/fork`, checked for anything personal, as branch `public/bigmaps-<number>` and tag `bigmaps-<number>`. It pushes nothing and prints the push command. Run it from the main checkout, because the printed command holds that checkout's path and you run it on the host. Give with `--private` (or in `BIGMAPS_PRIVATE`, separated by spaces) every name that must not become public: family first names and surnames, friends, places. The script cannot know them; it knows only your account, git and host names and addresses. It looks for each word as written, in what the fork adds; Polish endings change a word, so give those forms too. `--no-private-words` goes on without any. Publishing cannot be undone. It refuses every binary file, savegame, add-on and archive the fork adds, except `media/baseset/openttd.grf` and `media/baseset/openttd/underground.png` at the checksums recorded in the script (`RECORDED`); after a meant change of either, renew its checksum there as the comment says, or it refuses the new file.
2. Run the printed `git push` yourself; your GitHub login must be allowed to change workflows (a token needs the `workflow` scope). The tag starts the workflow "Bigmaps build" on GitHub (`.github/workflows/bigmaps-build.yml`); no other workflow is in the copy.
3. When the run is green (every run builds all dependencies, which may take an hour), download both artifacts from the run's page under "Actions" (you must be signed in; they are kept 30 days): `...-windows-x64` and `...-linux-x64`. Both come from one commit and one run.

   If the run fails in the step "Build", its errors are in the run's annotations, which can be read without signing in. The build goes on after an error, so one run shows all of them. `fork/tools/build_errors.sh` does this; `build_errors_check.py` checks it.

`fork/tools/releasecheck.py` checks what `publish.py` and `release.sh` refuse.

A local Linux build, for trying things out: `git worktree add ../bigmaps-<number> bigmaps-<number>`, then `../bigmaps-<number>/fork/tools/release.sh`. It builds only from a clean tree at such a tag.

## Installing

Unpack the download (GitHub wraps each artifact in a zip), then the zip (Windows) or `.tar.xz` (Linux) inside it, into a new folder. On Linux run `./openttd` in a terminal in that folder. On Windows start `openttd.exe`; the program is not signed, so Windows is likely to warn before the first start ("More info", then "Run anyway"). On the first start the game offers to download the graphics (OpenGFX) if it finds none. It uses the same settings and saves folder as an installed OpenTTD.

### Linux (Ubuntu 24.04)

Use the package from GitHub: it is built for any Linux with glibc 2.28 or newer and carries its libraries in `lib/`. It needs a normal desktop (X11 or Wayland, sound). If it does not start, run `ldd ./openttd | grep "not found"` in its folder and install what is named.

A package built by `release.sh` on Ubuntu 22.04 does **not** run on 24.04: it needs `libicu70`, and 24.04 ships ICU 74. On 22.04 it needs: `libpng16-16 zlib1g liblzma5 liblzo2-2 libcurl4 libfluidsynth3 liballegro4.4 libfreetype6 libfontconfig1 libharfbuzz0b libicu70 libopusfile0 libsoxr0 libstdc++6`.

## How to build a line

A first underground line with two stations and one train, for two players who have not built one. Like the rest of this file it is in English; where the game's own words are quoted, those of the Polish game follow in brackets. The keys are the game's defaults.

**Looking below.** The button with an arrow under a tree on the main toolbar, or `N`, switches between the surface and the underground view. Underground you see the town above as dark ground with see-through buildings. The building tools act on the level of the view you click in.

1. **Depot, on the surface.** In the railway toolbar build a depot ("warsztaty") on flat land outside the town, then take the autorail tool (`5`, "Autotory") and drag two or three pieces of track straight out of it. There is no depot underground.
2. **Ramp, on the surface.** Take the ramp tool of the railway toolbar, the yellow arrow (`Y`, "Zbuduj zjazd do podziemia"), and point at the empty tile right behind the last piece of track, near the edge at which the track arrives; on the track itself the game refuses. The outline shows where the ramp goes, with its cost and length. Click. On flat land the game raises or lowers the ground by one step for you. From a higher place the ramp is longer, one tile for each step of height and one more. Trains go in at this mouth.
3. **Track, underground.** Switch the view (`N`). The ramp's lower end has a white bar; the arrows along the ramp point up to the yellow bar at its mouth. Take the autorail tool again (`5`), since the ramp tool is still in hand, and drag track from the white bar under the town. Signals work underground too; one train needs none.
4. **Stations, underground.** Take the station tool ("Zbuduj stację kolejową", `9`), pick in its window the direction ("Ukierunkowanie") that runs as your track does, and drag along the track, as many tiles as the train is long or more; 4 or 5 is enough for a first train. Do it under the part of the town you want to serve, then a second time further along. The station covers the houses above it, within the usual distance.
5. **Train, on the surface.** Close the station window, switch back (`N`), click the depot, "New Vehicles" ("Nowe pojazdy"), pick a passenger train and buy it ("Kup tabor kolejowy"). An engine alone (capacity "N/A", "N/D") needs wagons, bought the same way; each joins the engine by itself. A multiple unit carries passengers by itself. Electric trains need electric track on the ramp and below too.
6. **Orders.** Click the train in the depot window to open the train's window, and there the button for its orders ("Pokaż polecenia pociągu"). A train with no orders yet has "Go To" ("Idź do") already pressed, so do not press it. Switch the view (`N`) and click a platform of the first station, then one of the second. The list shows both.
7. **Start.** Click the red "Stopped" ("Zatrzymany") at the bottom of the train's window. The train goes down the ramp, stops at both stations and turns back by itself. It earns money each time it brings passengers to the other station.

**Following it.** The train's window shows the level the train is on. The pin at its bottom right moves the main view to the station the train is heading for, on the right level.

**Station names** show from both levels. A downward arrow in front of a name means the station is underground only and you are looking from above; an upward arrow means it is on the surface only and you are looking from below; a station with parts on both levels, or on the level you look at, has no arrow. Waypoints never have one. The settings menu of the main toolbar has "Underground stations" ("Stacje podziemne") and "Surface stations" ("Stacje naziemne") at the end of the station names, to hide either sort.

**What does not work underground.** Road and tram tools: underground there is no road or tram to build yet, and those toolbars have no ramp button; every road and tram tool but dynamite says "This tool works on the surface only" ("To narzędzie działa tylko na powierzchni") there. Depots, waypoints, bridges and tunnels say the same. Dynamite and the remove tool work on the level you look at.

## Checks to do once, with two computers

Both computers install the same `bigmaps-<number>`.

To connect over the internet: the host opens Multiplayer, Start server, sets Visibility to "Invite only", starts, and reads the invite code in the "Online players" window. The other player opens Multiplayer, Add server, and types the code. No router changes are needed. When hosting on Windows, allow the program if the firewall asks. To host a saved game, use "Load Game" in the start-server window. If the savegame uses NewGRFs, the joining computer needs the same ones: its "Find missing content online" button gets them.

### 1. Sync check (Linux and Windows play the same game)

1. One computer hosts your savegame. The other joins while the game is running.
2. Play at least 15 minutes, both building and running vehicles; let the joining player leave and join again once.
3. Right: the game runs on. Wrong: "Network-Game synchronisation failed" on either side. Then note the time and what was being done.
4. Repeat with the other computer hosting.

### 2. Kick on a slow link, Windows host

1. The Windows computer hosts a large map (a new 4096x4096 one gives the longest download). The Linux computer is on a slow link, for example a phone's mobile data with a poor signal.
2. The Linux player joins. While the download bar is moving, the host kicks: "Online players", the player's row, Kick (or in the console `clients`, then `kick <number>`).
3. Right: within about 10 s the joining computer says it was kicked. Wrong: it says the connection was lost, or nothing for longer.

## Long routes on 8192

`longroute.py` sends a train, a road vehicle and a ship over very long routes on an 8192x8192 map and wants none of them reported lost; `--broken` cuts the routes and wants all three reported, which shows that the check can fail.

## The underground's tables and pictures

The six recolouring tables and the new pictures in `media/baseset/openttd.grf` are made by `underground_tables.py --gfx <dir>` from the approved prototype; `--check` and `--pictures` compare a built file. Change the prototype or the script, never the marked parts of the `.nfo` files or `underground.png`. The two signs in front of a station's name are characters of the game's font, written into `chars.nfo` and checked by `--pictures`. `openttd.grf` is committed: after writing, rebuild it with a build that finds `grfcodec`, `grfid` and `nforenum` (Ubuntu package `grfcodec`), and commit it with its `.hash`.

## The underground in the running game

`underground_scenes.py --gfx <dir> --out <dir>` makes savegames of the approved prototype's states and the scene of the refusals (`oway.sav`), through the hidden test case of `src/tests/underground_scenes.cpp`; `<dir>` of `--gfx` holds the three grf files the prototype's kit loads, and Pillow is needed. `underground_oway.py --scene <dir>/oway.sav --out <dir>` tries every refusal that needs no vehicle, in both views, and checks that money and both levels stay. `underground_pictures.py --scenes <dir> --out <dir>` pictures the states beside the prototype's. Both run the built game under Xvfb and need xdotool and ImageMagick (`underground_game.py`); `--graphics` adds OpenGFX2 Classic. The tables, scenes and pictures scripts read the prototype in `docs/fork`, which the public copy of the fork leaves out.

`underground_road_off.py --save <game.sav> --content <dir> --out <dir>` tries every road and tram tool but dynamite underground, by button and by hotkey, and checks that money and both levels stay; `--pictures` keeps pictures of both toolbars. The save needs road and tramway types on offer, so a tram add-on. `underground_road_play.py` has the built game load and run a save with roads underground and buses in front of the mouths, through the hidden test case of `src/tests/underground_road_play.cpp`.

## Trains underground: checks and measurements

`underground_sync.py --trains <save>` lets clients join a server whose trains run underground and compares the states. With the `lines.sav` of `underground_scenes.py`, and `lines.json` beside it, two clients play in the trains' company and build and remove stations on the lines while the trains serve them; `underground_lab.py line` makes a save from the game with many vehicles, on which nobody builds and `--days` sets the length.

`underground_lab.py` measures what the underground costs. `patch <tree>` adds a route-search driver, a console command `lab` and a game-loop timer from `underground_lab/` to a tree, `unpatch` takes them out; build between the two, and keep the built program apart from the tree's own. It applies to the tree at the end of the underground's first phase (`04301986c1`) as well, which is the reference. `state` compares a game with a line underground that has no ramp with the same game without it; `queries` compares the surface's searches, answers and nodes, with `--callgrind` their instructions too; `time` times them against the unmodified game, built from the upstream commit with the same patch; `load` counts the nodes a tick and times the game loop with the line in use. The save of the game with many vehicles, the list of pieces of its line and the family's game lie outside the repository. Run timed and callgrind runs on an idle machine.

`underground_family.py --save <copy of a game> --content <dir> --lab <lab build>/openttd --ref <unmodified>/openttd --out <dir>` builds, in a copy of a player's game, a line with two stations under a town with the console command `underground`, and lets a copy of one of the game's passenger trains serve it for a game year; it checks that the train is paid, that the log holds no line the unmodified game does not write and that each game ends cleanly when it is stopped, and prints the frame rate.

## The long list of Polish town names

`polish_towns.py` makes `polish_town_names.grf`, an add-on with about 26,000 Polish town and village names, for maps that want more towns than the built-in list has names. The towns come from the official register of names (PRNG, GUGiK, free to reuse); villages and hamlets are those GeoNames (CC BY 4.0) has that the register confirms. A town is drawn about 30 times as often as a village. Its `--help` says where to download the two inputs and how to get nml; neither they nor the built file are committed. `polish_towns_check.py` checks the cleaning and the odds without downloads.

Keep the built file and give every computer that one. Saved games keep the names only as numbers into its lists, and both sources change over time, so a file built later renames the towns of a saved game.

To install, copy the file into the `newgrf` folder: `~/.local/share/openttd/newgrf/` on Linux (`~/.openttd/newgrf/` if that is where the game keeps its saves), `Documents\OpenTTD\newgrf\` on Windows. In the game: New Game, NewGRF Settings, pick "Polskie miasta i wsie (długa lista)" under the inactive files, Add, close the window, then pick the same entry under "Town names".
If the game was already running when the file was copied, press "Rescan files" first.

A computer that only joins a network game needs the file in the folder and nothing else. Without it, or with another build of it, the server is marked "NEWGRF MISMATCH" and cannot be joined; "Find missing content online" does not have the file. "NewGRF Settings" shows a checksum to compare between computers; it covers only the add-on's data, so it differs from the file's md5.

## How long drawing takes

`draw_speed.py <savegame> base=<program> new=<program> --tile <x> <y> --out <dir>` loads the savegame in each program in turn under Xvfb, redraws the paused view in full with the console command `drawtest`, at normal zoom and the farthest, surface and underground, and prints the median times beside the first program's and how many pixels of the pictures differ from its. `--hw` turns hardware acceleration on; without it the game draws with the 32bpp animation blitter. A program needs a build with SDL and must lie in its build directory, beside its `lang/`. A savegame with add-ons needs `--link content_download=<dir>`. Nothing else should run on the machine meanwhile.
