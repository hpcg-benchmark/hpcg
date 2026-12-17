param(
  [string]$Exe = "build\xhpcg_opt.exe",
  [int]$Nx = 104,
  [int]$Rt = 8,
  [int]$Reps = 2,
  [string]$OutCsv = "data/results/sweep.csv"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

if (-not (Test-Path (Split-Path -Parent $OutCsv))) {
  New-Item -ItemType Directory -Force -Path (Split-Path -Parent $OutCsv) | Out-Null
}
"timestamp,axis,omp_threads,slabs,nx,rep,mg_s,total_s,iters,wall_s,valid" |
  Set-Content -Path $OutCsv -Encoding ASCII

function Run-One {
  param([string]$tag, [int]$threads, [int]$slabs, [int]$rep)

  $dir = Join-Path "build\runs" ("sweep_{0}_t{1}_s{2}" -f $tag, $threads, $slabs)
  New-Item -ItemType Directory -Force -Path $dir | Out-Null
  @("HPCG benchmark input file", "sweep", "$Nx $Nx $Nx", "$Rt") |
    Set-Content -Path (Join-Path $dir "hpcg.dat") -Encoding ASCII
  Copy-Item $Exe (Join-Path $dir "xhpcg.exe") -Force
  Get-ChildItem (Join-Path $dir "HPCG-Benchmark_*.txt") -ErrorAction SilentlyContinue | Remove-Item -Force

  $env:OMP_NUM_THREADS = "$threads"
  $env:HPCG_SYMGS = "slab"
  $env:HPCG_SLABS = "$slabs"

  $sw = [Diagnostics.Stopwatch]::StartNew()
  Push-Location $dir
  & .\xhpcg.exe *> "run.log" 2>$null
  Pop-Location
  $sw.Stop()

  $f = Get-ChildItem (Join-Path $dir "HPCG-Benchmark_*.txt") |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
  $t = Get-Content $f.FullName -Raw
  $mg = [double]([regex]::Match($t, "Benchmark Time Summary::MG=([0-9.eE+-]+)").Groups[1].Value)
  $tot = [double]([regex]::Match($t, "Benchmark Time Summary::Total=([0-9.eE+-]+)").Groups[1].Value)
  $it = [int]([regex]::Match($t, "Total number of optimized iterations=([0-9]+)").Groups[1].Value)
  $valid = if ($t -match "HPCG result is (VALID|INVALID)") { $Matches[1] } else { "?" }

  "{0},{1},{2},{3},{4},{5},{6},{7},{8},{9},{10}" -f `
    (Get-Date -Format "s"), $tag, $threads, $slabs, $Nx, $rep, $mg, $tot, $it, [math]::Round($sw.Elapsed.TotalSeconds, 1), $valid |
    Add-Content -Path $OutCsv -Encoding ASCII

  Write-Host ("{0} threads={1} slabs={2} rep={3}: MG={4:N2}s iters={5} {6}" -f `
    $tag, $threads, $slabs, $rep, $mg, $it, $valid)
}

$blocks = 4, 8, 16, 24, 32, 48
$threads = 1, 4, 8, 12, 24

foreach ($b in $blocks) {
  foreach ($r in 1..$Reps) { Run-One -tag "blocks" -threads 24 -slabs $b -rep $r }
}
foreach ($t in $threads) {
  foreach ($r in 1..$Reps) { Run-One -tag "threads" -threads $t -slabs 24 -rep $r }
}

Write-Host "SWEEP_DONE"
