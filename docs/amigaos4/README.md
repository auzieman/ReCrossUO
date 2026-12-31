# ReCrossUO for AmigaOS 4

ReCrossUO is an Ultima Online client. This is its native AmigaOS 4.1 port:
an Amiga program with its own drawer, icons, Installer script and
`ENVARC:` preferences. It is not a Linux build in a wrapper. It draws through
graphics.library compositing (CompositeTags), with the game world rasterised
on the CPU and only the changed parts of the screen uploaded each frame.

**Status: beta.** It is playable on the A1222 "Tabor". Other machines have not
been tested yet; reports are welcome. See [KNOWN-ISSUES.md](KNOWN-ISSUES.md).

![The castle on the A1222](screenshots/castle-a1222.png)

## Requirements

- AmigaOS 4.1 Final Edition
- A graphics card and driver with hardware compositing (RadeonHD / RX).
  The world view needs composited triangles; drivers without them can't draw it.
- 2 GB RAM recommended. The client uses about 350 MB, and the game data
  stays on disk and is read on demand.
- clib4.library 2.5 or newer. A copy ships in the drawer's `Libs/`.
- Ultima Online game data (see below), about 2–5 GB of disk space

There are two builds, and the Installer picks the right one:

| Machine | Build | State |
|---|---|---|
| A1222 Tabor (e500v2) | **A1222 build** (SPE) | being measured; the classic build is tested at 15–40 fps at 1103×549 |
| X5000 (e5500) | classic | untested |
| X1000, Sam460, Pegasos II | classic | untested |

The A1222's e500 processor has no classic FPU. A program built for the
other machines still runs on it, but every floating point instruction is
emulated by the kernel. The A1222 build uses the e500's SPE unit instead.
It needs the SPE flavour of clib4.library (included), and it can't run on
any other CPU. It checks both at startup and tells you if something is wrong.

## Game data

ReCrossUO ships no Ultima Online data. Use the data of the shard you play on,
or the files from your own Classic client install (the folder that holds
`tiledata.mul`, `cliloc.enu` and the `*.uop` archives). Copy that folder to
the Amiga; the Installer asks where it is.

**UO Forever:** choose "UO Forever" in the Installer, then double-click
**Get UO Forever data** in the ReCrossUO drawer. It downloads UO Forever's
data (about 5.2 GB, 131 files) from the public directory UO Forever's own
launcher uses, straight onto the Amiga, and sets ReCrossUO up for UO Forever.
On the A1222 it fetched about 0.7 MB/s, so plan on a couple of hours. Run
it again to resume after Ctrl-C or to update. From a shell:
`UOF-Setup [DEST <drawer>] [DRYRUN] [NOCONFIG] [ONLY <part of a name>]`.
On other systems, `tools/uof-fetch-data.py` does the same.

## Installing

1. Unpack `ReCrossUO.lha` anywhere, for example to `RAM:`.
2. Double-click **Install-ReCrossUO**. It asks for:
   - the build, on an A1222 (the A1222 build is the default there);
   - the drawer to install into (a `ReCrossUO` drawer is created there);
   - the folder with your UO game data;
   - the shard's login server and port (you can change these later).
3. Start **ReCrossUO** from its icon.

The Installer writes `crossuo.cfg` next to the program: data path, login
server, client version and shard name. The client reads it on every start
and never rewrites it, so your choices stick; edit it with any text editor
to change them. Everything the client saves itself (window layout, options,
the remembered account) goes to `ENVARC:crossuo/`.

Started from its icon, ReCrossUO takes its tooltypes as arguments, for
example `LOGIN=myname`, `AUTOLOGIN=1`, `CHARACTER=Name` or `LOG-VERBOSE`. The
log goes to `ReCrossUO.log` in the program's drawer.

## Playing on a shard

Free shards that accept Classic clients should work, such as RunUO, ServUO and
UOX3 based ones. The Installer offers three choices: a server on your own
network, UO Forever (`play.uoforever.com,2599`), or another shard by address.
Both a local UOX3 shard and UO Forever have been tested in-world (let
**Get UO Forever data** finish so UO Forever's custom tile art and map files
are used).

The official EA servers (Broadsword) are not supported.

## Grid containers

Containers can also open as a grid, as in the Enhanced Client: items sit in
cells at their normal size, with a search field, a sort button (type, name,
hue, amount) and a resize handle. Click the small square at the top left of a
container to switch between the classic and the grid view; the choice is
saved (`GridContainers` in the shard's config). Game boards (chess,
backgammon) always open classic.

![A grid backpack on the A1222](screenshots/grid-a1222.png)

## Where things are

| Path | What |
|---|---|
| `ReCrossUO/ReCrossUO` | the program |
| `ReCrossUO/crossuo.cfg` | data path, shard and login (written by the Installer) |
| `ReCrossUO/Libs/clib4.library` | C runtime, used if the system has none |
| `ENVARC:crossuo/` | per-shard settings, saved by the client |

## Building it yourself

See [BUILDING.md](BUILDING.md).

## License

AGPL-3.0-or-later, with some older files under MIT. See the repository's
`LICENSE` and `LICENSES`.
