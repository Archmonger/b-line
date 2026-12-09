# One-command install

<sub>Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).</sub>

`scripts/install.sh` takes an Ubuntu 26.04 machine with 1 or more Arc Pro B70 / B65 cards (32 GB) to a running
Qwen4-35B-A3B with an OpenAI API, in one command. It is the [cookbook](b70-cookbook.md) path, scripted: it calls the same
`scripts/b70/` scripts and adds nothing of its own to the engine.

**Credit:** B-Line, built on Niluthon's Xenithium. The DFlash2 drafter is RadixArk's (no licence published): the
installer downloads it from their page to your disk and never re-hosts it. Qwen4-35B-A3B is Qwen's.

**Status:** tested on fake machines (fake PCI tree, fake downloads, fake build and servers: `tests/install/`), and run
once for real (5 Dec 2026) on two Arc Pro B70 cards of our 12-card box, which serves other models on its other cards
(`--pci` two cards, `--share-host`, existing model files with `--model-dir`). Steps 1-5 with `--no-serve`: checks 3 s,
driver download and unpack 4 s, build with the host tests 9 min 21 s (16 jobs; 30 of 31 host tests passed, the one
failure is the known thinking-budget-host), model and drafter found and checked in 1 s. Steps 6-7 then ran on the same
two cards. Every number below was measured on our box, with the same bench and settings (xenithium-bench, concurrency,
thinking off) as our hand-started server on those two cards:
- One 2-card copy answered `/health` 26 s after its start. The smoke test passed, and requests without the key or with
  a wrong key got 401. Greedy output was identical to our hand-started server on 3 prompts. Speed: 1 user 438 and 421
  tok/s, 4 users 767, 16 users 1,077; our hand-started server: 443, 786 and 1,122. That is 1-5 % lower; the copy ran at
  the lowest CPU priority on 30 host threads.
- `--copies-of 1` started two 1-card copies behind the router. Each conversation stayed on one copy. After a `kill -9`
  of one idle copy, the router kept answering: 275 of 276 requests got 200, and the one sent into the dying copy got 502
  (by design, a request a copy already took is never sent twice). The supervisor started the copy again after
  `BLINE_RETRY_MIN` (60 s).
- Speed through the router: 1 user 333 tok/s, the same as one copy on its own (296 before the router turned Nagle off;
  see CHANGES.md); 16 users 1,217-1,255 and 32 users 1,557-1,570 (2 runs; the estimate below said about 1,550).
- `--uninstall` removed only what the installer had added. The model folders kept every file with the same size and
  time, and the files of the other server already on the box were unchanged.

The cookbook's manual steps are what we measured; this script is the same steps in order.

```bash
git clone https://github.com/nxtlvlyt/b-line && cd b-line
scripts/install.sh --dry-run     # shows every step and changes nothing
scripts/install.sh               # asks before each download and each sudo step
```

Run it as your own user, not with sudo: it asks for sudo itself for the few steps that need root, and refuses to run as
root.

## The steps

Each step prints one status line, is safe to run again, and is remembered in `~/.local/share/bline/state`. If a step
fails, fix the line marked `STOP` and run the same command again: finished steps are skipped.

