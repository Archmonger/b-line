# Sourced by scripts/install.sh and scripts/download-model.sh: one way to download from Hugging Face, faster.
#   hf_dl HF_TOOL REPO REVISION LOCAL_DIR [GB]
# Runs `hf download REPO --revision REVISION --local-dir LOCAL_DIR --max-workers N` (a stopped download resumes: the
# hub keeps partial files under LOCAL_DIR/.cache; the revision stays pinned; every file is still sha256-checked by the
# caller). Verified against huggingface_hub 2.5.0 + hf_xet 1.8.0 (source on the build PC):
#   - `hf download --max-workers N` : parallel file workers (the tool's own default is 8; we ask for 16);
#   - HF_XET_HIGH_PERFORMANCE=1     : hf_xet's high-performance mode (more parallel range requests, more RAM and CPU);
#   - HF_HUB_DISABLE_TELEMETRY=1    : no anonymous usage ping from huggingface_hub (see SECURITY.md).
# Your own values win: BLINE_HF_WORKERS (default 16), HF_XET_HIGH_PERFORMANCE, HF_HUB_DISABLE_TELEMETRY.
# BLINE_HF_ESTIMATE=0 skips the size / time line (it asks the hub for the file list and fetches 16 MiB to time the line).
hf_dl() {
  local hf=$1 repo=$2 rev=$3 dest=$4 gb=${5:-}
  local workers=${BLINE_HF_WORKERS:-16}
  case $workers in ''|*[!0-9]*|0) workers=16 ;; esac
  export HF_XET_HIGH_PERFORMANCE=${HF_XET_HIGH_PERFORMANCE:-1}
  export HF_HUB_DISABLE_TELEMETRY=${HF_HUB_DISABLE_TELEMETRY:-1}
  local line=""
  if [ "${BLINE_HF_ESTIMATE:-1}" != 0 ]; then
    line=$(python3 -I "$(dirname "${BASH_SOURCE[0]}")/hf-estimate.py" "$repo" "$rev" 2>/dev/null || true)
  fi
  [ -n "$line" ] || line="download: about ${gb:-?} GB (size and speed could not be checked first); a stopped download resumes where it stopped"
  echo "        $line" >&2
  echo "        ($workers parallel workers, hf_xet high-performance mode ${HF_XET_HIGH_PERFORMANCE}; BLINE_HF_WORKERS changes the workers)" >&2
  local args=("$repo")
  [ -z "$rev" ] || args+=(--revision "$rev")
  "$hf" download "${args[@]}" --local-dir "$dest" --max-workers "$workers"
}
