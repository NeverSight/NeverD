Unicode true
SetCompressor /SOLID /FINAL lzma
SetCompressorDictSize 32

!define MULTIUSER_MUI
!define MULTIUSER_EXECUTIONLEVEL Highest
!define MULTIUSER_NOUNINSTALL
!define MULTIUSER_USE_PROGRAMFILES64
!define MULTIUSER_INSTALLMODE_INSTDIR "NeverD"
!define MULTIUSER_INSTALLMODE_COMMANDLINE
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\NeverD"
!define MULTIUSER_INSTALLMODE_INSTDIR_REGISTRY_KEY "${UNINST_KEY}"
!define MULTIUSER_INSTALLMODE_INSTDIR_REGISTRY_VALUENAME "InstallLocation"
!define MULTIUSER_INSTALLMODE_DEFAULT_REGISTRY_KEY "${UNINST_KEY}"
!define MULTIUSER_INSTALLMODE_DEFAULT_REGISTRY_VALUENAME "InstallLocation"

!include MUI2.nsh
!include MultiUser.nsh
!include LogicLib.nsh
!include Sections.nsh
!include FileFunc.nsh
!include WinMessages.nsh
!include x64.nsh
!insertmacro GetParameters
!insertmacro GetOptions
!insertmacro un.GetParameters

; Per-user installs and updates run without UAC. Per-machine operations elevate
; only when required.
RequestExecutionLevel user

Name "NeverD"
OutFile "${OUTPUT}"
InstallDir "$PROGRAMFILES64\NeverD"
VIProductVersion "${NUMERIC_VERSION}"
VIAddVersionKey /LANG=1033 "ProductName" "NeverD"
VIAddVersionKey /LANG=1033 "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=1033 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=1033 "FileDescription" "NeverD Desktop Installer"
VIAddVersionKey /LANG=1033 "CompanyName" "NeverSight"
VIAddVersionKey /LANG=1033 "LegalCopyright" "NeverSight"

!define MUI_ICON "${ICON}"
!define MUI_UNICON "${ICON}"
!define MUI_ABORTWARNING
!insertmacro MUI_PAGE_WELCOME
!insertmacro MULTIUSER_PAGE_INSTALLMODE
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_RESERVEFILE_LANGDLL
ReserveFile "${WORK}\windows_installer.ps1"
ReserveFile "${WORK}\neverd-installed-files.txt"

AllowSkipFiles off
SetOverwrite on
ShowInstDetails show
ShowUninstDetails show

Var Scope
Var HelperResult
Var HelperOutput
Var Privilege
Var TokenType
Var CommandFlags
Var RequestedDirectory
Var HasRequestedDirectory
Var AutoUpdate
Var NeedElevation
Var RelaunchTarget

!macro NEVERD_ELEVATION PREFIX
Function ${PREFIX}CheckPrivileges
  Push $0
  Push $1
  Push $2
  Push $3
  UserInfo::GetAccountType
  Pop $Privilege
  StrCpy $TokenType 0
  System::Call 'kernel32::GetCurrentProcess() p .r0'
  System::Call 'advapi32::OpenProcessToken(p r0, i 8, *p .r1) i .r2'
  ${If} $2 != 0
    ; TokenElevationType is 3 for an administrator with a filtered UAC token.
    System::Call 'advapi32::GetTokenInformation(p r1, i 18, *i .r3, i 4, *i .r2) i .r0'
    ${If} $0 != 0
      StrCpy $TokenType $3
    ${EndIf}
    System::Call 'kernel32::CloseHandle(p r1)'
  ${EndIf}
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

