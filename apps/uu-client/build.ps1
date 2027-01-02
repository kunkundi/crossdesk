param(
    [string]$PayloadPath = "",
    [string]$RootCertPath = "",
    [string]$OutputPath = ""
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($PayloadPath)) { $PayloadPath = Join-Path $here 'payload.zip' }
if ([string]::IsNullOrWhiteSpace($RootCertPath)) {
    $candidate = Join-Path $here 'root.cer'
    if (Test-Path -LiteralPath $candidate) { $RootCertPath = $candidate }
}
if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $outDir = Join-Path $here 'dist'
    if (!(Test-Path -LiteralPath $outDir)) { New-Item -ItemType Directory -Path $outDir | Out-Null }
    $OutputPath = Join-Path $outDir 'CrossDeskUU.exe'
} else {
    $outDir = Split-Path -Parent $OutputPath
    if ($outDir -and !(Test-Path -LiteralPath $outDir)) { New-Item -ItemType Directory -Path $outDir | Out-Null }
}

if (!(Test-Path -LiteralPath $PayloadPath)) {
    throw "Missing payload.zip. Put the CrossDesk official Windows engine archive at '$PayloadPath' or pass -PayloadPath."
}
$PayloadPath = (Resolve-Path -LiteralPath $PayloadPath).Path
if ($RootCertPath) {
    if (!(Test-Path -LiteralPath $RootCertPath)) { throw "Root certificate not found: $RootCertPath" }
    $RootCertPath = (Resolve-Path -LiteralPath $RootCertPath).Path
}

$candidates = @(
    'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe',
    'C:\Windows\Microsoft.NET\Framework\v4.0.30319\csc.exe'
)
$csc = $null
foreach ($c in $candidates) { if (Test-Path -LiteralPath $c) { $csc = $c; break } }
if (!$csc) { throw 'csc.exe (.NET Framework 4.x) not found. Install .NET Framework 4.x on Windows.' }
$fxDir = Split-Path -Parent $csc
$wpfDir = Join-Path $fxDir 'WPF'

$sources = @('Program.cs','Engine.cs','EngineUi.cs','MainForm.cs','MainForm.Paint.cs','SwitchBackPill.cs')
foreach ($s in $sources) {
    if (!(Test-Path -LiteralPath (Join-Path $here $s))) { throw "Missing source file: $s" }
}

$cscArgs = @(
    '/nologo', '/target:winexe', '/platform:x64', '/optimize+',
    "/out:$OutputPath",
    '/r:System.dll', '/r:System.Core.dll', '/r:System.Windows.Forms.dll', '/r:System.Drawing.dll',
    '/r:System.IO.Compression.dll', '/r:System.IO.Compression.FileSystem.dll',
    "/r:$wpfDir\UIAutomationClient.dll", "/r:$wpfDir\UIAutomationTypes.dll", "/r:$wpfDir\WindowsBase.dll",
    "/resource:$PayloadPath,payload.zip",
    "/win32icon:$(Join-Path $here 'app.ico')",
    "/win32manifest:$(Join-Path $here 'app.manifest')"
)
if ($RootCertPath) { $cscArgs += "/resource:$RootCertPath,root.cer" }
foreach ($s in $sources) { $cscArgs += (Join-Path $here $s) }

Push-Location $here
try {
    & $csc @cscArgs
    if ($LASTEXITCODE -ne 0) { throw "csc.exe failed with exit code $LASTEXITCODE" }
} finally {
    Pop-Location
}
$fi = Get-Item -LiteralPath $OutputPath
$hash = (Get-FileHash -LiteralPath $OutputPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Output "Built: $($fi.FullName)"
Write-Output "Size:  $($fi.Length) bytes"
Write-Output "SHA256: $hash"