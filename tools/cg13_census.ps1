param([int]$Seconds = 180, [string]$Name = "cg13_census", [string]$Script = "20:START,24:A", [int]$Sticks = 240,
      [string]$Extra = "", [switch]$Visible, [int]$Top = 40, [string]$Log = "", [string]$UserData = "")
$root = Split-Path -Parent $PSScriptRoot
if ($Log -ne "") {
  $log = $Log
} else {
  $cache = Join-Path $root "app\out\pc\CMakeCache.txt"
  if (-not (Test-Path $cache)) { Write-Error "no PC build (app\out\pc): tools\build_pc.bat first"; exit 1 }
  if (Select-String -Path $cache -Pattern '^BLUR_FPCR_ONE_MODE:BOOL=ON$' -Quiet) {
    Write-Error ("the PC build has BLUR_FPCR_ONE_MODE ON: the mode never switches, so the census sees nothing. " +
                 "Configure it OFF (cmake -DBLUR_FPCR_ONE_MODE=OFF app\out\pc), build, and run this again")
    exit 1
  }
  $census = "--banjo_diag_runtime_census=true"
  if ($Script -ne "") { $census += " --input_script=$Script --input_script_sticks=$Sticks" }
  if ($Extra -ne "") { $census += " $Extra" }
  $run = @{ Seconds = $Seconds; Name = $Name; Extra = $census }
  if ($Visible) { $run.Visible = $true }
  if ($UserData -ne "") { $run.UserData = $UserData }
  & (Join-Path $PSScriptRoot "run_pc.ps1") @run
  $log = Join-Path $root "out\pc_runs\$Name\$Name.log"
}
if (-not (Test-Path $log)) { Write-Error "no log at $log"; exit 1 }
$log = (Resolve-Path $log).Path
$cg13 = [regex]'\[census\] CG-13 \(one flush mode\): per second (\d+) any-mode cold paths and (\d+) of (\d+) FPU-mode regions'
$switches = [regex]'\[census\] guest code per second: (\d+) flush-mode switches'
$windows = 0; $hit = 0; $maxRegions = 0; $maxCold = 0; $regions = 0.0; $sw = 0.0; $swn = 0
foreach ($line in [System.IO.File]::ReadLines($log)) {
  $m = $cg13.Match($line)
  if ($m.Success) {
    $windows++
    $cold = [int64]$m.Groups[1].Value; $den = [int64]$m.Groups[2].Value
    $regions += [double]$m.Groups[3].Value
    if ($cold -gt 0 -or $den -gt 0) { $hit++ }
    if ($den -gt $maxRegions) { $maxRegions = $den }
    if ($cold -gt $maxCold) { $maxCold = $cold }
    continue
  }
  $m = $switches.Match($line)
  if ($m.Success) { $sw += [double]$m.Groups[1].Value; $swn++ }
}
if ($windows -eq 0) {
  Write-Output "No '[census] CG-13' line in $log (a run shorter than 10 s, or a build without the census)."
  exit 1
}
$rt = [regex]('\[census\] runtime calls per second: .*?critical sections entered (\d+) \((\d+) already owned, (\d+) ' +
              'tried, (\d+) waited\).*?handle lookups (\d+) \((\d+) found the global lock taken\)')
$th = [regex]('\[census\] threading per second: mutant waits (\d+), releases (\d+) \(thread_mutant_acquire_fast\); ' +
              'PulseEvent ([\d.]+), SignalObjectAndWait on an event ([\d.]+)')
