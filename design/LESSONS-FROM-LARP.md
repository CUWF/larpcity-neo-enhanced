# Lessons from larp: how the Rust project found its wins, and what Neo should copy

Analysis only. Nothing in this document is implemented yet.

- **Subject:** the Rust project `larpcity/larp` ("larp (CNF Build)", started by its author CNF), from its
  first import (`1c2a608`, tag `v1c2a608-stock-original`) to `v1.3.0-rc.1` and `main` at `038c34ec`.
- **Reader:** agents working on LarpCity Neo (`F:\larpcitycpp`).
- **Sources:** the local read-only clone `F:\larp-next\wt` (commit shas below are from it), the released
  source `F:\larpcitycpp-build\rel-src` (`06c7b857`, `v1.2.6-rc.2`), the AMD line
  `F:\larpcitycpp-build\amd-src`, the GitHub tracker of `larpcity/larp` (PR and issue numbers written `#N`),
  the release notes, and Neo's own run notes (`F:\larpcitycpp-run\VISUAL-TEST-2.md`).
- **Related:** `design/PERF-ROADMAP.md` covers structural D3D12 techniques from outside research. This
  document covers only what larp itself proved, and how. `design/ARCHITECTURE.md` §8.4 already specifies the
  A/B harness (`tools/abperf`) that part (b) asks for.
- **Naming:** no title, franchise or character is named here. "The title" is the one console program larp
  runs. Shaders are named by the 16-digit hash the logs print.

## Contents

