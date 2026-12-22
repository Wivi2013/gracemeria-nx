# pgr3-nx (2026-12-01): -Original writes the shaders as translated without tools/pgr3_no_fallthrough.py into
param([switch]$NoCentroid, [switch]$Original)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$py = "C:\Python314\python.exe"
$exe = Join-Path $root "app\out\pc\xenos_recomp\build\XenosRecomp\XenosRecomp.exe"
$common = Join-Path $root "app\thirdparty\reblue-XenosRecomp\XenosRecomp\shader_common.h"
$dump = Join-Path $root "out\renut_shader_dump"
$work = Join-Path $root $(if ($Original) { "out\deko3d_shaders_original" } elseif ($NoCentroid) { "out\deko3d_shaders_nocentroid" } else { "out\deko3d_shaders" })
$pkg = $(if ($NoCentroid) { "app\out\renut_switch_nocentroid" } else { "app\out\renut_switch" })
if ($NoCentroid) { $env:BANJO_CENTROID = "0" } else { Remove-Item Env:\BANJO_CENTROID -ErrorAction SilentlyContinue }
$early = Join-Path $work "early_alpha_hlsl"
$spirv = Join-Path $work "spirv"
foreach ($d in @($early, $spirv)) { if (Test-Path $d) { Remove-Item -Recurse -Force $d }; New-Item -ItemType Directory -Force $d | Out-Null }
if (-not (Test-Path $exe)) { throw "no ${exe}: build the PC app with Renut first" }
$ErrorActionPreference = "Continue"
$env:BANJO_HLSL_DUMP_ONLY = "1"
& $exe $dump (Join-Path $work "early_alpha_pass1.cpp") $common $early
if ($LASTEXITCODE -ne 0) { throw "XenosRecomp (early-alpha dump) failed" }
Remove-Item Env:\BANJO_HLSL_DUMP_ONLY
& $py (Join-Path $root "tools\renut_early_alpha.py") $early
if ($LASTEXITCODE -ne 0) { throw "renut_early_alpha.py failed" }
# drawn) is one loop of a switch whose cases fall through into each other; SPIRV-Cross copied each case's whole tail into
# it (51,000 lines of GLSL) and uam ran 29 minutes without finishing. tools/pgr3_no_fallthrough.py ends each case of
# run-time variant of one, 96ACDB44E6073A72, in Ryujinx at a Tokyo race's load): tools/pgr3_no_fallthrough_hashes.txt.
if (-not $Original) {
    & $py (Join-Path $root "tools\pgr3_no_fallthrough.py") $early --hash-file (Join-Path $root "tools\pgr3_no_fallthrough_hashes.txt")
    if ($LASTEXITCODE -ne 0) { throw "pgr3_no_fallthrough.py failed" }
}
$env:BANJO_HLSL_OVERRIDE = $early
$env:BANJO_DEKO3D_SPIRV_DIR = $spirv
& $exe $dump (Join-Path $work "shader_cache_deko3d.cpp") $common
if ($LASTEXITCODE -ne 0) { throw "XenosRecomp (deko3d SPIR-V) failed" }
Remove-Item Env:\BANJO_HLSL_OVERRIDE; Remove-Item Env:\BANJO_DEKO3D_SPIRV_DIR
Push-Location $root
try {
    if ($Original) {
        & $py tools\deko3d_shaders.py --spirv $spirv --out $work --no-uam
    } else {
        & $py tools\deko3d_shaders.py --spirv $spirv --out $work
    }
    if ($LASTEXITCODE -ne 0) { throw "deko3d_shaders.py failed" }
    & $py tools\deko3d_glsl_opt.py --in (Join-Path $work "glsl") --out (Join-Path $work "glsl_opt")
    if ($LASTEXITCODE -ne 0) { throw "deko3d_glsl_opt.py failed" }
    if ($Original) { return }
    & $py tools\deko3d_shader_package.py --glsl (Join-Path $work "glsl_opt") --out $pkg
    if ($LASTEXITCODE -ne 0) { throw "deko3d_shader_package.py failed" }
    if (-not $NoCentroid) {
        & $py tools\renut_switch_shader_cache.py --pc app\out\pc
        if ($LASTEXITCODE -ne 0) { throw "renut_switch_shader_cache.py failed" }
    }
} finally { Pop-Location; Remove-Item Env:\BANJO_CENTROID -ErrorAction SilentlyContinue }
Get-ChildItem (Join-Path $root $pkg) | Select-Object Name, Length
