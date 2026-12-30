#!/usr/bin/env python3
"""Makes the setup Wi-Fi password and the QR label for one unit.

Usage: setup_label.py [--new] FOLDER

Writes FOLDER/setup_wifi.h (compiled into the firmware) and FOLDER/label.svg (print it).
An existing password is kept, so a printed label keeps working. --new picks another one,
for a second unit or a lost label: build, flash and print again afterwards.
"""
import re
import secrets
import sys
from pathlib import Path

import qrcodegen

SSID = "Reminder-Setup"
PAGE = "4.3.2.1"                                # must match SETUP_IP in main/wifi.c
LETTERS = "abcdefghjkmnpqrstuvwxyz23456789"     # nothing that looks alike in print


def write_if_changed(path, text):
    if not path.exists() or path.read_text(encoding="utf-8") != text:
        path.write_text(text, encoding="utf-8")


def label(password):
    """A 42 x 32 mm label. It fits the bottom of the housing, between the feet and the screws."""
    qr = qrcodegen.QrCode.encode_text(f"WIFI:T:WPA;S:{SSID};P:{password};;", qrcodegen.QrCode.Ecc.MEDIUM)
    size = qr.get_size()
    scale = 25 / (size + 8)                     # 4 modules of white on every side
    cells = "".join(f"M{x + 4},{y + 4}h1v1h-1z" for y in range(size) for x in range(size) if qr.get_module(x, y))
    lines = [
        (25, 5.8, 2.7, "bold", "Wi-Fi setup"),
        (25, 10.0, 2.1, "normal", "Hold the button"),
        (25, 12.8, 2.1, "normal", "for 30 seconds,"),
        (25, 15.6, 2.1, "normal", "then scan."),
        (25, 19.4, 2.1, "normal", "No page? Open"),
        (25, 22.2, 2.1, "normal", PAGE),
        (2.7, 26.4, 2.1, "normal", f"Wi-Fi: {SSID}"),
        (2.7, 29.4, 2.1, "normal", f"Password: {password}"),
    ]
    text = "".join(f'<text x="{x}" y="{y}" font-size="{s}" font-weight="{w}">{t}</text>' for x, y, s, w, t in lines)
    return (
        '<svg xmlns="http://www.w3.org/2000/svg" width="42mm" height="32mm" viewBox="0 0 42 32">'
        '<rect x="0.1" y="0.1" width="41.8" height="31.8" fill="#fff" stroke="#999" stroke-width="0.2"/>'
        f'<path transform="scale({scale:.5f})" shape-rendering="crispEdges" d="{cells}"/>'
        f'<g font-family="Helvetica, Arial, sans-serif">{text}</g></svg>\n'
    )


def main():
    args = [a for a in sys.argv[1:] if a != "--new"]
    if len(args) != 1:
        sys.exit(__doc__)
    folder = Path(args[0])
    folder.mkdir(parents=True, exist_ok=True)
    header = folder / "setup_wifi.h"
    found = header.exists() and re.search(r'SETUP_PASSWORD "([a-z0-9]{8,63})"', header.read_text(encoding="utf-8"))
    if found and "--new" not in sys.argv:
        password = found.group(1)
    else:
        password = "".join(secrets.choice(LETTERS) for _ in range(10))
        print(f"New setup Wi-Fi password. Print {folder / 'label.svg'}")
    write_if_changed(header, "// Made by tools/setup_label.py. Matches the printed label. Don't commit.\n"
                             f'#pragma once\n#define SETUP_SSID "{SSID}"\n#define SETUP_PASSWORD "{password}"\n')
    write_if_changed(folder / "label.svg", label(password))


if __name__ == "__main__":
    main()
