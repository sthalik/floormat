#!/bin/bash
# Switches /opt/aarch64_be-sysroot to the toolchain build-toolchain.sh built and refreshes its libc in
# /opt/aarch64_be-floormat-sysroot, then rebuilds the aarch64-be runner image.
set -euo pipefail

GCC_VERSION=${GCC_VERSION:-16.2.0}

triple=aarch64_be-none-linux-gnu
new=/opt/aarch64_be-gcc-$GCC_VERSION
link=/opt/aarch64_be-sysroot
floormat=/opt/aarch64_be-floormat-sysroot
manifest=$floormat/.toolchain-files
srv=/srv/aarch64-be

[ -x "$new/bin/$triple-g++" ] || { echo "no toolchain in $new" >&2; exit 1; }
[ -L "$link" ] || { echo "$link must be a symlink" >&2; exit 1; }

# The manifest lists the files the last run copied in, so that the X11 and glvnd libraries survive.
if [ -e "$manifest" ]; then
    while IFS= read -r f; do
        rm -f -- "$floormat/$f"
    done < "$manifest"
fi

# The floormat sysroot has real lib64 directories where the toolchain's libc has symlinks to lib.
rsync -a --copy-dirlinks "$new/$triple/libc/" "$floormat/"
(cd "$new/$triple/libc" && find -L . ! -type d -printf '%P\n') > "$manifest"

sudo -n ln -sfn "$(basename "$new")" "$link"

rsync -a --delete --force "$new/" "$srv/image/toolchain/"
rsync -a --delete "$floormat/" "$srv/image/sysroot/"
flock -s -w 1800 -E 75 /tmp/cpu.lock sudo -n podman build --layers -t localhost/aarch64-be:latest \
    -f "$srv/Containerfile" "$srv/image"

echo "Image rebuilt. Restarting aarch64-be.service kills a running CI job, so restart it when none runs."
