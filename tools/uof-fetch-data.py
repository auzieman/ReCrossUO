#!/usr/bin/env python3
"""Download Ultima Online Forever's client data for CrossUO.

Fetches the files UO Forever's own launcher serves from its public
directory (about 5 GB: .mul/.uop archives, cliloc, datafiles/, override/)
into the folder crossuo-uof reads, so no Windows installer or Wine is
needed. Re-running only fetches files that are missing or changed size.

  crossuo-uof-data [--dest DIR] [--dry-run]
"""
import argparse
import os
import re
import sys
import urllib.parse
import urllib.request

BASE = "http://portal.uoforever.com/launcher/latest/"
DEFAULT_DEST = os.path.join(
    os.environ.get("XDG_DATA_HOME", os.path.expanduser("~/.local/share")),
    "crossuo-public", "uo-data")


def listing():
    with urllib.request.urlopen(BASE, timeout=60) as r:
        page = r.read().decode("utf-8", "replace")
    # entries are href=".NAME" (relative to the listing, leading dot)
    names = sorted(set(re.findall(r'href="\.([^"\']+)"', page)))
    names = [n for n in names if not n.startswith("/") and ".." not in n.split("/")]
    if not names:
        sys.exit("no files found at " + BASE + " (page layout changed?)")
    return names


def remote_size(url):
    req = urllib.request.Request(url, method="HEAD")
    with urllib.request.urlopen(req, timeout=60) as r:
        n = r.headers.get("Content-Length")
    return int(n) if n is not None else None


def fetch(url, path):
    part = path + ".part"
    with urllib.request.urlopen(url, timeout=120) as r, open(part, "wb") as f:
        while True:
            chunk = r.read(1 << 20)
            if not chunk:
                break
            f.write(chunk)
    os.replace(part, path)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("--dest", default=DEFAULT_DEST)
    ap.add_argument("--dry-run", action="store_true",
                    help="only list what would be downloaded")
    a = ap.parse_args()

    names = listing()
    print("%d files listed at %s" % (len(names), BASE))
    print("destination:", a.dest)
    got = skipped = 0
    for i, name in enumerate(names, 1):
        url = BASE + urllib.parse.quote(name)
        path = os.path.join(a.dest, *name.split("/"))
        size = remote_size(url)
        if size is not None and os.path.isfile(path) and os.path.getsize(path) == size:
            skipped += 1
            continue
        mb = (size or 0) / (1 << 20)
        print("[%d/%d] %s (%.1f MB)" % (i, len(names), name, mb), flush=True)
        if a.dry_run:
            continue
        os.makedirs(os.path.dirname(path), exist_ok=True)
        fetch(url, path)
        got += 1
    print("done: %d downloaded, %d already up to date" % (got, skipped))


if __name__ == "__main__":
    main()
