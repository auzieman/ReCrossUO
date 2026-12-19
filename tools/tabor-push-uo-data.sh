#!/bin/sh
# Copy a local Ultima Online Classic install's data files to a Tabor board
# and point CrossUO at them. Game data is never packaged in the .deb.
#
# usage: tabor-push-uo-data.sh [classic-dir] [ssh-host]
set -eu

SRC=${1:-"/var/lib/bottles/$USER/UltimaOnline/drive_c/Program Files (x86)/Electronic Arts/Ultima Online Classic"}
HOST=${2:-root@192.168.1.249}
DEST=/home/tabor/.local/share/crossuo/uo-classic
CFG=/home/tabor/.local/opt/crossuo/port-smoke.cfg

test -f "$SRC/tiledata.mul" || { echo "no Classic data in: $SRC" >&2; exit 1; }

ssh "$HOST" "mkdir -p '$DEST'"
# Data only: the .mul/.uop/.idx archives plus the cliloc and .def/.txt
# tables. tar over ssh, so the board needs nothing extra installed.
(cd "$SRC" && find . -maxdepth 1 -type f \( -iname '*.mul' -o -iname '*.uop' \
    -o -iname '*.idx' -o -iname '*.rle' -o -iname 'cliloc.*' -o -iname '*.def' \
    -o -iname '*.txt' \) -print0 | tar --null -T - -cf -) |
    ssh "$HOST" "tar -xf - -C '$DEST'"
ssh "$HOST" "chown -R tabor:tabor /home/tabor/.local/share/crossuo &&
    sed -i 's|^CustomPath=.*|CustomPath=$DEST|' '$CFG' && grep ^CustomPath '$CFG'"