| # | Step | What it does | Needs |
|---|---|---|---|
| 1 | checks | OS, kernel (7.0 or newer, `xe` driver), the cards (by PCI id: B70 `e223`, B65 `e222`; a 24 GB B60 is named and not used; `--pci` picks exact ones), slot link at the root port, access to `/dev/dri/renderD*` (the render group), RAM, disk (a download that stopped half way counts what it has), Docker or host mode, free cards (no other program has their render node open), other GPU programs on the machine (a `xenithium-server` B-Line did not start, or any program with another card open: a stop unless `--share-host`), free ports. Every miss gets a plain explanation. | nothing changed |
| 2 | runtime | Intel compute-runtime 26.44.40734.8 + IGC 2.43.9 + gmmlib 22.10.2 unpacked into `~/neo-26.44.40734.8` by `scripts/b70/get-neo-26.44.sh` (sha256 checked, not installed system-wide). Compile tools (cmake, ninja, git, a C++ compiler). Level Zero loader: the system one when its headers are there too (`libze1` + `libze-dev`), else built from source into `~/ze-loader-1.34.0` (`build-ze-loader.sh`). oneAPI 2026.2: found automatically (umbrella or component layout, or the folder `XEN_ONEAPI` names: an umbrella folder, or a conda / pip environment with `bin/icpx` and `lib/`); oneDNN's library and its headers are checked too (a conda environment often has `libdnnl.so` without the headers: point `XEN_DNNL_ROOT` at a oneDNN 3.13 install). If oneAPI is missing, it explains how to get it from Intel's apt repository and offers to run `scripts/install-deps.sh` (see "What needs root"). | downloads (asked); sudo only for oneAPI or build tools (asked, with the reason) |
| 3 | build | `scripts/b70/build.sh --test`: compiles with oneAPI, runs the CPU tests. Log in `~/.local/share/bline/logs/build.log`. | 10-20 minutes |
| 4 | model | Finds model files by content (see `--model-dir`), else by default downloads our pre-baked 4-bit model `nxtlvltech/Qwen4-35B-A3B-B-Line-int4` (about 45 GB) at a pinned revision (`--bits 8`: the 8-bit one, see "8-bit experts" below); with `--from-source`, or while no revision is pinned in `install.sh` (it then says so and does this), it downloads `Qwen/Qwen4-35B-A3B` at revision `849378c8db0d` (about 106 GB) and bakes it in step 5. The drafter `RadixArk/Qwen4-35B-A3B-Dflash2` at `cb9d9b218715` (0.8 GB) always comes from RadixArk's page. Everything is fetched with the `hf` command. Downloads resume; every file is checked against `scripts/data/*.sha256`, and a check that failed is run again on the next run (a bad file of its own download stops the install until you delete it; files you gave with `--model-dir` only get a warning). The pre-baked model is downloaded into `<model folder>.part` and used only after all of this holds: it has no links and no file that is not in `scripts/data/qwen4-35b-a3b-bline-int4.sha256`, its own `SHA256SUMS` is identical to that list, `config.json` has the 4-bit format this installer reads (`xenithium_bake` `rtn`, `ple_embedding_dtype` `int8`), this checkout contains the commit `8c9e28b` that added the format (when it is a git checkout), and every file's sha256 matches. Then the folder is renamed into place, so a stopped or damaged download is never taken for a finished model. With a BF16 source or a baked model already on disk (`--model-dir`), nothing is downloaded for the model. | downloads (asked); `hf` (`pipx install huggingface_hub`, no sudo) |
| 5 | bake | Skipped with the pre-baked model. Otherwise `scripts/b70/bake.sh`: the 4-bit model, CPU only, about 4 minutes, about 80 GB of disk (`--bits 8`: `BITS=8`, about 2 minutes, about 107 GB). It never writes into a folder that holds another model. Then the card clock settings of cookbook 6b are shown and applied only if you agree, to the cards in use only (root, not permanent; a rerun after a reboot sets them again; the old values are saved once for `--uninstall`). | sudo only for 6b (asked) |
| 6 | serve | Makes the API key file, matches the cards to Level Zero numbers (and warns when a 2-card pair has no peer access), writes the layout, stops what an earlier run started and starts the copies through `scripts/bline-ctl.sh`, waits for each `/health`. A rerun with the same layout and every copy healthy restarts nothing. | |
| 7 | router + smoke test | With more than one copy, starts the router. Asks one question through it, checks that a request without the key is refused, prints the URL, the key file path and how to stop and start. | |

Disk: about 60 GB for the pre-baked model (45 GB download, spare room for the rename) plus 1 GB for the drafter. With
`--from-source`: about 190 GB when starting from nothing (106 GB source, 58 GB baked model, 21 GB work folder; the work folder can be
deleted afterwards). RAM: each server copy holds a 21 GB table in RAM and wants 8 GiB spare, so a box with 256 GB fits 11
copies; if RAM allows fewer copies than cards, the installer says so and leaves the last cards unused.

## Flags