$rtn = 0; $csw = 0.0; $look = 0.0; $lookBlocked = 0.0; $thn = 0; $mw = 0.0; $pulse = 0.0; $saw = 0.0
foreach ($line in [System.IO.File]::ReadLines($log)) {
  $m = $rt.Match($line)
  if ($m.Success) {
    $rtn++; $csw += [double]$m.Groups[4].Value; $look += [double]$m.Groups[5].Value
    $lookBlocked += [double]$m.Groups[6].Value
    continue
  }
  $m = $th.Match($line)
  if ($m.Success) {
    $thn++; $mw += [double]$m.Groups[1].Value; $pulse += [double]$m.Groups[3].Value; $saw += [double]$m.Groups[4].Value
  }
}
if ($rtn -gt 0 -and $thn -gt 0) {
  $csw = $csw / $rtn; $look = $look / $rtn; $lookBlocked = $lookBlocked / $rtn
  $mw = $mw / $thn; $pulse = $pulse / $thn; $saw = $saw / $thn
  Write-Output (("Threading keys (ports 401-404; the porting prompt's step 7 k), a second on average: handle lookups " +
                 "{0:N0} ({1:N0} found the lock taken: kernel_handle_lookup_striped), critical-section waits {2:N0} " +
                 "(kernel_critsec_direct_futex), mutant waits {3:N0} (thread_mutant_acquire_fast), PulseEvent {4:N1} " +
                 "and SignalObjectAndWait on an event {5:N1} (thread_event_pulse_exact).") -f
                $look, $lookBlocked, $csw, $mw, $pulse, $saw)
  $ab = @()
  if ($look -ge 10000 -or $lookBlocked -gt 0) { $ab += "kernel_handle_lookup_striped" }
  if ($csw -ge 100) { $ab += "kernel_critsec_direct_futex" }
  if ($mw -ge 1000) { $ab += "thread_mutant_acquire_fast" }
  if ($pulse -gt 0 -and $saw -gt 0) { $ab += "thread_event_pulse_exact (condition variables on events: a fix there)" }
  if ($ab.Count -gt 0) {
    Write-Output ("  Census fine for: " + ($ab -join ", ") + ". Turn each on in this game's toml once its check " +
                  "run with it on is clean (PC, then Ryujinx: 0 errors, no thread stuck in a wait, the same picture); " +
                  "the console A/B only confirms it is not slower.")
  } else { Write-Output "  None of them has enough to act on in this run: they would change nothing, leave them off." }
} else {
  Write-Output "No '[census] threading' line (a build before port 405): the threading keys' census is not in this log."
}
$avgRegions = [math]::Round($regions / $windows)
$avgSwitches = if ($swn -gt 0) { [math]::Round($sw / $swn) } else { 0 }
$runName = [System.IO.Path]::GetFileNameWithoutExtension($log)
Write-Output (("CG-13 census, {0}: {1} windows of 10 s; about {2} flush-mode switches a second in the game code (each " +
               "an msr fpcr on the console, which the Switch build leaves out) and {3} FPU-mode regions a second.") -f
              $runName, $windows, $avgSwitches, $avgRegions)
if ($hit -eq 0) {
  Write-Output ("Verdict: 0 regions with a denormal and 0 any-mode cold paths in every window: the one flush mode " +
                "changes no scalar result in what this run played. Keep BLUR_FPCR_ONE_MODE on for the Switch build.")
  exit 0
}
Write-Output (("Verdict: {0} of {1} windows met denormals (at most {2} regions and {3} any-mode cold paths a second). The " +
              "sites follow; banjo::FormsSelfCheck's are its own deliberate ones at start-up. Look at what each site " +
              "computes: a value that decays to zero anyway is harmless; a division, a normalisation, a guard against " +
              "zero or a replay's simulation is not. If one matters, build the Switch folder with " +
              "-DBLUR_FPCR_ONE_MODE=OFF (docs/building.md) and retrain the PGO profile.") -f
              $hit, $windows, $maxRegions, $maxCold)
if (Get-Command python -ErrorAction SilentlyContinue) {
  & python -B (Join-Path $PSScriptRoot "census_sites.py") $log --denormal --top $Top
} else {
  & py -3 -B (Join-Path $PSScriptRoot "census_sites.py") $log --denormal --top $Top
}
exit 2
