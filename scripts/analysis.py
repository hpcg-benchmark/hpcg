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
PEAK_GBS = 89.6          # DDR5-5600, dual channel, theoretical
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
    rows = [r for r in load("sweep2.csv") if r["axis"] == "threads"]
    if not rows:
        return
    by = {}
    for r in rows:
        by.setdefault(int(r["threads"]), []).append(float(r["per_set"]))
    xs = sorted(by)
    ys = [med(by[x]) for x in xs]
    fig, ax = plt.subplots(figsize=(5.2, 3.2))
    ax.plot(xs, ys, "o-", color="#2f6f9f")
    ax.set_xlabel("OpenMP threads")
    ax.set_ylabel("MG time per CG set (s)")
    ax.set_title("104^3, slab = 24 (1-set and 2-set runs mixed, see notes)")
    fig.tight_layout()
    fig.savefig(os.path.join(FIG, "f7_threads.png"), dpi=160)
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

    bytes_per_iter = 2.0 * (NNZ * BYTES_PER_NNZ + NROW * 8.0)
    ideal_ms = bytes_per_iter / (PEAK_GBS * 1e9) * 1000.0

    lines = ["# Roofline 计算", ""]
    lines.append(f"- 每次 CG 迭代从内存读取的矩阵字节约 "
                 f"2 × ({NNZ:,} nnz × {BYTES_PER_NNZ:.0f} B + {NROW:,} × 8 B) = "
                 f"{bytes_per_iter/1e6:.0f} MB")
    lines.append(f"- 理论峰值带宽（DDR5-5600 双通道）：{PEAK_GBS:.1f} GB/s")
    lines.append(f"- 峰值带宽下的理想时间：{ideal_ms:.1f} ms/迭代")
    lines.append("")
    lines.append("| 版本 | 单次 SYMGS 调用 | 折算每次 CG 迭代 | 有效带宽 | 占峰值 |")
    lines.append("|---|---|---|---|---|")
    for name, t in (("上游基线", base), ("优化版", opt)):
        per_iter = t * SYMGS_PER_ITER
        bw = bytes_per_iter / (per_iter / 1000.0) / 1e9
        lines.append(f"| {name} | {t:.1f} ms | {per_iter:.0f} ms | {bw:.1f} GB/s | {100*bw/PEAK_GBS:.0f}% |")
    lines.append("")
    lines.append(f"结论：即使优化后，有效带宽仍只有峰值的几个百分点，"
                 f"说明内核是**延迟受限**而不是带宽受限——"
                 f"每行 27 次间接寻址，x 的随机访问要等 L3/内存返回。")
    with open(os.path.join(ROOT, "docs", "report", "roofline.md"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    fig_baseline_vs_opt()
    fig_blocks()
    fig_threads()
    roofline()
    print("figures ->", FIG)
