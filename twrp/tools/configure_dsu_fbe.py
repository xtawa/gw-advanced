"""Select upstream TWRP FBEv2 for an already mapped DSU filesystem.

Run only in a separate build tree. No Samsung key locations, credentials,
metadata initialization, formatting or physical-userdata fallback.
"""
import argparse
from pathlib import Path


def configure(device, fs):
    options = {"ext4": "noload", "f2fs": "norecovery"}[fs]
    lines = (device / "recovery.fstab").read_text().splitlines()
    targets = [i for i, line in enumerate(lines)
               if not line.lstrip().startswith("#") and line.split()[1:2] == ["/data"]]
    if len(targets) != 1:
        raise ValueError("Expected exactly one /data partition")
    lines[targets[0]] = (
        f"/dev/block/mapper/userdata_gsi /data {fs} ro,nosuid,nodev,noatime,{options} "
        "fileencryption=aes-256-xts:aes-256-cts:v2"
    )
    result = "\n".join(lines) + "\n"
    if "/by-name/userdata" in result or "keydirectory=" in result:
        raise ValueError("Unexpected physical data or metadata key target")
    (device / "dsu-fbe.fstab").write_text(result)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("device", type=Path)
    parser.add_argument("fs", choices=("ext4", "f2fs"))
    args = parser.parse_args()
    configure(args.device, args.fs)
