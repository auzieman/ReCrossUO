#!/bin/sh
# Build ReCrossUO.lha, the AmigaOS 4 release archive.
#
#   make-package.sh --classic <stripped classic binary> --clib4 <clib4.library>
#                   --cpucheck <CPUCheck, built from cpucheck.c with -mcrt=newlib>
#                   --uofsetup <UOF-Setup, built from uof-setup/uofsetup.c>
#                   [--spe <stripped SPE binary> --spe-clib4 <SPE clib4.library>]
#                   [--out ReCrossUO.lha]
#
# Layout of the archive (unpacked, the user runs Install-ReCrossUO):
#   ReCrossUO/            drawer: program, Libs/clib4.library, docs
#   ReCrossUO-SPE/        only with --spe: the A1222 SPE program and its clib4
#   Install-ReCrossUO     Installer script
#   CPUCheck              tells the Installer whether this is an A1222
#   ReCrossUO.readme      os4depot/Aminet readme
# Icons come from dist/amigaos4/icons/ when they are there.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
classic= clib4= spe= speclib4= cpucheck= uofsetup= out=ReCrossUO.lha
while [ $# -gt 0 ]; do
    case $1 in
        --classic) classic=$2; shift 2 ;;
        --clib4) clib4=$2; shift 2 ;;
        --spe) spe=$2; shift 2 ;;
        --spe-clib4) speclib4=$2; shift 2 ;;
        --cpucheck) cpucheck=$2; shift 2 ;;
        --uofsetup) uofsetup=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
[ -n "$classic" ] && [ -n "$clib4" ] && [ -n "$cpucheck" ] && [ -n "$uofsetup" ] ||
    { echo "need --classic, --clib4, --cpucheck and --uofsetup" >&2; exit 2; }
if [ -n "$spe" ] && [ -z "$speclib4" ]; then
    echo "--spe needs --spe-clib4" >&2; exit 2
fi
case $out in /*) ;; *) out=$PWD/$out ;; esac

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
icons=$here/icons
icon() { # icon <name> <dest>
    if [ -f "$icons/$1.info" ]; then cp "$icons/$1.info" "$2.info"; fi
}

d=$stage/ReCrossUO
mkdir -p "$d/Libs"
cp "$classic" "$d/ReCrossUO"
cp "$clib4" "$d/Libs/clib4.library"
cp "$root/docs/amigaos4/README.md" "$d/README"
cp "$root/docs/amigaos4/KNOWN-ISSUES.md" "$d/KNOWN-ISSUES"
cp "$root/LICENSE" "$d/LICENSE"
# every licence the binaries need: ReCrossUO's own set, plus clib4 (BSD-3,
# its binary licence asks for the notice to travel with the library)
mkdir -p "$d/Licenses"
cp "$root"/LICENSES/* "$d/Licenses/"
cp "$here"/licenses/* "$d/Licenses/"
icon drawer "$stage/ReCrossUO"
icon program "$d/ReCrossUO"
for f in README KNOWN-ISSUES LICENSE; do icon text "$d/$f"; done
cp "$uofsetup" "$d/UOF-Setup"
cp "$here/uof-setup/Get UO Forever data" "$d/Get UO Forever data"
icon uofsetup "$d/Get UO Forever data"

if [ -n "$spe" ]; then
    s=$stage/ReCrossUO-SPE
    mkdir -p "$s/Libs"
    cp "$spe" "$s/ReCrossUO"
    cp "$speclib4" "$s/Libs/clib4.library"
    icon program "$s/ReCrossUO"
fi

cp "$here/Install-ReCrossUO" "$stage/Install-ReCrossUO"
if [ -f "$icons/shard.info" ]; then cp "$icons/shard.info" "$stage/Shard.info"; fi
cp "$cpucheck" "$stage/CPUCheck"
icon installer "$stage/Install-ReCrossUO"
cp "$here/ReCrossUO.readme" "$stage/ReCrossUO.readme"
icon text "$stage/ReCrossUO.readme"

rm -f "$out"
(cd "$stage" && lha aq "$out" *)
echo "$out:"
lha l "$out"
