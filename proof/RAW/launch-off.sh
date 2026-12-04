#!/bin/bash
# The exact launcher of the one-card test server (drafter off), comments removed, home paths shortened to ~, local folder and script names generalized.
# Our 2-card launcher with: port 8019, ZE_AFFINITY_MASK=8 (one card), XEN_Q38_TP=1 and the line marked TP1.
D=~; L=<test-dir>/logs; mkdir -p "$L"
if ss -ltnH "sport = :8019" 2>/dev/null | grep -q .; then echo "serve-qwen4-b70: :8019 already listening" >&2; exit 1; fi
S=$D/xen-build-8aa68ea; N=~/neo-26.44.40734.8
export LD_LIBRARY_PATH=$S/build:~/neo-26.44/loader/lib:~/intel/oneapi/env/lib:$N/root/usr/lib/x86_64-linux-gnu:$N/root/usr/local/lib
export OCL_ICD_FILENAMES=$N/root/usr/lib/x86_64-linux-gnu/intel-opencl/libigdrcl.so OCL_ICD_VENDORS=$N/ocd
export ZE_ENABLE_ALT_DRIVERS=$N/root/usr/lib/x86_64-linux-gnu/libze_intel_gpu.so.1
export ZE_AFFINITY_MASK=8 ZE_FLAT_DEVICE_HIERARCHY=FLAT XEN_Q38_TP=1
export XEN_OTHER_SERVER_OK=1 XEN_MODEL_ENV=qwen4-35b-a3b XEN_HOST=127.0.0.1 XEN_PORT=8019 XEN_REQ_LOG=1
export XEN_KV=int8-v4 XEN_VISION=1 XEN_KV_POOL_TOKENS=auto XEN_SLOTS=16
export XEN_DRAFTER_MODEL=~/models-qwen4/Qwen4-35B-A3B-Dflash2 XEN_DRAFTER_CUT=0 XEN_QWEN38_MROPE=1
export XEN_RESERVE=1.6 XEN_PREFILL_CHUNK=4096 XEN_SAMPLE_THREADS=8 XEN_DRAFTER=0 XEN_DRAFTER_MODEL= XEN_LOOKUP=0  # TP1, no speculation
export XEN_EFFORT_RAISE=1
cd "$S" || exit 1
echo "[$(date -u +%FT%TZ)] serve-qwen4-b70 start (8aa68ea secfix, effort raise 1, DFlash 2 tap 1, cut 0, step-rows 32, decode-wire bf16)" >> "$L/serve-tp1-off.log"
scripts/start-server.sh --model-alias my-alias --step-rows 32 --decode-wire bf16 >> "$L/serve-tp1-off.log" 2>&1
