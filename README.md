# TurboQuant: Near-Optimal Vector Quantization Engine

**Self Project · Aug '26** · C, Python, NumPy, ChampSim, Ramulator

TurboQuant is a near-optimal vector quantization engine, built and profiled all the way down to the memory-system level. It pairs an information-theoretic quantizer design (rotation + codebook + a randomized sketch) with real cache and PIM (processing-in-memory) characterization on ChampSim and Ramulator, so the compression scheme isn't just accurate on paper — its hot data structures are placed and evaluated against actual memory-hierarchy behavior.

## Motivation

Vector quantization is the backbone of large-scale similarity search and retrieval (nearest-neighbor search over embeddings, ANN indexes, RAG pipelines) — it's the technique that lets you store and compare millions to billions of high-dimensional vectors without keeping full-precision floats around. The two things that matter in practice are (1) how close the quantization error gets to the theoretical (Shannon) limit for a given bit budget, and (2) whether the resulting compressed representation is fast to score at query time. Most quantization work stops at (1). TurboQuant treats (2) as a first-class concern: every design choice (matrix size, codebook size, bit allocation) is evaluated for where it actually lives in the memory hierarchy, not just its compression ratio.

## What it does

- **2-stage quantizer**: A Haar rotation decorrelates the input vector's coordinates, followed by per-dimension Lloyd-Max scalar quantization to build the codebook. This combination gets mean-squared error within **2.35x of the Shannon rate-distortion bound** at d=128 — i.e., close to the information-theoretic best case for the bit budget used.
- **Unbiased inner-product estimator**: To score compressed vectors against each other (the operation retrieval systems actually run at query time), TurboQuant combines (b-1)-bit MSE quantization with a 1-bit QJL (Quantized Johnson-Lindenstrauss) sketch. The two are combined so the resulting inner-product estimate is **unbiased**, giving **8x compression at 6% relative error at 4-bit precision** — no systematic bias creeping into large-scale similarity rankings.
- **Cache characterization (ChampSim)**: Swept vector dimension d from 128 to 4096 through ChampSim's cycle-accurate cache model. Result: the **64-byte Lloyd-Max codebook stays resident in L1** across the whole sweep (it's tiny and reused constantly), while the **64MB Haar rotation matrix at large d spills out to L3 and beyond** — the two structures sit in completely different points of the memory hierarchy despite being part of the same pipeline.
- **PIM evaluation (Ramulator)**: Because the rotation matrix is the part that's actually memory-bound, its GEMV (matrix-vector product against the rotation matrix) at d=4096 was modeled on a PIM substrate in Ramulator. Result: **~3x latency reduction** versus a CPU baseline doing the same GEMV, since PIM's in-memory bandwidth advantage is exactly what a 64MB DRAM-resident structure needs.

## Architecture at a glance

```
input vector
     │
     ▼
Haar rotation ──────► Lloyd-Max codebook (64B, L1-resident)
  (64MB matrix,              │
   L3/DRAM at d=4096)        │
     │                       │
     ▼                       ▼
(b-1)-bit MSE quantizer + 1-bit QJL sketch
     │
     ▼
unbiased inner-product estimate (8x compression, 6% error @ 4-bit)
```

The pipeline has two structures with very different memory footprints and access patterns:
- the **codebook** — small (64B), hot, and reused on every quantize/dequantize call → stays in L1 for free.
- the **rotation matrix** — large (64MB at d=4096) and DRAM-bound → this is the piece worth accelerating, and the piece PIM was applied to.

## Why PIM only for the rotation matrix, not the codebook

This is the natural interview follow-up ("why not PIM the whole pipeline?"), and it's the core design insight of the project:

The codebook is 64 bytes — a permanent L1 resident. PIM cannot beat an L1 hit; offloading it would only add interconnect/command overhead for a structure that's already free to access. The actual bottleneck is the rotation matrix at LLM-scale dimensions: at d=4096 it's 64MB and fully DRAM-bound, which is exactly the regime where PIM's in-memory bandwidth advantage pays off (the ~3x latency cut measured here). Applying PIM selectively — after profiling where the DRAM traffic actually is, rather than by default — is the point: it demonstrates the bottleneck was identified from data (the ChampSim sweep), not assumed.

## Results summary

| Component | Metric | Result |
|---|---|---|
| Quantizer (Haar + Lloyd-Max) | MSE vs. Shannon bound (d=128) | 2.35x |
| IP estimator ((b-1)-bit MSE + 1-bit QJL) | Compression / error @ 4-bit | 8x compression, 6% error |
| Codebook placement (ChampSim, d=128–4096) | Cache level | L1-resident (64B) |
| Rotation matrix placement (ChampSim, d=128–4096) | Cache level | Spills to L3 at large d (64MB) |
| Rotation-matrix GEMV on PIM (Ramulator, d=4096) | Latency vs. CPU baseline | ~3x reduction |

## Methodology

1. **Quantizer design**: Derived the 2-stage Haar-rotation + Lloyd-Max scheme and measured MSE against the Shannon rate-distortion bound across bit budgets and dimensions.
2. **Estimator design**: Derived the unbiased inner-product estimator combining (b-1)-bit MSE quantization with a 1-bit QJL sketch, and validated compression ratio vs. relative error at 4-bit precision.
3. **Cache profiling**: Instrumented the quantizer/estimator's memory accesses and replayed them through **ChampSim**, sweeping d = 128, 256, ..., 4096, to classify each data structure's steady-state cache residency (L1 / L2 / L3 / DRAM).
4. **PIM modeling**: Took the DRAM-bound rotation-matrix GEMV identified in step 3 and modeled its latency on a PIM-augmented memory system in **Ramulator**, comparing against a CPU-only baseline at d=4096.

## Repo structure

This repo is built on top of [ChampSim](https://github.com/ChampSim/ChampSim) (the cycle-accurate microarchitectural simulator used for the cache characterization step) and integrates a Ramulator-based DRAM/PIM backend (`inc/ramulator_wrapper.h`, `src/ramulator_wrapper.cc`) used for the PIM GEMV modeling step. Notable paths:

- `src/`, `inc/` — ChampSim core simulator + the Ramulator DRAM/PIM wrapper
- `champsim_config.json`, `config/` — simulator configuration used for the cache/PIM sweeps
- `sanity_logs/` — example simulation logs (base vs. PIM, builtin vs. Ramulator backend)
- `run_sim_1C.sh`, `run_sim_8C.sh`, `run_all.sh` — simulation run scripts
- `bar_graph_plotter.py`, `postprocess.sh` — result aggregation and plotting

## Stack

- **C** — quantizer/estimator core and ChampSim/Ramulator integration
- **Python, NumPy** — quantizer design, Shannon-bound/MSE analysis, and result post-processing
- **ChampSim** — cycle-accurate cache-hierarchy simulation for codebook/rotation-matrix placement
- **Ramulator** — cycle-accurate DRAM/PIM simulation for the rotation-matrix GEMV latency comparison