| Flag | |
|---|---|
| `--dry-run` | print every action, change nothing (it still reads the machine) |
| `--yes` | yes to downloads and disk questions; never to sudo |
| `--sudo` | allow the root steps (oneAPI via `install-deps.sh`, build tools, card clocks) without asking each time |
| `--bits 4\|8` | the experts: 4-bit (default, 1 or more cards) or 8-bit experts (2 cards per copy recommended; 1 card works at about 142 tok/s; see "8-bit experts" below) |
| `--cards N` | use the first N cards (default all, at most 8; up to 16 if you ask, unmeasured) |
| `--pci LIST` | use exactly these cards, by PCI address, in this order: `--pci c3:00.0,cf:00.0` (or `0000:c3:00.0,...`; `lspci -D` lists them). Instead of `--cards`. A card that another program has open is refused. See "Beside other servers" below. |
| `--copies-of 1\|2` | with 2 or more cards: copies of 2 cards (default) or of 1 card |
| `--model-dir PATH` | use files already on disk; give it more than once for files in several places. PATH and its sub-folders are searched by content: `config.json` with a Qwen4Moe architecture and every shard of its index (BF16 source), this port's 4-bit bake, or its 8-bit bake with `--bits 8` (`quantization_config` with `xenithium_bake` and the bits asked for, every layer's `experts-LNN` file, `trunk-*` and `ple-int8-*` files; another quantization is not used), or a DFlash architecture with its `model.safetensors` (drafter). Folder names do not matter; an incomplete folder is reported and skipped. Files you give are only read: never written into, never deleted. A download or the bake that would write into a `--model-dir` folder (or into an existing folder of yours inside one, such as a half-done download or bake) stops the install; point `--models-dir` elsewhere. |
| `--models-dir PATH` | where downloads and the baked model go: `PATH/src`, `PATH/qwen4-35b-a3b-w4` (or `PATH/qwen4-35b-a3b-w8` with `--bits 8`; default `~/models-src`, `~/models/qwen4-35b-a3b-w4` or `-w8`) |
| `--port N` | the port you use (default 8000) |
| `--host ADDR` | IPv4 listen address (default `127.0.0.1`; `0.0.0.0` opens it to the network, the key is then your only guard) |
| `--share-host` | other GPU programs (another `xenithium-server`, vLLM, ...) run on other cards of this machine: run beside them on B-Line's own cards. Off by default: without it the installer stops when it sees them. |
| `--no-serve` | stop after step 5 (checks, runtime, build, model, bake): nothing is started. Busy cards and ports are only warned about, so the long steps can run while the cards still serve something else. Run again without it to serve. |
| `--from-source` | do not download the pre-baked model: download Qwen's BF16 originals (about 106 GB) and bake them here with `scripts/b70/bake.sh`, as before. The pre-baked files were built from Qwen's originals with that script (round-to-nearest, no calibration data), so this rebuilds them: compare the result with `scripts/data/qwen4-35b-a3b-bline-int4.sha256` (`--bits 8`: `BITS=8`, `qwen4-35b-a3b-bline-int8.sha256`) to verify. |
| `--force` | run the driver and build steps again (the model files and the bake are found by content) |
| `--uninstall` | stop the servers and remove only what the installer added (see below) |
| `--purge-models` | with `--uninstall`: also delete model files the installer downloaded or baked |

Environment: `BLINE_HOME` (state, key, logs, spill; default `~/.local/share/bline`; not your home folder itself),
`NEO_DIR`, `ZE_LOADER_DIR`, `XEN_ONEAPI` / `ONEAPI_ROOT`, `XEN_DNNL_ROOT` as in the cookbook (`XEN_ONEAPI` and
`XEN_DNNL_ROOT` are kept in the layout, so the copies get them also when `bline-ctl.sh` starts them from another shell),
`JOBS` (parallel build jobs, default all cores), `BLINE_SPILL_GIB` (the KV spill cap per copy in GiB, or `off`).

## 8-bit experts (`--bits 8`)

```bash
scripts/install.sh --bits 8 --dry-run      # the plan, changes nothing
scripts/install.sh --bits 8                # downloads the pre-baked 8-bit model (about 60 GB, sha256 checked), serves it
scripts/install.sh --bits 8 --from-source  # Qwen's BF16 originals + BITS=8 scripts/b70/bake.sh instead
```

