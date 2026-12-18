; Set search path
!addincludedir "${__FILEDIR__}"
!addplugindir /x86-unicode "${__FILEDIR__}"
!define /ifndef TARGET_ARCH x64
!define /ifndef APP_BUILD_DIR "..\..\..\..\build\windows\${TARGET_ARCH}\release"
!ifndef SERVICE_BUILD_ID
    !error "Package the installer with pkg.ps1 to supply the expected service build."
!endif

Unicode true

; Installer initial constants
!define PRODUCT_NAME "CrossDesk"
!define PRODUCT_VERSION "${VERSION}"
!define PRODUCT_VERSION_NUMERIC "${VERSION_NUMERIC}"
!define PRODUCT_PUBLISHER "CrossDesk"
!define PRODUCT_WEB_SITE "https://www.crossdesk.cn/"
!define APP_NAME "CrossDesk"
!define UNINSTALL_REG_KEY "CrossDesk"
!define UNLOCK_CLSID "{FBEC31A3-7425-4EB0-9A95-C0F61B79CF3A}"
!define UNLOCK_PROVIDER "Software\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\${UNLOCK_CLSID}"
!define UNLOCK_COM "Software\Classes\CLSID\${UNLOCK_CLSID}"
!define UNLOCK_DLL "$SYSDIR\crossdesk_unlock.dll"
!define PRODUCT_SERVICE_NAME "CrossDeskService"
!define REPAIR_FILENAME "Repair-CrossDesk-Service.cmd"
Var DriverName

; Installer icon path
!define MUI_ICON "${__FILEDIR__}\..\..\resources\windows\crossdesk.ico"

; Compression settings
SetCompressor /FINAL lzma

; Request admin privileges (needed to write HKLM)
RequestExecutionLevel admin

; ------ MUI Modern UI Definition ------
!include "MUI2.nsh"
!include "nsDialogs.nsh"
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TITLE_3LINES
!define MUI_WELCOMEPAGE_TEXT "$(WelcomeDrivers)"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES

; Add run-after-install option
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_TITLE_3LINES
!define MUI_FINISHPAGE_RUN_FUNCTION LaunchApp
!define MUI_FINISHPAGE_NOREBOOTSUPPORT

!insertmacro MUI_PAGE_FINISH
UninstPage custom un.DataPage un.LeaveDataPage
!insertmacro MUI_UNPAGE_INSTFILES
!include "installer_languages.nsh"
; ------ End of MUI Definition ------

; Include LogicLib for process handling
!include "LogicLib.nsh"
!include "WinVer.nsh"
!include "x64.nsh"
!include "FileFunc.nsh"
Var UpdateMode
Var CreateDesktopShortcut
Var DriverSetupResult
Var UnlockSetupResult
Var UnattendedBeforeInstall
Var ServiceWasRunning
Var ServiceFailure
Var InstallFailureCode
Var PurgeCheckbox
Var PurgeLocalData

; NSIS matches the UI language before .onInit. The primary language alone
; cannot distinguish Hong Kong and Macao from other Chinese variants.
!macro SelectChineseVariant
    ${If} $LANGUAGE = ${LANG_SIMPCHINESE}
    ${OrIf} $LANGUAGE = ${LANG_TRADCHINESE}
        System::Call 'kernel32::GetUserDefaultUILanguage() i .r0'
        ${If} $0 = 0x0c04 ; zh-HK
        ${OrIf} $0 = 0x1404 ; zh-MO
        ${OrIf} $0 = ${LANG_TRADCHINESE}
            StrCpy $LANGUAGE ${LANG_TRADCHINESE}
        ${Else}
            StrCpy $LANGUAGE ${LANG_SIMPCHINESE}
        ${EndIf}
    ${EndIf}
!macroend

Function un.onInit
    !insertmacro SelectChineseVariant
FunctionEnd

Function .onInit
    !insertmacro SelectChineseVariant
    StrCpy $InstallFailureCode 1
    ${IfNot} ${AtLeastWin10}
        MessageBox MB_ICONSTOP|MB_OK "$(WindowsVersion)" /SD IDOK
        SetErrorLevel 1
        Abort
    ${EndIf}
    !if "${TARGET_ARCH}" == "x64"
        ${IfNot} ${RunningX64}
            MessageBox MB_ICONSTOP|MB_OK "$(UseX86)" /SD IDOK
            SetErrorLevel 1
            Abort
        ${EndIf}
    !endif
    ${GetParameters} $0
    ClearErrors
    ${GetOptions} $0 "/CROSSDESK_UPDATE" $1
    StrCpy $UpdateMode 0
    ${IfNot} ${Errors}
        StrCpy $UpdateMode 1
    ${EndIf}
