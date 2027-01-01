#!/usr/bin/env python3

# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

"""
Plays Doom in reloco's WebAssembly interpreter: downloads the module from its own server, builds the demo, and starts it.

The module comes without sound: its compiler was given a sound driver with empty functions. The game still calls them,
and all recordings and songs are there. So a copy of the module is made where these functions call this program.

Doom is free software with a license of its own (GPL-2.0), and its first episode is shareware. So neither is in reloco;
they come from https://github.com/jacobenget/doom.wasm, and stay in the build directory. Usage:

    play.py [--build-dir DIR] [--no-run] [--frames N]
"""

import argparse
import hashlib
import subprocess
import sys
import urllib.request
from pathlib import Path

URL = "https://github.com/jacobenget/doom.wasm/releases/download/v0.1.0/doom-v0.1.0.wasm"
SHA256 = "8edfe49a7583fd975199969302d8e9adcf8e714d0af72bf3e672f991fd810faa"

# The module imports gameSaving.writeSaveGame(slot, address, size), as function 2. There are only a few slots, so greater
# numbers can tell the demo something else: see `sound_call` in wasm_doom.cpp.
CALL_HOST = b"\x10\x02"
DROP = b"\x1a"


def constant(value):
    """i32.const"""
    return b"\x41" + signed(value)


def argument(i):
    """local.get"""
    return bytes([0x20, i])


def volume_and_side(volume, side):
    """Both in one number: volume | side << 8"""
    return argument(volume) + argument(side) + constant(8) + b"\x74\x72"


def signed(value):
    """LEB128, for values that are not negative"""
    out = bytearray()
    while value >= 64:
        out.append(value & 127 | 128)
        value >>= 7
    return bytes(out) + bytes([value])


# The functions of the sound driver in version 0.1.0 of the module, by their numbers, and what they do now.
DRIVER = {
    796: constant(0x100) + argument(1) + b"\x6a" + argument(0) + volume_and_side(2, 3) + CALL_HOST,  # start an effect
    797: constant(0x200) + argument(0) + volume_and_side(1, 2) + CALL_HOST + DROP,  # change it
    794: constant(0x201) + argument(0) + constant(0) + CALL_HOST + DROP,  # stop it
    294: constant(0x202) + argument(0) + constant(0) + CALL_HOST,  # is it still heard?
    788: constant(0x300) + argument(0) + argument(1) + CALL_HOST,  # here is a song
    785: constant(0x301) + argument(0) + argument(1) + CALL_HOST + DROP,  # play it, once or for ever
    784: constant(0x302) + constant(0) + constant(0) + CALL_HOST + DROP,  # stop it
    789: constant(0x303) + constant(1) + constant(0) + CALL_HOST + DROP,  # pause
    293: constant(0x303) + constant(0) + constant(0) + CALL_HOST + DROP,  # and go on
    790: constant(0x304) + argument(0) + constant(0) + CALL_HOST + DROP,  # how loud music is
}
EMPTY = (b"\x00\x0b", b"\x00\x41\x00\x0b")  # no locals, then nothing, or 0
IMPORTS = 10
# The function that makes the picture larger, and gives it colors, byte by byte, is 97 of 100 steps. SDL does that for
# nearly nothing. So "nothing to do if the width is less than 1" becomes "if it is greater".
PICTURE = 406
LESS, GREATER = b"\x20\x02\x41\x01\x48", b"\x20\x02\x41\x01\x4a"


def is_right(data):
    """Whether these are the bytes that the demo was written for."""
    return hashlib.sha256(data).hexdigest() == SHA256


def number(data, at):
    """An unsigned LEB128, and where it ends."""
    value = shift = 0
    while True:
        byte = data[at]
        at += 1
        value |= (byte & 127) << shift
        shift += 7
        if byte < 128:
            return value, at


def unsigned(value):
    """LEB128"""
    out = bytearray()
    while value >= 128:
        out.append(value & 127 | 128)
        value >>= 7
    return bytes(out) + bytes([value])


def with_sound(module):
    """The module with the functions of DRIVER, and without the work of PICTURE."""
    out = bytearray(module[:8])
    at = 8
    while at < len(module):
        kind = module[at]
        size, start = number(module, at + 1)
        end = start + size
        if kind != 10:  # not the code
            out += module[at:end]
            at = end
            continue
        count, place = number(module, start)
        code = bytearray(unsigned(count))
        for index in range(IMPORTS, IMPORTS + count):
            length, place = number(module, place)
            body = module[place:place + length]
            place += length
            if index in DRIVER:
                assert body in EMPTY
                body = b"\x00" + DRIVER[index] + b"\x0b"
            elif index == PICTURE:
                assert body.count(LESS) == 1
                body = body.replace(LESS, GREATER)
            code += unsigned(len(body)) + body
        out += bytes([kind]) + unsigned(len(code)) + code
        at = end
    return bytes(out)


def download(to):
    """Gets the module, unless it is there already. Nothing else is ever stored under its name."""
    if to.is_file() and is_right(to.read_bytes()):
        return
    print(f"Downloading {URL}")
    with urllib.request.urlopen(URL, timeout=60) as answer:
        data = answer.read()
    if not is_right(data):
        sys.exit("What came is not the module that was expected, so it is not used.")
    to.write_bytes(data)


def program_in(build):
    """The program that was built; some generators have a directory for each configuration."""
    for name in ("wasm_doom", "wasm_doom.exe", "Release/wasm_doom.exe", "Release/wasm_doom"):
        if (build / name).is_file():
            return build / name
    sys.exit(f"There is no program in {build}.")


def main():
    here = Path(__file__).resolve().parent
    options = argparse.ArgumentParser(description="Plays Doom in reloco's WebAssembly interpreter.")
    options.add_argument("--build-dir", type=Path, default=here / "build")
    options.add_argument("--no-run", action="store_true", help="only download and build")
    options.add_argument("--frames", type=int, default=0, help="end after so many frames")
    args = options.parse_args()

    build = args.build_dir.resolve()
    build.mkdir(parents=True, exist_ok=True)
    original = build / "doom.wasm"
    download(original)
    module = build / "doom-with-sound.wasm"
    module.write_bytes(with_sound(original.read_bytes()))
    subprocess.run(["cmake", "-S", here, "-B", build], check=True)
    subprocess.run(["cmake", "--build", build, "--config", "Release", "--parallel"], check=True)
    command = [program_in(build), module] + ([str(args.frames)] if args.frames else [])
    if args.no_run:
        print("To play:", *command)
        return 0
    return subprocess.run(command, check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