Function ${PREFIX}Elevate
  Push $0
  Push $1
  Push $2
  !if "${PREFIX}" == ""
    ${GetParameters} $0
    StrCpy $1 "$EXEPATH"
    StrCpy $0 "/NeverDElevated $0"
  !else
    ; The uninstaller may be running from a temporary copy.
    StrCpy $1 "$INSTDIR\Uninstall.exe"
    StrCpy $0 "/NeverDElevated"
    IfSilent 0 +2
    StrCpy $0 "/S /NeverDElevated"
  !endif
  System::Call 'kernel32::SetEnvironmentVariableW(w "NEVERD_SETUP_EXE", w r1) i .r2'
  System::Call 'kernel32::SetEnvironmentVariableW(w "NEVERD_SETUP_ARGS", w r0) i .r2'
  ; Encoded PowerShell starts NEVERD_SETUP_EXE elevated and returns its exit code.
  nsExec::Exec '"$WINDIR\Sysnative\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand dAByAHkAIAB7ACAAJABpACAAPQAgAE4AZQB3AC0ATwBiAGoAZQBjAHQAIABEAGkAYQBnAG4AbwBzAHQAaQBjAHMALgBQAHIAbwBjAGUAcwBzAFMAdABhAHIAdABJAG4AZgBvADsAIAAkAGkALgBGAGkAbABlAE4AYQBtAGUAIAA9ACAAJABlAG4AdgA6AE4ARQBWAEUAUgBEAF8AUwBFAFQAVQBQAF8ARQBYAEUAOwAgACQAaQAuAEEAcgBnAHUAbQBlAG4AdABzACAAPQAgACQAZQBuAHYAOgBOAEUAVgBFAFIARABfAFMARQBUAFUAUABfAEEAUgBHAFMAOwAgACQAaQAuAFUAcwBlAFMAaABlAGwAbABFAHgAZQBjAHUAdABlACAAPQAgACQAdAByAHUAZQA7ACAAJABpAC4AVgBlAHIAYgAgAD0AIAAnAHIAdQBuAGEAcwAnADsAIAAkAHAAIAA9ACAAWwBEAGkAYQBnAG4AbwBzAHQAaQBjAHMALgBQAHIAbwBjAGUAcwBzAF0AOgA6AFMAdABhAHIAdAAoACQAaQApADsAIAAkAHAALgBXAGEAaQB0AEYAbwByAEUAeABpAHQAKAApADsAIABlAHgAaQB0ACAAJABwAC4ARQB4AGkAdABDAG8AZABlACAAfQAgAGMAYQB0AGMAaAAgAHsAIABlAHgAaQB0ACAAMQAyADIAMwAgAH0A'
  Pop $0
  ${If} $0 == "1223"
    MessageBox MB_OK|MB_ICONEXCLAMATION "Administrator permission was declined. NeverD was not changed." /SD IDOK
  ${ElseIf} $0 == "error"
    StrCpy $0 1
    MessageBox MB_OK|MB_ICONSTOP "NeverD could not start an administrator process. NeverD was not changed." /SD IDOK
  ${EndIf}
  SetErrorLevel $0
  Quit
FunctionEnd
!macroend
!insertmacro NEVERD_ELEVATION ""
!insertmacro NEVERD_ELEVATION "un."

Function ReadCommandOptions
  ${GetParameters} $CommandFlags
  StrCpy $HasRequestedDirectory 0
  StrCpy $RequestedDirectory ""
  StrLen $9 $CommandFlags
  StrCpy $8 0
  option_loop:
    ${If} $8 >= $9
      Goto option_done
    ${EndIf}
    StrCpy $7 $CommandFlags 3 $8
    ${If} $7 == "/D="
      StrCpy $6 " "
      ${If} $8 > 0
        IntOp $5 $8 - 1
        StrCpy $6 $CommandFlags 1 $5
      ${EndIf}
      ${If} $6 == " "
        IntOp $5 $8 + 3
        StrCpy $RequestedDirectory $CommandFlags "" $5
        StrCpy $HasRequestedDirectory 1
        StrCpy $CommandFlags $CommandFlags $8
        Goto option_done
      ${EndIf}
    ${EndIf}
    IntOp $8 $8 + 1
    Goto option_loop
  option_done:
FunctionEnd

!macro NEVERD_HAS_FLAG OPTION TARGET
  StrCpy ${TARGET} 0
  ClearErrors
  ${GetOptions} $CommandFlags "${OPTION}" $1
  ${IfNot} ${Errors}
    StrCpy ${TARGET} 1
  ${EndIf}
  ClearErrors
!macroend

Var FlagCurrentUser
Var FlagAllUsers
Var FlagElevated

!macro NEVERD_HELPER PREFIX
Function ${PREFIX}RunHelper
  Exch $HelperResult
  nsExec::ExecToStack '"$WINDIR\Sysnative\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$PLUGINSDIR\windows_installer.ps1" -Action $HelperResult -InstallDir "$INSTDIR" -Scope $Scope -NewManifest "$PLUGINSDIR\neverd-installed-files.txt"'
  Pop $HelperResult
  Pop $HelperOutput
  ${If} $HelperOutput != ""
    DetailPrint $HelperOutput
  ${EndIf}
  ${If} $HelperResult != "0"
    SetErrorLevel 1
    MessageBox MB_OK|MB_ICONSTOP "NeverD setup could not complete: $\r$\n$HelperOutput" /SD IDOK
    Abort "NeverD setup failed."
  ${EndIf}