FunctionEnd

Name "${PRODUCT_NAME} ${PRODUCT_VERSION}"
OutFile "crossdesk-win-${TARGET_ARCH}-${PRODUCT_VERSION}.exe"
VIProductVersion "${PRODUCT_VERSION_NUMERIC}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "CompanyName" "CrossDesk"
VIAddVersionKey /LANG=${LANG_ENGLISH} "FileDescription" "CrossDesk Installer"
VIAddVersionKey /LANG=${LANG_ENGLISH} "FileVersion" "${PRODUCT_VERSION}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "LegalCopyright" "Copyright (C) CrossDesk contributors"
VIAddVersionKey /LANG=${LANG_ENGLISH} "OriginalFilename" "crossdesk-win-${TARGET_ARCH}-${PRODUCT_VERSION}.exe"
VIAddVersionKey /LANG=${LANG_ENGLISH} "ProductName" "${PRODUCT_NAME}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "ProductVersion" "${PRODUCT_VERSION}"
!if "${TARGET_ARCH}" == "x64"
    InstallDir "$PROGRAMFILES64\CrossDesk"
!else
    InstallDir "$PROGRAMFILES\CrossDesk"
!endif
InstallDirRegKey HKCU "Software\${PRODUCT_NAME}" "InstallDir"
ShowInstDetails show

; Keep a single installer or uninstaller in the file replacement and service
; registration steps. Windows releases this handle when the process exits.
!macro LockInstallation
    System::Call 'kernel32::CreateMutexW(p 0, i 0, w "Global\CrossDeskInstaller") p .r0 ?e'
    Pop $1
    ${If} $0 = 0
    ${OrIf} $1 = 183
        MessageBox MB_ICONSTOP|MB_OK "$(InstallFilesFailed)" /SD IDOK
        StrCpy $InstallFailureCode 43
        SetErrorLevel 43
        Abort
    ${EndIf}
!macroend

Section "MainSection"
    !insertmacro LockInstallation
    ; The updater has already coordinated shutdown. Never kill unrelated
    ; instances by name during an unattended upgrade.
    ${If} $UpdateMode = 1
        Goto installApp
    ${EndIf}
    ; Check if CrossDesk is running
    StrCpy $1 "CrossDesk.exe"
    
    nsProcess::_FindProcess "$1"
    Pop $R0
    ${If} $R0 = 0  ;
        MessageBox MB_ICONQUESTION|MB_YESNO "$(CloseToInstall)" IDYES closeApp IDNO cancelInstall
    ${Else}
        Goto installApp
    ${EndIf}

closeApp:
    nsProcess::_KillProcess "$1"
    Pop $R0
    Sleep 500
    Goto installApp

cancelInstall:
    SetDetailsPrint both
    MessageBox MB_ICONEXCLAMATION|MB_OK "$(MUI_TEXT_ABORT_TITLE)"
    Abort

installApp:
    ; Manual upgrades lack /CROSSDESK_UPDATE. Check before replacing the executable.
    StrCpy $CreateDesktopShortcut 0
    ${If} $UpdateMode = 0
    ${AndIfNot} ${FileExists} "$INSTDIR\CrossDesk.exe"
        StrCpy $CreateDesktopShortcut 1
    ${EndIf}

    ; Finish extraction in NSIS private storage before modifying the installation.
    InitPluginsDir
    SetOutPath "$PLUGINSDIR"
    SetOverwrite on
    AllowSkipFiles off
    File "${APP_BUILD_DIR}\crossdesk_install_files.exe"
    SetOutPath "$PLUGINSDIR\payload"
    File /oname=CrossDesk.exe "${APP_BUILD_DIR}\crossdesk.exe"
    File "${APP_BUILD_DIR}\slint_cpp.dll"
    File "${APP_BUILD_DIR}\crossdesk_updater.exe"
    File "${APP_BUILD_DIR}\crossdesk_service.exe"
    File "${APP_BUILD_DIR}\crossdesk_session_helper.exe"
    File "/oname=${REPAIR_FILENAME}" "${REPAIR_SCRIPT}"
    File "${APP_BUILD_DIR}\crossdesk_privacy_cursor_helper.exe"
    File "${APP_BUILD_DIR}\crossdesk_privacy_window.dll"
    File /x crossdesk_unlock.dll /x crossdesk_privacy_window.dll /x slint_cpp.dll "${APP_BUILD_DIR}\*.dll"
    File /r "${APP_BUILD_DIR}\usbmmidd_v2"
    File "${APP_BUILD_DIR}\VBCABLE_Driver_Pack46.zip"
    ClearErrors
    WriteUninstaller "$PLUGINSDIR\payload\uninstall.exe"
    IfErrors install_files_failed
    AllowSkipFiles on

    ${If} ${RunningX64}
        SetRegView 64
    ${EndIf}
    ReadRegDWORD $UnattendedBeforeInstall HKLM "Software\CrossDesk\Unattended" "Enabled"
    SetRegView 32
    ${If} $UpdateMode = 0
        Call RememberRunningService
    ${EndIf}
    Call StopInstalledService

    SetOutPath "$PLUGINSDIR"
    ClearErrors
    CreateDirectory "$INSTDIR"
    IfErrors install_files_failed
    nsExec::ExecToLog '"$PLUGINSDIR\crossdesk_install_files.exe" "$INSTDIR\."'
    Pop $0
    StrCmp $0 "0" files_installed
    StrCmp $0 "43" install_files_failed
    ; A launch failure is safe. An unexpected exit during replacement is not.
    StrCmp $0 "error" install_files_failed restore_failed