- **What it is.** The same Qwen4-35B-A3B with the routed experts stored as int8, one fp32 scale per output row, and bf16
  activations (W8A16). Everything else is the 4-bit build's: trunk BF16 on disk (int8 per row at load), engram table
  int8 rows in host RAM, router and norms BF16. Round-to-nearest, no calibration data. Answers are closer to the BF16
  model; it costs some speed and half the KV room. Details: [qwen4-quant.md](qwen4-quant.md#q8-experts-option).
- **Cards.** 2 cards per copy recommended (Arc Pro B70 / B65, 32 GB): 364 tok/s for one user. One card works too
  (1 card, `--copies-of 1`, or the odd last card of a 3-card machine becomes a 1-card copy, as with 4-bit): the int8
  experts (30.1 GiB) do not all fit a 31.3 GiB card, so the engine keeps 4,643 of the 10,240 on the card (plus 2,780
  lent into free KV pages; KV pool 1,048,576 tokens) and reads the rest from host RAM over PCIe. Measured on one
  Arc Pro B70: 142 tok/s for 1 user, 183 tok/s together for 4 users; 16 users not measured. That is below 4-bit on one
  card (334 for 1 user) and above other engines' 4-bit on one B70. The installer prints one warning with these
  speeds; the 1-card copy runs with `XEN_W8_ONE_CARD=1` (set by `serve-1card.sh`) and vision off, as measured.
  With 2 or more cards the default stays 2-card copies. Not run end to end through the installer on real cards
  (the card numbers come from hand-started servers: `XEN_Q38_TP=1 XEN_W8_ONE_CARD=1 XEN_RESERVE=1.6
  XEN_PREFILL_CHUNK=4096`).
- **RAM.** A 2-card copy needs what a 4-bit copy needs (the 21 GB engram table plus 8 GiB spare). A 1-card 8-bit copy
  also keeps the experts that are not on the card in host RAM: about 30 GB of experts + the 21 GB table + 8 GiB spare,
  so the installer wants 59 GiB free for the first 1-card copy and 51 GiB more for each further one, and says so in
  plain words when it is short. Copies that do not fit are left out (the 2-card ones are placed first).
- **Download and disk.** Step 4 downloads `nxtlvltech/Qwen4-35B-A3B-B-Line-int8` at a pinned revision into
  `~/models/qwen4-35b-a3b-w8` (about 60 GB; disk wanted about 65 GB plus 1 GB for the drafter) and checks it as it checks
  the 4-bit one: only the listed files, its `SHA256SUMS` identical to `scripts/data/qwen4-35b-a3b-bline-int8.sha256`, the
  8-bit format in `config.json` (`xenithium_bake` `rtn8`, `xenithium_expert_format` `w8r1`), a checkout that contains
  commit `7cf0ed9`, every file's sha256. The download has no two-card expert packs, so the server packs the experts at
  each load. With `--from-source`: Qwen's originals (106 GB), then `BITS=8 scripts/b70/bake.sh` (about 2 minutes on the
  CPU, 92.6 GB written with the packs); about 215 GB of disk when starting from nothing (the 21 GB work folder can be
  deleted afterwards). RAM: as the 4-bit model for 2-card copies (see RAM above for 1 card).
- **Model name.** The copies answer to `qwen4-35b-a3b-w8` (the 4-bit model: `qwen4-35b-a3b`); the smoke test and the
  summary at the end use it.
- **Status.** `--bits 8` is tested on the fake machines (`tests/install/`), not yet run end to end on real cards. The
  numbers below are from our hand-started servers (the one-card numbers are in Cards above).

Measured on our box, 2 x Arc Pro B70, 5 Dec 2026, 4-bit and 8-bit in the same session. Other servers were busy on the
box's other cards, so the 4-bit numbers here are lower than the quiet-box ones above (443 / 1,122): compare the two
columns with each other.

| Users | 4-bit | 8-bit |
|---|---:|---:|
| 1 | 424 tok/s | 364 tok/s |
| 4 at once, total | 675 tok/s | 595 tok/s |
| 16 at once, total | 839 tok/s | 801 tok/s |

- Against the BF16 model on the cards (2,048 tokens): KL 0.0272 (4-bit 0.0445), same top token 94.5-94.8 % (92.0 %),
  perplexity 3.81 (3.84; BF16 3.80).
- Our question bank 253 / 315 (4-bit 253) and coding set 86 / 108 (4-bit 87), 0 errors (temperature 0.6, effort
  `xhigh`, thinking budget 6,144): the same within run-to-run noise.
- KV pool on 2 cards: 1,853,568 tokens, about 7 chats of 262K or one of 1M (4-bit: 3,406,656, about 13).
- Exactness: the GPU kernel gates' 8-bit sections pass 628 / 628 (bit-exact against the int8 dense GEMM and exact
  sums), and the card KL check gives bit-identical results at 1 and at 4 rows per step.

