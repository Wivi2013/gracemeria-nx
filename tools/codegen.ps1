param([string]$Rexglue = "", [string]$Log = "")
$root = Split-Path -Parent $PSScriptRoot
if (-not $Rexglue) { $Rexglue = Join-Path $root "sdk\out\win-amd64\rexglue.exe" }
if (-not $Log) { $Log = Join-Path $root "out\codegen.log" }
$env:REXGLUE_DUMP_IMAGE = Join-Path $root "out\renut_image.bin"
Push-Location (Join-Path $root "app")
try {
    & $Rexglue codegen --ignore-stamp renut_manifest.toml *> $Log
    $code = $LASTEXITCODE
} finally {
    Pop-Location
}
Get-Content $Log -Tail 4
exit $code
