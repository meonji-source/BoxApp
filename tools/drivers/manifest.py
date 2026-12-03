#!/usr/bin/env python3
"""Writes drivers.json next to the bundled driver archives: file name and Mesa version of each.

usage: manifest.py <dir containing turnip-musl-aarch64.tar.gz and mesa-zink-musl-aarch64.tar.gz>
The version is read from the shared libraries inside the archive; if none is found it is left empty.
"""
import json, os, re, sys, tarfile

DRIVERS = {
    "turnip": ("turnip-musl-aarch64.tar.gz", ("vulkan_freedreno", "libvulkan")),
    "zink": ("mesa-zink-musl-aarch64.tar.gz", ("libgallium", "libEGL", "zink_dri")),
}
PAT = re.compile(rb"Mesa (\d+\.\d+\.\d+[-A-Za-z0-9.]*)")


def version_of(path, hints):
    with tarfile.open(path) as t:
        for m in t:
            if m.isfile() and ".so" in m.name and any(h in m.name for h in hints):
                data = t.extractfile(m).read()
                hit = PAT.search(data)
                if hit:
                    return "Mesa " + hit.group(1).decode()
    return ""


def main(d):
    out = {}
    for key, (name, hints) in DRIVERS.items():
        p = os.path.join(d, name)
        if os.path.exists(p):
            out[key] = {"file": name, "version": version_of(p, hints), "bytes": os.path.getsize(p)}
    json.dump(out, open(os.path.join(d, "drivers.json"), "w"), indent=1)
    print(json.dumps(out, indent=1))


main(sys.argv[1])
