#!/usr/bin/env bash
# Host test for scripts/b70/check-pcie-topo.py on a fixture of a real 2-card layout (issue #12, deriknel):
# card 0 at 0000:03:00.0 under CPU root port 0000:00:01.0 (x16); card 1 at 0000:0a:00.0 under the Intel chipset root port
# 0000:00:1d.0 (x4, 8 GT/s). Each B70 sits behind its own switch and reports 2.5 GT/s x1 at the endpoint.
set -u
R=$(cd "$(dirname "$0")/../.." && pwd); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
S=$W/sys; mkdir -p "$S/bus/pci/devices"
dev() {  # dev PATH-UNDER-pci0000:00 BDF VENDOR CLASS DEVICE MAXW CURW SPEED
  local d=$S/devices/pci0000:00/$1; mkdir -p "$d"
  echo "$3" > "$d/vendor"; echo "$4" > "$d/class"; echo "$5" > "$d/device"; echo "$6" > "$d/max_link_width"; echo "$7" > "$d/current_link_width"
  echo "$8" > "$d/current_link_speed"; ln -s "../../../devices/pci0000:00/$1" "$S/bus/pci/devices/$2"
}
card() {  # card ROOTPORT RPWIDTH RPSPEED SWITCH-UP SWITCH-DOWN ENDPOINT
  local rp=$1 up=$4 dn=$5 ep=$6
  dev "$rp" "$rp" 0x8086 0x060400 0x1234 "$2" "$2" "$3"
  dev "$rp/$up" "$up" 0x8086 0x060400 0xe2ff 1 1 "2.5 GT/s PCIe"
  dev "$rp/$up/$dn" "$dn" 0x8086 0x060400 0xe2ff 1 1 "2.5 GT/s PCIe"
  dev "$rp/$up/$dn/$ep" "$ep" 0x8086 0x030000 0xe223 1 1 "2.5 GT/s PCIe"
}
card 0000:00:01.0 16 "8.0 GT/s PCIe" 0000:04:00.0 0000:05:01.0 0000:03:00.0
card 0000:00:1d.0 4 "8.0 GT/s PCIe" 0000:0b:00.0 0000:0c:01.0 0000:0a:00.0
fail=0; chk() { local n=$1; shift; if "$@"; then echo "ok    $n"; else echo "FAIL  $n"; fail=1; fi; }
OUT=$(python3 -I "$R/scripts/b70/check-pcie-topo.py" --sysfs "$S" --no-lspci); RC=$?
has() { grep -qF -- "$1" <<<"$OUT"; }
chk "exit 0 (a warning only)" test $RC = 0
chk "card 1 named chipset-attached, slot x4 at 8 GT/s" bash -c 'grep -q "0000:0a:00.0.*chipset" <<<"$1" && grep -q "slot is x4 at 8.0 GT/s" <<<"$1"' _ "$OUT"
chk "card 0 not flagged" bash -c '! grep -q "card (0000:03:00.0)" <<<"$1"' _ "$OUT"
chk "root-port width is read, not the endpoint's x1" bash -c 'grep -q "0000:0a:00.0 .*slot x4" <<<"$1" && grep -q "0000:03:00.0 .*slot x16" <<<"$1"' _ "$OUT"
chk "summary does not recommend peer" bash -c '! grep -q "recommended XEN_P2P_MODE=peer" <<<"$1" && grep -q "XEN_P2P_MODE: no recommendation (chipset-attached card: 0000:0a:00.0)" <<<"$1"' _ "$OUT"
chk "says TP across it is untested, one server per card, host if it fails or is slow" bash -c 'grep -q "not tested tensor parallel" <<<"$1" && grep -q "one server per card" <<<"$1" && grep -q "XEN_P2P_MODE=host" <<<"$1" && grep -q "not measured peer against host" <<<"$1"' _ "$OUT"
J=$(python3 -I "$R/scripts/b70/check-pcie-topo.py" --sysfs "$S" --no-lspci --json)
chk "json: no recommended mode, chipset card listed" python3 -I -c 'import json,sys; d=json.loads(sys.argv[1]); assert d["recommended_p2p_mode"]=="" and d["chipset_cards"]==["0000:0a:00.0"]' "$J"
WO=$(python3 -I "$R/scripts/b70/check-pcie-topo.py" --sysfs "$S" --no-lspci --warn-only); RC2=$?
chk "--warn-only: the two warnings, exit 0" bash -c '[ $2 = 0 ] && [ "$(grep -c "^warning: PCIe link" <<<"$1")" = 2 ]' _ "$WO" "$RC2"
# one chipset card alone: nothing about tensor parallel to say
O1=$(python3 -I "$R/scripts/b70/check-pcie-topo.py" --sysfs "$S" --no-lspci --pci 0a:00.0)
chk "one card only: unchanged summary" bash -c 'grep -q "recommended XEN_P2P_MODE=peer" <<<"$1"' _ "$O1"
echo; [ $fail = 0 ] && echo "pcie-topo tests: all passed" || echo "pcie-topo tests: FAILURES"; exit $fail