FunctionEnd
!macroend
!insertmacro NEVERD_HELPER ""
!insertmacro NEVERD_HELPER "un."

!macro NEVERD_ABORT MESSAGE CODE
  SetErrorLevel ${CODE}
  MessageBox MB_OK|MB_ICONSTOP "${MESSAGE}" /SD IDOK
  Abort "${MESSAGE}"
!macroend

Section "NeverD" SEC_MAIN
  SectionIn RO
  ReadRegStr $1 SHCTX "${UNINST_KEY}" "InstallLocation"
  ${If} $MultiUser.InstallMode == "CurrentUser"
    StrCpy $Scope "User"
    ReadRegStr $2 HKLM "${UNINST_KEY}" "InstallLocation"
    ${If} $1 == ""
      ReadEnvStr $INSTDIR "LOCALAPPDATA"
      StrCpy $INSTDIR "$INSTDIR\Programs\NeverD"
    ${Else}
      StrCpy $INSTDIR $1
    ${EndIf}
  ${Else}
    StrCpy $Scope "Machine"
    ReadRegStr $2 HKCU "${UNINST_KEY}" "InstallLocation"
    ${If} $1 == ""
      StrCpy $INSTDIR "$PROGRAMFILES64\NeverD"
    ${Else}
      StrCpy $INSTDIR $1
    ${EndIf}
  ${EndIf}

  ${If} $AutoUpdate == 1
    ${If} $1 == ""
      !insertmacro NEVERD_ABORT "NeverD is not registered in the selected installation scope. The current installation was not changed." 1
    ${EndIf}
    ${If} $HasRequestedDirectory != 1
    ${OrIf} $RequestedDirectory != $INSTDIR
      !insertmacro NEVERD_ABORT "The requested update directory does not match the registered NeverD installation. The current installation was not changed." 1
    ${EndIf}
  ${EndIf}

  ${If} $Scope == "Machine"
    Call CheckPrivileges
    ${If} $Privilege != "Admin"
      !insertmacro NEVERD_ABORT "Administrator permission is required to install NeverD for all users. The current installation was not changed." 1
    ${EndIf}
  ${EndIf}

  ${If} $2 != ""
    SetErrorLevel 1
    MessageBox MB_OK|MB_ICONSTOP "NeverD is already installed for a different installation scope in $2.$\r$\nUninstall that copy first, or run this installer with the same scope to upgrade it." /SD IDOK
    Abort "NeverD is installed in another scope."
  ${EndIf}

  InitPluginsDir
  SetOutPath "$PLUGINSDIR"
  File "${WORK}\windows_installer.ps1"
  File "${WORK}\neverd-installed-files.txt"

  ; Create recovery information before modifying an existing installation.
  Push "prepare"
  Call RunHelper

  SetOutPath "$INSTDIR"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  WriteINIStr "$INSTDIR\neverd-installer.ini" "NeverD" "InstallMode" "WindowsInstaller"
  WriteINIStr "$INSTDIR\neverd-installer.ini" "NeverD" "Scope" "$Scope"
  WriteRegStr SHCTX "${UNINST_KEY}" "DisplayName" "NeverD"
  WriteRegStr SHCTX "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr SHCTX "${UNINST_KEY}" "Publisher" "NeverSight"
  WriteRegStr SHCTX "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\NeverD.ico,0"
  WriteRegStr SHCTX "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr SHCTX "${UNINST_KEY}" "URLInfoAbout" "https://github.com/NeverSight/NeverD"
  WriteRegStr SHCTX "${UNINST_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr SHCTX "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD SHCTX "${UNINST_KEY}" "EstimatedSize" ${SIZE_KB}
  WriteRegDWORD SHCTX "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD SHCTX "${UNINST_KEY}" "NoRepair" 1

  !include "${WORK}\payload.nsh"

  SetOutPath "$INSTDIR"
  File "/oname=NeverD.ico" "${ICON}"
  File "${WORK}\neverd-installed-files.txt"

  Delete "$SMPROGRAMS\NeverD\NeverD Harness.lnk"
  CreateDirectory "$SMPROGRAMS\NeverD"
  SetOutPath "$INSTDIR\bin"
  CreateShortcut "$SMPROGRAMS\NeverD\NeverD.lnk" "$INSTDIR\bin\neverd-gui.exe" "" "$INSTDIR\NeverD.ico" 0
  !ifdef HAS_HARNESS
    CreateShortcut "$SMPROGRAMS\NeverD\NeverD Harness.lnk" "$INSTDIR\bin\neverd-harness-gui.exe" "" "$INSTDIR\bin\neverd-harness-gui.exe" 0
  !endif
  CreateShortcut "$SMPROGRAMS\NeverD\Uninstall NeverD.lnk" "$INSTDIR\Uninstall.exe"
