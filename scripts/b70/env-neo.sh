# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech
#
# env-neo.sh - run THIS process (and its children) on the unpacked compute-runtime 26.44.40734.8 instead of the system
# driver. Source it, do not run it:   source scripts/b70/env-neo.sh
#
#   NEO_DIR        the folder get-neo-26.44.sh unpacked into        (default $HOME/neo-26.44.40734.8)
#                  EXPORT it (export NEO_DIR=...) when it is elsewhere: a plain NEO_DIR=... line in your shell is not
#                  seen by the scripts you start from it
#   ZE_LOADER_DIR  a Level Zero loader build (build-ze-loader.sh)   (default $HOME/ze-loader-1.34.0 if it exists,
#                                                                     else the system loader)
#   ONEAPI_LIB     oneAPI 2026.2 runtime libraries (SYCL, oneDNN)    (default: the first of these that holds
#                                                                     libsycl.so*: $XEN_ONEAPI/lib,
#                                                                     /opt/intel/oneapi/2026.2/lib, the component
#                                                                     layout ($ONEAPI_ROOT or /opt/intel/oneapi)/
#                                                                     compiler/2026.2*/lib and compiler/latest/lib,
#                                                                     then the lib dir beside the icpx on PATH)
#                  oneDNN's libdnnl.so* is added from dnnl/2026.2*/lib or dnnl/latest/lib when it is not in that dir
#
# Why: the engine is built ahead of time with this release's ocloc (IGC 2.43). On Ubuntu 26.04's own 26.05 runtime the
# same build gave wrong results in kernels that handle odd row counts (odd-length prompts came out as garbage). On
# 26.44 it is right. We have not tested this port on Xenithium's own pinned 26.35.
NEO_DIR=${NEO_DIR:-$HOME/neo-26.44.40734.8}
if [ -z "${ZE_LOADER_DIR:-}" ] && [ -e "$HOME/ze-loader-1.34.0/lib/libze_loader.so.1" ]; then
  ZE_LOADER_DIR=$HOME/ze-loader-1.34.0
fi
# a lib dir that holds the SYCL runtime
_xen_has() { compgen -G "$1/$2" >/dev/null 2>&1; }
_xen_pick() {  # first existing dir of the arguments that holds libsycl.so*
  local d
  for d in "$@"; do [ -n "$d" ] && _xen_has "$d" 'libsycl.so*' && { printf '%s' "$d"; return 0; }; done
  return 1
}
_xen_root=${ONEAPI_ROOT:-/opt/intel/oneapi}
_xen_comp=(); _xen_dn=()
while IFS= read -r _d; do _xen_comp+=("$_d"); done < <(compgen -G "$_xen_root/compiler/2026.2*/lib" 2>/dev/null | sort -r; echo "$_xen_root/compiler/latest/lib")
while IFS= read -r _d; do _xen_dn+=("$_d"); done < <(compgen -G "$_xen_root/dnnl/2026.2*/lib" 2>/dev/null | sort -r; echo "$_xen_root/dnnl/latest/lib")
_xen_icpx=$(command -v icpx 2>/dev/null || true)
[ -n "$_xen_icpx" ] && _xen_icpx=$(dirname "$(dirname "$(readlink -f "$_xen_icpx")")")/lib
if [ -n "${ONEAPI_LIB:-}" ]; then
  # set by you: used as given, but it must hold libsycl
  _xen_has "$ONEAPI_LIB" 'libsycl.so*' || { echo "env-neo.sh: ONEAPI_LIB=$ONEAPI_LIB has no libsycl.so* (set ONEAPI_LIB to the oneAPI 2026.2 compiler lib dir)" >&2; return 1 2>/dev/null || exit 1; }
else
  ONEAPI_LIB=$(_xen_pick "${XEN_ONEAPI:+$XEN_ONEAPI/lib}" /opt/intel/oneapi/2026.2/lib "${_xen_comp[@]}" "$_xen_icpx") || {
    echo "env-neo.sh: no oneAPI 2026.2 runtime found (no libsycl.so* under \$XEN_ONEAPI/lib, /opt/intel/oneapi/2026.2/lib, $_xen_root/compiler/2026.2*/lib, compiler/latest/lib, or beside icpx). Set ONEAPI_LIB to the directory that holds libsycl.so" >&2
    return 1 2>/dev/null || exit 1; }
fi
# oneDNN: in the same dir (umbrella layout), else the component layout's own dir
_xen_dnnl_lib=
if ! _xen_has "$ONEAPI_LIB" 'libdnnl.so*'; then
  _xen_dnnl_lib=$(for _d in "${_xen_dn[@]}"; do _xen_has "$_d" 'libdnnl.so*' && { printf '%s' "$_d"; break; }; done; true)
fi
_n=$NEO_DIR/root
if [ ! -e "$_n/usr/lib/x86_64-linux-gnu/libze_intel_gpu.so.1" ]; then
  echo "env-neo.sh: no unpacked driver under NEO_DIR=$NEO_DIR (run get-neo-26.44.sh first, or: export NEO_DIR=<the folder it unpacked into>)" >&2
  return 1 2>/dev/null || exit 1
fi
export LD_LIBRARY_PATH=${ZE_LOADER_DIR:+$ZE_LOADER_DIR/lib:}$ONEAPI_LIB${_xen_dnnl_lib:+:$_xen_dnnl_lib}:$_n/usr/lib/x86_64-linux-gnu:$_n/usr/local/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
# the Level Zero loader loads exactly this driver file and no system one
export ZE_ENABLE_ALT_DRIVERS=$_n/usr/lib/x86_64-linux-gnu/libze_intel_gpu.so.1
# OpenCL (oneDNN builds its GPU kernels through it): our vendors dir names the unpacked libigdrcl.so
export OCL_ICD_VENDORS=$NEO_DIR/ocd
export OCL_ICD_FILENAMES=$_n/usr/lib/x86_64-linux-gnu/intel-opencl/libigdrcl.so
export NEO_DIR ZE_LOADER_DIR ONEAPI_LIB
echo "env-neo: driver $NEO_DIR, loader ${ZE_LOADER_DIR:-system}, oneAPI libs $ONEAPI_LIB${_xen_dnnl_lib:+ + $_xen_dnnl_lib}" >&2
unset _n _d _xen_root _xen_comp _xen_dn _xen_icpx _xen_dnnl_lib
unset -f _xen_has _xen_pick
