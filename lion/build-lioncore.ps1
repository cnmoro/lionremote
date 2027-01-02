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
$savedCpu = $env:BLOOD_CPU
Push-Location "$PSScriptRoot\core"
try {
  # Any x86-64 CPU since 2009. The default would need AVX2.
  if ($Arch -eq "x64") { $env:BLOOD_CPU = "x86-64-v2" }
  blood build lioncore.abi --release --opt 3 --target "windows-$Arch" `
    --emit cdylib --emit-header "$Out\lioncore.h" -o "$Out\lioncore.dll"
  if ($LASTEXITCODE) { throw "blood build failed" }
} finally {
  Pop-Location
  if ($null -eq $savedCpu) { Remove-Item Env:BLOOD_CPU -ErrorAction SilentlyContinue }
  else { $env:BLOOD_CPU = $savedCpu }
}

# A second, AVX2-tuned copy for x64. Its exported names are prefixed so both
# DLLs can be loaded at once and chosen at run time.
if ($Arch -eq "x64") {
  $core = Join-Path $PSScriptRoot "core"
  $tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("lioncore-avx2-" + [guid]::NewGuid())
  New-Item -ItemType Directory -Force $tmp | Out-Null
  try {
    Copy-Item (Join-Path $core "*.blood") $tmp
    Get-ChildItem (Join-Path $tmp "*.blood") | ForEach-Object {
      $text = [System.IO.File]::ReadAllText($_.FullName)
      $text = $text.Replace("namespace lioncore", "namespace lioncore_avx2")
      $text = $text.Replace("lioncore.", "lioncore_avx2.")
      if ($_.Name -eq "abi.blood" -or $_.Name -eq "lcevc_abi.blood") {
        $text = $text.Replace('@export("lc_', '@export("lc_avx2_')
      }
      [System.IO.File]::WriteAllText($_.FullName, $text)
    }
    Push-Location $tmp
    try {
      $env:BLOOD_CPU = "x86-64-v3"
      blood build lioncore_avx2.abi --release --opt 3 --target "windows-x64" `
        --emit cdylib -o "$Out\lioncore_avx2.dll"
      if ($LASTEXITCODE) { throw "blood build avx2 failed" }
    } finally {
      Pop-Location
      if ($null -eq $savedCpu) { Remove-Item Env:BLOOD_CPU -ErrorAction SilentlyContinue }
      else { $env:BLOOD_CPU = $savedCpu }
    }
  } finally {
    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
  }
}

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