install_files_failed:
    StrCpy $InstallFailureCode 43
    ; The in-app updater handles its own service restart. Manual installs
    ; restore only a service they found running, and only after a safe failure.
    ${If} $ServiceWasRunning = 1
        nsExec::ExecToLog '"$SYSDIR\sc.exe" start ${PRODUCT_SERVICE_NAME}'
        Pop $0
    ${EndIf}
    MessageBox MB_ICONSTOP|MB_OK "$(InstallFilesFailed)$\r$\n$INSTDIR" /SD IDOK
    SetErrorLevel $InstallFailureCode
    Abort
restore_failed:
    StrCpy $InstallFailureCode 44
    MessageBox MB_ICONSTOP|MB_OK "$(RestoreFilesFailed)$\r$\n$INSTDIR" /SD IDOK
    SetErrorLevel $InstallFailureCode
    Abort

files_installed:
    SetOutPath "$INSTDIR"
    ; Publish the repair entry before service registration or verification can fail.
    SetShellVarContext all
    !insertmacro RemoveRepairShortcuts
    CreateShortCut "$SMPROGRAMS\$(RepairShortcut).lnk" "$INSTDIR\${REPAIR_FILENAME}" "" "$INSTDIR\CrossDesk.exe"
    SetShellVarContext current

    ; LogonUI loads this DLL as SYSTEM. Always use the native, protected
    ; system directory even when the user chooses a custom application folder.
    StrCpy $UnlockSetupResult 0
    !if "${TARGET_ARCH}" == "x64"
        SetRegView 64
        ${DisableX64FSRedirection}
    !else
        ${IfNot} ${RunningX64}
    !endif
        Call InstallUnlockComponent
    !if "${TARGET_ARCH}" == "x64"
        ${EnableX64FSRedirection}
        SetRegView 32
    !else
        ${EndIf}
    !endif

    Call PrepareBundledDrivers
    !if "${TARGET_ARCH}" == "x64"
        Call RegisterVirtualCameraSource
    !endif
    Call RegisterInstalledService

    ; Import the previous user's startup preference after installing service
    ; binaries. The migration CLI also runs during a silent updater install.
    ClearErrors
    ExecWait '"$INSTDIR\CrossDesk.exe" --autostart-migrate' $0
    ${If} ${Errors}
    ${OrIf} $0 != 0
        DetailPrint "$(RetryAutostart)"
        IfSilent +2
        MessageBox MB_ICONEXCLAMATION|MB_OK "$(RetryAutostart)"
    ${EndIf}

    ; Write uninstall information
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${UNINSTALL_REG_KEY}" "DisplayName" "${PRODUCT_NAME}"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${UNINSTALL_REG_KEY}" "UninstallString" "$INSTDIR\uninstall.exe"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${UNINSTALL_REG_KEY}" "DisplayVersion" "${PRODUCT_VERSION}"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${UNINSTALL_REG_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${UNINSTALL_REG_KEY}" "Publisher" "${PRODUCT_PUBLISHER}"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${UNINSTALL_REG_KEY}" "URLInfoAbout" "${PRODUCT_WEB_SITE}"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${UNINSTALL_REG_KEY}" "DisplayIcon" "$INSTDIR\CrossDesk.exe"
    WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${UNINSTALL_REG_KEY}" "NoModify" 1
    WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${UNINSTALL_REG_KEY}" "NoRepair" 1
    WriteRegStr HKCU "Software\${PRODUCT_NAME}" "InstallDir" "$INSTDIR"
    Call VerifyUnattendedUpgrade
    ; Report the optional component only after the service and uninstall entry
    ; are in place. Keep the existing silent driver result precedence.
    ${If} $UnlockSetupResult = 3010
        ${If} $DriverSetupResult = 0
            StrCpy $DriverSetupResult 3010
        ${EndIf}
        DetailPrint "$(UnlockPending)"
        MessageBox MB_ICONINFORMATION|MB_OK "$(UnlockPending)" /SD IDOK
    ${ElseIf} $UnlockSetupResult != 0
        StrCpy $DriverSetupResult 1603
        DetailPrint "$(UnlockFailed)"
        MessageBox MB_ICONEXCLAMATION|MB_OK "$(UnlockFailed)" /SD IDOK
    ${EndIf}
