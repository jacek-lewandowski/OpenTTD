#!/usr/bin/env python3
"""The game on a virtual screen, driven by keys and clicks, for checks and pictures of the underground.

A module, not a command. It needs Xvfb, xdotool and ImageMagick's import. Each game runs in its own new
directory with its own configuration, so nothing of the user's is read or written.

A build with the Allegro video driver knows a fixed list of screen sizes, without 1920x1080: it takes 1920x1200,
of which the virtual screen cuts off the bottom, so that the view is 60 pixels off the middle. Use a build with
SDL for that size.
"""
import os
import pathlib
import shutil
import subprocess
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]
CONFIG = ("[misc]\nresolution = {w},{h}\nlanguage = {language}\n"
          # The interface at its own size, as the prototype draws it: a large screen would double it.
          "gui_scale = 100\n[gui]\nautosave_interval = 0\n"
          "[news_display]\n{news}")
NEWS = ("arrival_player", "arrival_other", "accident", "accident_other", "company_info", "open", "close", "economy",
        "production_player", "production_other", "production_nobody", "advice", "new_vehicles", "acceptance",
        "subsidies", "general")


class Game:
    """One game on its own screen; 'out' receives the pictures and 'out/run' is the game's directory."""

    def __init__(self, out, args, size=(1280, 800), graphics=None, links=None, language="english.lng",
                 binary=None, display=":87", wait=12):
        self.out = pathlib.Path(out)
        self.run = self.out / "run"
        shutil.rmtree(self.out, ignore_errors=True)
        (self.run / "baseset").mkdir(parents=True)
        build = ROOT / "build"
        for file in [*(build / "baseset").glob("ogfx*.grf"), build / "baseset/opengfx.obg"]:
            (self.run / "baseset" / file.name).symlink_to(file)
        for name, target in (links or {}).items():
            (self.run / name).symlink_to(target)  # such as the add-ons of a player's game
        (self.run / "openttd.cfg").write_text(CONFIG.format(
            w=size[0], h=size[1], language=language, news="".join(f"{name} = off\n" for name in NEWS)))
        self.env = {"PATH": os.environ["PATH"], "LANG": "C.UTF-8", "HOME": str(self.run),
                    "XDG_DATA_HOME": str(self.run / "xdg"), "XDG_CONFIG_HOME": str(self.run / "xdgc"),
                    "OTTD_AGENT_MARK": f"underground pictures {ROOT}", "DISPLAY": display}
        self.size = size
        self.screen = subprocess.Popen(["Xvfb", display, "-screen", "0", f"{size[0]}x{size[1]}x24", "-nolisten", "tcp"],
                                       env=self.env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(1.5)
        command = [str(binary or build / "openttd"), "-c", "openttd.cfg", "-x", "-s", "null", "-m", "null"]
        if graphics:
            (self.run / "baseset" / pathlib.Path(graphics).name).symlink_to(pathlib.Path(graphics).resolve())
            command += ["-I", "OpenGFX2 Classic"]
        self.log = self.out / "log"
        with self.log.open("w") as log:
            self.process = subprocess.Popen(command + args, cwd=self.run, env=self.env, stdout=log, stderr=log)
        time.sleep(wait)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        for process in (self.process, self.screen):
            process.terminate()
            try:
                process.wait(20)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()

    def xdo(self, *args):
        subprocess.run(["xdotool", *map(str, args)], env=self.env, check=True)

    def key(self, key, pause=0.5):
        self.xdo("key", "--delay", "120", key)
        time.sleep(pause)

    def console(self, *lines, pause=0.5):
        self.key("grave")
        for line in lines:
            self.xdo("type", "--delay", "20", line)
            self.key("Return", 0.3)
        self.key("grave", pause)

    def move(self, x, y, pause=0.3):
        self.xdo("mousemove", x, y)
        time.sleep(pause)

    def click(self, x, y, pause=0.8):
        self.move(x - 3, y, 0.1)
        self.move(x, y)
        self.xdo("mousedown", 1)
        time.sleep(0.2)
        self.xdo("mouseup", 1)
        time.sleep(pause)

    @property
    def middle(self):
        return self.size[0] // 2, self.size[1] // 2

    def shot(self, name, park=True, pause=0.8):
        """A picture of the screen; 'park' takes the pointer out of the way first."""
        if park:
            self.move(self.size[0] - 2, self.size[1] - 2, 0.1)
        time.sleep(pause)
        path = self.out / f"{name}.png"
        subprocess.run(["import", "-window", "root", str(path)], env=self.env, check=True)
        return path
