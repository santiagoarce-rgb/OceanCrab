; makensis -DVERSION=... -DAPP=<folder> -DOUT=<exe> installer.nsi
; For the current user only: it asks for no administrator rights.
Unicode true
!include MUI2.nsh

Name "Ocean Crab"
OutFile "${OUT}"
; Fixed on purpose: uninstalling deletes the whole folder.
InstallDir "$LOCALAPPDATA\Programs\OceanCrab"
RequestExecutionLevel user
SetCompressor /SOLID lzma
BrandingText "Ocean Crab ${VERSION}"

!define MUI_ICON "${__FILEDIR__}\oceancrab.ico"
!define MUI_UNICON "${__FILEDIR__}\oceancrab.ico"
!define MUI_FINISHPAGE_RUN "$INSTDIR\OceanCrab.exe"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "Spanish"

!define UNINSTALL "Software\Microsoft\Windows\CurrentVersion\Uninstall\OceanCrab"

Section
    RMDir /r "$INSTDIR"
    SetOutPath "$INSTDIR"
    File /r "${APP}\*"
    WriteUninstaller "$INSTDIR\Uninstall.exe"
    CreateShortcut "$SMPROGRAMS\Ocean Crab.lnk" "$INSTDIR\OceanCrab.exe"
    CreateShortcut "$DESKTOP\Ocean Crab.lnk" "$INSTDIR\OceanCrab.exe"
    WriteRegStr HKCU "${UNINSTALL}" "DisplayName" "Ocean Crab"
    WriteRegStr HKCU "${UNINSTALL}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "${UNINSTALL}" "DisplayIcon" "$INSTDIR\OceanCrab.exe"
    WriteRegStr HKCU "${UNINSTALL}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
SectionEnd

; The player's game and saves stay, in %LOCALAPPDATA%\OceanCrab.
Section Uninstall
    Delete "$SMPROGRAMS\Ocean Crab.lnk"
    Delete "$DESKTOP\Ocean Crab.lnk"
    RMDir /r "$LOCALAPPDATA\Programs\OceanCrab"
    DeleteRegKey HKCU "${UNINSTALL}"
SectionEnd
