# Installs the virtual display, and checks that the desktop can have any size.
# It needs an administrator, and changes the displays of this computer.
#
#   lion/bench/resize.ps1 <directory with the programs>
param([string]$Dir)
$ErrorActionPreference = "Stop"

function Show-Displays($when) {
  Add-Type -AssemblyName System.Windows.Forms
  $all = Get-CimInstance Win32_VideoController |
    ForEach-Object { "$($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)" }
  Write-Host "$when the displays are: $($all -join ', ')"
}

# Nobody can answer the question whether to trust the driver here
$cert = (Get-AuthenticodeSignature "$Dir\display\MttVDD.cat").SignerCertificate
$store = New-Object Security.Cryptography.X509Certificates.X509Store "TrustedPublisher", "LocalMachine"
$store.Open("ReadWrite"); $store.Add($cert); $store.Close()

Show-Displays "Before"
$setup = Start-Process "$Dir\virtual-display-setup.exe" "install", "-quiet" -Wait -PassThru -NoNewWindow
if ($setup.ExitCode) {
  Get-Content C:\Windows\INF\setupapi.dev.log -Tail 60
  throw "The setup failed"
}
Get-Service LionRemoteDisplay | Format-List Name, Status
pnputil /enum-devices /class Display

$server = Start-Process "$Dir\winvnc4.exe" "-SecurityTypes", "None", "-localhost", "-PortNumber", "5918",
  "-Log", "*:stderr:30" -PassThru -NoNewWindow -RedirectStandardError resize.log
Start-Sleep 5
python "$PSScriptRoot\resize.py" 127.0.0.1 5918 1280x720 1601x901 1111x777 800x600 1919x1079 1280x720 2560x1300 640x480 500x400
$result = $LASTEXITCODE
Start-Sleep 3
Get-Content resize.log
Show-Displays "After"
$server | Stop-Process

$setup = Start-Process "$Dir\virtual-display-setup.exe" "remove", "-quiet" -Wait -PassThru -NoNewWindow
if ($setup.ExitCode) { throw "Removing it failed" }
pnputil /enum-devices /class Display
if (Get-Service LionRemoteDisplay -ErrorAction SilentlyContinue) { throw "The service is still there" }
exit $result
