# Qwen4-35B-A3B on ONE Intel Arc Pro B70: the numbers, and how to check them

Measured 4 Dec 2026, 14:49-14:55 UTC, one request at a time, on a single Arc Pro B70 (32 GB). Everything below comes from
files in `RAW/`, and `reproduce.sh` runs the same test against any OpenAI-compatible server.

## Result

Decode speed in tokens per second. Each row has 3 runs with 512-token answers and thinking off. Time comes from the
client's clock on the raw token stream.

| Prompt | Sampling | DFlash 2 drafter ON: median (min-max) | Drafter OFF (plain decode) | Speed-up | ON, prompt read counted too | Tokens per model step, ON (server log) |
|---|---|---:|---:|---:|---:|---:|
| Chat question | temp 0.6 | **249** (246-251) | 141 (140-141) | 1.8x | 244 | 2.6 |
| Chat question | greedy | **267** (266-267) | 143 (143-143) | 1.9x | 262 | 2.7 |
| Code task | temp 0.6 | **377** (377-407) | 141 (141-142) | 2.7x | 368 | 4.6 |
| Code task | greedy | **426** (424-429) | 143 (143-143) | 3.0x | 414 | 5.1 |
| Maths / reasoning | temp 0.6 | **419** (414-452) | 141 (140-142) | 3.0x | 404 | 5.0 |
| Prose story | temp 0.6 | **186** (186-191) | 141 (141-141) | 1.3x | 184 | 1.8 |
| **All 18 runs** | | **322** (186-452) | **141** (140-143) | 2.3x | | |

- **With the drafter:** 186 to 426 tok/s depending on the prompt, with a median of 322 over all 18 runs. Our earlier
  "334" came from Xenithium's own mixed bench (chat, code and reasoning, 600-800-token replies). We re-ran it in the same
  session and got **333 / 324 / 333** (`RAW/xenithium-bench-1user.txt`).
- **Without any drafter** (one token per model step, nothing speculative): **141 tok/s** on every prompt.
- **Same text either way.** All 18 answers are character-for-character identical with the drafter on and off. That holds
  for greedy runs and for temperature 0.6 runs with the same seed. The drafter changes how fast the answer arrives, not
  what it says.
- The server's own log agrees with the client: per-request tok/s within 0.5 % (`RAW/server-log-*.txt`, `REQ_DONE` lines).
- 128K needle (127,667-token prompt, passphrase at 50 %): **found**. The prompt was read in 21.6 s (5,921 tok/s).

## One card: the evidence

All of this is in `RAW/one-card-evidence-on.txt`, `RAW/gpu-memory-scan-on.txt` and `RAW/power-memory-on.tsv`.

- **Card selection:** the server process's own environment has `ZE_AFFINITY_MASK=8`, so the GPU runtime exposes one
  device. It runs with `--tp 1 --card 0`.
- **What the GPU runtime sees** with that selection (`sycl-ls`): one device,
  `[level_zero:gpu] Intel(R) Arc(TM) Pro B70 Graphics 20.2.0 [1.18.40734+8]`.
- **What the server prints at start:**
  `card 0: Arc Pro B70 (BMG-G31, by pci id): 32 Xe cores, 31.3 GiB, 608 GB/s, 2,800 MHz ... at 0000:c3:00.0` and
  `model loaded in 11.4 s (TP1 on card 0); 16 slots x 1048576 tokens, KV int8-v4; hot experts 8522 of 10240 (whole on the card)`.
  The other 1,718 experts also sit on the card, in free KV-pool pages.
- **What the Linux kernel counts** (DRM fdinfo, per process and per card): the server holds **30.95 GiB on PCI c3** and
  nothing on any other card. The pair's second B70 (PCI cf) has **0 processes and 0 GiB**.
- **Power, sampled every 0.5 s from each card's energy counter:** the test card ran at 2,800 MHz and a median of ~216 W
  while decoding (190 W with the drafter off). The second card stayed at 44 W with its clock at 0 MHz, which means idle.
