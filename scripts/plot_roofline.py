"""Roofline plot for the SpMV microbenchmark (course project, figure F4).

Usage: python plot_roofline.py <bench.csv> <out.png> [bw_stream.csv]

Ceilings:
  memory bandwidth: measured STREAM-style triad best rate at 24 threads
    (bw_bench.cpp, E19) when bw_stream.csv is given; the machine has a
    SINGLE 16 GB DDR5-5600 DIMM (Win32_PhysicalMemory: one ChannelA DIMM),
    so the analytic single-channel ceiling is 44.8 GB/s, not the 89.6 GB/s
    dual-channel value assumed before E19.  Measured triad ~33 GB/s = 74%
    of the single-channel analytic peak, a normal STREAM efficiency.
  FP64 compute     ~1150 GFLOP/s (8 P-cores x 2 FMA/cycle x 8 lanes x 2 flop
                   x ~4.5 GHz; E-cores add little, estimate labelled as such)
Points: one per (matrix, mode); x = arithmetic intensity (flop/B),
y = achieved GFLOP/s.  Both axes log scale.
"""
import csv
import sys

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

BW_SINGLE_ANALYTIC = 44.8
FP_GFLOPS = 1150.0

COLORS = {"ref": "#888888", "contig": "#1f77b4", "contig64": "#9467bd",
          "stencil": "#d62728", "stencil_avx": "#ff7f0e"}


def main(csv_path, out_path, bw_path=None):
    bw_meas = None
    if bw_path:
        bw_rows = list(csv.DictReader(open(bw_path, newline="")))
        tri = [r for r in bw_rows if r["kernel"] == "triad"]
        if tri:
            top = max(int(r["threads"]) for r in tri)
            bw_meas = max(float(r["best_gbps"]) for r in tri if int(r["threads"]) == top)
    rows = list(csv.DictReader(open(csv_path, newline="")))
    fig, ax = plt.subplots(figsize=(8, 5.5))
    ai_min, ai_max = 1e-2, 1e2
    if bw_meas:
        ax.plot([ai_min, ai_max], [bw_meas * ai_min, bw_meas * ai_max],
                "k-", lw=1.5,
                label=f"measured STREAM triad ceiling {bw_meas:.1f} GB/s (24 threads)")
    ax.plot([ai_min, ai_max], [BW_SINGLE_ANALYTIC * ai_min, BW_SINGLE_ANALYTIC * ai_max],
            color="#888888", ls=":", lw=1.2,
            label=f"single-channel analytic {BW_SINGLE_ANALYTIC} GB/s")
    ax.axhline(FP_GFLOPS, color="k", ls="--", lw=1.2,
               label=f"FP64 compute ceiling ~{FP_GFLOPS:.0f} GFLOP/s (analytic)")
    seen = set()
    for k, r in enumerate(rows):
        gf, gb = float(r["gflops"]), float(r["gbps"])
        if gf <= 0 or gb <= 0:
            continue
        ai = gf / gb
        mode = r["mode"]
        label = mode if mode not in seen else None
        seen.add(mode)
        ax.scatter(ai, gf, s=42, color=COLORS.get(mode, "#333333"),
                   label=label, zorder=3, edgecolors="white", linewidths=0.6)
        dy = 5 if k % 2 == 0 else -9
        ax.annotate(r["name"], (ai, gf), textcoords="offset points",
                    xytext=(6, dy), fontsize=6.5)
    ax.text(0.012, 700, "points above the bandwidth line:\nworking set fits in L3 (logical byte model)",
            fontsize=7, va="top")
    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.set_xlim(ai_min, ai_max)
    ax.set_ylim(1, 3000)
    ax.set_xlabel("arithmetic intensity (flop/byte)")
    ax.set_ylabel("achieved performance (GFLOP/s)")
    ax.set_title("SpMV roofline: SuiteSparse matrices + HPCG 27-point stencil\n"
                 "i7-14650HX, 24 threads, single-channel DDR5-5600")
    ax.grid(True, which="both", alpha=0.25)
    ax.legend(loc="lower right", fontsize=8)
    fig.tight_layout()
    fig.savefig(out_path, dpi=150)
    print(f"saved {out_path} ({len(rows)} points)")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)