SectionEnd

Section -AdditionalIcons
    ${If} $CreateDesktopShortcut = 1
        CreateShortCut "$DESKTOP\${PRODUCT_NAME}.lnk" "$INSTDIR\CrossDesk.exe" "" "$INSTDIR\CrossDesk.exe"
    ${EndIf}

    ; Start menu shortcut
    CreateShortCut "$SMPROGRAMS\${PRODUCT_NAME}.lnk" "$INSTDIR\CrossDesk.exe" "" "$INSTDIR\CrossDesk.exe"
SectionEnd

Section "Uninstall"
    !insertmacro LockInstallation
    ; Check if CrossDesk is running
    StrCpy $1 "CrossDesk.exe"
    
    nsProcess::_FindProcess "$1"
    Pop $R0
    ${If} $R0 = 0
        MessageBox MB_ICONQUESTION|MB_YESNO "$(CloseToUninstall)" IDYES closeApp IDNO cancelUninstall
    ${Else}
        Goto uninstallApp
    ${EndIf}

closeApp:
    nsProcess::_KillProcess "$1"
    Pop $R0
    Sleep 500
    Goto uninstallApp

cancelUninstall:
    SetDetailsPrint both
    MessageBox MB_ICONEXCLAMATION|MB_OK "$(MUI_UNTEXT_ABORT_TITLE)"
    Abort

uninstallApp:
    ; A damaged installation may not be able to load the GUI's Slint DLL.
    nsExec::ExecToLog '"$INSTDIR\crossdesk_service.exe" --autostart-uninstall'
    Pop $0
    ${If} $0 S!= "0"
        MessageBox MB_ICONEXCLAMATION|MB_OK "$(RemoveAutostartFailed)" /SD IDOK
    ${EndIf}

    ; LogonUI loads this DLL as SYSTEM. Always use the native, protected
    ; system directory even when the user chooses a custom application folder.
    !if "${TARGET_ARCH}" == "x64"
        SetRegView 64
        ${DisableX64FSRedirection}
    !else
        ${IfNot} ${RunningX64}
    !endif
        DeleteRegKey HKLM "${UNLOCK_PROVIDER}"
        DeleteRegKey HKLM "${UNLOCK_COM}"
        ; Cancel the source of a queued replacement before removing the DLL.
        Delete "${UNLOCK_DLL}.pending"
        Delete /REBOOTOK "${UNLOCK_DLL}"
    !if "${TARGET_ARCH}" == "x64"
        ${EnableX64FSRedirection}
        SetRegView 32
    !else
        ${EndIf}
    !endif

    Call un.UnregisterInstalledService
    ${If} $PurgeLocalData == ${BST_CHECKED}
        nsExec::ExecToLog '"$INSTDIR\crossdesk_service.exe" --purge-local-data'
        Pop $0
        ${If} $0 S!= "0"
            MessageBox MB_ICONSTOP|MB_OK "$(PurgeFailed)" /SD IDOK
            SetErrorLevel 1
            Quit
        ${EndIf}
    ${EndIf}
    Call un.RemoveUsbmmiddDriver
    !if "${TARGET_ARCH}" == "x64"
        Call un.UnregisterVirtualCameraSource
    !endif

    ; Delete main executable and uninstaller
    Delete "$INSTDIR\CrossDesk.exe"
    Delete "$INSTDIR\crossdesk_updater.exe"
    Delete "$INSTDIR\crossdesk_service.exe"
    Delete "$INSTDIR\crossdesk_session_helper.exe"
    Delete "$INSTDIR\crossdesk_privacy_cursor_helper.exe"
    Delete "$INSTDIR\crossdesk_privacy_window.dll"
    Delete "$INSTDIR\uninstall.exe"

    ; Leave the install directory before removing it
    SetOutPath "$TEMP"

    ; Recursively delete installation directory
    RMDir /r "$INSTDIR"

    ; Delete desktop and start menu shortcuts
    Delete "$DESKTOP\${PRODUCT_NAME}.lnk"
    Delete "$SMPROGRAMS\${PRODUCT_NAME}.lnk"
    SetShellVarContext all
    !insertmacro RemoveRepairShortcuts
    SetShellVarContext current

    ; Delete registry uninstall entry
    DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${UNINSTALL_REG_KEY}"

    ; Delete remembered install dir
    DeleteRegKey HKCU "Software\${PRODUCT_NAME}"
