#!/usr/bin/env python3
"""Plays a wallpaper of each kind and reads the screen, because a wallpaper that nobody sees fails no call.

The same as scripts/windows/screen.ps1, for macOS. The wallpapers are in scripts/wallpapers: all of them are one flat
color, and what moves goes to another one each second. Each has to show, to stay while a pause gives back its memory,
and to go on after it. It shows them on the desktop of whoever uses the machine, so it is for a machine of CI, where a
script may read the screen.

Usage: scripts/screen_macos.py <fondo>
"""
import collections
import os
import pathlib
import struct
import subprocess
import sys
import tempfile
import time

MEDIA = pathlib.Path(__file__).resolve().parent / "wallpapers"
# Part of the screen, in percent, that a wallpaper has to cover: the menu bar and the Dock are in front of it.
ENOUGH = 60
# Each part is over or under the middle, with room for what the screen does to the colors of a video.
FLAT = {"green": (0, 1, 0), "pink": (1, 0, 1)}


class Look:
    """What the screen shows: the color of the wallpaper, or None, and words for a person."""

    def __init__(self, folder):
        file = folder / "screen.bmp"
        subprocess.run(["/usr/sbin/screencapture", "-x", "-t", "bmp", file], check=True)
        data = file.read_bytes()
        file.unlink()
        start, = struct.unpack_from("<I", data, 10)
        width, height, _, bits = struct.unpack_from("<iiHH", data, 18)
        row = (width * bits + 31) // 32 * 4
        # One pixel of sixteen says the same in less time.
        pixels = collections.Counter()
        for y in range(0, abs(height), 4):
            line = data[start + y * row:start + (y + 1) * row]
            step = bits // 8 * 4
            pixels.update(zip(line[2::step], line[1::step], line[0::step]))
        total = pixels.total()
        self.shares = {name: 100 * sum(n for p, n in pixels.items() if all(v > 190 if f else v < 60 for v, f in zip(p, flat))) / total for name, flat in FLAT.items()}
        self.color = next((name for name, share in self.shares.items() if share >= ENOUGH), None)
        self.words = " and ".join(f"{share:.0f} % {name}" for name, share in self.shares.items())
        self.most = ", ".join(f"{100 * n / total:.0f} % of #{bytes(p).hex().upper()}" for p, n in pixels.most_common(3))


def fail(text):
    raise AssertionError(text)


def wait_for(process, folder, wanted, seconds, when):
    """Looks until all of these colors were there, and returns the last look."""
    until, left = time.monotonic() + seconds, set(wanted)
    while True:
        now = Look(folder)
        left.discard(now.color)
        if not left:
            return now
        if process.poll() is not None:
            fail(f"{when}, it ended with {process.returncode}")
        if time.monotonic() > until:
            fail(f"{when}, no {' and no '.join(sorted(left))} in {seconds} s: the screen is {now.words}. Most of it: {now.most}")


def try_wallpaper(fondo, file, colors, folder):
    until = time.monotonic() + 15
    while max((before := Look(folder)).shares.values()) >= 1:
        if time.monotonic() > until:
            fail(f"before it starts the screen is already {before.words}")
    with open(folder / "said", "w+") as said:
        start = time.monotonic()
        process = subprocess.Popen([fondo, file, "volumen=0", "pausa=no", "idioma=en"], stdin=subprocess.PIPE, stdout=said, stderr=said, text=True, bufsize=1)
        try:
            process.stdin.write('{"op":"ajustes","version":1}\n')
            shown = wait_for(process, folder, colors[:1], 45, "after the start")
            took = time.monotonic() - start
            wait_for(process, folder, colors, 10, "while it plays")

            process.stdin.write('{"op":"ajustes","liberar_en_pausa":true,"pausado":true}\n')
            time.sleep(3.5)
            # Half a turn of what moves. If it changes, nothing was paused, and nothing was given back.
            kept, until = None, time.monotonic() + 1.5
            while time.monotonic() < until:
                if process.poll() is not None:
                    fail(f"on pause, it ended with {process.returncode}")
                paused = Look(folder)
                if not paused.color:
                    fail(f"on pause, the screen is {paused.words}. Most of it: {paused.most}")
                if kept and kept != paused.color:
                    fail(f"on pause, it still moves: {kept}, then {paused.color}")
                kept = paused.color
            process.stdin.write('{"op":"pausa","activa":false}\n')
            time.sleep(0.5)
            after = wait_for(process, folder, colors, 15, "after the pause")

            process.stdin.close()
            try:
                process.wait(10)
            except subprocess.TimeoutExpired:
                fail("its input is closed and it does not end")
            return f"before {before.words}; shown in {took:.1f} s: {shown.words}; on pause {paused.words}; after it {after.words}"
        except (AssertionError, BrokenPipeError) as why:
            process.kill()
            process.wait()
            said.seek(0)
            fail(f"{why}\n    it said: {' | '.join(said.read().split(chr(10))).strip(' |')}")


def main():
    if not os.environ.get("CI"):
        sys.exit("this script is for CI")
    if len(sys.argv) != 2:
        sys.exit("usage: scripts/screen_macos.py <fondo>")
    failed = []
    with tempfile.TemporaryDirectory() as name:
        folder = pathlib.Path(name)
        # The first picture of the animation, as files that do not move.
        for kind in "png", "jpeg":
            subprocess.run(["/usr/bin/sips", "-s", "format", kind, MEDIA / "picture.gif", "--out", folder / f"picture.{kind}"], check=True, stdout=subprocess.DEVNULL)
        both = ["green", "pink"]
        cases = {
            "PNG": (folder / "picture.png", ["green"]),
            "JPEG": (folder / "picture.jpeg", ["green"]),
            "GIF": (MEDIA / "picture.gif", both),
            "video": (MEDIA / "video.mp4", both),
            "shader": (MEDIA / "shader.wgsl", both),
            "scene": (MEDIA / "scene", both),
            "page": (MEDIA / "page.html", both),
        }
        for case, (file, colors) in cases.items():
            try:
                print(f"ok: {case}: {try_wallpaper(sys.argv[1], file, colors, folder)}", flush=True)
            except AssertionError as why:
                failed.append(case)
                print(f"not so: {case}: {why}", flush=True)
    if failed:
        sys.exit(f"not seen as they should be: {', '.join(failed)}")


main()
