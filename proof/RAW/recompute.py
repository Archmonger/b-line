#!/usr/bin/env python3
"""Recompute tokens per second from saved stream logs, without trusting any number we computed.

usage: python3 recompute.py RAW/drafter-on/*.sse.log

Each *.sse.log line is: <wall clock UTC> TAB <ms since the request was sent> TAB <raw SSE line from the server>.
tokens = usage.completion_tokens (the server's count, in the last data line before [DONE])
decode time = last content chunk - first content chunk   (wall clock column)
end-to-end time = last content chunk - request sent       (the '# request sent' header)
"""
import datetime, json, sys


def ts(s):
    return datetime.datetime.strptime(s, "%Y-%m-%dT%H:%M:%S.%fZ").replace(tzinfo=datetime.timezone.utc).timestamp()


def one(path):
    sent = first = last = None; usage = None; chunks = 0
    for line in open(path):
        line = line.rstrip("\n")
        if line.startswith("# request sent "):
            sent = ts(line.split()[3].rstrip(";"))
            continue
        wall, _ms, raw = line.split("\t", 2)
        if not raw.startswith("data: ") or raw.strip() == "data: [DONE]":
            continue
        j = json.loads(raw[6:])
        if j.get("usage"):
            usage = j["usage"]
        for ch in j.get("choices") or []:
            d = ch.get("delta") or {}
            if d.get("content") or d.get("reasoning_content") or d.get("reasoning"):
                t = ts(wall); chunks += 1
                first = t if first is None else first
                last = t
    n = usage["completion_tokens"]
    return n, chunks, first - sent, last - first, n / (last - first), n / (last - sent)


if __name__ == "__main__":
    print("%-44s %6s %6s %9s %8s %9s %11s" % ("file", "tokens", "chunks", "1st tok s", "decode s", "decode/s", "end-to-end/s"))
    for p in sys.argv[1:]:
        n, c, f, d, r, e = one(p)
        print("%-44s %6d %6d %9.3f %8.3f %9.1f %11.1f" % (p.split("/")[-1][:44], n, c, f, d, r, e))