SectionEnd

Section "Desktop shortcuts" SEC_DESKTOP
SectionEnd

Section "Add command-line tools to PATH" SEC_PATH
SectionEnd

Section "-Apply options"
  SetOutPath "$INSTDIR\bin"
  ${If} ${SectionIsSelected} ${SEC_DESKTOP}
    CreateShortcut "$DESKTOP\NeverD.lnk" "$INSTDIR\bin\neverd-gui.exe" "" "$INSTDIR\NeverD.ico" 0
    !ifdef HAS_HARNESS
      CreateShortcut "$DESKTOP\NeverD Harness.lnk" "$INSTDIR\bin\neverd-harness-gui.exe" "" "$INSTDIR\bin\neverd-harness-gui.exe" 0
    !endif
    WriteRegDWORD SHCTX "${UNINST_KEY}" "DesktopShortcuts" 1
  ${Else}
    Delete "$DESKTOP\NeverD.lnk"
    Delete "$DESKTOP\NeverD Harness.lnk"
    WriteRegDWORD SHCTX "${UNINST_KEY}" "DesktopShortcuts" 0
  ${EndIf}

  ${If} ${SectionIsSelected} ${SEC_PATH}
    Push "path-add"
    Call RunHelper
    WriteRegDWORD SHCTX "${UNINST_KEY}" "AddToPath" 1
  ${Else}
    Push "path-remove"
    Call RunHelper
    WriteRegDWORD SHCTX "${UNINST_KEY}" "AddToPath" 0
  ${EndIf}
  SendMessage ${HWND_BROADCAST} ${WM_SETTINGCHANGE} 0 "STR:Environment" /TIMEOUT=5000
  SetOutPath "$TEMP"
SectionEnd

Function .onInit
  ${GetNativeMachineArchitecture} $0
  !if "${ARCH}" == "arm64"
    ${If} $0 != 43620
  !else
    ${If} $0 != 34404
    ${AndIf} $0 != 43620
  !endif
      SetErrorLevel 1
      MessageBox MB_OK|MB_ICONSTOP "This NeverD installer requires a compatible 64-bit Windows system (${ARCH})." /SD IDOK
      Abort
    ${EndIf}
  SetRegView 64
  Call ReadCommandOptions
  !insertmacro NEVERD_HAS_FLAG "/AutoUpdate" $AutoUpdate
  !insertmacro NEVERD_HAS_FLAG "/CurrentUser" $FlagCurrentUser
  !insertmacro NEVERD_HAS_FLAG "/AllUsers" $FlagAllUsers
  !insertmacro NEVERD_HAS_FLAG "/NeverDElevated" $FlagElevated

  ${If} $AutoUpdate == 1
    IntOp $3 $FlagCurrentUser + $FlagAllUsers
    ${If} $3 != 1
      !insertmacro NEVERD_ABORT "A NeverD update must specify exactly one installation scope." 1
    ${EndIf}
  ${EndIf}

  Call CheckPrivileges
  ${If} $Privilege != "Admin"
    StrCpy $NeedElevation 0
    ${If} $FlagAllUsers == 1
      StrCpy $NeedElevation 1
    ${ElseIf} $FlagCurrentUser == 0
      ReadRegStr $3 HKLM "${UNINST_KEY}" "InstallLocation"
      ReadRegStr $4 HKCU "${UNINST_KEY}" "InstallLocation"
      ${If} $3 != ""
      ${OrIf} $4 == ""
        ; Preserve the default per-machine interactive installation for admins.
        ${If} $TokenType == 3
          StrCpy $NeedElevation 1
        ${EndIf}
      ${EndIf}
    ${EndIf}
    ${If} $NeedElevation == 1
      ${If} $FlagElevated == 1
        !insertmacro NEVERD_ABORT "NeverD setup did not receive administrator permission." 1
      ${EndIf}
      Call Elevate
    ${EndIf}
  ${EndIf}

  !insertmacro MULTIUSER_INIT
  SectionSetFlags ${SEC_MAIN} 17

  ; Upgrades retain the choices recorded by the previous installation.
  ReadRegDWORD $3 SHCTX "${UNINST_KEY}" "DesktopShortcuts"
  ${If} $3 == "0"
    !insertmacro UnselectSection ${SEC_DESKTOP}
  ${EndIf}
  ReadRegDWORD $3 SHCTX "${UNINST_KEY}" "AddToPath"
  ${If} $3 == "0"
    !insertmacro UnselectSection ${SEC_PATH}
  ${EndIf}

  ClearErrors
  ${GetOptions} $CommandFlags "/NoDesktopShortcuts" $1
  ${IfNot} ${Errors}
    !insertmacro UnselectSection ${SEC_DESKTOP}
  ${EndIf}
  ClearErrors
  ${GetOptions} $CommandFlags "/NoModifyPath" $1
  ${IfNot} ${Errors}
    !insertmacro UnselectSection ${SEC_PATH}
  ${EndIf}
  ClearErrors