## Beside other servers (`--pci`, `--share-host`, `--no-serve`)

By default the installer wants the machine to itself. On a machine where other programs already use some of the cards:

```bash
scripts/install.sh --pci c3:00.0,cf:00.0 --share-host --no-serve   # checks, driver, build, model, bake; starts nothing
scripts/install.sh --pci c3:00.0,cf:00.0 --share-host              # later, with those two cards free: serve
```

- `--pci` takes exactly the cards named, in that order (pairs for 2-card copies are made in that order). Their Level
  Zero numbers are guessed from their place among the B70 / B65 cards in PCI order and checked with
  `xenithium-probe devices` run with `ZE_AFFINITY_MASK` set to the guess, so the probe does not open the other cards.
  Only when the guess is wrong (another Intel GPU is seen by Level Zero too) does it ask about every card. With `--pci`
  or `--share-host` the numbers are never left at the guess: when the probe cannot tell (no probe, or no PCI addresses
  in its answer), the install stops, because a wrong number would start a copy on a card that is not in the list.
- A card is busy when a process has its render node (`/dev/dri/renderD*`, from `/sys/bus/pci/devices/<address>/drm/`)
  open; B-Line's own copies do not count. A busy card stops the install (a warning with `--no-serve`). Processes of other
  users cannot be seen without root.
- `--share-host` allows other GPU programs on the other cards, with a warning: they share the host's CPU, RAM, disk and
  PCIe with B-Line, so speeds can be lower than ours (measured on machines to themselves), and a card or PCIe fault can
  stop every program on the machine. Every copy starts with `XEN_OTHER_SERVER_OK=1`, and `bline-ctl.sh` does not start
  (or restart) a copy while another program has one of its cards open. The render node is that guard, so with
  `--share-host` a card in use without one (no `xe` driver bound) stops the install.

## How the cards are used

