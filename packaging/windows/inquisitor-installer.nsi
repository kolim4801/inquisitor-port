Unicode true
RequestExecutionLevel user
SetCompressor /SOLID lzma
!include "MUI2.nsh"
!ifndef VERSION
!define VERSION "1.0.7"
!endif
!ifndef STAGE
!error "STAGE is required"
!endif
!ifndef OUTPUT
!error "OUTPUT is required"
!endif
Name "Inquisitor Native Port (${VERSION})"
OutFile "${OUTPUT}"
InstallDir "$LOCALAPPDATA\Inquisitor-Port"
InstallDirRegKey HKCU "Software\Inquisitor-Port" "InstallDir"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\bin\inquisitor-setup-gui.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Launch Inquisitor Setup Wizard now (recommended)"
!define MUI_FINISHPAGE_SHOWREADME "$INSTDIR\SETUP-WINDOWS.txt"
!define MUI_FINISHPAGE_SHOWREADME_TEXT "View 1-click setup guide"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${STAGE}\LICENSE"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
Section "Inquisitor Native Port & Setup Wizard"
  SetOutPath "$INSTDIR\bin"
  File "${STAGE}\bin\*.*"
  SetOutPath "$INSTDIR\manifests"
  File "${STAGE}\manifests\*.*"
  SetOutPath "$INSTDIR\codec-licenses"
  File "${STAGE}\codec-licenses\*.txt"
  SetOutPath "$INSTDIR"
  File "${STAGE}\Play.bat"
  File "${STAGE}\Setup.bat"
  File "${STAGE}\SETUP-WINDOWS.txt"
  File "${STAGE}\README.md"
  File "${STAGE}\LICENSE"
  File "${STAGE}\LICENSE-docs"
  File "${STAGE}\CREDITS.md"
  File "${STAGE}\LEGAL.md"
  File "${STAGE}\THIRD_PARTY.md"
  CreateDirectory "$SMPROGRAMS\Inquisitor Native Port"
  CreateShortCut "$SMPROGRAMS\Inquisitor Native Port\Inquisitor Native Port Setup & Settings.lnk" "$INSTDIR\bin\inquisitor-setup-gui.exe"
  CreateShortCut "$SMPROGRAMS\Inquisitor Native Port\Uninstall.lnk" "$INSTDIR\Uninstall.exe"
  CreateShortCut "$DESKTOP\Inquisitor Port Setup Wizard.lnk" "$INSTDIR\bin\inquisitor-setup-gui.exe"
  WriteRegStr HKCU "Software\Inquisitor-Port" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Inquisitor-Port" "DisplayName" "Inquisitor Native Port"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Inquisitor-Port" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Inquisitor-Port" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Inquisitor-Port" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Inquisitor-Port" "Publisher" "Good Old Games Dev"
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Inquisitor-Port" "NoModify" 1
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Inquisitor-Port" "NoRepair" 1
  WriteUninstaller "$INSTDIR\Uninstall.exe"
SectionEnd
Section "Uninstall"
  Delete "$DESKTOP\Inquisitor Port Setup Wizard.lnk"
  Delete "$DESKTOP\Inquisitor Native Port.lnk"
  Delete "$SMPROGRAMS\Inquisitor Native Port\Inquisitor Native Port.lnk"
  Delete "$SMPROGRAMS\Inquisitor Native Port\Inquisitor Native Port Setup & Settings.lnk"
  Delete "$SMPROGRAMS\Inquisitor Native Port\Inquisitor Setup & Settings.lnk"
  Delete "$SMPROGRAMS\Inquisitor Native Port\Uninstall.lnk"
  RMDir "$SMPROGRAMS\Inquisitor Native Port"
  RMDir /r "$SMPROGRAMS\Inquisitor Port"
  RMDir /r "$INSTDIR\bin"
  RMDir /r "$INSTDIR\manifests"
  Delete "$INSTDIR\codec-licenses\FFmpeg-LGPL-2.1.txt"
  Delete "$INSTDIR\codec-licenses\libogg.txt"
  Delete "$INSTDIR\codec-licenses\libvorbis.txt"
  RMDir "$INSTDIR\codec-licenses"
  Delete "$INSTDIR\Play.bat"
  Delete "$INSTDIR\Setup.bat"
  Delete "$INSTDIR\Play Inquisitor Native Port.bat"
  Delete "$INSTDIR\Inquisitor Native Port Setup.bat"
  Delete "$INSTDIR\SETUP-WINDOWS.txt"
  Delete "$INSTDIR\README.md"
  Delete "$INSTDIR\LICENSE"
  Delete "$INSTDIR\LICENSE-docs"
  Delete "$INSTDIR\CREDITS.md"
  Delete "$INSTDIR\LEGAL.md"
  Delete "$INSTDIR\THIRD_PARTY.md"
  Delete "$INSTDIR\settings.ini"
  Delete "$INSTDIR\.gogsetup-launcher.ini"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  DeleteRegKey HKCU "Software\Inquisitor-Port"
  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Inquisitor-Port"
SectionEnd