FunctionEnd

Function .onInstSuccess
  StrCpy $RelaunchTarget ""
  ClearErrors
  ${GetOptions} $CommandFlags "/RelaunchGUI" $1
  ${IfNot} ${Errors}
    StrCpy $RelaunchTarget "$INSTDIR\bin\neverd-gui.exe"
  ${EndIf}
  ClearErrors
  ${GetOptions} $CommandFlags "/RelaunchHarness" $1
  ${IfNot} ${Errors}
    StrCpy $RelaunchTarget "$INSTDIR\bin\neverd-harness-gui.exe"
  ${EndIf}
  ClearErrors
  ${If} $RelaunchTarget != ""
    SetOutPath "$TEMP"
    Call CheckPrivileges
    ${If} $Privilege == "Admin"
      ; Hand the application to the desktop shell so it does not inherit elevation.
      Exec '"$WINDIR\explorer.exe" "$RelaunchTarget"'
    ${Else}
      Exec '"$RelaunchTarget"'
    ${EndIf}
  ${EndIf}
FunctionEnd

Function un.onInit
  SetRegView 64
  ReadRegStr $0 HKLM "${UNINST_KEY}" "InstallLocation"
  ${If} $0 == $INSTDIR
  ${AndIf} $0 != ""
    StrCpy $Scope "Machine"
    Call un.CheckPrivileges
    ${If} $Privilege != "Admin"
      ${un.GetParameters} $CommandFlags
      ${If} $CommandFlags == "/NeverDElevated"
      ${OrIf} $CommandFlags == "/S /NeverDElevated"
        !insertmacro NEVERD_ABORT "Administrator permission is required to uninstall NeverD for all users." 1
      ${EndIf}
      Call un.Elevate
    ${EndIf}
    SetShellVarContext all
    Return
  ${EndIf}
  ReadRegStr $1 HKCU "${UNINST_KEY}" "InstallLocation"
  ${If} $1 == $INSTDIR
  ${AndIf} $1 != ""
    StrCpy $Scope "User"
    SetShellVarContext current
    Return
  ${EndIf}
  SetErrorLevel 1
  MessageBox MB_OK|MB_ICONSTOP "This NeverD installation is not registered for this computer or user." /SD IDOK
  Abort
FunctionEnd

Section "Uninstall"
  SetOutPath "$TEMP"
  InitPluginsDir
  SetOutPath "$PLUGINSDIR"
  File "${WORK}\windows_installer.ps1"
  SetOutPath "$TEMP"

  Push "uninstall"
  Call un.RunHelper
  Push "path-remove"
  Call un.RunHelper

  Delete "$SMPROGRAMS\NeverD\NeverD.lnk"
  Delete "$SMPROGRAMS\NeverD\NeverD Harness.lnk"
  Delete "$SMPROGRAMS\NeverD\Uninstall NeverD.lnk"
  RMDir "$SMPROGRAMS\NeverD"
  Delete "$DESKTOP\NeverD.lnk"
  Delete "$DESKTOP\NeverD Harness.lnk"

  Delete "$INSTDIR\NeverD.ico"
  Delete "$INSTDIR\neverd-installed-files.txt"
  Delete "$INSTDIR\neverd-installer.ini"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  DeleteRegKey SHCTX "${UNINST_KEY}"
  SendMessage ${HWND_BROADCAST} ${WM_SETTINGCHANGE} 0 "STR:Environment" /TIMEOUT=5000
SectionEnd
