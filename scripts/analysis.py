#!/usr/bin/env python3
"""Turn the benchmark CSVs into the figures and numbers used by the report.

Usage:
    python core/scripts/analysis.py

Inputs  data/results/{per_call,sweep2}.csv
Outputs docs/report/figures/*.png, docs/report/roofline.md
"""

import csv
import os
import statistics

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RES = os.path.join(ROOT, "data", "results")
FIG = os.path.join(ROOT, "docs", "report", "figures")
os.makedirs(FIG, exist_ok=True)

NNZ = 29_791_000
NROW = 1_124_864
BYTES_PER_NNZ = 12.0     # 8 B value + 4 B index
PEAK_GBS = 44.8          # DDR5-5600 SINGLE channel (one 16 GB DIMM), analytic
MEAS_GBS = 33.0          # E19 measured STREAM triad best, 24 threads
SYMGS_PER_ITER = 8       # two smoothers on four multigrid levels


def load(name):
    path = os.path.join(RES, name)
    if not os.path.exists(path):
        return []
    with open(path, newline="", encoding="utf-8-sig") as f:
        return list(csv.DictReader(f))


def med(values):
    return statistics.median(values)


def fig_baseline_vs_opt():
    rows = load("per_call.csv")
    if not rows:
        return
    by = {}
    for r in rows:
        by.setdefault(r["cfg"], []).append(float(r["per_call_ms"]))
    base = med(by["A_ref"])
    opt = med(by["D_slab"])
    fig, ax = plt.subplots(figsize=(5, 3.2))
    bars = ax.bar(["upstream\n(reference SYMGS)", "optimised\n(slab GS)"],
                  [base, opt], color=["#9aa5b1", "#2f6f9f"])
    for b, v in zip(bars, [base, opt]):
        ax.text(b.get_x() + b.get_width() / 2, v + 0.6, f"{v:.1f}", ha="center")
    ax.set_ylabel("time per SYMGS call (ms)")
    ax.set_title("104^3, 24 threads, 104^3, two interleaved rounds")
    ax.set_ylim(0, max(base, opt) * 1.2)
    fig.tight_layout()
    fig.savefig(os.path.join(FIG, "f5_per_call.png"), dpi=160)
    plt.close(fig)


def fig_blocks():
    rows = [r for r in load("sweep2.csv") if r["axis"] == "blocks" and int(r["sets"]) == 2]
    if not rows:
        return
    by = {}
    for r in rows:
        by.setdefault(int(r["slabs"]), []).append(float(r["per_set"]))
    xs = sorted(by)
    ys = [med(by[x]) for x in xs]
    fig, ax = plt.subplots(figsize=(5.2, 3.2))
    ax.plot(xs, ys, "o-", color="#2f6f9f")
    ax.set_xlabel("slab count")
    ax.set_ylabel("MG time per CG set (s)")
    ax.set_title("104^3, 24 threads (only runs with 2 sets compared)")
    fig.tight_layout()
    fig.savefig(os.path.join(FIG, "f6_blocks.png"), dpi=160)
    plt.close(fig)


def fig_threads():
    # E24: per-call metric, fixed rt=2, six thread counts interleaved 3 reps.
    rows = load("thread_percall.csv")
    if not rows:
        return
    by = {}
    for r in rows:
        t = int(r["omp_threads"])
        d = by.setdefault(t, {"spmv": [], "symgs": []})
        if float(r["spmv_percall_ms"] or 0) > 0:
            d["spmv"].append(float(r["spmv_percall_ms"]))
        if float(r["symgs_calls"] or 0) > 0:
            d["symgs"].append(float(r["prof_symgs_s"]) / float(r["symgs_calls"]) * 1000)
    xs = sorted(by)
    ys = [med(by[x]["spmv"]) for x in xs]
    ys2 = [med(by[x]["symgs"]) for x in xs]
    fig, ax = plt.subplots(figsize=(5.2, 3.2))
    ax.plot(xs, ys, "o-", color="#d62728", label="SpMV per call")
    ax.plot(xs, ys2, "s-", color="#2f6f9f", label="SYMGS per call")
    ax.set_xlabel("OpenMP threads")
    ax.set_ylabel("time per kernel call (ms)")
    ax.set_title("104^3, rt=2, 3 interleaved reps (E24, per-call metric)")
    ax.set_xticks(xs)
    ax.legend(fontsize=8)
    fig.tight_layout()
    fig.savefig(os.path.join(FIG, "f7_threads.png"), dpi=160)
    plt.close(fig)


