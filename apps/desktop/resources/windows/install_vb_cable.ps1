# CrossDesk supplies $archive as a literal path to the unmodified VB-Audio ZIP.
$ErrorActionPreference = 'Stop'
$env:PSModulePath = Join-Path $PSHOME 'Modules'
$mutex = [Threading.Mutex]::new($false, 'Global\CrossDesk-VB-CABLE-Setup')
try {
    try { $locked = $mutex.WaitOne(90000) }
    catch [Threading.AbandonedMutexException] { $locked = $true }
    if (!$locked) { exit 1618 }

    function Find-Cable {
        Get-CimInstance Win32_PnPEntity -Filter "Service='VBAudioVACMME' AND Present=TRUE"
    }
    $view = if ([Environment]::Is64BitOperatingSystem) { 'Registry64' } else { 'Registry32' }
    $machine = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', $view)
    $key = $machine.CreateSubKey('SOFTWARE\CrossDesk')
    # A volatile key survives app restarts and disappears on the next Windows boot.
    function Require-Restart {
        $marker = $key.CreateSubKey('VbCablePendingRestart', 'ReadWriteSubTree', 'Volatile')
        $marker.SetValue('Required', 1, 'DWord')
        $marker.Dispose()
    }
    $restart = $key.OpenSubKey('VbCablePendingRestart')
    if ($restart) {
        $required = $restart.GetValue('Required')
        $restart.Dispose()
        if ($key.GetValue('VbCableReinstallRequested')) { exit 3017 }
        # Earlier builds marked even successful installs. Reuse the present driver.
        if (!$required -and (Find-Cable)) { exit 0 }
        exit 3010
    }
    if (Find-Cable) { exit 0 }

    # A removed device may leave its kernel driver loaded until Windows restarts.
    $driver = Get-CimInstance Win32_SystemDriver -Filter "Name='VBAudioVACMME'"
    $renames = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager').PendingFileRenameOperations
    function Read-LastEvent($filter) {
        $query = [System.Diagnostics.Eventing.Reader.EventLogQuery]::new(
            'Microsoft-Windows-Kernel-PnP/Configuration', 'LogName', $filter)
        $query.ReverseDirection = $true
        $reader = [System.Diagnostics.Eventing.Reader.EventLogReader]::new($query)
        try { return $reader.ReadEvent() } finally { $reader.Dispose() }
    }
    # Device removal can drop the PnP node before the kernel unloads the driver.
    # A boot after the matching removal already fulfills the reinstall guard.
    $cleanBoot = $false
    $lastChange = 0
    try {
        $install = Read-LastEvent "*[System[EventID=400] and EventData[Data[@Name='MatchingDeviceId']='VBAudioVACWDM']]"
        if ($install) {
            $lastChange = $install.TimeCreated.ToUniversalTime().Ticks
            $instance = ([xml]$install.ToXml()).Event.EventData.Data |
                Where-Object Name -eq DeviceInstanceId | Select-Object -ExpandProperty '#text'
            if ($instance -match '^ROOT\\MEDIA\\[0-9A-F]+$') {
                $remove = Read-LastEvent "*[System[EventID=420] and EventData[Data[@Name='DeviceInstanceId']='$instance']]"
                if ($remove -and $remove.TimeCreated -ge $install.TimeCreated) {
                    $lastChange = $remove.TimeCreated.ToUniversalTime().Ticks
                    $cleanBoot = $remove.TimeCreated -lt (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
                }
            }
        }
    } catch { $lastChange = [Math]::Max([long]1, [long]$lastChange) }
    finally {
        if ($install) { $install.Dispose() }
        if ($remove) { $remove.Dispose() }
    }
    $requested = [long]$key.GetValue('VbCableReinstallRequested', 0)
    if ($driver.State -eq 'Running' -or ($renames -match 'vbaudio_cable|vbmmecable') -or
        (!$cleanBoot -and ($lastChange -gt $requested -or ($driver -and !$requested)))) {
        $key.SetValue('VbCableReinstallRequested', [DateTime]::UtcNow.Ticks, 'QWord')
        Require-Restart
        exit 3017
    }

    # Use an administrator-owned directory even for portable copies in Downloads.
    # Hash and extract the same private copy before running any vendor code.
    $parent = [Environment]::GetFolderPath('ProgramFiles')
    $stage = Join-Path $parent ('CrossDesk-VBCABLE-' + [guid]::NewGuid())
    $null = New-Item -ItemType Directory -Path $stage
    $zip = Join-Path $stage 'VB-CABLE.zip'
    [IO.File]::Copy($archive, $zip)
    if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne
        'BC44E8974191A5A2427D6C979E2DAB08DBB09925F3F435DFA2F0BA3E45B6EB90') { exit 13 }

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $stage)
    $exe = if ([Environment]::Is64BitOperatingSystem) { 'VBCABLE_Setup_x64.exe' } else { 'VBCABLE_Setup.exe' }
    $key.DeleteValue('VbCableReinstallRequested', $false)
    $setup = Start-Process -FilePath (Join-Path $stage $exe) -ArgumentList '-i','-h' -WorkingDirectory $stage -PassThru -Wait
    if ($setup.ExitCode -eq 3010) { Require-Restart; exit 3010 }
    if ($setup.ExitCode -ne 0) { exit 1603 }
    for ($i = 0; $i -lt 20; $i++) {
        if (Find-Cable) { exit 0 }
        Start-Sleep -Milliseconds 250
    }
    exit 1603
} catch {
    Write-Error -ErrorAction Continue $_
    exit 1603
} finally {
    if ($stage) { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }
    if ($locked) { $mutex.ReleaseMutex() }
    $mutex.Dispose()
}
