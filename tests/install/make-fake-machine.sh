#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
# make-fake-machine.sh DIR N [RAM_GB]: a fake machine for scripts/install.sh tests: a PCI tree with N Arc Pro B70 cards
# (and one integrated GPU), os-release, meminfo, fake oneAPI, fake docker and hf on bin/, and fake b70 scripts that
# only log their calls (DIR/calls.log) and start fake-backend.py as the "server". Nothing real runs; no GPU.
set -euo pipefail
D=$(realpath -m "$1"); N=$2; RAM=${3:-256}
HERE=$(cd "$(dirname "$0")" && pwd)
rm -rf "$D"; mkdir -p "$D"/{sys/bus/pci/devices,sys/bus/pci/drivers/xe,bin,scripts/b70,oneapi/compiler/2026.2.0/bin,home,data}
dev() {  # addr vendor device class driver cur max
  local p=$D/sys/bus/pci/devices/$1; mkdir -p "$p"
  echo "$2" > "$p/vendor"; echo "$3" > "$p/device"; echo "$4" > "$p/class"
  [ -z "$5" ] || ln -s ../../drivers/"$5" "$p/driver"
  echo "${6:-16}" > "$p/current_link_width"; echo "${7:-16}" > "$p/max_link_width"; echo "16.0 GT/s PCIe" > "$p/current_link_speed"
}
dev 0000:00:02.0 0x8086 0x7d55 0x030000 "" 0 0
for i in $(seq 0 $((N-1))); do dev "0000:$(printf '%02x' $((3+i))):00.0" 0x8086 0xe223 0x030000 xe "${CUR_W:-16}" 16; done
if [ -n "${SWITCHED:-}" ]; then   # cards behind their own PCIe switch: the card reports x1 2.5 GT/s, the root port the slot link
  for i in $(seq 0 $((N-1))); do
    ad="0000:$(printf '%02x' $((3+i))):00.0"; root=$D/sys/devices/pci0000:00/0000:00:01.$i
    mkdir -p "$root/0000:01:00.0/0000:02:01.0"; mv "$D/sys/bus/pci/devices/$ad" "$root/0000:01:00.0/0000:02:01.0/$ad"
    ln -s ../../../devices/pci0000:00/0000:00:01.$i/0000:01:00.0/0000:02:01.0/$ad "$D/sys/bus/pci/devices/$ad"
    echo 1 > "$root/0000:01:00.0/0000:02:01.0/$ad/current_link_width"; echo 1 > "$root/0000:01:00.0/0000:02:01.0/$ad/max_link_width"; echo "2.5 GT/s PCIe" > "$root/0000:01:00.0/0000:02:01.0/$ad/current_link_speed"
    echo 8 > "$root/current_link_width"; echo 8 > "$root/max_link_width"; echo "16.0 GT/s PCIe" > "$root/current_link_speed"
  done
fi
[ -z "${EXTRA_B60:-}" ] || dev 0000:20:00.0 0x8086 0xe211 0x030000 xe 16 16
printf 'ID=ubuntu\nVERSION_ID="26.04"\nPRETTY_NAME="Ubuntu 26.04 LTS"\n' > "$D/os-release"
printf 'MemTotal: %d kB\nMemAvailable: %d kB\n' $((RAM*1048576)) $((RAM*1048576)) > "$D/meminfo"
cat > "$D/oneapi/compiler/2026.2.0/bin/icpx" <<'X'
#!/bin/sh
echo "Intel(R) oneAPI DPC++/C++ Compiler 2026.2.0 (2026.2.0.20261001)"
X
printf '#!/bin/sh\nexit 0\n' > "$D/bin/dpkg-deb"
cat > "$D/bin/docker" <<'X'
#!/bin/sh
exit 0
X
cat > "$D/bin/hf" <<'X'
#!/usr/bin/env bash
# fake: hf download REPO --revision R --local-dir DIR
echo "hf $*" >> "$FAKE_CALLS"
repo=$2; while [ $# -gt 0 ]; do case $1 in --local-dir) dir=$2; shift ;; esac; shift; done
mkdir -p "$dir"
case $repo in
  */Qwen4-35B-A3B)
    printf '{"architectures":["Qwen4MoeForConditionalGeneration"],"model_type":"qwen4_moe"}' > "$dir/config.json"
    echo '{"weight_map":{"a":"model-00001-of-00002.safetensors","b":"model-00002-of-00002.safetensors"}}' > "$dir/model.safetensors.index.json"
    for i in 1 2; do head -c 4096 /dev/zero | tr '\0' "$i" > "$dir/model-0000$i-of-00002.safetensors"; done ;;
  *Dflash2)
    printf '{"architectures":["DFlash2DraftModel"],"model_type":"qwen3"}' > "$dir/config.json"
    head -c 20000000 /dev/zero > "$dir/model.safetensors" ;;