def fig_simd():
    # E22/E23: explicit AVX2 vs scalar stencil, isolated and inside HPCG.
    iso = load("simd_ab.csv")
    inh = load("simd_hpcg_ab.csv")
    if not iso or not inh:
        return
    iso_med = {}
    for r in iso:
        iso_med.setdefault(r["mode"], []).append(float(r["med_ms"]))
    inh_med = {}
    for r in inh:
        inh_med.setdefault(r["spmv_mode"], []).append(float(r["spmv_percall_ms"]))
    fig, axes = plt.subplots(1, 2, figsize=(7.2, 3.0))
    for ax, data, title in (
        (axes[0], iso_med, "isolated microbench (E22)"),
        (axes[1], inh_med, "inside HPCG, per call (E23)"),
    ):
        keys = ["stencil", "stencil_avx"]
        vals = [med(data[k]) for k in keys]
        bars = ax.bar(["scalar", "AVX2"], vals, color=["#9aa5b1", "#ff7f0e"])
        for b, v in zip(bars, vals):
            ax.text(b.get_x() + b.get_width() / 2, v * 1.02, f"{v:.3f}", ha="center", fontsize=8)
        ax.set_title(title, fontsize=9)
        ax.set_ylabel("ms per SpMV call")
        ax.set_ylim(0, max(vals) * 1.2)
    fig.tight_layout()
    fig.savefig(os.path.join(FIG, "f9_simd_ab.png"), dpi=160)
    plt.close(fig)


def roofline():
    rows = load("per_call.csv")
    if not rows:
        return
    by = {}
    for r in rows:
        by.setdefault(r["cfg"], []).append(float(r["per_call_ms"]))
    base = med(by["A_ref"])
    opt = med(by["D_slab"])

    bw_rows = load("bw_stream.csv")
    meas = MEAS_GBS
    tri = [r for r in bw_rows if r["kernel"] == "triad" and int(r["threads"]) == 24]
    if tri:
        meas = max(float(r["best_gbps"]) for r in tri)
    bytes_per_iter = 2.0 * (NNZ * BYTES_PER_NNZ + NROW * 8.0)
    ideal_ms = bytes_per_iter / (meas * 1e9) * 1000.0

    lines = ["# Roofline 计算", ""]
    lines.append(f"- 每次 CG 迭代从内存读取的矩阵字节约 "
                 f"2 × ({NNZ:,} nnz × {BYTES_PER_NNZ:.0f} B + {NROW:,} × 8 B) = "
                 f"{bytes_per_iter/1e6:.0f} MB")
    lines.append(f"- 实测带宽天花板（E19，STREAM triad 24 线程 best）：{meas:.1f} GB/s；"
                 f"单通道解析参照 {PEAK_GBS:.1f} GB/s（本机仅一条 16 GB DDR5-5600）")
    lines.append(f"- 实测天花板下的理想时间：{ideal_ms:.1f} ms/迭代")
    lines.append("")
    lines.append("| 版本 | 单次 SYMGS 调用 | 折算每次 CG 迭代 | 有效带宽 | 占实测天花板 |")
    lines.append("|---|---|---|---|---|")
    for name, t in (("上游基线", base), ("优化版", opt)):
        per_iter = t * SYMGS_PER_ITER
        bw = bytes_per_iter / (per_iter / 1000.0) / 1e9
        lines.append(f"| {name} | {t:.1f} ms | {per_iter:.0f} ms | {bw:.1f} GB/s | {100*bw/meas:.0f}% |")
    lines.append("")
    lines.append(f"结论：优化后 SYMGS 有效带宽约为实测天花板的三分之一"
                 f"（基线约一成），间接寻址延迟仍是主要瓶颈；SYMGS 块内串行、"
                 f"无法像 SpMV 那样把带宽推满（E24：SpMV 8 线程后扩展 plateau）。")
    with open(os.path.join(ROOT, "docs", "report", "roofline.md"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    fig_baseline_vs_opt()
    fig_blocks()
    fig_threads()
    fig_simd()
    roofline()
    print("figures ->", FIG)
