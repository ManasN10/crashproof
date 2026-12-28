#!/bin/sh
# Build the guest: a kernel, a tiny root file system holding only busybox and
# the store, and an empty ext4 disk. Output goes to data/vm.
#   build_image.sh [WORKER] [INITRD NAME]
set -eu
cd "$(dirname "$0")/../.."
out=data/vm
worker=${1:-build/worker-static}
initrd=${2:-initrd.gz}
mkdir -p $out
if [ ! -f $out/vmlinuz ]; then
  # Any stock Ubuntu kernel has ext4 and virtio built in.
  (cd $out && apt-get download -q "$(apt-cache depends linux-image-virtual | awk '/Depends: linux-image-[0-9]/{print $2; exit}')" >/dev/null
   dpkg-deb -x linux-image-*.deb kernel && cp kernel/boot/vmlinuz-* vmlinuz && rm -rf kernel linux-image-*.deb)
fi
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
mkdir -p "$root/bin" "$root/dev" "$root/proc" "$root/sys" "$root/disk" "$root/plan"
cp "$(command -v busybox)" "$root/bin/busybox"
cp "$worker" "$root/bin/worker"
cp torture/vm/init "$root/init"
chmod +x "$root/init"
(cd "$root" && find . | cpio -o -H newc --quiet | gzip -1) >"$out/$initrd"
[ "$initrd" = initrd.gz ] || exit 0
rm -f $out/empty.img
truncate -s 256M $out/empty.img
mkfs.ext4 -q -F -E lazy_itable_init=0,lazy_journal_init=0 $out/empty.img
qemu-img convert -O qcow2 $out/empty.img $out/empty.qcow2
echo "vm: image ready"
