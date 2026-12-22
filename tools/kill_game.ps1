param([string]$PathLike = "*banjo-nx\app\out\pc-nx\*")
Get-Process renut -ErrorAction SilentlyContinue | Where-Object { $_.Path -like $PathLike } | ForEach-Object { Stop-Process -Id $_.Id -Force }
