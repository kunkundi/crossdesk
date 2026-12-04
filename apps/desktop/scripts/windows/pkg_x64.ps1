param(
  [Parameter(Mandatory = $true)]
  [string]$Version
)

& (Join-Path $PSScriptRoot "pkg.ps1") -Version $Version -Arch x64
exit $LASTEXITCODE
