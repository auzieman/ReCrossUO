#!/usr/bin/env python3
"""Write ReCrossUO's Workbench icons (.info) for AmigaOS 4.

    make-icons.py <output dir>

Each icon is a classic DiskObject (with a 1-plane silhouette for old
Workbenches) followed by an IFF FORM ICON holding a FACE chunk and two
zlib-compressed 64x64 ARGB images (normal, selected), the layout of the
system's own icons. The images are drawn by make-art.py.
"""
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import importlib

art = importlib.import_module("make-art")

WBDRAWER, WBTOOL, WBPROJECT = 2, 3, 4
NO_ICON_POSITION = 0x80000000
S = art.S


def planar(img):
    """1-plane silhouette from the alpha channel"""
    row = (S + 15) // 16 * 2
    data = bytearray(row * S)
    for y in range(S):
        for x in range(S):
            if img[y][x][3] >= 128:
                data[y * row + x // 8] |= 0x80 >> (x % 8)
    return bytes(data)


def image_struct(img):
    # Image: LeftEdge, TopEdge, Width, Height, Depth, ImageData, PlanePick, PlaneOnOff, NextImage
    return struct.pack(">hhhhhIBBI", 0, 0, S, S, 1, 1, 1, 0, 0) + planar(img)


def chunk(cid, data):
    return cid + struct.pack(">I", len(data)) + data + (b"\0" if len(data) & 1 else b"")


def argb_chunk(img):
    raw = bytes(c for row in img for (r, g, b, a) in row for c in (a, r, g, b))
    z = zlib.compress(raw, 9)
    return chunk(b"ARGB", struct.pack(">IIH", 1, len(z) - 1, 0) + z)


def strings(s):
    b = s.encode("latin-1") + b"\0"
    return struct.pack(">I", len(b)) + b


def icon(kind, normal, selected, tool=None, tooltypes=(), stack=0):
    drawer = kind == WBDRAWER
    # Gadget: Next, Left, Top, Width, Height, Flags (GADGIMAGE|GADGHIMAGE),
    # Activation (RELVERIFY|IMMEDIATE), Type (BOOLGADGET), GadgetRender,
    # SelectRender, Text, MutualExclude, SpecialInfo, ID, UserData (1 = OS 2.x)
    gadget = struct.pack(">IhhhhHHHIIIIIHI", 0, 0, 0, S, S, 4 | 2, 3, 1, 1, 1, 0, 0, 0, 0, 1)
    head = struct.pack(">HH", 0xE310, 1) + gadget + struct.pack(
        ">BBIIIIIII", kind, 0, 1 if tool else 0, 1 if tooltypes else 0, NO_ICON_POSITION,
        NO_ICON_POSITION, 1 if drawer else 0, 0, stack)
    out = head
    if drawer:
        # NewWindow (left, top, width, height, pens, IDCMP, flags, five
        # pointers, min/max sizes, screen type) + CurrentX/Y
        out += struct.pack(">hhhhBBIIIIIIIhhHHHii", 60, 40, 420, 220, 255, 255, 0, 0, 0, 0, 0, 0, 0,
                           90, 40, 65535, 65535, 1, 0, 0)
    out += image_struct(normal) + image_struct(selected)
    if tool:
        out += strings(tool)
    if tooltypes:
        out += struct.pack(">I", (len(tooltypes) + 1) * 4)
        for t in tooltypes:
            out += strings(t)
    if drawer:
        out += struct.pack(">IH", 0, 0)  # DrawerData2: flags, view modes (defaults)
    face = struct.pack(">BBBBH", S - 1, S - 1, 2, 0, 1)
    form = b"ICON" + chunk(b"FACE", face) + argb_chunk(normal) + argb_chunk(selected)
    return out + b"FORM" + struct.pack(">I", len(form)) + form


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    defs = [
        # tooltypes become arguments; the ones in brackets are switched off
        # examples a player can enable in the icon's Information window
        ("program", WBTOOL, art.program, None,
         ("(LOGIN=myaccount)", "(AUTOLOGIN=1)", "(CHARACTER=MyCharacter)", "(LOG-VERBOSE)"), 2097152),
        ("drawer", WBDRAWER, art.drawer, None, (), 0),
        ("installer", WBPROJECT, art.installer, "SYS:Utilities/Installer",
         ("APPNAME=ReCrossUO", "MINUSER=AVERAGE"), 65536),
        ("text", WBPROJECT, art.text, "SYS:Utilities/MultiView", (), 0),
        # a shard's settings file: the Installer sets its default tool to the
        # installed ReCrossUO, so a double-click plays that shard
        ("shard", WBPROJECT, art.program, "ReCrossUO", (), 2097152),
        # the "Get UO Forever data" script, run by IconX in a console window
        ("uofsetup", WBPROJECT, art.installer, "C:IconX",
         ("WINDOW=CON:40/40/640/320/UO Forever data for ReCrossUO/CLOSE/WAIT",), 65536),
    ]
    for name, kind, draw, tool, tts, stack in defs:
        data = icon(kind, draw(False), draw(True), tool, tts, stack)
        with open(os.path.join(out, name + ".info"), "wb") as f:
            f.write(data)
        print("%s.info: %d bytes" % (name, len(data)))


if __name__ == "__main__":
    main()
