#!/usr/bin/python3
# Fork-local (HelaFaye/FEX): prepare the RootFS "mount" directory that
# CI_FetchRootFS.py expects, on GitHub-hosted runners that have no access to
# the upstream CI's NFS share (/mnt/AutoNFS/rootfs).
#
# The image is pinned (URL and xxh3-64 hash, as published in
# https://rootfs.fex-emu.gg/RootFS_links.json on 2026-12-22) so that CI runs are
# reproducible. The hash is verified here because CI_FetchRootFS.py only
# re-copies on a mismatch and does not fail.
#
# Usage: CI_HostedRootFS.py MOUNT_DIR
import os
import subprocess
import sys

import xxhash

PINNED = {
    ("ubuntu", "24.04"): {
        "name": "Ubuntu 24.04 (SquashFS)",
        "url": "https://rootfs.fex-emu.gg/Ubuntu_24_04/2026-08-11/Ubuntu_24_04.sqsh",
        "hash": "3517e0e5ea25a473",
    },
}


def xxh3_file(path):
    x = xxhash.xxh3_64(seed=0)
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(32 * 1024 * 1024), b""):
            x.update(block)
    return int.from_bytes(x.digest(), "big")


def host_distro():
    info = {}
    with open("/etc/os-release") as f:
        for line in f:
            key, _, value = line.strip().partition("=")
            info[key] = value.strip('"')
    return info.get("ID", "unknown").lower(), info.get("VERSION_ID", "unknown")


def main():
    if len(sys.argv) != 2:
        print("usage: CI_HostedRootFS.py MOUNT_DIR")
        return 2
    mount = sys.argv[1]
    distro = host_distro()
    entry = PINNED.get(distro)
    if entry is None:
        print(f"No pinned RootFS for host {distro}; add one from RootFS_links.json")
        return 1

    os.makedirs(mount, exist_ok=True)
    image_name = os.path.basename(entry["url"])
    image = os.path.join(mount, image_name)
    expected = int(entry["hash"], 16)

    if os.path.exists(image) and xxh3_file(image) == expected:
        print(f"Cached {image_name} matches {entry['hash']}")
    else:
        partial = image + ".part"
        subprocess.run(["curl", "-fL", "--retry", "5", "--retry-delay", "10",
                        "-o", partial, entry["url"]], check=True)
        got = xxh3_file(partial)
        if got != expected:
            os.remove(partial)
            print(f"RootFS hash {got:x} != pinned {entry['hash']}")
            return 1
        os.replace(partial, image)
        print(f"Downloaded {image_name}, xxh3 {entry['hash']} verified")

    # The five-line record format read by CI_FetchRootFS.FindBestImageFit.
    with open(os.path.join(mount, "RootFS_links.txt"), "w") as f:
        f.write("\n".join([distro[0], distro[1], entry["name"], "/" + image_name, entry["hash"]]) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