SectionEnd

; ------ Functions ------
Function RegisterVirtualCameraSource
    ReadRegStr $0 HKLM "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion" "CurrentBuildNumber"
    ${If} $0 >= 22000
        ${If} ${FileExists} "$INSTDIR\crossdesk_vcam_dshow.dll"
            nsExec::ExecToLog '"$SYSDIR\regsvr32.exe" /u /s "$INSTDIR\crossdesk_vcam_dshow.dll"'
            Pop $0
        ${EndIf}
        ${If} ${FileExists} "$INSTDIR\crossdesk_vcam_source.dll"
            nsExec::ExecToLog '"$SYSDIR\regsvr32.exe" /s "$INSTDIR\crossdesk_vcam_source.dll"'
            Pop $0
        ${EndIf}
    ${Else}
        ${If} ${FileExists} "$INSTDIR\crossdesk_vcam_source.dll"
            nsExec::ExecToLog '"$SYSDIR\regsvr32.exe" /u /s "$INSTDIR\crossdesk_vcam_source.dll"'
            Pop $0
        ${EndIf}
        ${If} ${FileExists} "$INSTDIR\crossdesk_vcam_dshow.dll"
            nsExec::ExecToLog '"$SYSDIR\regsvr32.exe" /s "$INSTDIR\crossdesk_vcam_dshow.dll"'
            Pop $0
        ${EndIf}
    ${EndIf}
FunctionEnd

Function un.UnregisterVirtualCameraSource
    ReadRegStr $0 HKLM "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion" "CurrentBuildNumber"
    ${If} $0 >= 22000
        ${If} ${FileExists} "$INSTDIR\crossdesk_vcam_source.dll"
            nsExec::ExecToLog '"$SYSDIR\regsvr32.exe" /u /s "$INSTDIR\crossdesk_vcam_source.dll"'
            Pop $0
        ${EndIf}
    ${EndIf}
    ${If} ${FileExists} "$INSTDIR\crossdesk_vcam_dshow.dll"
        nsExec::ExecToLog '"$SYSDIR\regsvr32.exe" /u /s "$INSTDIR\crossdesk_vcam_dshow.dll"'
        Pop $0
    ${EndIf}
FunctionEnd

Function InstallUnlockComponent
    ; Never extract over a loaded DLL. Keep both the temporary file and any
    ; delayed replacement in the native system directory, outside $INSTDIR.
    StrCpy $UnlockSetupResult 1603
    ClearErrors
    GetTempFileName $0 "$SYSDIR"
    IfErrors done
    SetOverwrite try
    File "/oname=$0" "${APP_BUILD_DIR}\crossdesk_unlock.dll"
    SetOverwrite lastused
    IfErrors cleanup

    ; A second install before restart supersedes the previous pending file.
    ; REPLACE_EXISTING | WRITE_THROUGH, on the same volume.
    System::Call 'kernel32::MoveFileExW(w r0, w "${UNLOCK_DLL}.pending", i 9) i .r1 ?e'
    Pop $2
    ${If} $1 = 0
        DetailPrint "crossdesk_unlock.dll (stage, Win32 $2)"
        Goto cleanup
    ${EndIf}
    StrCpy $0 "${UNLOCK_DLL}.pending"
    System::Call 'kernel32::MoveFileExW(w r0, w "${UNLOCK_DLL}", i 9) i .r1 ?e'
    Pop $2
    ${If} $1 != 0
        ClearErrors
        WriteRegStr HKLM "${UNLOCK_COM}\InprocServer32" "" "${UNLOCK_DLL}"
        WriteRegStr HKLM "${UNLOCK_COM}\InprocServer32" "ThreadingModel" "Apartment"
        WriteRegStr HKLM "${UNLOCK_PROVIDER}" "" "CrossDesk"
        IfErrors done
        StrCpy $UnlockSetupResult 0
        Return
    ${EndIf}

    DetailPrint "crossdesk_unlock.dll (replace, Win32 $2)"
    ; A mapped image can report ACCESS_DENIED on rename. Check for a real
    ; sharing conflict without writing, truncating or changing permissions.
    ${If} $2 = 5
        System::Call 'kernel32::CreateFileW(w "${UNLOCK_DLL}", i 0x40000000, i 7, p 0, i 3, i 0x200000, p 0) p .r1 ?e'
        Pop $2
        ${If} $1 != -1
            System::Call 'kernel32::CloseHandle(p r1)'
            Goto cleanup
        ${EndIf}
    ${EndIf}
    ${If} $2 != 32
    ${AndIf} $2 != 33
    ${AndIf} $2 != 1224
        Goto cleanup
    ${EndIf}
    ; Only defer an existing installation. Never register a file that setup
    ; could not replace. Preserve the current registration until restart.
    ReadRegStr $3 HKLM "${UNLOCK_COM}\InprocServer32" ""
    StrCmp $3 "${UNLOCK_DLL}" 0 cleanup
    ; REPLACE_EXISTING | DELAY_UNTIL_REBOOT
    System::Call 'kernel32::MoveFileExW(w r0, w "${UNLOCK_DLL}", i 5) i .r1 ?e'
    Pop $2
    ${If} $1 != 0
        StrCpy $UnlockSetupResult 3010
        Return
    ${EndIf}
    DetailPrint "crossdesk_unlock.dll (defer, Win32 $2)"
