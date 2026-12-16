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

LangString InUse ${LANG_ENGLISH} "Ocean Crab is still open. Close it (and the game), then press Retry."
LangString InUse ${LANG_SPANISH} "Ocean Crab sigue abierto. Ciérralo (y el juego también) y pulsa Reintentar."
LangString Blocked ${LANG_ENGLISH} "OceanCrab.exe is missing after installing: an antivirus most likely blocked or removed it.$\r$\n$\r$\nAdd this folder to your antivirus exclusions and install again:$\r$\n$INSTDIR"
LangString Blocked ${LANG_SPANISH} "Falta OceanCrab.exe después de instalar: lo más probable es que un antivirus lo bloqueara o lo quitara.$\r$\n$\r$\nAgrega esta carpeta a las exclusiones del antivirus y vuelve a instalar:$\r$\n$INSTDIR"

; An update starts the installer while the old launcher is closing, and the
; game may still be running: wait until both programs can be deleted.
!macro WaitFree ID FILE
    StrCpy $0 0
    retry_${ID}:
    IfFileExists "${FILE}" 0 free_${ID}
    ClearErrors
    Delete "${FILE}"
    IfErrors 0 free_${ID}
    IntOp $0 $0 + 1
    IntCmp $0 20 ask_${ID} 0 ask_${ID}
    Sleep 500
    Goto retry_${ID}
    ask_${ID}:
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "$(InUse)" /SD IDCANCEL IDRETRY again_${ID}
    Abort
    again_${ID}:
    StrCpy $0 0
    Goto retry_${ID}
    free_${ID}:
!macroend

Section
    !insertmacro WaitFree launcher "$INSTDIR\OceanCrab.exe"
    !insertmacro WaitFree game "$INSTDIR\engine\SpongeBobNative.exe"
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
    ; Antiviruses may take a new, unsigned launcher away just after it is written.
    Sleep 2000
    IfFileExists "$INSTDIR\OceanCrab.exe" installed
    MessageBox MB_OK|MB_ICONSTOP "$(Blocked)" /SD IDOK
    Abort
    installed:
SectionEnd

; The player's game and saves stay, in %LOCALAPPDATA%\OceanCrab.
Section Uninstall
    Delete "$SMPROGRAMS\Ocean Crab.lnk"
    Delete "$DESKTOP\Ocean Crab.lnk"
    RMDir /r "$LOCALAPPDATA\Programs\OceanCrab"
    DeleteRegKey HKCU "${UNINSTALL}"
SectionEnd
