<!--
SPDX-FileCopyrightText: 2020 Danny Angelo Carminati Grein
SPDX-License-Identifier: AGPL-3.0-or-later
-->
# ReCrossUO

ReCrossUO is a fork of [CrossUO](https://github.com/crossuo/crossuo) that
keeps the client building and playable on current systems, including
big-endian PowerPC (the A1222 "Tabor"), alongside x86_64 Linux.

## What is new here

- Big-endian support: data file loading (BWT, string dictionary, gumps,
  cliloc), Twofish game crypto, vertex colours, splash and HTML colours.
- Robustness: survives player death and corrupt animation offsets on 32-bit
  BE, signed `char` on PowerPC/ARM, quieter per-packet logging.
- UI: EC-style hotbar and a tabbed chat window.
- Builds with distro curl; headless mode skips renderer configuration.
- `tools/uof-fetch-data.py`: downloads UO Forever's client data from its
  public launcher directory, so no Windows launcher or Wine is needed.

## Game data

ReCrossUO ships no Ultima Online game data. Use the data of the shard you
play on (for UO Forever, `tools/uof-fetch-data.py`) or your own Classic
client install.

## Branches and releases

| Branch | Tag | Target |
|---|---|---|
| `main` | `linux-0.9-beta` | Linux (x86_64 and big-endian PowerPC) |
| `tabor-linux` | `tabor-beta2.001` | A1222 "Tabor" PowerPC SPE Linux client |
| `amigaos4` | `aos4-0.9.2-beta` | Native AmigaOS 4.1 port (CompositeTags renderer, Workbench icons, Installer) |

## AmigaOS 4

A native AmigaOS 4.1 port (graphics.library compositing, Workbench icons,
Installer script, `ENVARC:` preferences) lives on the `amigaos4` branch. See
[docs/amigaos4/README.md](docs/amigaos4/README.md) to install and play it,
[docs/amigaos4/BUILDING.md](docs/amigaos4/BUILDING.md) to build it, and
[docs/amigaos4/KNOWN-ISSUES.md](docs/amigaos4/KNOWN-ISSUES.md).

## Credits and license

CrossUO is by Danny Angelo Carminati Grein and contributors, itself derived
from OrionUO. ReCrossUO changes are by auzieman and contributors. Licensed
under the GNU Affero General Public License v3 or later, with some older
files under MIT; see [LICENSE](LICENSE) and [LICENSES](LICENSES).

---

# CrossUO Client

CrossUO is a cross-platform Ultima Online client in active development.

Current supported platforms:

- Windows 7+
- Linux
- MacOSX
- Web/Wasm

And x64, aarch64 and i386 architectures.

### Downloading

To download, go to our [website](https://crossuo.com/#download) for the current stable release, or else get the nightly master build [here](https://github.com/crossuo/crossuo/releases).

## Contributing

Please read [CONTRIBUTING](docs/CONTRIBUTING.md) before doing any contribution to the project.

## Building

For instructions about building from source, read the section [Compiling](docs/CONTRIBUTING/Compiling.md).
