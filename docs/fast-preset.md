# The "fast" preset (opt-in)

<sub>Added in 2026 by nxtlvltech for an unofficial Qwen4-35B-A3B / Arc Pro B70 port (not upstream; see NOTICE, CHANGES.md).</sub>

Answers come back sooner when the model thinks for half as long and replies in a short voice. The "fast" preset does
both for a chat request that asks for it. It is off unless asked.

## Use it

- Per request: add `"preset": "fast"` to the chat request. `"preset": "off"` turns it off for that request.
- Whole server: start with `XEN_PRESET_DEFAULT=fast` (or `--preset-default fast`). The default is `off`. A request's own
  `"preset"` always wins.

## What it does

1. The thinking budget is halved (8192 becomes 4096, 2048 becomes 1024; at least 1). This is the budget in force for the
   request: the `--thinking-budget-table` entry for its effort, else the `--thinking-budget` value. A request's own
   `thinking_token_budget` is never changed. With no budget in force, nothing is halved.
2. A short-voice text is put in front as a system message. It tells the model to answer first, drop filler and keep code,
   numbers and paths exact.

## What it never does

- It does not touch a tool-call turn: a request with `tools`, or with a tool result or an assistant tool call in its
  messages, goes through as sent, even if the preset was asked for.
- It does not apply when the request has its own `system` or `developer` message. A request that names the preset
  itself can ask for it anyway with `"preset_with_system": true`; the voice then goes in front of its system prompt. The
  server default never does this.

## Measured

Test c379 on release rc5, Qwen4-35B-A3B int4, 2 cards, drafter on, greedy, 373 questions (284 math, 89 everyday
checks), the four arms run the same questions:

| | answer starts | total reply time | everyday items right (of 89) | math right (of 284) |
|---|---:|---:|---:|---:|
| normal | 2.5 s | 4.0 s | 68 | 182 |
| fast preset | 1.6 s | 2.7 s | 71 | 169 |

Total reply time was 33.5 % lower and the answer started 34 % sooner. On everyday items it lost nothing (71 against 68,
a difference that is within chance). **On math it lost 13 of 284 (182 to 169).** Use it for chat and quick questions, and
leave it off (or send `"preset": "off"`) for math, proofs and anything hard. The difference on all 373 questions was
not proven either way by the test's own rule, so treat the math loss as real.

## Which models it was measured on

**Qwen4-35B-A3B only.** The test above is the only one that found the preset safe for everyday questions. On
**Qwen3.8-Flash-Next** the preset costs accuracy: test c389 (release rc6, W4A16 on 4 cards, drafter on, greedy, the same
373 questions) got 248 right with the preset against 263 without, a difference the test's own rule calls worse (97.5 %
interval -7.5 to -0.8 points, p = 0.011). Math lost 12 of 284 (188 to 176) and the everyday checks 3 of 89 (75 to 72,
of which multi-step arithmetic 2 of 19). Replies were 28 % faster in total (4.5 s against 6.2 s; the answer started 35 %
sooner), so it is a trade, not a free win. A repeat of the normal arm gave the same 263, so the loss is not noise. Do not
set `XEN_PRESET_DEFAULT=fast` on a Qwen3.8 server; send `"preset": "fast"` per request only for questions where a
slightly less careful answer is fine.

## Credit

The voice text is the body of the `/caveman` skill from https://github.com/JuliusBrussee/caveman, Copyright 2026 Julius
Brussee, Apache-2.0, used unmodified (`include/xenithium/server/fast_voice.hpp`, copy in
`tests/data/fast_preset_voice.txt`; NOTICE). Gate: `ctest -L host -R fast-preset-host`.