cleanup:
    Delete "$0"
done:
    ClearErrors
FunctionEnd

!macro PrepareDriver name argument
    StrCpy $DriverName "${name}"
    DetailPrint "$(PrepareDriver)"
    ClearErrors
    ExecWait '"$INSTDIR\CrossDesk.exe" ${argument}' $0
    ${If} ${Errors}
        StrCpy $0 1603
    ${EndIf}
    ${If} $0 = 3010
        DetailPrint "$(DriverPending)"
        ${If} $DriverSetupResult = 0
            StrCpy $DriverSetupResult 3010
        ${EndIf}
    ${ElseIf} $0 = 3017
        ${If} $DriverSetupResult != 1603
            StrCpy $DriverSetupResult 3017
        ${EndIf}
        DetailPrint "$(DriverDeferred)"
    ${ElseIf} $0 != 0
        StrCpy $DriverSetupResult 1603
        DetailPrint "$(DriverFailed)"
        MessageBox MB_ICONEXCLAMATION|MB_OK "$(DriverFailed)$\r$\n$(DriverRetry)" /SD IDOK
    ${Else}
        DetailPrint "$(DriverInstalled)"
    ${EndIf}
!macroend

Function PrepareBundledDrivers
    StrCpy $DriverSetupResult 0
    !insertmacro PrepareDriver "Amyuni usbmmidd" "--install-display-driver"
    !insertmacro PrepareDriver "VB-CABLE" "--install-audio-driver"
FunctionEnd

Function .onInstSuccess
    ; Released CrossDesk updaters require zero after a successful app upgrade.
    ${If} $UpdateMode = 0
        IfSilent 0 +2
        SetErrorLevel $DriverSetupResult
    ${EndIf}
FunctionEnd

Function un.DataPage
    !insertmacro MUI_HEADER_TEXT "$(^UninstallCaption)" "$(KeepData)"
    nsDialogs::Create 1018
    Pop $0
    ${If} $0 == error
        Abort
    ${EndIf}
    nsDialogs::SetRTL $(^RTL)
    ${NSD_CreateCheckbox} 0 4u 100% 18u "$(PurgeData)"
    Pop $PurgeCheckbox
    ${NSD_CreateLabel} 12u 27u 94% 90u "$(PurgeWarning)"
    Pop $0
    nsDialogs::Show
FunctionEnd

Function un.LeaveDataPage
    ${NSD_GetState} $PurgeCheckbox $PurgeLocalData
FunctionEnd

Function LaunchApp
    ${If} $UpdateMode = 1
        Return
    ${EndIf}
    Exec "$INSTDIR\CrossDesk.exe"
FunctionEnd

Function .onInstFailed
    SetErrorLevel $InstallFailureCode
FunctionEnd

Function RememberRunningService
    StrCpy $ServiceWasRunning 0
    System::Call 'advapi32::OpenSCManagerW(p 0, p 0, i 1) p .r0'
    ${If} $0 = 0
        Return
    ${EndIf}
    System::Call 'advapi32::OpenServiceW(p r0, w "${PRODUCT_SERVICE_NAME}", i 4) p .r1'
    System::Call 'advapi32::CloseServiceHandle(p r0)'
    ${If} $1 = 0
        Return
    ${EndIf}
    ; SERVICE_STATUS is seven DWORDs, with dwCurrentState in the second.
    System::Alloc 28
    Pop $2
    ${If} $2 != 0
        System::Call 'advapi32::QueryServiceStatus(p r1, p r2) i .r3'
        ${If} $3 != 0
            System::Call '*$2(i, i .r4)'
            ${If} $4 = 4 ; SERVICE_RUNNING
            ${OrIf} $4 = 2 ; SERVICE_START_PENDING
                StrCpy $ServiceWasRunning 1
            ${EndIf}
        ${EndIf}
        System::Free $2
    ${EndIf}
    System::Call 'advapi32::CloseServiceHandle(p r1)'