esac
X
S=$D/scripts/b70
cat > "$S/get-neo-26.44.sh" <<'X'
#!/usr/bin/env bash
echo "get-neo NEO_DIR=$NEO_DIR" >> "$FAKE_CALLS"
mkdir -p "$NEO_DIR/root/usr/lib/x86_64-linux-gnu" "$NEO_DIR/root/usr/bin"
: > "$NEO_DIR/root/usr/lib/x86_64-linux-gnu/libze_intel_gpu.so.1"; printf '#!/bin/sh\n' > "$NEO_DIR/root/usr/bin/ocloc-26.44.1"; chmod +x "$NEO_DIR/root/usr/bin/ocloc-26.44.1"
X
cat > "$S/build-ze-loader.sh" <<'X'
#!/usr/bin/env bash
echo "build-ze-loader $ZE_LOADER_DIR" >> "$FAKE_CALLS"
mkdir -p "$ZE_LOADER_DIR/lib"; : > "$ZE_LOADER_DIR/lib/libze_loader.so.1"
X
cat > "$S/build.sh" <<'X'
#!/usr/bin/env bash
echo "build $* ZE=${ZE_LOADER_DIR:-unset}" >> "$FAKE_CALLS"
if [ -n "${FAKE_FAIL_BUILD:-}" ] && [ -e "$FAKE_FAIL_BUILD" ]; then rm -f "$FAKE_FAIL_BUILD"; echo "fake compile error" >&2; exit 1; fi
mkdir -p "$BUILD"; : > "$BUILD/xenithium-server"; chmod +x "$BUILD/xenithium-server"; echo "100% tests passed, 0 tests failed out of 12"
X
cat > "$S/bake.sh" <<'X'
#!/usr/bin/env bash
echo "bake SRC=$SRC OUT=$OUT" >> "$FAKE_CALLS"
mkdir -p "$OUT" "$OUT.work"
printf '{"architectures":["Qwen4MoeForConditionalGeneration"],"quantization_config":{"quant_method":"auto-round","bits":4}}' > "$OUT/config.json"
echo '{"weight_map":{"a":"model-w4-1.safetensors"}}' > "$OUT/model.safetensors.index.json"; head -c 4096 /dev/zero > "$OUT/model-w4-1.safetensors"
X
for c in 1 2; do
  n=$([ $c = 1 ] && echo CARD || echo CARDS)
  cat > "$S/serve-${c}card.sh" <<X
#!/usr/bin/env bash
echo "serve-${c}card $n=\$$n PORT=\$PORT HOST=\$HOST MODEL=\$MODEL DRAFTER=\$DRAFTER args=\$*" >> "\$FAKE_CALLS"
while [ \$# -gt 0 ]; do case \$1 in --api-key-file) K=\$2; shift ;; --kv-spill-dir) mkdir -p "\$2" ;; esac; shift; done
exec python3 -I "$HERE/fake-backend.py" --port "\$PORT" --name "${c}c-\$$n-\$PORT" --key-file "\$K"
X
done
chmod +x "$S"/*.sh "$D"/bin/* "$D"/oneapi/compiler/2026.2.0/bin/icpx
echo "$D"
