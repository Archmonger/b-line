# Updates

<sub>Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).</sub>

New results, fixes and re-measurements for this port, newest first. Each entry says what changed, what was measured,
on what, and where the raw logs are. Older numbers stay as they were; an entry that replaces one says so.

Template for a new entry:

```
## YYYY-MM-DD: <one line>

- What changed: <commit or setting>
- Measured on: <cards, runtime, kernel, build>
- Result: <the numbers, with the bench and its settings>
- Raw logs: <path in this repo, or "not published">
- Replaces: <the earlier number, or "nothing">
```

## 2026-12-04: new image set

- What changed: docs only. New phone-readable images in `docs/images/`: `hero.png` (README), `drafter-on-off.png`
  (README, drafting.md), `drafter-tap.png` (drafting.md), `intel-vs-nvidia.png` (cookbook; replaces `ceiling.png`,
  same numbers) and `quant-quality.png` (qwen4-quant.md). Every number in them is already in these docs; no result
  changed.

## 2026-12-04: first public release

- What changed: one commit on top of upstream Xenithium `8cabdb1e` (2 Dec 2026). It holds the Qwen4-35B-A3B port, the
  serving changes for Arc Pro B70, the DFlash2 drafter support (loader, feature tap, serving settings), the cookbook,
  the drafting doc and the one-card proof.
- Measured on: 1 and 2 x Arc Pro B70, compute-runtime 26.44.40734.8, kernel 7.3.7, the engine code in this commit.
- Result, 2 cards: 1 user 439-443 tok/s; 16 users 1,122 tok/s total (80 each while streaming); 1M-token prompt read and
  answered (288 s to the first token).
- Result, 1 card: 1 user 334 tok/s (Xenithium's bench); 16 users 773 tok/s total (56 each); prompts tested to 192K.
  With the drafter off, 141 tok/s; with it on, 322 median over 18 runs (186-426 by prompt type), with the same text.
- Raw logs: `proof/RAW/` (one card, drafter on and off). The two-card bench logs are not published.
- Replaces: nothing.
- Known: `thinking-budget-host` fails 4 checks (as before the port); a structured-output request that hits a thinking
  budget gets the whole close string. See CHANGES.md.

## 4 Dec 2026 - quantization notes
- Added [docs/qwen4-quant.md](docs/qwen4-quant.md): the live formats, KL / top-token on real Qwen4 chat text for live, our group-16 versions and Sergio's XeBit4, and why the live build keeps round-to-nearest group 128 (group-16 was closer to BF16 but not better on our question bank and 14 % slower).
