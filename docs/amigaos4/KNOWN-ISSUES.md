# Known issues (AmigaOS 4 beta)

## Rendering

- **No lighting or night:** the light pass (multiply blending) is skipped, so
  the world is always fully lit.
- **World map gump:** oversized zoom levels (4:1, 2:1) are now cropped to the
  visible area before drawing. This still needs checking at every zoom.
- **Roofs and upper floors switch at once** instead of fading. This is on
  purpose, for speed; set `XUO_COMP_FADES` to get the fades back.
- Hill shading is lit from the corners of each tile (Gouraud), not per pixel
  like the GL shader, so it can differ very slightly.
- Hued gumps and text may not match the colours of other clients.
- A spellbook that reopens right at login can look empty: its contents
  arrive a moment later. Close it and open it again.
- A black rectangle can show just under the game view, around the small
  gold gump there.

## Speed (A1222, classic build)

- Walking runs at about 35 fps in a 1103×549 view, and standing at 30–40 fps.
- Moving between floors in large buildings rebuilds the land layer and is
  slower.
- All text on screen is recreated every frame.

## A1222 (SPE) build

Not in this beta. The SPE toolchain's libgcc is built for the classic FPU,
so every software float helper the SPE build calls returns garbage. On the
A1222 the classic build is installed instead.

## Compatibility

- The official EA servers (Broadsword) are not supported.
- Tested in-world on a UOX3 shard and on UO Forever (`play.uoforever.com,2599`,
  using UO Forever's own client data downloaded by `Get UO Forever data`);
  other free shards are untested.
- Sound effects and music default off on the A1222 with the classic build: the
  audio mixer and MP3 decoder use floating point, which traps into the kernel
  FPU emulator on the e500. Sound effects can be turned back on in Options (or
  `XUO_SOUND` for new profiles), and `XUO_MUSIC` turns music on. Machines with
  an FPU play sound and music as usual.

## System

- Only one clib4.library can be resident. If another program loaded a
  different clib4 flavour first (the SPE one, for example), ReCrossUO runs on
  that one. Quit the other program and run `Avail FLUSH` before starting.
- On the A1222, a warm reboot after a crash can be slow: the SATA driver logs
  "Non-NCQ command time out" for a while during boot.
