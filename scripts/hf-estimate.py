#!/usr/bin/env python3
# Prints one line before a Hugging Face download: total size, file count and a rough time. Best effort: any problem
# (no network, a gated repo without HF_TOKEN, a slow answer) prints nothing and exits 0; it never blocks the download.
#   python3 -I scripts/hf-estimate.py REPO [REVISION]
# It talks to one host only: $HF_ENDPOINT (default https://huggingface.co): the repo's file list (GET /api/models/...)
# and the first 16 MiB of its largest file (a Range request) to time the line. HF_TOKEN, if set, is sent only there
# and never printed (it is dropped when a redirect leaves that host). Nothing is written to disk.
import json, os, sys, time, urllib.request, urllib.parse

class _NoAuthElsewhere(urllib.request.HTTPRedirectHandler):
    # urllib keeps every header on a redirect; the file's redirect goes to a CDN host, which must not get HF_TOKEN
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        new = super().redirect_request(req, fp, code, msg, headers, newurl)
        if new is not None and urllib.parse.urlparse(newurl).netloc != urllib.parse.urlparse(req.full_url).netloc:
            new.headers.pop("Authorization", None)
            new.unredirected_hdrs.pop("Authorization", None)
        return new

def main():
    if len(sys.argv) < 2: return
    repo, rev = sys.argv[1], (sys.argv[2] if len(sys.argv) > 2 else "main")
    base = os.environ.get("HF_ENDPOINT", "https://huggingface.co").rstrip("/")
    hdr = {"User-Agent": "bline-installer-estimate"}
    if os.environ.get("HF_TOKEN"): hdr["Authorization"] = "Bearer " + os.environ["HF_TOKEN"]
    q = urllib.parse.quote
    opener = urllib.request.build_opener(_NoAuthElsewhere)
    url = f"{base}/api/models/{q(repo)}/revision/{q(rev)}?blobs=true"
    with opener.open(urllib.request.Request(url, headers=hdr), timeout=8) as r:
        info = json.load(r)
    files = [(s.get("rfilename", ""), s.get("size") or 0) for s in info.get("siblings", [])]
    total = sum(n for _, n in files)
    if not total: return
    msg = f"download: {total / 1e9:.1f} GB in {len(files)} files"
    name, size = max(files, key=lambda f: f[1])
    n = min(16 << 20, size)
    if n >= (1 << 20):
        h = dict(hdr, Range=f"bytes=0-{n - 1}")
        t0 = time.monotonic()
        with opener.open(urllib.request.Request(f"{base}/{q(repo)}/resolve/{q(rev)}/{q(name)}", headers=h), timeout=10) as r:
            got = len(r.read())
        dt = max(time.monotonic() - t0, 1e-3)
        if got >= (1 << 20):
            mbps = got / dt / 1e6
            secs = total / (got / dt)
            eta = f"{secs / 60:.0f} min" if secs >= 90 else f"{secs:.0f} s"
            msg += (f"; one connection measured {mbps:.0f} MB/s, so at most about {eta} "
                    f"(parallel workers are usually faster)")
    print(msg + "; a stopped download resumes where it stopped")

try:
    main()
except Exception:
    pass
