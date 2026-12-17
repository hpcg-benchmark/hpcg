# Interleaved multi-config A/B runner (E23).
#
# Wraps bench.ps1: for each rep, runs every config once in round-robin order
# so thermal drift hits all configs equally (measurement-protocol.md D2).
# Clears HPCG_* env between configs so switches never leak across configs.
#
# Usage:
#   pwsh scripts/ab_run.ps1 -ConfigFile scripts/ab_example.json `
#        -Exe build\xhpcg_opt.exe -Nx 104 -Rt 2 -Reps 3 `
#        -OutCsv data/results/ab_run.csv
#
# ConfigFile: JSON array of {"tag": "...", "env": {"HPCG_SPMV": "...", ...}}.
# Summary: per-tag min/median of SpMV per-call ms, SYMGS per-call ms, MG s,
# rating; speedup of every tag vs the first tag (per-call SpMV median).

param(
  [Parameter(Mandatory = $true)][string]$ConfigFile,
  [string]$Exe = "build\xhpcg_opt.exe",
  [int]$Nx = 104,
  [int]$Rt = 2,
  [int]$Reps = 3,
  [int]$CooldownSec = 5,
  [string]$OutCsv = "data/results/ab_run.csv",
  [switch]$SummaryOnly,
  [string]$Since = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$configs = Get-Content $ConfigFile -Raw | ConvertFrom-Json
$t0 = if ($Since) { [datetime]$Since } else { Get-Date }

if (-not $SummaryOnly) {
  foreach ($rep in 1..$Reps) {
    foreach ($cfg in $configs) {
      Get-ChildItem Env: | Where-Object { $_.Name -like "HPCG_*" } |
        ForEach-Object { Remove-Item -LiteralPath ("Env:" + $_.Name) -Force }
      $h = @{}
      if ($cfg.env) {
        $cfg.env.PSObject.Properties | ForEach-Object { $h[$_.Name] = [string]$_.Value }
      }
      Write-Host ("=== rep {0}/{1} config {2} ===" -f $rep, $Reps, $cfg.tag)
      & "$PSScriptRoot\bench.ps1" -Exe $Exe -Tag $cfg.tag -Nx $Nx -Rt $Rt `
        -Reps 1 -CooldownSec 0 -OutCsv $OutCsv -EnvVars $h
      Start-Sleep -Seconds $CooldownSec
    }
  }
}

function Med([double[]]$v) {
  if ($v.Count -eq 0) { return 0.0 }
  $s = @($v | Sort-Object)
  return [double]$s[[int](($s.Count - 1) / 2)]
}

$rows = @(Import-Csv $OutCsv | Where-Object { [datetime]$_.timestamp -ge $t0 })
if ($rows.Count -eq 0) { Write-Host "no rows collected"; exit 1 }
$base = 0.0
foreach ($g in ($rows | Group-Object tag)) {
  $pc = [double[]]@($g.Group | ForEach-Object { [double]$_.spmv_percall_ms } | Where-Object { $_ -gt 0 })
  $sc = [double[]]@($g.Group | ForEach-Object {
    if ([double]$_.symgs_calls -gt 0) { [double]$_.prof_symgs_s / [double]$_.symgs_calls * 1000 } } |
    Where-Object { $_ -gt 0 })
  $mg = [double[]]@($g.Group | ForEach-Object { [double]$_.mg_s })
  $rat = [double[]]@($g.Group | ForEach-Object { [double]$_.rating })
  $spMed = Med $pc; $syMed = Med $sc; $mgMed = Med $mg; $rtMed = Med $rat
  $spMin = if ($pc.Count) { ($pc | Measure-Object -Minimum).Minimum } else { 0.0 }
  if ($base -eq 0.0) { $base = $spMed }
  $speed = if ($spMed -gt 0) { $base / $spMed } else { 0.0 }
  $nonValid = @($g.Group | Where-Object { $_.valid -ne "VALID" }).Count
  Write-Host ("{0,-14} n={1} spmv/call med={2:N4}ms min={3:N4}  symgs/call med={4:N4}ms  MG med={5:N2}s  rating med={6:N3}  speedup={7:N3}x  nonVALID={8}" -f `
    $g.Name, $g.Count, $spMed, $spMin, $syMed, $mgMed, $rtMed, $speed, $nonValid)
}