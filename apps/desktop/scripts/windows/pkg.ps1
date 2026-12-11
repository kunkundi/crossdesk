param(
  [Parameter(Mandatory = $true)]
  [string]$Version,
  [ValidateSet("x64", "x86")]
  [string]$Arch = "x64",
  [switch]$Portable,
  [string]$BuildRoot = (Join-Path $PSScriptRoot "..\..\..\..\build")
)

$ErrorActionPreference = "Stop"

function Normalize-AppVersion {
  param(
    [Parameter(Mandatory = $true)]
    [string]$InputVersion
  )

  $prefix = ""
  $body = $InputVersion

  if ($body.StartsWith("v")) {
    $prefix = "v"
    $body = $body.Substring(1)
  }

  if ($body -match '^([0-9]+(\.[0-9]+){1,3})-([0-9]{8})-([0-9]+)$') {
    return "${prefix}$($Matches[1])-$($Matches[4])-$($Matches[3])"
  }

  return $InputVersion
}

function Convert-To-WindowsVersion {
  param(
    [Parameter(Mandatory = $true)]
    [string]$InputVersion
  )

  $body = $InputVersion -replace '^v', ''
  $baseMatch = [regex]::Match($body, '^[0-9]+(?:\.[0-9]+){0,3}')
  if (!$baseMatch.Success) {
    return "0.0.0.0"
  }

  $parts = [System.Collections.Generic.List[int]]::new()
  foreach ($part in $baseMatch.Value.Split('.')) {
    $value = [int]$part
    if ($value -gt 65535) {
      $value = 0
    }
    $parts.Add($value)
  }
  while ($parts.Count -lt 4) {
    $parts.Add(0)
  }

  return ($parts -join '.')
}

$normalizedVersion = Normalize-AppVersion -InputVersion $Version
$windowsVersion = Convert-To-WindowsVersion -InputVersion $normalizedVersion
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$Arch = $Arch.ToLowerInvariant()
$releaseDir = (Resolve-Path -LiteralPath (Join-Path $BuildRoot "windows\$Arch\release")).Path

$application = Get-Item -LiteralPath (Join-Path $releaseDir "CrossDesk.exe")
if (($application.VersionInfo.FileDescription -eq "CrossDesk Portable") -ne $Portable.IsPresent) {
  throw "The CrossDesk build in $releaseDir does not match the requested package type."
}

# Check the application and runtime DLLs, not the NSIS bootstrap or the
# virtual display driver bundle (which deliberately contains both architectures).
$requiredFiles = @("CrossDesk.exe", "crossdesk_service.exe", "crossdesk_session_helper.exe",
    "crossdesk_privacy_cursor_helper.exe", "crossdesk_privacy_window.dll", "slint_cpp.dll", "wgc_plugin.dll")
if (!$Portable) {
  $requiredFiles += @("crossdesk_updater.exe", "crossdesk_unlock.dll", "crossdesk_install_files.exe")
}
$payload = @(foreach ($name in $requiredFiles) { Join-Path $releaseDir $name })
$payload += @(Get-ChildItem -LiteralPath $releaseDir -File -Filter "*.dll" |
    Where-Object { $_.Name -notin $requiredFiles } | ForEach-Object FullName)
$expectedMachine = if ($Arch -eq "x86") { 0x014c } else { 0x8664 }
foreach ($file in $payload) {
  $reader = [System.IO.BinaryReader]::new([System.IO.File]::OpenRead($file))
  try {
    $reader.BaseStream.Position = 0x3c
    $reader.BaseStream.Position = $reader.ReadInt32()
    if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne $expectedMachine) {
      throw "Expected a Windows $Arch binary: $file"
    }
  } finally {
    $reader.Dispose()
  }
}

$driverDir = Join-Path $releaseDir "usbmmidd_v2"
foreach ($file in "deviceinstaller.exe", "deviceinstaller64.exe", "Win32\usbmmIdd.dll", "x64\usbmmIdd.dll") {
  if (!(Test-Path -LiteralPath (Join-Path $driverDir $file) -PathType Leaf)) {
    throw "Missing virtual display driver file: $driverDir\$file"
  }
}

$mttvddDir = Join-Path $releaseDir "mttvdd"
foreach ($file in "MttVDD.inf", "MttVDD.cat", "MttVDD.dll") {
  if (!(Test-Path -LiteralPath (Join-Path $mttvddDir $file) -PathType Leaf)) {
    throw "Missing super screen display driver file: $mttvddDir\$file"
  }
}

$vbCable = Join-Path $releaseDir "VBCABLE_Driver_Pack46.zip"
if (!(Test-Path -LiteralPath $vbCable -PathType Leaf)) { throw "Missing VB-CABLE driver package: $vbCable" }

if ($Portable) {
  $payload += $driverDir
  $payload += $mttvddDir
  $payload += $vbCable
  $archive = Join-Path $scriptDir "crossdesk-win-$Arch-portable-$normalizedVersion.zip"
  $temporary = Join-Path $scriptDir ("portable-" + [guid]::NewGuid() + ".zip")
  try {
    Compress-Archive -LiteralPath $payload -DestinationPath $temporary
    Move-Item -LiteralPath $temporary -Destination $archive -Force
  } finally {
    if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary }
  }
  return
}

$repairScript = [System.IO.Path]::GetTempFileName()
Push-Location $scriptDir
try {
  # Pin the identity before extracting anything on the destination machine.
  $serviceBuild = & (Join-Path $releaseDir "crossdesk_service.exe") --build-id
  if ($LASTEXITCODE -ne 0 -or $serviceBuild -isnot [string] -or
      $serviceBuild -notmatch '^[a-zA-Z0-9._/: -]+$') {
    throw "The packaged service did not report a valid build identity for $Version."
  }
  $serviceVersion = Normalize-AppVersion -InputVersion ($serviceBuild.Split('/')[0])
  if ($serviceVersion.TrimStart('v') -ne $normalizedVersion.TrimStart('v')) {
    throw "The service version $serviceVersion differs from the package version $normalizedVersion."
  }
  $template = [System.IO.File]::ReadAllText((Join-Path $scriptDir "Repair-CrossDesk-Service.cmd.in"))
  $messages = [System.IO.File]::ReadAllText((Join-Path $scriptDir "repair_languages.cmd.in"))
  $script = $template.Replace('@REPAIR_MESSAGES@', $messages).Replace('@PACKAGE_BUILD_ID@', $serviceBuild) -replace '\r?\n', "`r`n"
  [System.IO.File]::WriteAllText($repairScript, $script, [System.Text.UTF8Encoding]::new($false))
  & makensis "/DVERSION=$normalizedVersion" "/DVERSION_NUMERIC=$windowsVersion" `
    "/DSERVICE_BUILD_ID=$serviceBuild" "/DREPAIR_SCRIPT=$repairScript" `
    "/DTARGET_ARCH=$Arch" "/DAPP_BUILD_DIR=$releaseDir" "nsis_script.nsi"
  if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
  }
} finally {
  Pop-Location
  Remove-Item -LiteralPath $repairScript -Force
}
