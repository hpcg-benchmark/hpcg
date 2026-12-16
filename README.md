# HPCG 单机 SpMV / SYMGS 优化

在单台 24 线程笔记本上优化 HPCG 的核心内核：SYMGS 单次调用 **3.7×**、SpMV 单次调用 **2.4×**
（stencil 快路径），显式 AVX2 再 **+1.09×**（E23）；整机 HPCG rating 从上游基线
**1.775 → 4.64 GFLOP/s（约 2.6×，rt=15 口径）**，rt=2 三轮交错中位 **5.20**（E24），
并解释每一分收益来自哪里。

上游：HPCG 3.1（BSD 3-Clause，见 `COPYING`）。上游自带说明保留在 `README.upstream.md`。

## 结果（104³，24 线程，交错测量取中位数）

| 配置 | 单次 SYMGS 调用 | 单次 SpMV 调用（MG 内均值） | rating |
|---|---|---|---|
| 上游默认（指针式行存储 + 参考内核） | 30.6 ms | 4.35 ms | 1.775（基线）/ 3.91（同测法 ref） |
| 连续存储 + slab 并行 GS + stencil SpMV | 8.4 ms | 1.82 ms | 4.64 |
| 同上 + 显式 AVX2 stencil（rt=2 三轮交错，E23） | 8.11 ms | 1.58 ms | 5.14 |

**SYMGS 3.7×、SpMV 2.4×**。指标说明：HPCG 的 MG 墙钟时间会随重复轮数跳变
（跑 1 轮和 2 轮不可比），所以主指标用 `HPCG_MG_TIME` 输出的
`内核总时间 / 调用次数`，与轮数无关；SYMGS 每次 CG 迭代 = 该值 × 8
（四个网格层各两次平滑）。完整测法见资料仓库的 `measurement-protocol.md`。

## 相对上游的改动

| 文件 | 改动 | 原因 |
|---|---|---|
| `src/SparseMatrix.hpp` | 初始化 `optimizationData`，改为 `mutable`；新增 `spmvData` 字段 | 上游从未初始化该字段，第一次惰性建表就会解引用野指针；SpMV 与 SYMGS 的优化数据需分开存放 |
| `src/ComputeMG.cpp` | V-cycle 改为调用内核 hook，递归走 `ComputeMG`；MGPROF 增加 SpMV 调用计数 | 上游 `ComputeMG_ref` 直接调 `*_ref`，任何优化在内层都不会生效 |
| `src/ComputeSYMGS.cpp` | z 向连续分块并行 GS（块内顺序、块间 block-Jacobi），内部平面走无分支快路径 | 参考实现是纯串行；按波前并行会打散访存，实测更慢 |
| `src/ComputeSPMV.cpp` | setup 期验证 27 点 stencil 模式；内部行只读 x 邻域 + 活对角值，不读值/索引数组；边界行走连续布局通用路径；AVX2 编译下内层 4 行/iter 显式 SIMD（活对角 gather 兼容 TestCG 窗口） | 参考内核每行 3 次指针表加载 + 324 B 矩阵流量；模式验证通过后矩阵流量降为每行 8 B。对角值活读是因为 TestCG 会临时放大对角 1e6 倍。MSVC 不自动向量化热循环（E21 /Qvec-report:2），显式 AVX2 孤立 1.30×、HPCG 内 1.09×（E22/E23） |
| `scripts/` | 构建、测法、交错 runner、矩阵下载校验、带宽/SpMV 微基准、OpenMP 探针 | 一键复现 |

被否决的方案（8 色着色、两种波前）与 SpMV 验证踩坑（TestCG 对角缩放）记录在资料仓库的实验日志里。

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
| `HPCG_SPMV` | `stencil_avx` / `stencil` / `contig` / `ref` | 显式 AVX2 stencil（AVX2 编译下默认）/ 标量 stencil / 仅连续布局（消融）/ 参考内核（A/B 用） |
| `HPCG_SNAPSHOT` | `bands` / `full` | 只拷块边界带（默认）/ 全向量快照（A/B 用） |
| `HPCG_MG_TIME` | `1` | 退出时打印 SYMGS/SpMV/限制/延拓累计耗时与调用数 |
| `HPCG_SPMV_DEBUG` | `1` | 退出时按网格层打印 SpMV 验证结果与每次调用耗时（诊断用） |

## 目录

```
src/              上游源码 + 四处优化
scripts/          构建、测量脚本
README.upstream.md 上游说明（原 README.md）
COPYING           上游 BSD 3-Clause 许可
```

## 限制

- 分块预条件子比顺序 GS 略弱（50 → 56 次/轮）。
- 笔记本无法锁频，所有对比都用交错 + min-of-N。
- 尚未使用硬件性能计数器；带宽自 E19 起为 STREAM 式实测（单通道 DDR5-5600，triad 33.0 GB/s）。
- SpMV 快路径依赖 setup 期的模式验证；任意非 stencil 矩阵自动退回通用路径。

## 路线图

- [x] 消除 SYMGS 中两次全量 x 快照拷贝（只拷块边界带，E17；8 块时拷贝量 -86%）
- [x] SpMV 定制内核：连续布局 + stencil 模式快路径（2.4×，见资料仓库 E15）
- [x] roofline / 有效带宽模型（含不同稀疏度矩阵集，E16 + F4 图）
- [x] slab 数 × 问题规模二维扫描与厚度启发式（E17）
- [x] 资料仓库的报告与图表（Word 稿待确认后转 PDF；PPT 11 页见资料仓 ppt/）
- [x] 带宽天花板实测闭环（E19：单通道真相，F4 改实测口径）
- [x] 行对齐假设消融（E20：证伪；E16 负结果归因并行开销伪影）
- [x] 向量化闭环（E21 报告 → E22 显式 AVX2 → E23 HPCG 内 A/B，默认开启）
- [x] 复现脚本固化（E23：ab_run.ps1 交错 runner、fetch_matrices.py）
- [x] 线程扩展 per-call 重测（E24：2.77×，8 线程后 plateau）

上游 PR：hpcg-benchmark/hpcg#86（课程提交物，不期望合并）。
