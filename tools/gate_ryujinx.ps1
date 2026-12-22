param([string]$Name, [string]$Toml, [int]$Seconds = 400, [double]$MinFree = 8, [int]$WaitMinutes = 90)
$runner = Join-Path $PSScriptRoot "run_ryujinx.ps1"
$deadline = (Get-Date).AddMinutes($WaitMinutes)
while ((Get-Date) -lt $deadline) {
    $os = Get-CimInstance Win32_OperatingSystem
    $free = $os.FreeVirtualMemory / 1MB
    if ($free -ge $MinFree -and -not (Get-Process Ryujinx -ErrorAction SilentlyContinue)) {
        Write-Output ("{0}: starting at {1} with {2:N1} GB free commit" -f $Name, (Get-Date -Format HH:mm:ss), $free)
        & powershell -NoProfile -File $runner -Seconds $Seconds -Name $Name -MinCommitGB $MinFree -Toml $Toml
        exit $LASTEXITCODE
    }
    Start-Sleep -Seconds 15
}
Write-Output ("{0}: free commit memory never reached {1} GB in {2} min" -f $Name, $MinFree, $WaitMinutes)
exit 5