The layout pairs cards in PCI order. Before it starts anything, the installer asks `xenithium-probe` for the Level Zero
number of each card (flat hierarchy), matched by PCI address: another Intel GPU (the CPU's, a B60) can come first in
Level Zero, and then the numbers differ from the PCI positions. A card Level Zero does not see stops the install.
Copies never share memory and there is no card-to-card traffic between copies; inside a 2-card copy the engine runs its
usual 2-card tensor parallel. Each copy has its own card mask (`ZE_AFFINITY_MASK`, set by `serve-1card.sh` /
`serve-2card.sh` from `CARD` / `CARDS`), port, log, KV spill folder (`--kv-spill-dir`) and expert-ranking file. They start
with `XEN_OTHER_SERVER_OK=1` (the copies run side by side on different cards), and only while every `xenithium-server`
on the machine is one of them. Behind the router they listen on `127.0.0.1` only.

**KV spill** (`--kv-spill-dir`, the prefix cache's disk tier) is not part of the measured runs. It is capped per copy:
by default half the free disk at `BLINE_HOME`, shared by the copies, at most 64 GiB each, and off when that is under
4 GiB. `BLINE_SPILL_GIB=N` sets the cap, `BLINE_SPILL_GIB=off` turns it off.

| Cards | Default: copies of 2 | Total, 16 users per copy | With `--copies-of 1` | Total, 16 users per copy |
|---:|---|---:|---|---:|
| 1 | one 1-card copy (measured) | 773 | same | 773 |
| 2 | one 2-card copy (measured) | 1,122 | 2 x 1 card | 1,557-1,570 (measured, 2 runs) |
| 3 | 2 + 1 | about 1,900 | 3 x 1 | about 2,320 |
| 4 | 2 x 2 | about 2,240 | 4 x 1 | about 3,090 |
| 5 | 2 + 2 + 1 | about 3,020 | 5 x 1 | about 3,870 |
| 6 | 3 x 2 | about 3,370 | 6 x 1 | about 4,640 |
| 7 | 3 x 2 + 1 | about 4,140 | 7 x 1 | about 5,410 |
| 8 | 4 x 2 | about 4,490 | 8 x 1 | about 6,180 |

**Every "about" number is an estimate, not a measurement** (every row from 3 cards on). They are
the number of copies times the 16-user total we measured for one copy (1,122 for 2 cards, 773 for 1 card), ignoring the router, the host CPU and RAM bandwidth that the copies
share, and the PCIe topology. The only multi-copy layout we have run is 2 x 1 card (16 users per copy, through the
router; the Status section above). The estimate for it was about 1,550. One user keeps 443 tok/s on a 2-card copy and
334 on a 1-card copy (measured on single copies); more copies add users, not speed for one user. 2-card copies fit best
on cards that sit on the same PCIe switch or CPU; the installer pairs cards in PCI order and does not know your wiring.
We also want to measure 4 cards as 2 x 2 against one 4-card server (today the engine refuses Qwen4 on 4 cards; see the
cookbook's Known limits).

## The router (more than one copy)

`scripts/bline-router.py` is a small Python 3 program (standard library only) outside the engine. It listens on your
port and sends requests to the copies:

- OpenAI API passthrough for everything under `/v1/`, streaming (SSE) included, and `/v1/models`.
- The API key is checked once, at the router, before the request body is read; the file is read at start and the key
  never appears on a command line or in a log. Request bodies need a `Content-Length` (chunked uploads get `411`).
- Least-busy copy (fewest requests in flight), with stickiness: the same system prompt + first user message goes to the
  same copy again, so that copy's prefix cache is reused. A full or dead copy is skipped for that request.
- Health checks (`/health` on each copy, every 5 s). A dead copy is skipped; the supervisor restarts it; the router takes
  it back when it answers. A request is sent to another copy only when the first one never got it; when a copy fails
  after it had the whole request, the client gets `502` (so one bad request cannot take every copy down in turn).
- Backpressure: a copy takes at most 16 requests at once (its slots). When all are full, requests wait up to 30 s
  (at most 64 waiting), then get `429` with `Retry-After`. If no copy is up: `503`. `GET /v1/models` is not held
  behind full slots. A client that stops sending or reading for 120 s is dropped.
- It logs one line per request (method, path, status, copy port, seconds) and never a body, header or key.
- `GET /health` on the router needs no key (200 when a copy is up). `GET /router/status` (key needed) shows each copy.

With one copy there is no router: the server itself listens on your port with `--api-key-file`.

## Start, stop, status

```bash
scripts/bline-ctl.sh status        # each copy and the router: healthy / down
scripts/bline-ctl.sh stop
scripts/bline-ctl.sh start
scripts/bline-ctl.sh logs [copy1|router|supervisor]
scripts/bline-ctl.sh unit          # prints an optional systemd --user unit
scripts/bline-ctl.sh update        # the transactional day-2 upgrade (below)
scripts/bline-ctl.sh check-settings  # warn about saved settings that conflict (below)
scripts/bline-ctl.sh reset-settings  # back up and reset the saved settings (below)
```

`stop` sends SIGTERM and waits `BLINE_STOP_WAIT` seconds (default 30) before SIGKILL; with `BLINE_STOP_KILL=0` it never
sends SIGKILL, names what still runs and exits 1.

`start` runs a small supervisor (a shell loop, your user, no system service). It starts the copies one after the other
(they all write `models/qwen4-35b-a3b.env` at start) and restarts any copy or the router that dies. A copy that dies
within 2 minutes of its start is tried again after a pause that grows from 15 s to 5 minutes (its log says why);
`BLINE_RETRY_MIN=S` makes every restart wait at least S seconds (for hosts that want a pause between one engine's stop
and the next start). It does
not survive a reboot; for that, use the unit `unit` prints. Every process it starts carries a tag in its environment, and
`stop` only signals tagged processes, so a pid file left from before a reboot never hits another program.

The copies do not read the repo's `server.env` (an upstream launcher file for other models). They run the cookbook's
settings; `XEN_*` lines in `~/.local/share/bline/copies.env` override them for every copy.

Use it (the header comes from the key file, so the key stays off the command line):

```bash
curl -s http://127.0.0.1:8000/v1/chat/completions \
  -H @<(printf 'Authorization: Bearer %s\n' "$(cat ~/.local/share/bline/api-key)") \
  -H 'Content-Type: application/json' \
  -d '{"model":"qwen4-35b-a3b","messages":[{"role":"user","content":"Hello"}],"max_tokens":64}'
```

With `--bits 8` the model name is `qwen4-35b-a3b-w8`.

## Updating B-Line (day-2 upgrades)

`scripts/bline-ctl.sh update` upgrades an installed B-Line transactionally: either the stack runs
the new version with a verified chat answer, or it runs the old version exactly as before.

```bash
scripts/bline-ctl.sh update                     # git: fetch, fast-forward, stage, swap, smoke test
scripts/bline-ctl.sh update --check             # what would happen; changes nothing
scripts/bline-ctl.sh update --dry-run           # the whole plan; changes nothing
scripts/bline-ctl.sh update --yes               # no confirmation prompt (needed without a terminal)
scripts/bline-ctl.sh update --from-tarball REL.tar --tarball-sha256=HEX
scripts/bline-ctl.sh update --no-restart        # swap code + engine; do not touch the running servers
scripts/bline-ctl.sh update --keep-backups 5    # keep the 5 newest backups (default 3)
```

The order is fixed: arguments, lock, free-disk check, repo-clean check, snapshot, apply, stage the
new engine, swap, smoke test. A second `update` while one runs is refused with the running PID; a
leftover lock file whose holder died is reclaimed. The snapshot
(`~/.local/share/bline/backups/update-<UTC stamp>/`) holds the code, the layout, your settings and
the engine binaries before anything changes; `backups/last-successful-update` names the snapshot a
successful update ended with, and pruning never removes it. The tarball path verifies the sha256
before extracting (required for a URL), refuses members with `..`, absolute paths, symlinks,
hardlinks or device nodes, and swaps `scripts/` and `models/presets/` atomically.

What the smoke test does: waits for every copy's (and the router's) `/health`, asks one question
with the key from the key file (read into memory, never printed, never a command-line argument),
checks the answer is not empty, and checks a keyless `/v1/models` is refused with 401.

**Exit codes.**

| code | meaning |
|---|---|
| 0 | updated and smoke-verified, or already up to date, or `--check` / `--dry-run` / `--no-restart` |
| 1 | the update failed and rolled back cleanly (the old stack is healthy, or nothing was running) |
| 2 | a preflight refusal (bad arguments, another update running, too little disk, uncommitted changes, a diverged history): nothing changed |
| 3 | the update failed and rolled back, but the old stack did not come back healthy: the printed backup path and the manual steps |
| 4 | the rollback itself hit errors: the printed backup path and the manual steps |

**Rollback guarantees.** A failure while staging the engine never touches the running servers (the
old code is rolled back and the staged copy removed; the same holds for `--no-restart`). A failure
after the swap (a crash, a failed health wait, a failed smoke test) stops the new stack, restores
code, engine binaries, layout and settings from the snapshot, starts the old stack again and
verifies `/health`. `--no-restart` swaps code and engine binaries but leaves the running servers
alone; run `scripts/bline-ctl.sh restart` to activate it.

**Manual recovery** (exit 3 or 4): `scripts/bline-ctl.sh stop`, copy back what
`backups/update-<stamp>/meta.json` lists (the folder holds the old code, layout, settings and
engine binaries), then `scripts/bline-ctl.sh start`. The API key is never printed, logged or
snapshotted; it stays in `~/.local/share/bline/api-key`.

## Resetting saved settings

`start` and `status` run a quiet check (`check-settings --quiet-ok`): it never blocks and never
changes the exit status; when there is something to say, it says it.
`scripts/bline-ctl.sh check-settings` shows the same report on demand (`--json` for machines).

It warns (never errors) when:

- a `XEN_*` key in `~/.local/share/bline/copies.env` or in a `models/*.env` file is not one this
  version knows (the key and the file are named);
- a model settings file exists whose preset changed since the settings were saved, or whose preset
  hash was never recorded. A file with no preset of its own is custom: never touched, never warned.

A plain commit difference with nothing conflicting is an info, not a warning, and a missing
`settings.meta` (a first run after an upgrade) warns about nothing: it only says what it would do.

`scripts/bline-ctl.sh reset-settings` fixes what the warnings name. It backs everything up first
(`~/.local/share/bline/backups/settings-<UTC stamp>/`, with a sha256 manifest and an operations
log, complete before any mutation), then resets `copies.env` (a commented template, mode 600) and
the preset-backed `models/<id>*.env` files only. Custom model files, weights, the API key and the
layout are never touched.

```bash
scripts/bline-ctl.sh reset-settings --dry-run   # what would be reset; changes nothing
scripts/bline-ctl.sh reset-settings --yes       # back up, then reset (no confirmation prompt)
scripts/bline-ctl.sh reset-settings --target copies   # only copies.env
scripts/bline-ctl.sh reset-settings --restore ~/.local/share/bline/backups/settings-<stamp>
```

Without `--yes` it asks for confirmation; without a terminal that is a refusal (exit 2, re-run with
`--yes`). `--restore` verifies the backup's sha256s before copying anything back, snapshots the
current state first (so a wrong restore is undoable), and verifies every file after the copy.

## What it writes, what needs root

Under `~/.local/share/bline` (`BLINE_HOME`, mode 700): `state`, `added.list`, `paths.conf`, `layout`, `api-key` (mode
600, random, never printed), `copies.env`, `settings.meta` (the commit and the preset hashes the settings checks compare
against), `backups/` (the snapshots updates and settings resets keep), `run/` (pid files), `logs/`, `spill/copyN/`, `experts/` (with several copies),
`clocks.saved` and `aspm.saved` (if you let it set the clocks). Outside it: `~/neo-26.44.40734.8`, `~/ze-loader-1.34.0`
and its `.src` folder (if built), the repo's `build/`, the model folders, `models/qwen4-35b-a3b.env` in the repo (an own
copy of yours is kept as `models/qwen4-35b-a3b.env.before-bline` first).

**What needs root.** Only: build tools through apt, the card clocks and PCIe power policy, and oneAPI when it is missing,
through Xenithium's `scripts/install-deps.sh`. That script does more than oneAPI: it adds Intel's oneAPI apt source and the
kobuk-team intel-graphics PPA (Launchpad), installs that PPA's GPU packages (runtime 26.35, which B-Line does not use)
system-wide, and pins every package it installs in `/etc/apt/preferences.d/xenithium-deps.pref`. If you want less on your
system, install the two oneAPI packages by hand as the installer shows. Each root step is asked with its reason; without
a terminal, pass `--sudo` or do the step yourself and run again.

**Downloads.** The installer never pipes a download into a shell. It downloads from Intel's GitHub releases (driver
files, sha256 checked), GitHub (the Level Zero loader source, tag v1.34.0), Hugging Face (the models, pinned revisions,
sha256 checked) and PyPI through pipx (the `hf` command); `install-deps.sh`, if you let it run, from Intel's apt
repository and the PPA.

