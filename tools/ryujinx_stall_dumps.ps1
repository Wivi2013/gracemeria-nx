param([string]$At = "45,90,150", [string]$Switch = "D:\New folder\ryu-data\renut-ultimate\sdcard\switch")
$start = Get-Date
foreach ($s in ($At.Split(",") | ForEach-Object { [int]$_ } | Sort-Object)) {
    $wait = $s - ((Get-Date) - $start).TotalSeconds
    if ($wait -gt 0) { Start-Sleep -Seconds $wait }
    Set-Content -Path (Join-Path $Switch "stall_dump") -Value "" -Encoding ascii
    Write-Output ("stall_dump at {0} s" -f $s)
}
