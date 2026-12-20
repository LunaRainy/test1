# Run from any directory. Relative -ImageDir paths use the caller's working directory.
param(
    [string]$ImageDir = (Join-Path $PSScriptRoot '..\firmware'),
    [string]$JLink = 'JLink.exe',
    [ValidateRange(100,4000)][int]$Speed = 1000
)
$ErrorActionPreference = 'Stop'
$executable = (Get-Command $JLink -CommandType Application -ErrorAction Stop).Source
$commandFile = Join-Path $PSScriptRoot 'flash.jlink'
$bin = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath (Join-Path $ImageDir 'fsync.bin')).Path)
if ($bin.Length -lt 256 -or $bin.Length -gt 65536 -or
    [BitConverter]::ToUInt32($bin,0) -ne 0x20005000 -or
    [BitConverter]::ToUInt32($bin,4) -lt 0x08000001 -or
    [BitConverter]::ToUInt32($bin,4) -ge (0x08000000 + $bin.Length)) {
    throw 'Invalid STM32F103C8 firmware image or address.'
}
Push-Location -LiteralPath $ImageDir
try {
    & $executable -Device STM32F103C8 -If SWD -Speed $Speed -AutoConnect 1 -ExitOnError 1 -CommandFile $commandFile
    if ($LASTEXITCODE -ne 0) { throw "J-Link failed with exit code $LASTEXITCODE" }
} finally {
    Pop-Location
}
