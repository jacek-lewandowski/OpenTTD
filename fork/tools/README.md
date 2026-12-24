# bigmaps: releases, installing, checks

## Which builds play together

Players only get builds of a `bigmaps-<number>` tag, and all use the same number: the version string is the tag, and the game refuses any other in network play. The original game and this one refuse each other. Savegames up to 4096 load in both.

## Making a release

1. `fork/tools/publish.py <number> --private <name> --private <name>` makes the public copy: one commit on top of the original project's, without `docs/fork`, checked for anything personal, as branch `public/bigmaps-<number>` and tag `bigmaps-<number>`. It pushes nothing and prints the push command. Run it from the main checkout, because the printed command holds that checkout's path and you run it on the host. Give with `--private` (or in `BIGMAPS_PRIVATE`, separated by spaces) every name that must not become public: family first names and surnames, friends, places. The script cannot know them; it knows only your account, git and host names and addresses. It looks for each word as written, in what the fork adds; Polish endings change a word, so give those forms too. `--no-private-words` goes on without any. Publishing cannot be undone.
2. Run the printed `git push` yourself; your GitHub login must be allowed to change workflows (a token needs the `workflow` scope). The tag starts the workflow "Bigmaps build" on GitHub (`.github/workflows/bigmaps-build.yml`); no other workflow is in the copy.
3. When the run is green (every run builds all dependencies, which may take an hour), download both artifacts from the run's page under "Actions" (you must be signed in; they are kept 30 days): `...-windows-x64` and `...-linux-x64`. Both come from one commit and one run.

`fork/tools/releasecheck.py` checks what `publish.py` and `release.sh` refuse.

A local Linux build, for trying things out: `git worktree add ../bigmaps-<number> bigmaps-<number>`, then `../bigmaps-<number>/fork/tools/release.sh`. It builds only from a clean tree at such a tag.

## Installing

Unpack the download (GitHub wraps each artifact in a zip), then the zip (Windows) or `.tar.xz` (Linux) inside it, into a new folder. On Linux run `./openttd` in a terminal in that folder. On Windows start `openttd.exe`; the program is not signed, so Windows is likely to warn before the first start ("More info", then "Run anyway"). On the first start the game offers to download the graphics (OpenGFX) if it finds none. It uses the same settings and saves folder as an installed OpenTTD.

### Linux (Ubuntu 24.04)

Use the package from GitHub: it is built for any Linux with glibc 2.28 or newer and carries its libraries in `lib/`. It needs a normal desktop (X11 or Wayland, sound). If it does not start, run `ldd ./openttd | grep "not found"` in its folder and install what is named.

A package built by `release.sh` on Ubuntu 22.04 does **not** run on 24.04: it needs `libicu70`, and 24.04 ships ICU 74. On 22.04 it needs: `libpng16-16 zlib1g liblzma5 liblzo2-2 libcurl4 libfluidsynth3 liballegro4.4 libfreetype6 libfontconfig1 libharfbuzz0b libicu70 libopusfile0 libsoxr0 libstdc++6`.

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
