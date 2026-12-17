param(
  [Parameter(Mandatory = $true)][string]$Exe,
  [string]$Tag = "run",
  [int]$Nx = 104,
  [int]$Rt = 15,
  [int]$Reps = 3,
  [int]$CooldownSec = 5,
  [string]$OutCsv = "data/results/bench.csv",
  [hashtable]$EnvVars = @{}
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

if (-not (Test-Path $OutCsv)) {
  New-Item -ItemType Directory -Force -Path (Split-Path -Parent $OutCsv) | Out-Null
  "timestamp,tag,exe,nx,rt,rep,omp_threads,slabs,symgs,spmv_mode,mg_s,spmv_s,total_s,iters,rating,wall_s,valid,prof_symgs_s,prof_spmv_s,symgs_calls,spmv_calls,spmv_percall_ms" |
    Set-Content -Path $OutCsv -Encoding ASCII
}

$runDir = Join-Path "build\runs" ("{0}_{1}" -f $Tag, (Get-Date -Format "yyyyMMdd_HHmmss"))
New-Item -ItemType Directory -Force -Path $runDir | Out-Null
@("HPCG benchmark input file", "bench $Tag", "$Nx $Nx $Nx", "$Rt") |
  Set-Content -Path (Join-Path $runDir "hpcg.dat") -Encoding ASCII
Copy-Item $Exe (Join-Path $runDir "xhpcg.exe") -Force

$exeName = Split-Path -Leaf $Exe
$rows = @()

foreach ($rep in 1..$Reps) {
  Get-ChildItem (Join-Path $runDir "HPCG-Benchmark_*.txt") -ErrorAction SilentlyContinue | Remove-Item -Force
  foreach ($k in $EnvVars.Keys) { Set-Item -Path "Env:$k" -Value $EnvVars[$k] }
  if (-not $EnvVars.ContainsKey("OMP_NUM_THREADS")) { $env:OMP_NUM_THREADS = "24" }

  $sw = [Diagnostics.Stopwatch]::StartNew()
  Push-Location $runDir
  # cmd handles the redirections natively: stdout to .log, stderr (MGPROF) to .err
  cmd /c ("xhpcg.exe > run_rep{0}.log 2> run_rep{0}.err" -f $rep)
  Pop-Location
  $sw.Stop()

  $f = Get-ChildItem (Join-Path $runDir "HPCG-Benchmark_*.txt") |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
  $text = Get-Content $f.FullName -Raw

  function Grab([string]$pattern) {
    $m = [regex]::Match($text, $pattern)
    if ($m.Success) { return $m.Groups[1].Value } else { return "" }
  }

  $mg    = Grab "Benchmark Time Summary::MG=([0-9.eE+-]+)"
  $spmv  = Grab "Benchmark Time Summary::SpMV=([0-9.eE+-]+)"
  $total = Grab "Benchmark Time Summary::Total=([0-9.eE+-]+)"
  $iters = Grab "Optimized CG iterations per set=([0-9]+)"
  $rating = Grab "GFLOP/s rating of=([0-9.eE+-]+)"
  $valid = if ($text -match "HPCG result is (VALID|INVALID)") { $Matches[1] } else { "?" }

  # MGPROF line (HPCG_MG_TIME=1): kernel totals inside the V-cycle + call counts
  $profSymgs = ""; $profSpmv = ""; $symgsCalls = ""; $spmvCalls = ""; $spmvPerCall = ""
  $errFile = Join-Path $runDir ("run_rep{0}.err" -f $rep)
  if (Test-Path $errFile) {
    $profText = Get-Content $errFile -Raw
    $pm = [regex]::Match($profText, "MGPROF symgs=([0-9.]+) spmv=([0-9.]+) restrict=([0-9.]+) prolong=([0-9.]+) symgs_calls=(\d+) spmv_calls=(\d+)")
    if ($pm.Success) {
      $profSymgs = $pm.Groups[1].Value
      $profSpmv  = $pm.Groups[2].Value
      $symgsCalls = $pm.Groups[5].Value
      $spmvCalls  = $pm.Groups[6].Value
      if ([int]$spmvCalls -gt 0) {
        $spmvPerCall = [math]::Round([double]$profSpmv / [int]$spmvCalls * 1000, 4)
      }
    }
  }

  $row = [pscustomobject]@{
    timestamp = (Get-Date -Format "s")
    tag       = $Tag
    exe       = $exeName
    nx        = $Nx
    rt        = $Rt
    rep       = $rep
    omp       = $env:OMP_NUM_THREADS
    slabs     = if ($EnvVars.ContainsKey("HPCG_SLABS")) { $EnvVars["HPCG_SLABS"] } else { "" }
    symgs     = if ($EnvVars.ContainsKey("HPCG_SYMGS")) { $EnvVars["HPCG_SYMGS"] } else { "slab" }
    spmvMode  = if ($EnvVars.ContainsKey("HPCG_SPMV")) { $EnvVars["HPCG_SPMV"] } else { "stencil" }
    mg        = [double]$mg
    spmv      = [double]$spmv
    total     = [double]$total
    iters     = [int]$iters
    rating    = [double]$rating
    wall      = [math]::Round($sw.Elapsed.TotalSeconds, 2)
    valid     = $valid
  }
  $rows += $row
  ("{0},{1},{2},{3},{4},{5},{6},{7},{8},{9},{10},{11},{12},{13},{14},{15},{16},{17},{18},{19},{20},{21}" -f `
    $row.timestamp, $row.tag, $row.exe, $row.nx, $row.rt, $row.rep, $row.omp, $row.slabs, $row.symgs, $row.spmvMode, `
    $row.mg, $row.spmv, $row.total, $row.iters, $row.rating, $row.wall, $row.valid, `
    $profSymgs, $profSpmv, $symgsCalls, $spmvCalls, $spmvPerCall) |
    Add-Content -Path $OutCsv -Encoding ASCII

  Write-Host ("rep {0}/{1}: MG={2:N2}s total={3:N2}s iters={4} rating={5:N2} wall={6:N1}s {7} spmv/call={8}ms" -f `
    $rep, $Reps, $row.mg, $row.total, $row.iters, $row.rating, $row.wall, $row.valid, $spmvPerCall)
  Start-Sleep -Seconds $CooldownSec
}

$mgMedian = ($rows | Sort-Object mg | Select-Object -Skip ([int](($Reps - 1) / 2)) -First 1).mg
$totalMedian = ($rows | Sort-Object total | Select-Object -Skip ([int](($Reps - 1) / 2)) -First 1).total
$ratingMedian = ($rows | Sort-Object rating | Select-Object -Skip ([int](($Reps - 1) / 2)) -First 1).rating
"MEDIAN tag=$Tag MG=$([math]::Round($mgMedian,2))s total=$([math]::Round($totalMedian,2))s rating=$([math]::Round($ratingMedian,2))"