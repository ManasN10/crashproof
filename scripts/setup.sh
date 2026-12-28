#!/bin/sh
# Install what the build and the torture runs need, and build LazyFS at a
# pinned commit. Safe to run twice. Linux only: on a Mac, use lima.yaml.
set -eu
cd "$(dirname "$0")/.."
if [ "$(uname -s)" != Linux ]; then
  echo "The harness needs Linux. On a Mac: limactl start --name=crashproof lima.yaml" >&2
  echo "then: limactl shell crashproof, and run make setup there." >&2
  exit 1
fi
SUDO=""
[ "$(id -u)" = 0 ] || SUDO="sudo"
need="gcc clang clang-format libclang-rt-18-dev make cmake g++ pkg-config git
  python3 python3-venv valgrind fuse3 libfuse3-dev qemu-system-x86 qemu-utils
  busybox-static cpio e2fsprogs"
missing=""
for p in $need; do dpkg -s "$p" >/dev/null 2>&1 || missing="$missing $p"; done
if [ -n "$missing" ]; then
  $SUDO apt-get update -qq
  # shellcheck disable=SC2086
  DEBIAN_FRONTEND=noninteractive $SUDO apt-get install -y -qq $missing >/dev/null
fi
python3 -m ruff --version >/dev/null 2>&1 || python3 -m pip install -q --break-system-packages ruff==0.14.10

LAZYFS_COMMIT=045a0b3a1126725e693934e29d3ba15e08cc39ec # release 0.3.1
mkdir -p data
if [ ! -d data/lazyfs/.git ]; then
  git clone -q https://github.com/dsrhaslab/lazyfs data/lazyfs
fi
if [ "$(git -C data/lazyfs rev-parse HEAD)" != "$LAZYFS_COMMIT" ]; then
  git -C data/lazyfs -c advice.detachedHead=false checkout -q "$LAZYFS_COMMIT"
fi
if [ ! -x data/lazyfs/lazyfs/build/lazyfs ]; then
  (cd data/lazyfs/libs/libpcache && ./build.sh) >data/lazyfs-build.log 2>&1
  (cd data/lazyfs/lazyfs && ./build.sh) >>data/lazyfs-build.log 2>&1
fi
echo "setup: ready"