- **Not on the card:**
  - The model's engram (per-layer embedding) lookup table, 21.1 GB of int8 rows, is kept in system RAM. It is a table
    lookup with no maths: 16 rows of 132 bytes per token go to the card.
  - The prefix cache (pinned system RAM) is also off the card. It was not used here: every prompt reported `cached=0`.
  - CPU expert offload was off (`--moe-cpu off`).
- The host has other GPUs that run other services. The checks above show this process used none of them.

## What was run

- **Card:** 1 x Intel Arc Pro B70 (Battlemage G31, 32 Xe cores, 31.3 GiB, 608 GB/s).
- **Host:** AMD EPYC 7713, 499 GiB RAM.
- **Software:**
  - Linux 7.3.7 with the in-tree xe driver.
  - Intel compute runtime 26.44.40734.8: Level Zero GPU driver 1.18.40734, IGC 2.43.9.
  - Level Zero loader 1.34.0.
- **Engine:** Xenithium (Niluthon's engine, Apache-2.0) + our Qwen4 port and patches, build `8aa68ea` of our working
  branch (`qwen4-intel-442-1204-2-g8aa68ea`). Its engine code is the code in this repository; only comments, docs,
  notices, one log message and one test differ. It is the same build as our two-card server, started here on one card.
  The launchers are `RAW/launch-on.sh` and `RAW/launch-off.sh`.
- **Model:** Qwen4-35B-A3B with our 4-bit quant: int4 experts (group 128) and int8 dense weights. The KV cache uses int8
  keys and int4 values. Context is 1M, with 16 slots and vision on.
- **Drafter (ON runs):** RadixArk's Qwen4-35B-A3B DFlash 2 block drafter
  (<https://huggingface.co/RadixArk/Qwen4-35B-A3B-Dflash2>, revision `cb9d9b21`; not included here, see
  [docs/drafting.md](../docs/drafting.md)). It guesses up to 7 tokens per step, and the model checks every guess
  (`XEN_DRAFTER_CUT=0`). The engine's prompt-lookup drafting (`XEN_LOOKUP=4`) was also on.
- **Drafter OFF runs:** the same build and flags with `XEN_DRAFTER=0`, no drafter model, `XEN_LOOKUP=0` and no
  `--drafter-feat-tap`. Its startup log shows no drafter loaded, and it counted 0 speculative steps.
- **TP1 settings:** `XEN_RESERVE=1.6`, because one card at the default 0.25 GiB crashed on a 64K prompt earlier.
  `XEN_PREFILL_CHUNK=4096` and `XEN_SAMPLE_THREADS=8` match the two-card preset.
- **Requests:**
  - OpenAI `/v1/chat/completions` with `stream: true` and `stream_options.include_usage`, `max_tokens: 512`, and
    `chat_template_kwargs.enable_thinking: false`.
  - temp 0.6 = `temperature 0.6, top_p 0.95, top_k 20, seed = run number`. Greedy = `temperature 0`.
  - Every run stopped at the 512-token cap. One short untimed warm-up request ran first.
  - The client ran on the same machine as the server (127.0.0.1), so no network time is included.
- **Prompts:** the exact text is in `reproduce.sh` and in every `RAW/*/*.json` (`request`). In short:
  - chat: a heat pump for a cold climate, at least 800 words
  - code: a thread-safe TTL LRU cache module + pytest tests
  - maths: 5 problems (birthday, inclusion-exclusion sum, 3x3 system, pipes, derivative/integral)
  - story: a 1,200-word lighthouse story

## How to recompute it yourself

Every run has its full stream saved as `RAW/drafter-on/*.sse.log` and `RAW/drafter-off/*.sse.log`. Each line is:

```
<wall clock, UTC, microseconds> TAB <ms since the request was sent> TAB <raw SSE line from the server>
```

- **tokens** = `usage.completion_tokens` in the last data line before `[DONE]` (the server's count)
- **decode time** = wall clock of the last content chunk minus the first content chunk
- **decode tok/s** = tokens / decode time. Leaving out the first token as well changes it by 0.2 %. Both are in each
  `.json`.
- **end-to-end** = tokens / (last content chunk minus request sent). This includes reading the prompt (~35 ms here).

Worked example, `RAW/drafter-on/on-code-greedy-r1.sse.log`: request sent 14:49:54.400360, first content chunk
(` ``` `) 35.1 ms later, last content chunk 1.208 s after that, `completion_tokens` 512. 512 / 1.208 = **423.8 tok/s**.

`python3 RAW/recompute.py RAW/drafter-on/*.sse.log` reparses the logs from scratch and prints the same numbers
(`RAW/recompute-output.txt`). The first content chunk in every log is one token (`#`, ` ``` `, `The`). With the drafter
on, later chunks carry several tokens each: 100-250 chunks for 512 tokens.

## Run it on your own B70 (or any server)

```
BASE_URL=http://127.0.0.1:8000/v1 MODEL=<your model name> ./reproduce.sh
# optional: API_KEY=... REPEATS=3 MAX_TOKENS=512 NEEDLE=1 (needs 130K+ context) OUT_DIR=myruns LABEL=mine
```

- It needs only bash and python3, and it prints per-run and median tok/s.
- With `OUT_DIR` set, it saves the same timestamped stream logs we did.
- It measures whatever server you point it at. To match our numbers you need the same engine build, quant and drafter.
- If your server ignores `enable_thinking: false`, thinking tokens are counted as output.

## Caveats

- **Speculative decoding** in one line: a small drafter guesses the next few tokens, and the full model checks them all
  in one pass, keeping only what it would have produced itself. That is why the text matches the drafter-off runs.
- **The speed depends on the prompt type.** Code and maths are easy to guess (4.6-5.1 tokens per step, 377-426 tok/s).
  Chat is in between (~2.7 per step, 249-267 tok/s). Free prose is hardest (1.8 per step, 186 tok/s). The honest
  no-speculation number is 141 tok/s.
- **This is a 4-bit quant** (int4 experts, int8 dense weights), not the BF16 model.
- **These are single-user numbers.** With more users at once, each one gets less: on 4 Dec this one-card setup gave
  153 tok/s each at 4 users and 103 each at 8 users.
- **The engram table needs ~21 GB of free system RAM** on top of the card.
- **Decode speed leaves out the prompt read.** The "prompt read counted too" column includes it. For these short prompts
  it is 2-4 % lower.

## Files

- `proof.png`: the summary image (1600x900).
- `reproduce.sh`: the test client we ran (the same file).
- `RAW/drafter-on/`, `RAW/drafter-off/`: per run, the request + numbers (`.json`), the timestamped stream (`.sse.log`)
  and the answer text (`.answer.txt`). The 128K needle is `on-needle-128k.*`.
- `RAW/one-card-evidence-{on,off}.txt`: server environment (card selection only), flags, startup lines, the `sycl-ls`
  view, kernel memory accounting and versions.
- `RAW/gpu-memory-scan-{on,off}.txt`: every process holding memory on the two cards, after the runs.
- `RAW/power-memory-{on,off}.tsv`: both cards every 0.5 s (board power, clock, the server's memory and engine-busy
  share).
- `RAW/server-log-{on,off}.txt`: the server's per-request lines (`REQ_DONE`: tokens, decode time, tok/s, tokens per
  step). `RAW/server-startup-{on,off}.txt` has the startup lines.
- `RAW/xenithium-bench-1user.txt`: the earlier mixed bench, re-run 3 times. Its power column adds up every GPU in the
  machine, not this card.
- `RAW/reproduce-output-{on,off}.txt`, `RAW/recompute-output.txt`, `RAW/recompute.py`, `RAW/run-log.txt`.

**Edited in `RAW/` before publishing:** our local folder names, the name of our launcher script and one extra model
alias that the server also answered to (now `~/xen-build-8aa68ea`, `serve-qwen4-b70`, `my-alias`), and two internal job
labels in comments and the run log. Nothing else was changed: the stream logs, answers, numbers, power and memory samples are as recorded. The
newer copy of the client, with two small fixes, is `scripts/b70/reproduce.sh`.

Credits: Xenithium is Niluthon's engine (Apache-2.0); this is our Qwen4 port and patches on it. DFlash2 drafter by
RadixArk ([docs/drafting.md](../docs/drafting.md)). Qwen4 by Qwen.
