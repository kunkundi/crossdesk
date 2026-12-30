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

$driverDir = Join-Path $releaseDir "vdd"
# VirtualDrivers/Virtual-Display-Driver 26.12.3 and 24.12.24 (Windows 10).
# Preserve the exact signed INF, catalog and UMDF binary for each Windows architecture.
$driverHashes = @{
  "ARM64\MttVDD.cat" = "eb0b345b0c068b491fb2ee9fbd818db05f4e01889a228028e820834b507bd734"
  "ARM64\MttVDD.dll" = "b544a546faaef6d70be0fa4312d5034a858e538e5b0260fda3400167883ff22c"
  "ARM64\MttVDD.inf" = "ffa14f3356037dacd8936158515f3fc8d1679aba6e39c196c9460cd55e7cc46b"
  "x64\MttVDD.cat" = "ee3501e3120210e16cf198b57cac55b23f4ad41a58f597199d99c47d6a5f5ac8"
  "x64\MttVDD.dll" = "b0e39e6ea01171f1dca7b047d09100400f40883ce6a4fe1b37eb80ac095d7828"
  "x64\MttVDD.inf" = "2cb2bbf71a3174bc37e5e12be245eb8b767b6b3aac0ab2b36da55ccc61f943b9"
  "win10\ARM64\MttVDD.cat" = "11806015a226be96e26d827bf46261fdb3bfdd8c08721c197b2ad2904efcb791"
  "win10\ARM64\MttVDD.dll" = "01188e8c4a605fcb0dd796d69581acf7491b7be506b06a5456bb86d230a24ca6"
  "win10\ARM64\MttVDD.inf" = "77c5a9a999d14a7283a77d3d891c355266559a81ae627949f3aa09898ae7712f"
  "win10\x64\MttVDD.cat" = "08a0093fc9b2e32b287a6f8a77ca4de0a31830d29fc33d2b13a918dc859468f6"
  "win10\x64\MttVDD.dll" = "c9ca837f57a98fbd43bc416a7f535a95843626e7759eaf85cf0cd7ce334dbb05"
  "win10\x64\MttVDD.inf" = "550d211fe481e74dfe3f9d724ed78be48b3a9113405965d683d9373e8d672f5d"
}
foreach ($file in $driverHashes.Keys) {
  $path = Join-Path $driverDir $file
  if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $driverHashes[$file]) {
    throw "Unexpected Virtual Display Driver file: $path"
  }
}
if (!(Test-Path -LiteralPath (Join-Path $driverDir "LICENSE.txt") -PathType Leaf)) {
  throw "Missing Virtual Display Driver license"
}

$vbCable = Join-Path $releaseDir "VBCABLE_Driver_Pack46.zip"
if (!(Test-Path -LiteralPath $vbCable -PathType Leaf)) { throw "Missing VB-CABLE driver package: $vbCable" }

if ($Portable) {
  $payload += $driverDir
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