- [What Neo owns today](#what-neo-owns-today)
- [(a) Timeline of breakthroughs](#a-timeline-of-breakthroughs)
- [(b) The methodology, as a checklist](#b-the-methodology-as-a-checklist)
- [What still hurts in the latest release, and who owns it](#what-still-hurts-in-the-latest-release-and-who-owns-it)
- [(c) Ranked actions for Neo](#c-ranked-actions-for-neo)
- [(d) Upstream PRs Neo should adopt](#d-upstream-prs-neo-should-adopt)

## What Neo owns today

Everything below depends on this split (`design/HYBRID.md`).

| Part | Code that runs in Neo | Neo can change it by |
|---|---|---|
| Loader, PE, crash handler, stacks | C++ (`src\loader`, `src\pe`) | editing C++ |
| Console system API: audio (`audio`, `apu`, `dsp`), DirectStorage (`dstorage`, `dstorage\store`), memory (`xmem`), waits, thread placement, files, input | C++ (`src\hle\modules`) | editing C++ |
| Formats: texture tiling, XMA, BCPack, zlib | C++ (`src\formats`) | editing C++ |
| Title hooks: mips, pieces, copy-back, heap events | C++ (`apps\larp`) | editing C++ |
| Start-up, CLI, settings file | C++ (`apps\larp`) | editing C++ |
| GPU layer: device, queues, lists, descriptors, pipelines, residency, streaming budget, presentation, frame generation | **Rust**, the released `larp-gpu` at `06c7b857`, linked as a static library | moving the source pin, or carrying a patch on a copy of the source |
| Shader translator and per-shader rules | **Rust** (`larp-shader`); the C++ port exists but is not on the title's path | the same |

Three facts about the hybrid matter for this document:

1. **The Rust source is built from source by Neo's own build** (`cmake\RustGpu.cmake`, `LARP_RUST_SRC`). So
   Neo can take any upstream Rust change by moving the pin or applying a patch. It does not have to wait for a
   larp release.
2. **Neo's cache is its own.** A change to the shader cache key costs a Neo user one recompile. The Rust
   project has to protect a large installed base from that, which is why it holds proven fixes back (see
   part (d)).
3. **Several things the Rust program does are not in Neo yet** (`design/HYBRID.md`, "What the release's
   program does that this one does not"): `nv-profile` and the start-up advisor, `zip-logs`, the movie
   skipper, the spatial-audio fallback, mods. Two of these are diagnosis tools that larp's method depends on.

## (a) Timeline of breakthroughs

All dates are in December 2026. The whole history spans five days, so "release" is the useful time unit.

### A.1 What CNF's first import already contained

The largest wins were in the code before the first community commit. They are described in the module
headers of the released source, each with the measurement that justified it. This is the baseline every later
gain is measured against.

| Subsystem (file under `crates\larp-gpu\src` unless noted) | Problem it solved | Evidence recorded in the source |
|---|---|---|
| Pipeline list and warm-up (`pipeline\created.rs`, `pipeline\make.rs`) | The title creates about 84,000 pipelines and draws with any of them without warning. Made at first draw, each one held the title's thread. | "1,050 first uses in 19 minutes of driving, 809 made by title threads". The second batch of 23,500 arrives 23 s before the world's first frame and takes 3.5 minutes to compile on 32 threads. Fix: every creation is recorded on disk, workers make them all while the title is held at its menu. |
| One blob file per pipeline (`pipeline\blobs.rs`) | The host pipeline library was rewritten whole at each save, and a run that ended early lost its work. | Library: 5.35 GB, 79 s per save under Proton; "two runs compiled the same 2,500 one after the other". Fix: one file per pipeline, written once by one low-priority writer, temp name then rename. |
| Release after making (`pipeline\make.rs`) | Keeping every pipeline alive cost host memory. | 95,000 live pipelines held 11.7 GB resident. Fix: a graphics pipeline is released once its blob is on disk and re-made from the blob in milliseconds at first draw. |
| Translated-shader cache (`shader_cache.rs`) | A rebuilt translator must never serve an old translation. | Key: container content + BLAKE3 of the translator's sources and settings + the per-hash rules that apply to the program. |
| Card memory as one budget (`cardmem.rs`, `hostmem.rs`, `pager.rs`) | Windows does not refuse memory past the card's budget. It moves the excess to system memory, frames take seconds, then the device is removed. | Two runs on a 7.1 GB budget: 11.8 and 13.6 GB in use at the removal. Fix: one account of every pool, a target below the budget, and a fixed order in which pools give memory back. The layer's own allocator replaces the title's streaming pager. |
| Staged descriptors (`descriptor\stage.rs`) | The title copies a 32-byte view record into every draw's table; making the host view per draw was the cost. | Fix: a record's host view is made once, in a staged region of the view heap, and draws name the slot. |
| Reserved (sparse) buffers (`sparse.rs`) | Ray-tracing structure memory and streamed geometry need fixed addresses but use part of their size. | Fix: `CreateReservedResource`, 64 KiB tiles mapped on use and unmapped after an idle time. |
| Decoded-result store (`larp-hle\src\modules\dstorage\store.rs`) | The same BCPack texture request is decoded again in every run. | Fix: decoded bytes kept across runs in `data.bin` + `index.bin`, CRC-checked, keyed by file identity, offsets and options. |
| Storage scheduler (`larp-hle\src\modules\dstorage.rs`) | The console runs requests in parallel but completes them in order. | One worker pool, weighted round robin over queue priorities, at most the staging buffer's worth of compressed source in flight. |
| Thread placement (`larp-hle\src\modules\placement.rs`) | The title's affinity masks describe a uniform 8-core console. | `LARP_CORES=fast`: title threads on the host's better cores, compile and I/O threads everywhere. |
| Replacement shaders (`shader_replace.rs`, `shaders\replace\`) and per-hash rules (`larp-shader\src\emit\by_hash\`) | Some programs cannot be translated well by general rules. | About 80 hand-written HLSL replacements chosen by program hash, and a table of narrow lowering rules. "The title is never updated, so a program's code never changes and a rule here is for good." |
| Built-in instruments (`stall.rs`, `framewaits.rs`, `cardzones.rs`, `copystat.rs`, `askwhy.rs`, `constcheck.rs`, `passrec.rs`, `loopreport.rs`, `aftermath.rs`) | Unknown stalls and faults. | "One run stopped for 4 min 30 s with nothing said; this says who waits for whom." Each instrument answers one question and costs nothing when off. |

### A.2 Timeline by release

| Release (date) | Cache label | Breakthroughs | Evidence |
|---|---|---|---|
| Import, first builds (12-05) | - | CNF's baseline (A.1). Device-removal bisect switches and the TDR log line. Frame-generation pacing fix. Water tile fix ported from a sibling fork. | `85b5b41a`; `d52dae54`, `4edb19d4`, `dc096f8a`, `7c66f913`, `eaedc1fe`; `ba5dd55c` (#186); `9a428715` (#24) |
| v1.1.3 (12-05) | PARTIAL | Five Tracy-found CPU fixes in the GPU layer, each behind its own switch. Start-up crash 15 s after launch (audio lock leak) fixed. BC7 decode fixed. | #185 (`28df1ee7`, `e9daac5b`, `b65a2f4e`, `cc0d9dda`, `45002a13`); #211 (`18229595`); #218 |
| v1.1.5 (12-05) | FULL | `copy_runs` rewrite. Cross-page shader accesses. | #306 (`7d96eac3`); #320 |
| v1.1.7 (12-06) | FULL on Windows | Pipeline blobs scoped by adapter, driver and PIX mode. Driver compiler out-of-memory on one replacement shader avoided. Worker count by processors and memory. | #376 (`8a9372ee`); #249/#452 (`3df74962`); `e168b47b` |
| v1.1.8 (12-06) | NONE | Host RAM leak fixed. 5-second stutters fixed. Audio decode decoupled from the mixer. Hybrid-GPU laptops start. | #795/#826 (`a3e55315`); #464/#497 (`5b29228e`, `f63a6f58`); #515/#860 (`8b333a98`, `69d088d8`); #852 |
| v1.1.9 (12-06) | NONE | Submission and diffing hot paths. First release with a published A/B table. | #926, #899 (`6f1b3f4b`), #868 (`0a931de4`), #866 (`072ad729`), #887 (`9d68c338`) |
| v1.1.11 (12-06) | NONE | Only the pipelines that draws actually used stay resident (`drawn-pipelines.txt`), with a commit-headroom guard. | `0ef11a7f`, building on #915 (`19aaf0c2`) |
| v1.1.12 (12-06) | NONE | Low-VRAM and low-RAM guards. Shadow replacement chosen per GPU generation. One-CCD placement on dual-CCD Ryzen (later found to be a mistake, see A.3 item 14). | #1256, #1240, #1162, #1122; #1265 (`56d48d45`); #1223 (`5a81338b`) |
| v1.2.0 (12-06) | FULL | Batch of shader translation fixes. It also shipped a 2.6x translation slowdown. | #1347 and others; regression bisected to merge `085f157` |
| v1.2.1 (12-07) | PARTIAL | Translation 40% faster, bit-exact. Reflection squares fixed. Multi-second freezes from quad-mask variants removed. Storage head-of-line blocking fixed. | #1769 (`2d63cd79`); #1691; #1640 (`d241fd19`); #1549 (`a9a94f50`) |
| v1.2.2 (12-07) | PARTIAL | Blocky shadows after a restart: static sampler order made deterministic. | #1858 |
| v1.2.3 (12-07) | NONE | 58 community fixes: descriptor slot race, stale per-heap caches, shader cache single-flight. Frame-report tool. | #1735, #1836, #687, #1419, #1060 |
| v1.2.4 (12-07) | FULL | Translation a further 39% faster. mimalloc. Warm manifest. Small host copies in shared heaps. Residency priorities. Faster texture detiling, reverb FFT, path lookups. | #2233 (`dc8fb7bd`); #2100 (`feb3edc1`); #2007 (`ecbd66eb`); #1717 (`45ea36ca`); #1450 (`6308c71d`); #1716; #1824; #1952 |
| v1.2.5 (12-08) | NONE | Stability batch: read-back seqlock race, sparse unmap ordering, barrier scopes. First release with a written soak checklist. | #1774 (`590f3e7d`), #2378 (`0cf2a35f`), #2389 |
| v1.2.6-rc.1, rc.2 (12-08) | NONE | Fence lifetime, DRED address decoding. First releases with an ABBA drive table in the notes. | #3033 (`6e1c82a2`), #2484 (`0e5d599f`) |
| v1.3.0-rc.1 (12-08) | FULL once, then scoped | Scoped shader cache keys: later translator edits re-translate only the shaders that use the edited part. Stair-stepped shadows and SSR squares fixed. Archive reads 4x faster. | #3099, #3683, #3875, #3755; #2586 (`d0522978`); #3251 (`9b3d8db9`); #3951 (`447b9cb1`); #3986 (`e33e3692`) |
| `main` after rc.1 (12-08) | shader change | Black and flickering objects on NVIDIA fixed. In no release yet. | #2811 (`038c34ec`) |

### A.3 The breakthroughs one by one

Each entry: symptom, root cause, fix, measured gain.

**Performance**

1. **Five CPU hot spots in the GPU layer (#185, v1.1.3).**
   - Symptom: open-world play 100% CPU-bound on a 24 GB card (0.6 ms GPU wait in a 33.3 ms frame).
   - Root cause, from 10-second Tracy captures: 8 recording threads serialised on one descriptor-heap lock
     (12.0 ms a frame); a double clear and per-list locks at command-list reset (12.2 ms); repeated heap
     walks per draw (7.7 ms); a global mutex in `release_held` (7.7 ms, 14.3 ms spikes); split copy submits
     (6.5–8.8 ms).
   - Fix: one switch per hot spot (`LARP_OPT_VIEW_MIRROR`, `LARP_OPT_LIST_REUSE`, `LARP_FAST_HEAP_TABLES`,
     `LARP_OPT_RELEASE_HELD`, `LARP_OPT_COPY_BATCH`), all on by default, in `perf_flags.rs`.
   - Gain: 31.0 → 37.4–41.7 fps average; 1% low 15.4 → 22.1–29.9 fps.
2. **`copy_runs` rewrite (#306, v1.1.5).**
   - Root cause: per-stage timing on top of #185 showed `copy_runs` at 3.0–4.1 ms a frame, half of all
     "preparing" time, rebuilding two tree maps per submission.
   - Fix: sort-and-cluster with thread-local scratch, checked by a 2,000-case fuzz test against the old code.
   - Gain: 3.0–4.1 → 0.05–0.50 ms a frame; 29–30 → 35–36 fps at about 8,500 draws a frame.
3. **Submission and diffing (v1.1.9: #926, #899, #868).**
   - #926 sends each buffer object once per submission instead of once per list: `object_written` calls
     62,399 → 14,768 in 30 s, submission mean 2.38 → 1.58 ms, frames 636 → 744.
   - Release A/B (RTX 3070 Ti 8 GB, same save and cache): median 20.9 → 23.4 fps (+12%), p95 present
     60.3 → 48.0 ms, longest spike 714.5 → 420.6 ms.
4. **Pipeline start-up chain.**
   - Blob scoping (#376, v1.1.7): blobs from another card or driver were loaded and refused one by one. Now
     one folder per adapter + driver + PIX mode. Protected by a named test and a hard rule in `AGENTS.md`.
   - Worker count (`e168b47b`, v1.1.7): 83,961 pipelines from empty caches, 1,854 s → 1,703–1,731 s (8%),
     peak 11.5 GB private.
   - Drawn-pipeline residency (`0ef11a7f`, v1.1.11): all 83,000–102,000 warm pipelines were discarded at
     start, so every first use hitched. Keeping them all needs 64 GB of RAM (#915: 65.0 GiB commit; windows
     with a frame over 100 ms 19.0% → 5.0%). Keeping only what earlier runs drew gets the benefit on 16–32 GB,
     with retention paused below 4 GiB of commit headroom.
   - Warm manifest (#2007, v1.2.4): a warm start still built 94,000 root signatures and loaded 13,600 unused
     translations just to find that the blobs existed. The manifest maps pipeline key to blob name. Measured:
     warm hold 10.8 s for 94,419 pipelines, `manifest_skipped=88,642`, `created_without_blob=0`.
   - Quad-mask variants (#1640, v1.2.1): variants were compiled on the title's thread at first use. Drawing
     with the base pipeline until a worker finishes: longest frame 2.69 s → 337 ms, median 40.1 → 45.5 fps.
5. **Shader translation speed.**
   - v1.2.0 shipped a 2.6x slowdown: 19,056 shaders, `--jobs 8`, 254 s (v1.1.12) → 653 s. Bisected to one
     merge (#1347): 3.68 s → 11.60 s on a 1,110-shader slice.
   - #1769 (v1.2.1): 11.73 → 7.04 s on the slice, DXIL byte-identical.
   - #2233 (v1.2.4): 201.8 → 122.9 s wall on 19,077 shaders, 20 threads, ABBA medians; thread-seconds −27%
     (32-lane hosts) and −34% (64-lane hosts); byte-identical.
   - mimalloc (#2100, v1.2.4): full-catalog translation 206.87 → 160.77 s (1.25x) on a 20-thread CPU, 1.25x
     to 1.98x on another, for 245–646 MB more peak commit.
   - Scoped cache keys (#3099 and follow-ups, v1.3.0-rc.1): a translator edit re-translates only the shaders
     that use the edited part; translation speed unchanged (5.15 s vs 5.23 s).
6. **Storage.**
   - Head-of-line blocking (#1549, v1.2.1): one large request at the head of a lane starved the others.
     Fixed with a fairness bound; workers capped by installed RAM. No in-game number was published.
   - Per-worker file handles (#3951, v1.3.0-rc.1): every worker read through one synchronous handle, and
     Windows serves a synchronous file object's reads one at a time. Reopening the file per worker
     (`ReOpenFile`), only on drives without a seek penalty: read time per request 0.54 → 0.12 ms,
     Submit-to-completion p99 329 → 89 ms, four cold-cache runs per build on NVMe.
7. **Memory under pressure.**
   - Residency priorities (#1450, v1.2.4): render targets and work heaps `HIGH`, upload and read-back heaps
     `LOW`, streamed textures left at `NORMAL`, so Windows trims cold textures first. No before/after number
     was published, and it went on by default. Users later bisected a 6 GB regression to it (18–23 fps on
     v1.2.3, 4.6–6.1 fps after, on one driver). On a newer driver: 18.35 fps with it, 21.64 fps with
     `LARP_RESIDENCY_PRIORITY=0`. An 8 GB card shows the opposite (24.9 fps on, 21.8 off). #3764 proposed
     on only from 7 GiB and was closed unmerged. This is the clearest case of a default set without a measurement.
   - Small host copies in shared heaps (#1717, v1.2.4): each small committed buffer cost 1–3 ms on the
     render thread at world entry and frame resets. Copies up to 1 MiB are now placed in 16 MiB heaps.
   - Automatic stream budget (#1122, v1.1.12): the title's streaming budgets are console constants. On cards
     under 10 GiB the layer asks for a third of the card (about 2,500 MB on 8 GB).
   - AMD line (#3169, v1.3.0-amd-rc.2): the AMD driver gives each small committed buffer at least 256 KiB.
     Packing four to a heap saved about 430 MB on an 8 GB card.
8. **Format and audio hot paths (v1.2.4).** Texture detiling 1.3x–2.3x (#1716, checked against the old walk
   as an oracle); reverb convolution 2.09x–3.17x per block (#1824); file path lookups 9x–62x (#1952, no
   frame-rate change claimed); placeholder joins at a frame reset 121 → 68 ms (#2392, 20 interleaved runs).

**Stability**

9. **Host RAM leak (#795/#826, v1.1.8).**
   - Symptom: private bytes grew by 500 MB or more a minute, to 33.9–40.3 GB, with paging and 16–27 fps.
     Audio crackle grew over 15–60 minutes for the same reason.
   - Diagnosis: v1.1.7 first shipped a `memory:` log line once a minute (#468) because the cause was unknown.
   - Root cause: placed views were keyed on raw structures that include uninitialised stack padding from the
     title, so every view looked new; a per-draw table vector never shrank; a diagnostics-only set was filled
     in release builds.
   - Fix: zero the padding before keying, bound and recycle the tables, cap ownerless views
     (`LARP_OWNERLESS_VIEWS`).
   - Gain: plateau at about 23 GB over a 47-minute run, 38–46 fps, no paging freezes.
10. **5-second freezes (#464, #497, v1.1.8).**
    - Root causes: a forced full GPU drain before a periodic 5-second sweep; and a descriptor writer that
      was pre-empted while readers spun (a scheduler trace showed the writer ready but not running for
      5.58 s).
    - Fix: no drain before the sweep; readers spin 32 times, then sleep 1 ms (#1419 later raised the spin
      count to 2,048).
    - Gain: 5-second windows containing a frame over 3 s: 6 → 0 in 15 minutes; longest frame 6,103 →
      1,288 ms; median unchanged.
11. **Device removed (`0x887A0005`, `0x887A0006`): a family, not one bug.**
    - Tooling first (12-05): the TDR settings are logged at device creation; `LARP_D3D12_DRED=1` names the
      command each list stopped at and the faulting address; `LARP_BYTE_VIEWS=0`, `LARP_SHADER_REPLACE=0`,
      `LARP_AGILITY=0`, `LARP_GPU_TIMING=1` each remove one suspect.
    - Causes found and fixed so far: card memory past the budget (CNF's `cardmem`); the NVIDIA driver's
      512 MiB shader heap (`nv-profile`, and since v1.2.5 the heap size is logged at start, #2988); null
      unordered views with the wrong channel type on RTX 50 (#819); sparse tiles unmapped before the copy
      queue's writes had run (#2378); a fence freed while a queue still waited on it (#3033); a blocking
      wait that did not block (#2215); a read-back seqlock race (#1774).
    - Still open: see "What still hurts".
12. **Driver compiler out-of-memory (#249/#452, v1.1.7; #1265, v1.1.12).** One compute replacement shader
    made NVIDIA 616–620 drivers' compiler grow to 40–139 GB. First fix: skip the replacement on those
    drivers (peak 11.5 GB). That brought blocky shadows back, so the second fix chooses per GPU generation:
    the optimised replacement on older cards, an unoptimised sidecar on the newest.
13. **Start-up crash 15 s after launch (#211, v1.1.3).** When the title could not set up the playback
    device, its mixer returned without releasing a lock; the audio thread blocked; a command buffer filled.
    Found with thread stacks at the watchdog kill (`LARP_STACKS_AT_KILL`). Fixed by pointing the early return
    at the function's own unlocking exit, checked against the image bytes before it is placed.
14. **A fix that was a regression: one-CCD pinning (#1223 → #1802).** v1.1.12 pinned the title to one cache
    domain on dual-CCD Ryzen CPUs after one reporter measured 22.5–25.5 → 27.3–30.9 fps on one PC (#1214).
    On another PC of the same CPU model it caused freezes: 5 of 11 windows had a freeze over 0.5 s. A
    same-PC A/B (6 runs per arm) found no gain and about 58% more frames of 50 ms or longer (p = 0.041).
    Reverted on the AMD line (`46f8f104`: freeze windows 5/11 → 4/60); the NVIDIA line at `06c7b857` still
    pins. One machine's gain is not a default.

**Correctness**

15. **Blocky shadows after a restart (#1858, v1.2.2).**
    - Symptom: the first start looked right; later starts, which load pipelines from blobs, showed square
      shadows and dark patches.
    - Root cause: the NVIDIA driver numbers static samplers in the order it first meets them, and cached
      pipelines keep those numbers. Pipelines are built on many threads, so the order changed from run to
      run and a cached pipeline read through the wrong sampler.
    - Fix: give the driver the title's 25 samplers in one fixed order right after device creation; add the
      order to the blob name.
    - Cost: 15,256 pipelines rebuilt once (about 31 minutes on an RTX 3070 Ti), then 36 s per start.
16. **Black and flickering objects on NVIDIA (#433 → #2811, merged after v1.3.0-rc.1).**
    - Root cause: pixel programs of mesh-shader pipelines sometimes read an older draw's user data when the
      constant-buffer row is a compile-time constant. Reads at a row the driver cannot know are always right.
    - Fix: on NVIDIA, every user-data read of a graphics stage adds a dword the host sets to 0.
    - Cost: one load per program; +0.2 ms GPU in one scene on an RTX 2080 Ti, within noise. It changes the
      shader cache key, which is why it was held (part (d)).
17. **Water tiles (#24, 12-05; `e7267f56`, v1.2.0).** Mosaic tiles on water came from the translator's
    handling of a loop that never executes and of the first-thread initialisation. A later rule makes the
    tile generator take each tile's list slot separately.
18. **Wave-size bugs (v1.1.1, v1.2.0, v1.2.1, v1.2.4, v1.3.0).** The console runs 64-lane waves in groups;
    NVIDIA hosts run 32 lanes. Reflection squares (#1691), stair-stepped shadow edges (#2586), glass banding
    (#2257) and lighting (`101e63b9`) were all fixed by exact per-program lowering rules for the affected
    hashes, never by a global change.
19. **Black skin and crushed lighting from a perf option (#335, v1.1.6).** `LARP_PIPELINE_WAIT_MS` could
    drop one-time LUT draws for good. Fix: those pipelines are always waited for, and a pipeline that ever
    lost a draw to the budget is never budget-dropped again. The option stayed opt-in.
20. **Audio crackle.**
    - Decode decoupled from the mixer (#515, v1.1.8): separate locks for decoder state and ring bookkeeping,
      one block per voice per round.
    - `LARP_AUDIO_LOCK` (#860): keeps the audio heap in the working set. Shipped as a mitigation, off by
      default, with the note that it "has not yet been shown on its own to stop the crackle".
    - `LARP_DSP_REVERB=0` (#2023, v1.2.6-rc.2): a comparison switch, off by default because it changes the
      sound.
21. **Frame-generation judder (#186, 12-05).** The first generated picture was presented at once but was
    still being made, so on-screen gaps alternated (about 13 and 20 ms at 30 fps 2x). The pacer now waits
    until the card has made it and shifts the queued pictures by that time (`LARP_FG_PACE_MADE`).

## (b) The methodology, as a checklist

How CNF and the maintainers worked, turned into rules for Neo agents. Each rule names where larp shows it.

### B.1 Before changing anything

- [ ] **Have a reproduction or a profile on the current build.** larp declines "blind" PRs with no linked
      issue, log evidence or profiler hot spot (`AGENTS.md` §3). #185 started from a Tracy capture, #497 from
      a scheduler trace, #1717 from stack samples taken during the stall.
- [ ] **If the cause is unknown, ship the instrument first, the fix later.** The `memory:` line (#468,
      v1.1.7) came one release before the leak fix (#795, v1.1.8). The "pipeline wait of 250 ms or more" line
      (#855, v1.1.9) came before the quad-mask fix (#1640, v1.2.1). The placed-view table fill line (#3901)
      and the stall-site timings (`diag/pager-stall-sites`) are the current examples.
- [ ] **Learn what the title actually does.** CNF's module headers have two parts: "What the title says"
      (the calls and their meaning, with addresses) and "What is done with it" (`streamed.rs`, `wcheap.rs`,
      `pager.rs`). The fix follows from the title's contract, not from a guess.
- [ ] **Write the measurement next to the decision.** CNF's comments read "one run: 1,050 first uses in
      19 minutes of driving, 809 made by title threads". A later reader can re-measure and see whether the
      reason still holds.

### B.2 Diagnosing

- [ ] **Read the periodic log lines first.** The frame line (every 5 s), the `memory:` line (every minute),
      `shader_cache_hits`/`misses`, `manifest_skipped`, `created_without_blob`, refusals for the budget.
- [ ] **Stalls:** `LARP_STALL_S` says which thread waits for what. `LARP_CARD_TIMES=1` says where the card's
      time goes and where the title's frame stands. `LARP_STACKS_AT_KILL=1` prints every thread's stack when
      the title's watchdog fires.
- [ ] **Device removed: walk the ladder, one suspect at a time.**
      1. The TDR settings line and the shader heap size line at start.
      2. `LARP_D3D12_DRED=1`: the command each list stopped at, and the faulting address.
      3. `LARP_BYTE_VIEWS=0`, then `LARP_SHADER_REPLACE=0`, then `LARP_AGILITY=0`.
      4. `LARP_GPU_TIMING=1`: no late submission.
      5. The debug layer and GPU-based validation; Aftermath (`LARP_AFTERMATH`).
- [ ] **Wrong picture: find the program, then the narrowest rule.** `LARP_LEAVE_OUT=<hash>` and
      `LARP_SHADER_REPLACE=0` bisect by shader. The pass recorder (`LARP_RECORD`) captures what one program
      read and wrote. The fix is a rule for that hash in `by_hash`, with the justification taken from the
      console code, or a replacement shader. General translator changes are the last resort.
- [ ] **Performance regressions: bisect.** v1.2.0's 2.6x translation slowdown was pinned to one merge. That
      only works when each PR is one change (`AGENTS.md`: "one focused change per PR so `git bisect` stays
      clean").

### B.3 Making the change

- [ ] **One switch per optimisation, read once, logged at start.** `perf_flags.rs`: every flag prints
      `perf: <label> (<VAR>) on=<bool>` when first read, so a log shows the exact configuration. Values are
      trimmed, because `set VAR=0 ` in a `.cmd` keeps the trailing space (#1217).
- [ ] **Default on only after measurement; otherwise opt-in and say so.**
      - On by default, with a kill switch: the five `LARP_OPT_*` flags, `LARP_RESIDENCY_PRIORITY`,
        `LARP_WARM_MANIFEST`, `LARP_KEEP_DRAWN_PIPELINES`.
      - Off by default until proven: `LARP_COPY_MEMO`, `LARP_TEXTURE_AT_CACHE`, `LARP_WAIT_SPIN_US`,
        `LARP_DESCRIPTOR_STRIPES`, `LARP_KEEP_WORLD_LOAD`, `LARP_PIPELINE_WAIT_MS`, `LARP_AUDIO_LOCK`,
        `LARP_MEMORY_ORPHANS`, `LARP_HOST_FLOAT`.
      - The documentation says what was and was not measured ("no consistent 1% low improvement in a
        GPU-bound scene", "not yet checked in play").
- [ ] **Every new switch needs an exit plan.** larp's rule: no new variable "unless the PR states a concrete
      plan to either promote it to default or remove it".
- [ ] **Anything that changes the picture or the sound is opt-in.** `LARP_DSP_REVERB=0` and
      `LARP_PIPELINE_WAIT_MS` are the pattern: off by default, documented as a trade.
- [ ] **Keep the old path as an oracle.** `copy_runs` (2,000-case fuzz against the reference), detiling
      (#1716, differential test against the old walk), the BDD tables in #2233 (node numbering checked
      against a map-based reference). Translator speed-ups must be byte-identical.
- [ ] **Add a regression test for the edge case fixed.**
- [ ] **Bound every cache and pool, and count it.** Each leak was an unbounded table (#795). Each new pool in
      larp arrives with a cap, an account line and a churn test (#1717: heaps kept ≤ 2 × live + 64 MiB).
- [ ] **Guard residency with commit headroom**, not installed RAM (`0ef11a7f`: pause below 4 GiB).

### B.4 Measuring

- [ ] **Same install, same cache, same save, same route.** Scripted drives, not free play.
- [ ] **Interleave: ABBA.** The release gate runs old, new, new, old (`F:\larp-v125\rc126rc2\gate.sh`);
      #2233 used ABBA medians with N=5; #2392 used 20 interleaved runs and reported p-values.
- [ ] **Report these numbers:** median fps, 10th-percentile fps, 1% low, draws per second, longest stall,
      errors, `shader_cache_misses`, `created_without_blob`.
- [ ] **Normalise by load.** fps follows the scene's draw count, so compare draws per second, or filter to
      windows with a similar draw count (#915 compared 6,000–10,000 draws a frame).
- [ ] **Count stalls in the world only.** Loading-screen stalls were once mistaken for an improvement in
      play; the gate now separates the phases.
- [ ] **Offline benchmarks for offline work.** `larp translate --jobs 8` on the same input; micro-benchmarks
      as ignored tests with documented controls (`docs\dstorage-submit-benchmark.md`).
- [ ] **Say what a benchmark does not show.** "These are scheduler-replay measurements, not game FPS";
      "no frame-rate gain is claimed" (#2337, #2402).
- [ ] **Run-to-run noise is the threshold.** A difference inside the spread of two legs of the same build is
      "no change". One run is an anecdote: the 8.68 s stall in one rc.2 leg did not repeat.

### B.5 Shipping

- [ ] **Label the cache impact of every change: NONE, PARTIAL or FULL.** Decided by path
      (`crates\larp-shader\`, `shaders\`, `shader_cache.rs`, blob names), enforced by a bot
      (`pr-guardrails.yml`), stated in every release's notes with the measured rebuild time.
- [ ] **Batch cache-changing work.** Patch releases stay NONE; shader changes wait for one FULL milestone.
      A cache-changing opt-in that slipped into a NONE release was reverted out of it (#3153).
- [ ] **Protect invariants with a named test** (#376: `legacy_windows_blobs_are_ignored_...`).
- [ ] **Release candidates with a written soak list:** warm restart shows `shader_cache_misses=0` and
      `manifest_skipped>0`; 15–30 minutes of driving, flying and cutscenes without a device removal; frame
      generation on and off; input.
- [ ] **A performance gate before publishing,** with the table in the notes (v1.2.6-rc.1, rc.2).
- [ ] **Revert first.** "When a merged PR causes a confirmed visual, crash, or performance regression,
      revert it first" (`AGENTS.md` §5).
- [ ] **Be honest in the notes.** "Not played on an AMD card by the maintainers"; "unit-tested only"; "the
      cause of the reported growth is not established yet".

### B.6 Reports from users

- [ ] **One command collects everything:** `larp zip-logs`, with profile paths redacted (#2576, #3202).
- [ ] **Required fields:** exact version or commit, cache state (fresh, or from which version), GPU and
      driver, OS, console profile, environment variables and mods.
- [ ] **One issue per fault family,** with new hardware and logs added as comments (#3281 for device
      removed, #3285 for streaming stalls).

### B.7 Traps larp fell into (do not repeat)

- A default set from one machine's result (#1223, #1450). Require two machines of different classes, or
  gate the default by hardware.
- A fix that was merged but did not load: the package shipped 86 replacement shaders while the build tree
  had 87, and the loader took the first folder it found (#2918). Log what was actually loaded (#3232).
- A diagnostic that changes the result: `LARP_CARD_TIMES=1` costs about 20 ms of GPU time a frame (#4172),
  which spoiled several A/B reports.
- A switch that does nothing: `LARP_COMPILER_GUARD=1` was a no-op because of a default in its reader. Test
  that each switch changes behaviour.
- A launcher that clears every `LARP_*` variable, so users' diagnostic switches never reached the program.
- A guard that reads the wrong figure: the commit-headroom guard counted the page file's current size, so
  retention stayed paused for whole runs on PCs with a growing page file (#2446).
- A cap that evicts the wrong entries: the ownerless-view cap (1,048,576) is below the title's view table
  (1,245,184) and evicts first-in-first-out, a suspect in black-texture reports (#3237).
- "A breadcrumb is the last recorded work, not proof." Do not merge reports on an error code or a final
  offset alone.

## What still hurts in the latest release, and who owns it

From the open tracker on 12-09 (backlog index #2714 and the umbrella issues), the `v1.2.6-rc.2` notes
(`F:\larp-v125\rc126rc2\notes.md`) and the maintainers' own drives. "Owner" is where the code runs in Neo:
**C++** (Neo can fix it directly) or **Rust** (the linked GPU layer or translator; Neo fixes it by taking or
carrying a patch).

| # | Problem | Numbers | Cause known? | Owner in Neo |
|---|---|---|---|---|
| 1 | Device removed on NVIDIA (#3281, #2925; exit `-2005270523`) | About 45–50 reporters per release, RTX 2060 to 5090. Shader heap fix: crashes at 15 s became 90 minutes clean. `LARP_GPU_TIMING=1`: 26 min clean against 4–13 min. RT off on a 6 GB card: two clean 15-minute sessions. | Several causes. The driver's 512 MiB shader heap is confirmed for many (a stale driver profile, or a renamed exe, leaves it at 512 MiB). Queue depth, acceleration-structure builds and 25 replacement shaders that loop on non-opaque candidates (#3813) are partial leads. The rest is unknown. | **C++** for the shader heap (`nv-profile`, the advisor and the heap log line are not ported). **Rust** for the rest. |
| 2 | 20–30 s stall, then the title's watchdog ends the run (#2701 and others) | Four sessions ended at 9–19 minutes on one 8 GB laptop; also seen on 16–32 GB cards | No. The submitting thread waits in `Host::execute_late`; the card is not out of memory | **Rust** (fences, relay); possibly C++ storage (dropped mip reads, #2231) |
| 3 | Crash in prestream with the streamed pool full (#2695 and others) | Pool 2376/2377 MB after 40 minutes on 8 GB, 64.5 million refusals a minute; 1741/1742 MB on 6 GB | In outline: the pager refuses a large request while the title prestreams. #2203 lends budget during the pause (open) | **Rust** (pager). The budget value is passed in by Neo's C++ start |
| 4 | Brief VRAM overflow, then a permanent 5 fps (#3789, part of #3285) | 8 GB: 6905–6946 MB used of 6800–6859; GPU time 2.5 → 125–134 ms; only a restart recovers. 10 GB: collapse at minute 53 | No. Leads: Windows demotes heaps and does not promote them back; some render-target formats cost 3x their size in the driver | **Rust** |
| 5 | Low-VRAM regression since v1.2.4 (#3285) | 6 GB: 18.35 fps default, 21.64 fps with `LARP_RESIDENCY_PRIORITY=0`; 8 GB is the other way round | Yes, for 6 GB (#1450). The proposed fix (#3764) was closed unmerged | **Rust** code, but the switch is an environment variable that Neo's C++ start can set by card size |
| 6 | 6 GB automatic stream budget a little high (#3231, rc.2 notes) | 1,716 MiB automatic against 1,500 recommended. Some 6 GB reporters say values under 2,000 crash within minutes | Disputed | **Rust** default; **C++** start passes the budget |
| 7 | In-play pipeline waits on warm starts (#2443, #3943, #3977) | All 70 waits in six sessions were mesh + pixel pipelines. Keeping mesh pipelines resident: hitches over 250 ms 10.9 / 6.2 → 0.8 per 10 minutes, for 4–5 GiB. Single creations of 6–14 s when the driver pages its own 8 GiB cache file in | Partly | **Rust**; see `design/PERF-ROADMAP.md` item 1 |
| 8 | Audio crackle under load (#94 and others) | The title's mixer thread runs at 187.5 Hz. Opus decode and reverb convolution take about 395 ms of each second on it; the quantum rate falls to 159 (minimum 119) | **Yes.** Fix open upstream (#2791, #3858, changes requested): 395 → 5 ms a second, quantum rate back to 186.9 | **C++** (`apu_win.cpp`, `dsp_win.cpp`) |
| 9 | Storage CPU cost (#3691, #3692) | 74,000 zlib-only requests a minute are inflated again in every run: 76 ms of worker time a frame on a 6-core laptop. Large detiles run on one core | Yes. #3629 (approved): 76 → 26 ms. #3635: −23% on a 16 MiB mip | **C++** (`dstorage\store_win.cpp`, `formats\texture.cpp`) |
| 10 | Keyboard and mouse taps lost (#3363) | A press is one pending bit kept for 100 ms; lost when a frame takes longer | Yes. Draft #3596 (changes requested) | **C++** (`gameinput`) |
| 11 | Window focus: stutter or a brightness pulse only while focused (#3161) | Luma swing 27.1 with tearing on, 1.5 with `LARP_NO_TEARING=1`, on one PC | No | **Rust** (present) and driver |
| 12 | Frame generation pacing (#3757, #2902) | RTX 50, default path: Reflex sleeps 0.0 ms, p95 present 24–48 ms at 2x–6x; Streamline backend: 29 ms | Partly; #3792 would change the default | **Rust** |
| 13 | RAM and commit on 16 GB PCs (#2821, #3981, #2446) | "Commit" 43.8–55.4 GB with about 23 GB physical; about 2 GB more process RAM since v1.2.4 | Partly (a `SEC_COMMIT` section costs 6,270 MiB against 24 MiB reserved) | **Rust**, and **C++** `xmem`; see `design/PERF-ROADMAP.md` item 8 |
| 14 | Blocky local-light shadows, water and reflection artefacts, ghosting by render size (#2806, #2935, #2908) | None published | No | **Rust** translator and rules |
| 15 | Access violations in title code (#3283) | Minutes to hours | One family fixed (#709, in `06c7b857`); others unknown | **C++** loader hooks for the known one |
| 16 | Black and flickering objects (#433) | 0 wrong reads in 5 captures with the fix | Yes, fixed by #2811 on `main` | **Rust**; not in `06c7b857`, so **Neo has this bug today** |

Neo's own state on top of this (`F:\larpcitycpp-run\VISUAL-TEST-2.md`, not a like-for-like route): median
19.4–20.6 fps against 20.7–21.9 for the Rust builds, but 10th percentile 13.6–16.3 against 18.8–19.7, and
2–3 stalls over 1 s against 0–1. The ABBA gate against `v1.2.6-rc.2` is prepared but has not run
(`F:\larp-v125\neo-bench\PENDING.txt`). Until it runs, nobody knows whether Neo's C++ runtime is slower.

## (c) Ranked actions for Neo

Ranked by expected gain times confidence, divided by effort. Every item is "quality impact: none" unless it
says opt-in. "Proven" means larp published a before/after number; "lead" means it did not. Effort: S is under
a day, M is days, L is more.

| # | Action | Expected gain | Quality impact | Effort | Risk | Files | How to measure |
|---|---|---|---|---|---|---|---|
| 1 | **Run the pending ABBA gate, and make it the rule.** Neo, rc.2, rc.2, Neo; 3-minute scripted drives; same package and caches. Then vendor Tracy and build `tools\abperf` (`design/ARCHITECTURE.md` §8.4). | No gain by itself. Every item below needs it, and it answers whether the 10th-percentile gap above is real | None | S to run, M for the tools | Low | `F:\larp-v125\neo-bench\neo-gate.sh`; `include\larp\core\prof.h`; `tools\abperf` (new) | The gate's own table: median, 10th percentile, 1% low, draws per second, longest in-world stall, `shader_cache_misses=0` |
| 2 | **Port `nv-profile`, the start-up advisor and the shader-heap log line.** Also detect a driver profile that names the exe by full path, which overrides the one `nv-profile` writes. | Stability, the largest crash family. Reports: 15 s → 90 minutes clean; 43 minutes clean at 1024 MiB on a laptop card. Not a cure for all cases | None | M | Low | `apps\larp\main.cpp`, `apps\larp\cli.cpp` (the command is listed as not ported), new `apps\larp\nvprofile.cpp`; `src\gpu\nvapi_win.cpp` | `play.log` shows `nvidia shader heap: 2048 MiB, from the driver profile`; device removals per soak hour before and after on a PC at the 512 MiB default |
| 3 | **Port `zip-logs` and make diagnostic switches reach the program.** Neo's launcher must pass `LARP_D3D12_DRED` and similar through. | No fps. Without it Neo cannot use larp's diagnosis method on user reports | None | S–M | Low | `apps\larp\cli.cpp`, new `apps\larp\ziplogs.cpp`; the package's `launch.ps1` | A report archive from a test PC contains `play.log`, settings and controls files with profile paths masked |
| 4 | **Take the audio work off the title's mixer thread** (upstream #2791 / #3858, both still under review). Decode Opus and run the reverb convolution on a worker, one quantum ahead. | Proven upstream: 395 → 5 ms a second on the mixer thread; quantum rate 159.3 → 186.9 of 187.5; dropouts 105 a minute → 0 in one Linux A/B | None intended. The output must be sample-identical to the synchronous path; ship behind one switch, default on only after that check | M | Medium: ordering and latency. Upstream reviewers asked for changes twice | `src\hle\modules\apu_win.cpp`, `src\hle\modules\dsp_win.cpp` | Time on the mixer thread per second and the mixer's quantum rate (add both as log figures first); `tools\apu_smoke.cpp` extended to compare the two paths' output |
| 5 | **Give each storage worker its own file handle** (upstream #3951, in v1.3.0-rc.1). Only on drives with no seek penalty. | Proven: read time per request 0.54 → 0.12 ms; Submit-to-completion p99 329 → 89 ms | None | S | Low. Fall back to the one handle if the reopen fails | `src\hle\modules\dstorage_win.cpp` (`read_from`, `open_file`) | Storage stats per request (read phase), Submit-to-completion p99, four cold-cache runs per build; world-entry stall in the gate |
| 6 | **Move the Rust source pin to a commit that has #2811, #2586, #3251, #2206, #3986 and the scoped cache keys.** One recompile for Neo users. Details in part (d). | Correctness: black flicker gone (0 wrong reads in 5 captures), stair-stepped shadows and SSR squares fixed. Later translator fixes then cost minutes, not a full rebuild | None (fixes). GPU cost of #2811: +0.2 ms, within noise | M: the bridge follows interface changes (`design/HYBRID.md` lists how that was done for `06c7b857`) | Medium. Neo stops sharing a cache with v1.2.x installs | `cmake\RustGpu.cmake` (`LARP_RUST_SRC`), `ffi\larp-gpu-ffi\src\*.rs`, `include\larp\ffi\gpu_rust.h`, `tools\shader-rules.py` | Gate before and after; `shader_cache_misses=0` on the second start; the reporters' scenes for #433 |
| 7 | **Make mimalloc the Rust library's allocator.** The Rust program set it in its `main.rs`; Neo links the layer as a static library, so the layer and the translator run on the system heap. | Proven upstream (#2100): full translation 206.87 → 160.77 s (1.25x; up to 1.98x on another CPU). Helps the first start, and recording threads | None | S | Low–medium: 245–646 MB more peak commit; no block may be freed across the C++/Rust boundary by the other side's allocator | `ffi\larp-gpu-ffi\Cargo.toml`, `ffi\larp-gpu-ffi\src\lib.rs` (`#[global_allocator]`) | Cold-cache "Compiling pipelines" time and `translating_s`; peak commit; ABBA with N ≥ 3 |
| 8 | **Keep zlib-only results in the decoded-result store** (upstream #3629, approved, not merged). Neo's store file is its own (`data-cpp.bin`), so the format can change freely. | Proven: 76 → 26 ms of worker time a frame on a 6-core laptop at 94–98% hits; no gain on a 16-core desktop | None | S | Low: disk growth; keep the store's cap | `src\hle\modules\dstorage\store_win.cpp`, `src\hle\modules\dstorage_win.cpp` | Worker time per frame, store hit rate, store size; a 6-core PC is where it shows |
| 9 | **Choose `LARP_RESIDENCY_PRIORITY` by card size at start** (upstream #3764, closed unmerged): off under 7 GiB unless the user set it. The switch is an environment variable the layer reads once, so Neo's C++ start can set it before the layer starts. | Proven on two 6 GB cards: 18.35 → 21.64 fps (+18%), p95 64.1 → 53.2 ms. 8 GB and above unchanged | None | S | Low | `apps\larp\start.cpp`, `apps\larp\run.cpp` | `play.log` line `residency: ... on=`; gate on a 6 GB and an 8 GB card |
| 10 | **Do not pin dual-CCD Ryzen CPUs by default** (AMD line `46f8f104`, #1802). Neo's NVIDIA flavour follows `06c7b857`, which pins. Keep `LARP_CORES=ccd` as the opt-in. | Proven on one PC: 58% fewer frames of 50 ms or longer; freeze windows 5/11 → 4/60. A different PC measured +25–30% fps with pinning, so re-measure | None | S | Low | `src\hle\modules\placement_win.cpp` (the `ccd` word exists only for the AMD flavour) | `thread placement: bound=… free=…` line; count of frames over 50 ms on a 5950X/7950X class CPU, 6 runs per arm |
| 11 | **Wire the layer options the C++ start does not pass yet:** `keep_graphics_pipelines`, the render-phase hook that `LARP_KEEP_WORLD_LOAD` needs, `pipeline_cache_dir`. Then test mesh-pipeline residency as an opt-in. | World entry: 139 pipelines made in the first second, one 1.6 s frame (the layer's own figure). Mesh residency lead: hitches over 250 ms 10.9 → 0.8 per 10 minutes | None by default; residency is opt-in (4–5 GiB of RAM) | S–M | Low | `apps\larp\start.cpp`, `apps\larp\hooks.cpp`, `src\ffi\rust_gpu_win.cpp` | Longest frame in the first 10 s in the world; "pipeline wait of 250 ms or more" lines per 10 minutes |
| 12 | **Fix lost keyboard and mouse taps** (upstream draft #3596): queue presses instead of one 100 ms bit. | Correctness under stalls; no fps | None | S | Low | `src\hle\modules\gameinput\` (taps) | Unit test: a tap during a 150 ms frame is delivered once; repeats do not merge |
| 13 | **Split large detiles into row bands** (upstream #3635, in review). | Proven: 16 MiB BC7 mip 3,216 → 2,481 µs (−23%) | None; byte-identical output, checked against the single-thread walk | S–M | Low–medium: threads compete with storage workers | `src\formats\texture.cpp` | The existing detile benchmark, medians of 15; world-entry stall in the gate |
| 14 | **Merge storage reads that continue each other in a file** (unmerged branch `perf/dstorage-merge`). | Lead: 47,000–59,000 disk reads served 122,000–150,000 requests a run; fps unchanged in that test. Worth it mainly on slow drives | None, if each request's status is still written when that request has run (the first port wrote them late and broke title memory reads in 2 of 5 runs) | M | Medium | `src\hle\modules\dstorage_win.cpp` | Disk reads per request; Submit-to-completion p99 on a SATA drive; zero "title memory read inside a buffer the GPU owns" errors in 5 runs |
| 15 | **Port the spatial-audio fallback and the movie skipper.** | Stability at start on PCs where the spatial initialiser fails (#3179); shorter start with `LARP_SKIP_INTRO=1` | None; the skipper is opt-in | S–M | Low | `src\hle\` (new), `src\hle\modules\media_win.cpp` | Start on a PC with spatial sound misconfigured; time to menu |
| 16 | **Reuse per-worker buffers in the storage read path.** `read_source` and the zlib stage allocate and zero a fresh vector per request. | Lead only; no upstream number for this exact change (#866, #1585 did the same elsewhere) | None | S | Low | `src\hle\modules\dstorage_win.cpp` | Allocations per request and worker time per frame, before and after |
| 17 | **Cap the 6 GB automatic stream budget only after measuring** (upstream #3231, open). Reports conflict: the notes recommend 1,500; some 6 GB users crash below 2,000. | Unknown | None | S | Medium | `apps\larp\start.cpp` | A 6 GB card, 30-minute soak at 1,500, 1,716 and 2,000 |
| 18 | **Carry an in-flight submission cap as a test switch.** A maintainer named queue depth as a lead for one device-removed signature; nobody has built the cap. | Lead: `LARP_GPU_TIMING=1` ran 26 minutes clean against 4–13 | Opt-in test switch | M (a patch on the Rust copy) | Medium | Rust `host.rs`, carried as a patch | Minutes to removal on an affected PC, 3 runs per arm |

Where C++ ownership gives Neo something the Rust release cannot easily do:

- **Its cache is its own.** Items 6 and 8 change cache or store formats. The Rust project batches such changes
  into milestones because every user pays; Neo users pay once, on a test build.
- **It starts the layer.** Items 9, 11 and 17 set the layer's defaults per machine from the C++ start, with
  no change to the Rust source.
- **It can ship what upstream still has in review.** Items 4, 8, 12 and 13 are C++ ports of open upstream
  PRs. Neo is a pre-release channel, so it can ship them behind switches and report the numbers back.
- **It is missing things the Rust has.** Items 2, 3, 7 and 15 are not wins over the Rust. They close gaps
  that today make Neo worse than the release on stability and first start.

Not worth doing now, by larp's own evidence: `LARP_WAIT_SPIN_US` (no measured gain; 200 µs was slower),
`LARP_TEXTURE_AT_CACHE` ("no consistent 1% low improvement"), `LARP_PIPELINE_HOLD_PRIORITY=normal` (about 3%
in one pair of runs), keeping all graphics pipelines resident (65 GiB of commit).

## (d) Upstream PRs Neo should adopt

State as read on 12-09. "In Neo?" is against the pinned source `06c7b857` and Neo's C++.

### D.1 In the Rust layer or translator: taken by moving the pin (action 6)

| PR | What | Numbers | Upstream state | Cache impact for Neo |
|---|---|---|---|---|
| #2811 (`038c34ec`) | Black and flickering objects on NVIDIA: user-data reads of graphics stages add a host zero | 0 wrong reads in 5 captures; 4,208 traced reads on ordinary vertex pipelines were never wrong, only mesh-shader pipelines; GPU 33.6 → 33.8 ms | Merged to `main` after `v1.3.0-rc.1`; approved earlier but held because it changes the shader cache key; in no release | Full re-translation, once |
| #2586 (`d0522978`) | Stair-stepped tiled shadow edges on 32-lane hosts: ten shaders run as lane pairs | Visual; none published | In `v1.3.0-rc.1` | About 51 of 1,110 programs with #3251 |
| #3251 (`9b3d8db9`) | SSR reflections resolved in 4x4 squares: a reciprocal rounded wrongly | Visual; none published | In `v1.3.0-rc.1` | As above |
| #2206 (`70807aab`) | Stale static-sampler blobs passed over once with a generation tag | Completes #1858 | In `v1.3.0-rc.1` | Pipelines with static samplers compile once more (about 15,000–17,000) |
| #3099, #3683, #3875, #3755 | Scoped shader cache keys | Translation speed unchanged (5.15 s vs 5.23 s); later edits re-translate only users of the edited part | In `v1.3.0-rc.1` | Full once, then scoped |
| #3986 (`e33e3692`) | Descriptor stage tables swept incrementally, outside the submit lock | Micro-benchmark: sweep median 112.4 → 20.9 µs; time under the submit lock 537.8 → 0.1 µs. No in-game number | In `v1.3.0-rc.1` | None |
| #3764 | Residency priorities on only from 7 GiB | 6 GB: 18.35 → 21.64 fps | Closed unmerged | None. Neo can do it from its start today (action 9) |
| #3813 | 25 ray-tracing replacement shaders treat candidates as opaque instead of looping | Fixes hangs at fixed places (#486); 9 shaders were not enough | Open draft, changes requested | Those 25 programs' pipelines |
| #2203 | Lend stream budget while the title prestreams | Targets the full-pool crash (problem 3). A ceiling bug found in review was fixed | Open, changes requested | None |
| #3792 | Streamline as the default frame-generation backend on RTX 50 | p95 present 24–48 ms → 29 ms | Open, changes requested | None |

Before moving the pin, check each interface the bridge wraps (`design/HYBRID.md`, "What differs between the
two sources") and run `tools\shader-rules.py` against the new source.

### D.2 In code Neo owns in C++: ported by hand

| PR | What | Numbers | Upstream state | In Neo? | Neo files |
|---|---|---|---|---|---|
| #3951 (`447b9cb1`) | A file handle per storage worker | 0.54 → 0.12 ms per request; p99 329 → 89 ms | In `v1.3.0-rc.1` | No | `src\hle\modules\dstorage_win.cpp` |
| #2791, #3858 | Opus decode and reverb convolution off the mixer thread | 395 → 5 ms a second; quantum rate 159.3 → 186.9 | Open, changes requested | No | `src\hle\modules\apu_win.cpp`, `dsp_win.cpp` |
| #3629 | zlib-only results in the decoded-result store | 76 → 26 ms worker time a frame (6 cores) | Open, approved | No | `src\hle\modules\dstorage\store_win.cpp` |
| #3635 | Large detiles in row bands on up to four threads | 3,216 → 2,481 µs (−23%) | Open, in review | No | `src\formats\texture.cpp` |
| #3596 | Queued taps | Correctness | Draft | No | `src\hle\modules\gameinput\` |
| `46f8f104` (#1802) | No pinning on dual-CCD CPUs | 58% fewer long frames | AMD line only | Only in the AMD flavour | `src\hle\modules\placement_win.cpp` |
| #2100 (`feb3edc1`) | mimalloc | 1.25x translation | In `06c7b857`, but in the Rust program's `main.rs`, which Neo does not link | No | `ffi\larp-gpu-ffi` |
| #2988, `nvprofile.rs`, `advisor.rs` | Shader heap: set, check and log | See problem 1 | In `06c7b857` (program side) | No | `apps\larp` |
| #3179 | Spatial-audio failures diagnosed, fallback endpoint | Start-up stability | In `06c7b857` | Not ported | `src\hle` |
| `perf/dstorage-merge` (local branch) | Merged contiguous reads | 122,000–150,000 requests from 47,000–59,000 disk reads | Never opened upstream | No | `src\hle\modules\dstorage_win.cpp` |

### D.3 Already in Neo through the `06c7b857` port

Listed so nobody ports them twice: scratch reuse in audio, XMA and DSP (#1585), the FFT convolution (#1824),
macro-tile detiling (#1716), lock-free path lookups (#1952), placeholder joins (#2392), storage head-of-line
fix and worker cap (#1549), retained pending-command capacity (#1984), the audio lock split (#515),
`LARP_AUDIO_LOCK` (#860), `LARP_DSP_REVERB` (#2023), `LARP_WAIT_SPIN_US` (#1629), the range-allocator lock
(#709), the audio mix unlock (#211).

### D.4 More open upstream PRs with measured gains (from a sweep of all 852 open PRs)

Numbers are the PR authors' own, mostly measured on bases older than `06c7b857`. None was re-measured here.
Each needs Neo's gate before a default changes.

**Rust layer, no cache change (take as carried patches, or when upstream merges them)**

| PR | What | Numbers | Upstream state |
|---|---|---|---|
| #2335 | The ray-tracing counts buffer moves from CPU-mapped memory to card memory in non-diagnostics builds (61 lines) | One compute pass 4.153 → 0.191 ms; graphics-queue GPU time 40.20 → 35.59 ms (−11.5%) on a 16 GB card | Open, one approval |
| #3746 | The title's streaming thread parks when the stream budget is full, instead of spinning | Refusals per minute 41,927,080 → 71; process CPU 71.4% → 59.6%; frame p95 66.65 → 56.85 ms on an 8 GB card | Open, one approval |
| #3740 | Background compile workers capped at 2 after world load | Longest frame 6,960 → 253 ms; median 19.2 → 21.3 fps on an 8 GB laptop card | Open, approved |
| #4097 | 128 MiB reserved above a lowered stream budget for small allocations | Longest frame 3,940 → 611 ms; median 21.4 → 25.0 fps | Open, one approval |
| #3326 | Large late submissions split in two so the card starts earlier | "Submission not yet sent" 5.24 → 3.28 ms; p99 96.1 → 87.7 ms; longest frame 601 → 291 ms | Open, approved |
| #936 | Small fed-heap writes coalesced before upload (`LARP_HEAP_COALESCE`) | "Preparing" 10.85 → 6.55 ms; 1% low 13.71 → 15.13 fps; no change on one AMD card | Open, approved |
| #3438 | Ownerless-view cap evicts by use, not by age (the suspect in #3237) | Correctness | Open, approved |
| #3751 | Recording threads at highest priority on CPUs with 8 or fewer cores (`LARP_OPT_RECORD_PRIORITY`, opt-in) | −3.6 ms a frame on 8 cores, −6.1 ms on 6 cores; untested on 12+ | Open, approved |
| #2673 | Non-lasting graphics pipelines built asynchronously in play (`LARP_ASYNC_PIPELINES=1`, opt-in) | Longest frame median 95.7 → 69.8 ms; removes in-play waits of 274–2,652 ms | Open, approved |
| #3863 | Deferred list translation (`LARP_DEFER_LISTS`, default off) | Very mixed over 15 testers: +12% to +136% on several many-core PCs, slower on others | Open |
| #4011, #3640, #4133 | Use-after-free at a frame reset; a missed free descriptor run; fallback samplers overwritten | Correctness | Open, approved |

**Rust translator, cache-changing (cheap for Neo to take together with action 6)**

| PR | What | Numbers | Upstream state |
|---|---|---|---|
| #995 | Ray-tracing counters compiled out of six replacement shaders in release builds | 1% low 25.07 → 29.60 fps (+18%), mean +8.1%, on a 32 GB card. Overlaps #2335, which needs no cache change | Open |
| #3600 | Native 16-bit float lowering (`LARP_FP16_FULL=1`, opt-in) | 36.75 → 40.45 fps (+10.1%); p99 62.9 → 43.9 ms. Exactness is disputed in review, so it must stay opt-in | Open |
| #3426 | Translator speed, byte-identical | Cold corpus 185.65 → 124.43 s (−33%) | Open, changes requested |

**Code Neo owns in C++ (port by hand, in addition to D.2)**

| PR | What | Numbers | Upstream state | Neo files |
|---|---|---|---|---|
| #3784, #1881 | AVX2 BCPack decode | Unpack worker time 39.0–40.3 s → 8.9 s over a 10-minute cold run; 1.5 → 0.35 ms per request; frame rate unchanged | Open; one is disputed over the origin of its dependency | `src\formats\bcpack.cpp` |
| #2256 | Storage workers and the XMA decoder on E-cores of hybrid CPUs (`LARP_BG_CORES`) | 10th-percentile fps 22.68 → 24.45 (+7.8%); mean flat | Open, changes requested | `src\hle\modules\placement_win.cpp`, `dstorage_win.cpp` |
| #3713 | On CPUs with one large-cache die, non-recording title threads go to the other die | About 2.1 ms a frame in the heaviest scene on one PC | Open, changes requested | `src\hle\modules\placement_win.cpp` |
| #2022 | Audio threads in the "Pro Audio" scheduling class (`LARP_SOUND_THREADS`) | 130–190 output gaps of 10 ms or more per 10 s before, on a 6-core PC | Open, changes requested (a later priority call undoes it for one thread) | `src\hle\modules\audio_win.cpp`, `waits_win.cpp` |
| #2733 | Three thread-priority tiers | While pipelines compile: minimum 34.0 → 52.1 fps, p95 29.4 → 19.2 ms | Open, changes requested | `src\hle\modules\placement_win.cpp` |
| #2458 | XMA decode on two workers | p99 76.6 → 68.7 ms; minimum 12.5 → 15.2 fps | Open, disputed | `src\hle\modules\audio_win.cpp` |
| #2289 | Console-only instructions that trap on Intel CPUs patched at load | 41.9 → 46.9 fps in one scene on Intel | Open; blocked upstream on policy, not on the measurement | `src\loader\console_insn_win.cpp` |

Placement PRs (#2256, #3713, #2733, action 10) each change who runs where. Measure them one at a time; the
CCD history in A.3 item 14 shows why.

Corrections to the tables above from the same sweep: #3231 is open with changes requested, and a reviewer
notes the cited 6 GB report shows a full pool, so a smaller budget may make textures worse (this supports
action 17's "measure first"). #1717's measured effect was 2,527 copies in 775 ms → 2,422 in 44 ms at world
entry. #3951 also cut busy workers 4.7 → 2.1.
