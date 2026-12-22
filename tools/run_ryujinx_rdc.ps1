param([int]$Seconds = 420, [string]$Name = "rdc", [string]$Toml = "", [string]$Times = "330", [double]$MinCommitGB = 8)
$root = Split-Path -Parent $PSScriptRoot
$rdcDir = if ($env:RENDERDOC_DIR) { $env:RENDERDOC_DIR } else { "D:\Banjo kazooie port\tools\RenderDoc_1.46_64" }
$ryu = "D:\New folder\Ryubing-src\ryubing\build\Ryujinx.exe"
$data = "D:\New folder\ryu-data\katamari"
$sd = Join-Path $data "sdcard\switch\katamari-nx"
$nro = Join-Path $sd "katamari-nx.nro"
$out = Join-Path $root "out\emu_runs\$Name"
if (Get-Process -Name Ryujinx -ErrorAction SilentlyContinue) { Write-Output "a Ryujinx is running (another port's?): not starting"; exit 2 }
$os = Get-CimInstance Win32_OperatingSystem
$freeCommit = $os.FreeVirtualMemory / 1MB
if ($freeCommit -lt $MinCommitGB) { Write-Output ("free commit memory {0:N1} GB < {1} GB: not starting" -f $freeCommit, $MinCommitGB); exit 3 }
$sdToml = Join-Path $sd "katamari.toml"
$savedToml = Join-Path $sd "katamari.toml.saved"
if ($Toml) { if (Test-Path $sdToml) { Copy-Item $sdToml $savedToml -Force }; Copy-Item $Toml $sdToml -Force }
New-Item -ItemType Directory -Force $out | Out-Null
$logs = Join-Path $sd "logs"
if (Test-Path $logs) { Remove-Item -Recurse -Force $logs }
$env:DOTNET_ROOT = "D:\New folder\dotnet10"
$env:VK_LAYER_PATH = $rdcDir
$env:VK_INSTANCE_LAYERS = "VK_LAYER_RENDERDOC_Capture"
$env:ENABLE_VULKAN_RENDERDOC_CAPTURE = "1"
$p = Start-Process -FilePath $ryu -ArgumentList @("-r", "`"$data`"", "`"$nro`"") -PassThru -WindowStyle Minimized `
     -RedirectStandardOutput (Join-Path $out "ryujinx_stdout.txt") -RedirectStandardError (Join-Path $out "ryujinx_stderr.txt")
Remove-Item Env:\VK_LAYER_PATH, Env:\VK_INSTANCE_LAYERS, Env:\ENABLE_VULKAN_RENDERDOC_CAPTURE
$env:RDC_OUT = $out
$env:RDC_TIMES = $Times
$q = Start-Process -FilePath (Join-Path $rdcDir "qrenderdoc.exe") -ArgumentList @("--python", "`"$(Join-Path $root 'tools\rdc_trigger.py')`"") `
     -PassThru -WindowStyle Minimized
Write-Output ("started Ryujinx pid {0} and qrenderdoc pid {1} (free commit {2:N1} GB)" -f $p.Id, $q.Id, $freeCommit)
$deadline = (Get-Date).AddSeconds($Seconds)
while ((Get-Date) -lt $deadline -and -not $p.HasExited) { Start-Sleep -Seconds 2 }
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; Write-Output "stopped Ryujinx pid $($p.Id) after $Seconds s" }
Start-Sleep -Seconds 3
if (-not $q.HasExited) { Stop-Process -Id $q.Id -Force; Write-Output "stopped qrenderdoc pid $($q.Id)" }
if (Test-Path $logs) { Copy-Item -Recurse $logs (Join-Path $out "logs") -Force }
if ($Toml) { if (Test-Path $savedToml) { Copy-Item $savedToml $sdToml -Force; Remove-Item $savedToml } else { Remove-Item $sdToml -ErrorAction SilentlyContinue } }
$caps = Join-Path $sd "capturas"
if (Test-Path $caps) { Get-ChildItem $caps -Filter *.png | Move-Item -Destination $out -Force -ErrorAction SilentlyContinue }
Get-Content (Join-Path $out "trigger.txt") -ErrorAction SilentlyContinue
