#!/bin/bash
# Builds the aarch64_be-none-linux-gnu toolchain into $PREFIX with crosstool-NG.
# A version missing from crosstool-NG's packages/ needs git pull and a rebuild of $CTNG.
set -euo pipefail

GCC_VERSION=${GCC_VERSION:-16.2.0}
BINUTILS_VERSION=${BINUTILS_VERSION:-2.47}
GLIBC_VERSION=${GLIBC_VERSION:-2.44}
LINUX_VERSION=${LINUX_VERSION:-7.2.9}

script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
build_root=${BUILD_ROOT:-$HOME/toolchain-build}
CTNG=${CTNG:-$build_root/crosstool-ng}
WORK=${WORK:-$build_root/aarch64_be-gcc-$GCC_VERSION}
PREFIX=${PREFIX:-/opt/aarch64_be-gcc-$GCC_VERSION}

major_minor() { local IFS=.; set -- $1; echo "${1}_${2}"; }

if [ ! -w "$PREFIX" ]; then
    echo "$PREFIX must exist and be writable:" >&2
    echo "  sudo install -d -o $(id -un) -g $(id -gn) $PREFIX" >&2
    exit 1
fi

# crosstool-NG can't remove $PREFIX itself, since /opt is root's, and a rerun fails on what it left there.
find "$PREFIX" -mindepth 1 -delete

if [ ! -x "$CTNG/ct-ng" ]; then
    git clone https://github.com/crosstool-ng/crosstool-ng.git "$CTNG"
    (cd "$CTNG" && ./bootstrap && ./configure --enable-local && make)
fi

# On big-endian, GCC 16.2 takes element 0 of an SVE vector from the vector's end in VL1 masked loads and stores
# and in extracts of Advanced SIMD vectors. patches/ fixes both, and test-toolchain.sh fails while either remains.
patch_dir=$script_dir/patches
[ -d "$patch_dir" ] || { echo "no $patch_dir: run this script from a floormat checkout" >&2; exit 1; }

mkdir -p "$WORK" "$build_root/tarballs"
cd "$WORK"
cat > defconfig <<EOF
CT_CONFIG_VERSION="4"
CT_LOCAL_TARBALLS_DIR="$build_root/tarballs"
CT_PREFIX_DIR="$PREFIX"
# CT_RM_RF_PREFIX_DIR is not set
# CT_PREFIX_DIR_RO is not set
CT_ARCH_ARM=y
CT_ARCH_BE=y
CT_ARCH_64=y
CT_TARGET_VENDOR="none"
CT_SYSROOT_NAME="libc"
CT_KERNEL_LINUX=y
CT_LINUX_V_$(major_minor "$LINUX_VERSION")=y
CT_BINUTILS_V_$(major_minor "$BINUTILS_VERSION")=y
CT_BINUTILS_PLUGINS=y
CT_GLIBC_V_$(major_minor "$GLIBC_VERSION")=y
CT_GLIBC_KERNEL_VERSION_NONE=y
CT_GCC_V_${GCC_VERSION%%.*}=y
CT_CC_LANG_CXX=y
CT_PATCH_BUNDLED_LOCAL=y
CT_LOCAL_PATCH_DIR="$patch_dir"
EOF
"$CTNG/ct-ng" defconfig DEFCONFIG=defconfig

# defconfig silently falls back to the default version when one is missing.
check() {
    local got
    got=$(sed -n "s/^CT_$1_VERSION=\"\(.*\)\"/\1/p" .config)
    if [ "$got" != "$2" ]; then
        echo "crosstool-NG in $CTNG picked $1 $got, not $2" >&2
        exit 1
    fi
}
check GCC "$GCC_VERSION"
check BINUTILS "$BINUTILS_VERSION"
check GLIBC "$GLIBC_VERSION"
check LINUX "$LINUX_VERSION"

# crosstool-NG fetches GNU packages only from gnu.org and doesn't check the digest of a local tarball.
gnu_mirror=${GNU_MIRROR:-https://ftp.fau.de/gnu}
prefetch() {
    local pkg=$1 dir=$2 ext=$3 version file want
    version=$(sed -n "s/^CT_${pkg^^}_VERSION=\"\(.*\)\"/\1/p" .config)
    file=$pkg-$version$ext
    [ -e "$build_root/tarballs/$file" ] && return
    want=$(awk -v f="$file" '$1 == "sha512" && $2 == f { print $3 }' "$CTNG/packages/$pkg/$version/chksum")
    curl -fL --retry 3 -o "$build_root/tarballs/$file.part" "$gnu_mirror/${dir//@V/$version}/$file"
    echo "$want  $build_root/tarballs/$file.part" | sha512sum -c --quiet
    mv "$build_root/tarballs/$file.part" "$build_root/tarballs/$file"
}
prefetch binutils binutils .tar.xz
prefetch glibc glibc .tar.xz
prefetch gcc gcc/gcc-@V .tar.xz
prefetch mpfr mpfr .tar.xz
prefetch mpc mpc .tar.xz
prefetch gettext gettext .tar.xz
prefetch libiconv libiconv .tar.gz
prefetch ncurses ncurses .tar.gz

flock -s -w 1800 -E 75 /tmp/cpu.lock "$CTNG/ct-ng" build
"$script_dir/test-toolchain.sh" "$PREFIX"
