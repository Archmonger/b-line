# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech
#
# env-neo.sh - run THIS process (and its children) on the unpacked compute-runtime 26.44.40734.8 instead of the system
# driver. Source it, do not run it:   source scripts/b70/env-neo.sh
#
#   NEO_DIR        the folder get-neo-26.44.sh unpacked into        (default $HOME/neo-26.44.40734.8)
#   ZE_LOADER_DIR  a Level Zero loader build (build-ze-loader.sh)   (default $HOME/ze-loader-1.34.0 if it exists,
#                                                                     else the system loader)
#   ONEAPI_LIB     oneAPI 2026.2 runtime libraries (SYCL, oneDNN)    (default $XEN_ONEAPI/lib, else
#                                                                     /opt/intel/oneapi/2026.2/lib)
#
# Why: the engine is built ahead of time with this release's ocloc (IGC 2.43). On Ubuntu 26.04's own 26.05 runtime the
# same build gave wrong results in kernels that handle odd row counts (odd-length prompts came out as garbage). On
# 26.44 it is right. We have not tested this port on Xenithium's own pinned 26.35.
NEO_DIR=${NEO_DIR:-$HOME/neo-26.44.40734.8}
if [ -z "${ZE_LOADER_DIR:-}" ] && [ -e "$HOME/ze-loader-1.34.0/lib/libze_loader.so.1" ]; then
  ZE_LOADER_DIR=$HOME/ze-loader-1.34.0
fi
ONEAPI_LIB=${ONEAPI_LIB:-${XEN_ONEAPI:-/opt/intel/oneapi/2026.2}/lib}
_n=$NEO_DIR/root
if [ ! -e "$_n/usr/lib/x86_64-linux-gnu/libze_intel_gpu.so.1" ]; then
  echo "env-neo.sh: no unpacked driver under $NEO_DIR (run get-neo-26.44.sh first, or set NEO_DIR)" >&2
  return 1 2>/dev/null || exit 1
fi
export LD_LIBRARY_PATH=${ZE_LOADER_DIR:+$ZE_LOADER_DIR/lib:}$ONEAPI_LIB:$_n/usr/lib/x86_64-linux-gnu:$_n/usr/local/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
# the Level Zero loader loads exactly this driver file and no system one
export ZE_ENABLE_ALT_DRIVERS=$_n/usr/lib/x86_64-linux-gnu/libze_intel_gpu.so.1
# OpenCL (oneDNN builds its GPU kernels through it): our vendors dir names the unpacked libigdrcl.so
export OCL_ICD_VENDORS=$NEO_DIR/ocd
export OCL_ICD_FILENAMES=$_n/usr/lib/x86_64-linux-gnu/intel-opencl/libigdrcl.so
export NEO_DIR ZE_LOADER_DIR
echo "env-neo: driver $NEO_DIR, loader ${ZE_LOADER_DIR:-system}, oneAPI libs $ONEAPI_LIB" >&2
unset _n
