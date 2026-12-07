# HPCG 单机 SpMV / SYMGS 优化

在单台 24 线程笔记本上优化 HPCG 的核心内核：把 multigrid 的**每次 CG 迭代**耗时从
**229.6 ms 降到 71.5 ms（3.2×）**，并解释每一分收益来自哪里。

上游：HPCG 3.1（BSD 3-Clause，见 `COPYING`）。上游自带说明保留在 `README.upstream.md`。

## 结果（104³，24 线程，4 次测量取中位数）

| 配置 | 单次 SYMGS 调用 | 折算每次 CG 迭代 | 有效带宽 |
|---|---|---|---|
| 上游默认（指针式行存储 + 参考 SYMGS） | 30.6 ms | 245 ms | 3.0 GB/s |
| 连续存储 + slab 并行 GS | 8.4 ms | 69 ms | 10.7 GB/s |

**单次内核调用 3.7×**。指标说明：HPCG 的 MG 墙钟时间会随重复轮数跳变
（跑 1 轮和 2 轮不可比），所以主指标用 `HPCG_MG_TIME` 输出的
`SYMGS 总时间 / 调用次数`，与轮数无关；`每次 CG 迭代 = 该值 × 8`
（四个网格层各两次平滑）。完整测法见资料仓库的 `measurement-protocol.md`。

## 相对上游的改动

| 文件 | 改动 | 原因 |
|---|---|---|
| `src/SparseMatrix.hpp` | 初始化 `optimizationData`，改为 `mutable` | 上游从未初始化该字段，第一次惰性建表就会解引用野指针 |
| `src/ComputeMG.cpp` | V-cycle 改为调用内核 hook，递归走 `ComputeMG` | 上游 `ComputeMG_ref` 直接调 `*_ref`，任何优化在内层都不会生效 |
| `src/ComputeSYMGS.cpp` | z 向连续分块并行 GS（块内顺序、块间 block-Jacobi），内部平面走无分支快路径 | 参考实现是纯串行；按波前并行会打散访存，实测更慢 |
| `scripts/` | 构建、测法、OpenMP 探针 | 一键复现 |

被否决的方案（8 色着色、两种波前）记录在资料仓库的实验日志里。

## 构建

需要 Visual Studio 2022（MSVC）与 `/openmp` 支持：

```bat
scripts\build_hpcg.bat base   :: 上游默认配置
scripts\build_hpcg.bat opt    :: 连续存储 + AVX2
```

产物：`build\xhpcg_base.exe`、`build\xhpcg_opt.exe`。

## 运行

```bat
set OMP_NUM_THREADS=24
set HPCG_SYMGS=slab
set HPCG_SLABS=24
build\xhpcg_opt.exe
```

输入文件 `hpcg.dat` 三行：注释、注释、`nx ny nz`、运行秒数，例如 `104 104 104` 与 `15`。

开关：

| 变量 | 取值 | 说明 |
|---|---|---|
| `HPCG_SYMGS` | `slab` / `ref` | 分块并行 / 参考串行（A/B 用） |
| `HPCG_SLABS` | 整数，默认 24 | 块数，与线程数解耦以保证可复现 |
| `HPCG_MG_TIME` | `1` | 退出时打印 SYMGS/SpMV/限制/延拓累计耗时 |

## 目录

```
src/              上游源码 + 三处优化
scripts/          构建、测量脚本
README.upstream.md 上游说明（原 README.md）
COPYING           上游 BSD 3-Clause 许可
```

## 限制

- 分块预条件子比顺序 GS 略弱（50 → 56 次/轮）。
- 笔记本无法锁频，所有对比都用交错 + min-of-5。
- 尚未使用硬件性能计数器，带宽为解析值。

## 路线图

- [ ] 消除 SYMGS 中两次全量 x 快照拷贝
- [ ] SpMV 连续布局 + 向量化
- [ ] roofline / 有效带宽模型
- [ ] 资料仓库的报告与图表