FunctionEnd

Function StopInstalledService
    IfFileExists "$INSTDIR\crossdesk_service.exe" 0 stop_with_sc

    DetailPrint "$(StopService)"
    nsExec::ExecToLog '"$INSTDIR\crossdesk_service.exe" --stop'
    Pop $0
    ${If} $0 S== "0"
        Return
    ${EndIf}

stop_with_sc:
    DetailPrint "$(StopService) (SCM)"
    ClearErrors
    ExecWait '"$SYSDIR\sc.exe" stop ${PRODUCT_SERVICE_NAME}' $0
    ${If} ${Errors}
        StrCpy $0 -1
    ${EndIf}
    ${If} $0 != 0
    ${AndIf} $0 != 1060
    ${AndIf} $0 != 1062
        MessageBox MB_ICONSTOP|MB_OK "$(StopFailed)$\r$\n$(MUI_TEXT_ABORT_TITLE)" /SD IDOK
        Abort
    ${EndIf}
    Sleep 1500
FunctionEnd

Function RegisterInstalledService
    IfFileExists "$INSTDIR\CrossDesk.exe" 0 missing_service_binary
    IfFileExists "$INSTDIR\crossdesk_service.exe" 0 missing_service_binary
    IfFileExists "$INSTDIR\crossdesk_session_helper.exe" 0 missing_service_binary

    ; Register without loading the GUI and media runtime. Keep the command's
    ; output in the installer details even if it cannot open the user log.
    DetailPrint "$(RegisterService)"
    nsExec::ExecToLog '"$INSTDIR\crossdesk_service.exe" --install'
    Pop $0
    StrCmp $0 "0" registered
    ${If} $0 == "error"
        StrCpy $ServiceFailure "$(ServiceLaunchFailed)"
    ${Else}
        StrCpy $ServiceFailure "$(RegistrationFailed)$\r$\n$LOCALAPPDATA\CrossDesk\logs\crossdesk-service-cli.log"
    ${EndIf}
    DetailPrint "$ServiceFailure"
    ${If} $UnattendedBeforeInstall = 1
        Call FailUnattendedUpgrade
    ${EndIf}
    MessageBox MB_ICONSTOP|MB_OK "$ServiceFailure$\r$\n$(MUI_TEXT_ABORT_TITLE)" /SD IDOK
    Abort

registered:
    DetailPrint "$(ServiceRegistered)"
    Return

missing_service_binary:
    MessageBox MB_ICONSTOP|MB_OK "$(NoServiceFiles)$\r$\n$(MUI_TEXT_ABORT_TITLE)" /SD IDOK
    Abort
FunctionEnd

Function FailUnattendedUpgrade
    DetailPrint "$(UpgradeIncomplete)$\r$\n$(RepairHint)$\r$\n$INSTDIR\${REPAIR_FILENAME}"
    MessageBox MB_ICONSTOP|MB_OK "$ServiceFailure$\r$\n$(RepairHint)$\r$\n$INSTDIR\${REPAIR_FILENAME}" /SD IDOK
    StrCpy $InstallFailureCode 42
    SetErrorLevel 42
    Abort
FunctionEnd

Function VerifyUnattendedUpgrade
    ; Migration can enable a legacy installation. An existing opt-in must also
    ; be verified if the migration unexpectedly lost that preference.
    ${If} ${RunningX64}
        SetRegView 64
    ${EndIf}
    ReadRegDWORD $1 HKLM "Software\CrossDesk\Unattended" "Enabled"
    SetRegView 32
    ${If} $1 = 1
    ${OrIf} $UnattendedBeforeInstall = 1
        nsExec::ExecToLog '"$INSTDIR\crossdesk_service.exe" --start'
        Pop $0
        ${If} $0 S== "0"
            nsExec::ExecToLog '"$INSTDIR\crossdesk_service.exe" --verify-upgrade "${SERVICE_BUILD_ID}"'
            Pop $0
            StrCmp $0 "0" verified_upgrade
        ${EndIf}
        StrCpy $ServiceFailure "$(UpgradeIncomplete)"
        Call FailUnattendedUpgrade
    ${EndIf}
verified_upgrade:
FunctionEnd

Function un.UnregisterInstalledService
    ; Also disarm unattended startup when removal must fall back to sc.exe.
    ${If} ${RunningX64}
        SetRegView 64
    ${EndIf}
    DeleteRegKey HKLM "Software\CrossDesk\Unattended"
    SetRegView 32
    IfFileExists "$INSTDIR\crossdesk_service.exe" 0 unregister_with_sc

    ; --uninstall waits for the service to stop before deleting it.
    DetailPrint "$(RemoveService)"
    nsExec::ExecToLog '"$INSTDIR\crossdesk_service.exe" --uninstall'
    Pop $0
    ${If} $0 S== "0"
        Return
    ${EndIf}

