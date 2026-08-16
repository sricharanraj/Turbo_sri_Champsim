# TurboQuant: Near-Optimal Vector Quantization Engine

**Self Project · Aug '26** · C, Python, NumPy, ChampSim, Ramulator

TurboQuant is a near-optimal vector quantization engine built and profiled down to the memory-system level — combining an information-theoretic quantizer design with real cache and PIM (processing-in-memory) characterization on ChampSim and Ramulator.

## What it does

- **2-stage quantizer**: Haar rotation + Lloyd-Max codebooks, achieving MSE within 2.35x of the Shannon bound at d=128.
- **Unbiased inner-product estimator**: (b-1)-bit MSE quantization combined with a 1-bit QJL (Quantized Johnson-Lindenstrauss) sketch, giving 8x compression at 6% error at 4-bit precision.
- **Cache characterization (ChampSim)**: Swept d=128 to d=4096 and found the 64B codebook stays L1-resident, while the 64MB rotation matrix spills to L3.
- **PIM evaluation (Ramulator)**: Modeled the 64MB rotation-matrix GEMV at d=4096 on a PIM substrate, showing ~3x latency reduction over a CPU baseline.

## Architecture at a glance

```
input vector
     │
     ▼
Haar rotation ──► Lloyd-Max codebook (64B, L1-resident)
     │
     ▼
(b-1)-bit MSE quantizer + 1-bit QJL sketch
     │
     ▼
unbiased inner-product estimate (8x compression)
```

The rotation matrix (64MB at d=4096) is the memory-bound component and is where the PIM offload is applied; the codebook is small and permanently cache-resident, so it is left on the CPU path.

## Why PIM only for the rotation matrix, not the codebook

The codebook is 64 bytes — a permanent L1 resident. PIM cannot beat an L1 hit, so offloading it would add overhead for no benefit. The actual bottleneck is the rotation matrix at LLM-scale dimensions: at d=4096 it's 64MB and fully DRAM-bound, which is exactly the regime where PIM's in-memory bandwidth advantage pays off (~3x latency cut over the CPU baseline in this evaluation). Applying PIM selectively — after profiling, not by default — is the point: it targets the component that is actually memory-bound rather than applying PIM everywhere indiscriminately.

## Methodology

1. Designed the 2-stage quantizer (Haar rotation + Lloyd-Max) and derived the unbiased IP estimator combining MSE and QJL quantization.
2. Simulated cache behavior across vector dimensions (d=128 to 4096) in **ChampSim** to identify which components are cache-resident vs. DRAM-bound.
3. Modeled the DRAM-bound rotation-matrix GEMV in **Ramulator** with and without PIM to quantify the latency benefit of in-memory compute.

## Stack

C, Python, NumPy for the quantizer and estimator; ChampSim for cache/L1/L3 characterization; Ramulator for PIM-based GEMV latency modeling.