## Uninstall

`scripts/install.sh --uninstall` stops the servers and removes only what `added.list` says the installer created (driver
and loader folders, the build folder, models it downloaded or baked, also half-done ones, only with `--purge-models`, the
repo's `models/*.env` it wrote, state, key, logs, `settings.meta`, `backups/`), puts back your own `models/qwen4-35b-a3b.env` (or `-w8.env`), and puts the card clocks
and the PCIe power policy back. It does not remove apt packages and never touches model files you supplied with
`--model-dir`. A `BLINE_HOME` without B-Line state is left alone. If a server does not stop (`BLINE_STOP_KILL=0`), it
stops there and removes nothing, so `bline-ctl.sh` can still find and stop it. Try it with `--uninstall --dry-run` first.

## Not covered

Docker mode (use the README's compose path), ModelScope downloads, other models (this installer is for Qwen4-35B-A3B on the
Arc Pro B70 / B65), distributions without `dpkg-deb`, and any layout of more than 8 cards that we have measured.

## Tests

`tests/install/test-install.sh WORKDIR` (fake machines for 1, 2, 3, 5, 8 and 12 cards, resume after a failed step,
restart of a killed copy, a new layout on a rerun, card numbers matched by PCI address, stale pid files, uninstall,
`--pci`, busy cards and other programs with and without `--share-host`, card numbers never guessed with `--pci` /
`--share-host`, `--no-serve`, `--model-dir` folders never written, a server that does not stop, a conda oneAPI, and
`--bits 8`: 1-card and 1+2-card layouts, the RAM check, download checks, fallback, disk, the served name, `--bits 4` the same as no flag) and
`python3 -I tests/install/test-router.py` (the router against fake backends).
The update machinery has its own host-only suites, all against fakes (a local bare git remote, a real `bline-ctl.sh`
supervisor over fake serve scripts, failure hooks for every rollback trigger): `tests/install/test-update-core.py`
(the primitives), `tests/install/test-settings.py` (staleness, reset, restore) and
`tests/install/test-update-e2e.py` (the end-to-end update, rollback, preflight, lock and prune scenarios, including
the check that the API key never reaches an output, a log or a backup).
They run on any Linux host: no GPU, no downloads, no sudo.
