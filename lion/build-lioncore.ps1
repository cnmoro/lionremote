# Builds lioncore.dll, lioncore.lib and lioncore.h on Windows.
#
#   lion\build-lioncore.ps1 -Arch x64|arm64 -Out <dir>
#
# Needs blood, LLVM (clang, lld-link, llvm-dlltool) and the Visual Studio
# Build Tools with the libraries for the architecture.
param([ValidateSet("x64", "arm64")][string]$Arch = "x64",
      [Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = "Stop"

New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
Push-Location "$PSScriptRoot\core"
try {
  # Any x86-64 CPU since 2009. The default would need AVX2.
  if ($Arch -eq "x64") { $env:BLOOD_CPU = "x86-64-v2" }
  blood build lioncore.abi --release --opt 3 --target "windows-$Arch" `
    --emit cdylib --emit-header "$Out\lioncore.h" -o "$Out\lioncore.dll"
  if ($LASTEXITCODE) { throw "blood build failed" }
} finally { Pop-Location }

$names = Select-String -Path "$Out\lioncore.h" -AllMatches `
  -Pattern '\b((?:lc|blood)_[a-z0-9_]+)\s*\(' |
  ForEach-Object { $_.Matches } | ForEach-Object { $_.Groups[1].Value } |
  Sort-Object -Unique
@("LIBRARY lioncore.dll", "EXPORTS") + $names |
  Set-Content -Encoding ascii "$Out\lioncore.def"
$machine = if ($Arch -eq "x64") { "i386:x86-64" } else { "arm64" }
llvm-dlltool -m $machine -d "$Out\lioncore.def" -l "$Out\lioncore.lib"
if ($LASTEXITCODE) { throw "llvm-dlltool failed" }
Get-ChildItem $Out
