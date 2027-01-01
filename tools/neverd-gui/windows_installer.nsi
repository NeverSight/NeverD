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
  !insertmacro MULTIUSER_INIT
  SectionSetFlags ${SEC_MAIN} 17
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/NoDesktopShortcuts" $1
  ${IfNot} ${Errors}
    !insertmacro UnselectSection ${SEC_DESKTOP}
  ${EndIf}
  ClearErrors
  ${GetOptions} $0 "/NoModifyPath" $1
  ${IfNot} ${Errors}
    !insertmacro UnselectSection ${SEC_PATH}
  ${EndIf}
  ClearErrors
FunctionEnd

Function un.onInit
  SetRegView 64
  ReadRegStr $0 HKLM "${UNINST_KEY}" "InstallLocation"
  ${If} $0 == $INSTDIR
  ${AndIf} $0 != ""
    StrCpy $Scope "Machine"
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
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  DeleteRegKey SHCTX "${UNINST_KEY}"
  SendMessage ${HWND_BROADCAST} ${WM_SETTINGCHANGE} 0 "STR:Environment" /TIMEOUT=5000
SectionEnd
