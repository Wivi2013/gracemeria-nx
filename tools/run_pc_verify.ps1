param([int]$Seconds = 300, [string]$Name = "verify1", [int]$Every = 15, [string]$Script = "", [int]$Sticks = 0,
      [string]$Extra = "")
$root = Split-Path -Parent $PSScriptRoot
$cache = Join-Path $root "app\out\pc\CMakeCache.txt"
if ((Test-Path $cache) -and (Select-String -Path $cache -Pattern '^SASRT_HOT_GUARD_FORMS:BOOL=(OFF|0|FALSE|NO|N)$' -Quiet)) {
    Write-Output ("app\out\pc has no guard forms (SASRT_HOT_GUARD_FORMS OFF): this run would check no native copy. " +
                  "Configure it with -DSASRT_HOT_GUARD_FORMS=ON (cmake -DSASRT_HOT_GUARD_FORMS=ON app\out\pc), then " +
                  "tools\build_pc.bat")
    exit 2
}
if ((Test-Path $cache) -and (Select-String -Path $cache -Pattern '^SASRT_HOT_IN_PLACE:BOOL=(ON|1|TRUE|YES|Y)$' -Quiet)) {
    Write-Output ("app\out\pc has the copies in place (SASRT_HOT_IN_PLACE ON): no hook, so this run would check no " +
                  "native copy. Configure it with -DSASRT_HOT_IN_PLACE=OFF (cmake -DSASRT_HOT_IN_PLACE=OFF app\out\pc), " +
                  "then tools\build_pc.bat")
    exit 2
}
$runKeys = "--banjo_cpu_verify=true --banjo_hot_guard_calls=4000 --banjo_hot_guard_period=1 " +
           "--katamari_hand_transform_chain_verify=true --katamari_hand_sphere_box=true"
if ($Extra) { $runKeys += " $Extra" }
if ($Script) { $runKeys += " --input_script=$Script" }
if ($Sticks -gt 0) { $runKeys += " --input_script_sticks=$Sticks" }
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root "tools\run_pc.ps1") -Seconds $Seconds -Name $Name -Every $Every -Visible -Extra $runKeys
