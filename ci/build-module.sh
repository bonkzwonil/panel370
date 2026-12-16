#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
#
# Build panel370.so against one SDL-Hercules version.  Used by CI inside
# a Debian container (native or under QEMU); also works on a Pi.
#
#   ci/build-module.sh <hyperion git ref> <name> [configure options...]
#
# Output: dist/panel370-<PANEL370_VERSION>-hercules-<name>-<arch>.so
# Hercules is only configured, not built: the module is linked without
# libherc, Hercules resolves those symbols itself at ldmod time.
set -eu
REF=$1; NAME=$2; shift 2
ROOT=$(cd "$(dirname "$0")/.." && pwd)
: "${PANEL370_VERSION:=dev}"
: "${HYPERION_URL:=https://github.com/SDL-Hercules-390/hyperion.git}"

# Build tools.  Once a Debian release reaches end of life, deb.debian.org
# keeps serving its security index while the packages are removed (404).
# archive.debian.org has the whole frozen release, including the security
# updates already in the image, so use it whenever it has this release.
if command -v apt-get >/dev/null && [ "$(id -u)" = 0 ]; then
    export DEBIAN_FRONTEND=noninteractive
    # subshell: os-release also sets NAME, which would clobber ours
    C=$(. /etc/os-release && echo "$VERSION_CODENAME")
    ARCHIVE=http://archive.debian.org
    # perl-base is in every Debian image; curl/wget are not
    if perl -e 'use IO::Socket::INET; my $s=IO::Socket::INET->new(PeerAddr=>"archive.debian.org:80",Timeout=>10) or exit 1; print $s "HEAD /debian/dists/$ARGV[0]/Release HTTP/1.0\r\nHost: archive.debian.org\r\n\r\n"; exit((<$s> =~ / 200 /) ? 0 : 1)' "$C"; then
        echo "using archive.debian.org for $C"
        rm -f /etc/apt/sources.list.d/*
        cat > /etc/apt/sources.list <<SRC
deb $ARCHIVE/debian $C main
deb $ARCHIVE/debian $C-updates main
deb $ARCHIVE/debian-security $C-security main
SRC
        echo 'Acquire::Check-Valid-Until "false";' > /etc/apt/apt.conf.d/99archive
    fi
    apt-get -qq update
    apt-get -qq install -y --no-install-recommends build-essential git ca-certificates \
        autoconf automake libtool libltdl-dev m4 cmake file zlib1g-dev libbz2-dev >/dev/null
fi

ARCH=$(dpkg --print-architecture 2>/dev/null || uname -m)
SRC=$ROOT/build-ci/hyperion-$NAME-$ARCH
if [ ! -d "$SRC/.git" ]; then
    git clone -q --filter=blob:none "$HYPERION_URL" "$SRC"
fi
git -C "$SRC" -c advice.detachedHead=false checkout -q "$REF"
# configure output only; keep the tree "unmodified" for _dynamic_version
( cd "$SRC" && ./autogen.sh >/dev/null 2>&1 && ./configure "$@" > configure.out 2>&1 ) \
    || { tail -40 "$SRC/configure.out"; exit 1; }

OUT=$ROOT/build-ci/mod-$NAME-$ARCH
make -C "$ROOT" -s HERC_SRC="$SRC" HERC_LIB= OUT="$OUT" \
     PANEL370_VERSION="$PANEL370_VERSION"

mkdir -p "$ROOT/dist"
DEST=$ROOT/dist/panel370-$PANEL370_VERSION-hercules-$NAME-$ARCH.so
cp "$OUT/panel370.so" "$DEST"
strip --strip-debug "$DEST"
echo "built $(basename "$DEST") for $("$SRC/_dynamic_version" "$SRC" VERSION 2>/dev/null)"
echo "needs: $(objdump -T "$DEST" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)"