unregister_with_sc:
    DetailPrint "$(RemoveService) (SCM)"
    ExecWait '"$SYSDIR\sc.exe" stop ${PRODUCT_SERVICE_NAME}' $0
    ${If} $0 != 0
    ${AndIf} $0 != 1060
    ${AndIf} $0 != 1062
        MessageBox MB_ICONSTOP|MB_OK "$(StopFailed)$\r$\n$(MUI_UNTEXT_ABORT_TITLE)"
        Abort
    ${EndIf}
    Sleep 1500

    ExecWait '"$SYSDIR\sc.exe" delete ${PRODUCT_SERVICE_NAME}' $0
    ${If} $0 != 0
    ${AndIf} $0 != 1060
        MessageBox MB_ICONSTOP|MB_OK "$(RemoveFailed)$\r$\n$(MUI_UNTEXT_ABORT_TITLE)"
        Abort
    ${EndIf}
FunctionEnd

; The installer or first headless session records HKLM\SOFTWARE\CrossDesk\
; UsbmmiddDriverInstalled in the 64-bit registry view. Only a driver CrossDesk
; installed is removed here; one set up by the user for other software stays.
; The native driver installer resolves usbmmIdd.dll relative to the working
; directory, so run it from the driver folder. Failures are logged, not fatal:
; the driver can still be removed from Device Manager.
Function un.RemoveUsbmmiddDriver
    ${If} ${RunningX64}
        StrCpy $3 "$INSTDIR\usbmmidd_v2\deviceinstaller64.exe"
        SetRegView 64
    ${Else}
        StrCpy $3 "$INSTDIR\usbmmidd_v2\deviceinstaller.exe"
    ${EndIf}
    ClearErrors
    ReadRegDWORD $0 HKLM "Software\${PRODUCT_NAME}" "UsbmmiddDriverInstalled"
    ${If} ${Errors}
        Goto done
    ${EndIf}

    ; 1 = installed by CrossDesk, 2 = removal attempted or pending.
    ; A device with the same hardware ID may have been installed since the
    ; last uninstall. A pending marker permits only a read-only query.
    ${If} $0 == 1
        ; Record the attempt first so interruption cannot authorize another removal.
        ClearErrors
        WriteRegDWORD HKLM "Software\${PRODUCT_NAME}" "UsbmmiddDriverInstalled" 2
        ${If} ${Errors}
            DetailPrint "$(DriverMarkerFailed)"
            Goto done
        ${EndIf}
    ${ElseIf} $0 != 2
        Goto done
    ${EndIf}

    IfFileExists "$3" 0 done
    SetOutPath "$INSTDIR\usbmmidd_v2"
    ${If} $0 == 2
        Goto confirm_absence
    ${EndIf}

    DetailPrint "$(RemoveDriver)"
    ; Unplug every virtual monitor first (the driver allows up to four).
    StrCpy $1 0
unplug_loop:
    nsExec::ExecToLog '"$3" enableidd 0'
    Pop $2
    IntOp $1 $1 + 1
    ${If} $2 = 0
    ${AndIf} $1 < 4
        Goto unplug_loop
    ${EndIf}
    nsExec::ExecToLog '"$3" stop usbmmidd'
    Pop $2
    nsExec::ExecToLog '"$3" remove usbmmidd'
    Pop $2
    ${If} $2 = 1
        DetailPrint "$(RestartToRemove)"
        Goto leave_driver_dir
    ${ElseIf} $2 != 0
        DetailPrint "$(DriverRemovalFailed)"
        Goto leave_driver_dir
    ${EndIf}

confirm_absence:
    ; DevCon may return zero even when a per-device removal failed. Check all
    ; devices (including non-present ones) and require the bundled tool's exact
    ; absence message; errors, unknown or truncated output must keep ownership.
    nsExec::ExecToStack '"$3" findall usbmmidd'
    Pop $2
    Pop $4
    ${If} $2 != 0
    ${OrIf} $4 S!= "No matching devices found.$\r$\n"
        DetailPrint "$(DriverRemovalUnknown)"
        DetailPrint "$4"
        Goto leave_driver_dir
    ${EndIf}

    DeleteRegValue HKLM "Software\${PRODUCT_NAME}" "UsbmmiddDriverInstalled"
    DeleteRegKey /ifempty HKLM "Software\${PRODUCT_NAME}"

leave_driver_dir:
    SetOutPath "$TEMP"
done:
    SetRegView 32
FunctionEnd
