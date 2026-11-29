Unicode true
!include "x64.nsh"
!include "LogicLib.nsh"
!include "MUI2.nsh"
!define PRODUCT "FilmGate Stabilizer"
!define KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\FabioColor.FilmGateStabilizer"
Name "${PRODUCT}"
OutFile "${OUTDIR}/FilmGateStabilizer-${VERSION}-windows-x64.exe"
RequestExecutionLevel admin
ShowInstDetails show
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "This installer requires 64-bit Windows."
    Abort
  ${EndIf}
FunctionEnd

Section
  SetRegView 64
  SetOutPath "$COMMONFILES64\OFX\Plugins\FilmGateStabilizer.ofx.bundle"
  ClearErrors
  File /r "${BUNDLEDIR}\*"
  IfErrors install_failed
  SetOutPath "$PROGRAMFILES64\FabioColor\FilmGate Stabilizer"
  File /oname=Runtime-licences.txt "${NOTICES}"
  IfErrors install_failed
  WriteUninstaller "$OUTDIR\Uninstall.exe"
  IfErrors install_failed
  WriteRegStr HKLM "${KEY}" "DisplayName" "${PRODUCT}"
  WriteRegStr HKLM "${KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${KEY}" "Publisher" "FabioColor"
  WriteRegStr HKLM "${KEY}" "UninstallString" '"$OUTDIR\Uninstall.exe"'
  Goto done
  install_failed:
    Abort "Installation failed. Close your OFX hosts and run the installer again."
  done:
SectionEnd

Section "Uninstall"
  SetRegView 64
  SetOutPath "$COMMONFILES64\OFX\Plugins\FilmGateStabilizer.ofx.bundle"
  Delete "$OUTDIR\Contents\Win64\FilmGateStabilizer.ofx"
  Delete "$OUTDIR\Contents\Resources\OpenFX-LICENSE.md"
  Delete "$OUTDIR\Contents\Resources\LICENSE.txt"
  !include "${FILELIST}"
  RMDir "$OUTDIR\Contents\Resources\Analyzer\presets"
  RMDir "$OUTDIR\Contents\Resources\Analyzer"
  RMDir "$OUTDIR\Contents\Resources"
  RMDir "$OUTDIR\Contents\Win64"
  RMDir "$OUTDIR\Contents"
  SetOutPath "$TEMP"
  RMDir "$COMMONFILES64\OFX\Plugins\FilmGateStabilizer.ofx.bundle"
  Delete "$PROGRAMFILES64\FabioColor\FilmGate Stabilizer\Runtime-licences.txt"
  Delete "$PROGRAMFILES64\FabioColor\FilmGate Stabilizer\Uninstall.exe"
  RMDir "$PROGRAMFILES64\FabioColor\FilmGate Stabilizer"
  DeleteRegKey HKLM "${KEY}"
SectionEnd
