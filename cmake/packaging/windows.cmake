# Windows Packaging Configuration

# NSIS installer + portable ZIP
set(CPACK_GENERATOR "NSIS;ZIP")
set(CPACK_NSIS_PACKAGE_NAME "YAZE Editor")
set(CPACK_NSIS_DISPLAY_NAME "YAZE Editor v${CPACK_PACKAGE_VERSION}")
set(CPACK_NSIS_CONTACT "scawful")
set(CPACK_NSIS_URL_INFO_ABOUT "https://github.com/scawful/yaze")
set(CPACK_NSIS_HELP_LINK "https://github.com/scawful/yaze")
set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
set(CPACK_NSIS_MODIFY_PATH ON)
set(CPACK_PACKAGE_INSTALL_REGISTRY_KEY "yaze ${CPACK_PACKAGE_VERSION}")

if(EXISTS "${CMAKE_SOURCE_DIR}/assets/yaze.ico")
    set(CPACK_NSIS_MUI_ICON "${CMAKE_SOURCE_DIR}/assets/yaze.ico")
    set(CPACK_NSIS_MUI_UNIICON "${CMAKE_SOURCE_DIR}/assets/yaze.ico")
    set(CPACK_NSIS_INSTALLED_ICON_NAME "yaze.exe")
endif()

set(CPACK_NSIS_MENU_LINKS
    "yaze.exe" "YAZE Editor"
    "https://github.com/scawful/yaze" "YAZE Homepage"
)

# Register .yaze / .yazeproj / .yazeproposal file associations, yaze-proposal://
# URL scheme, and non-intrusive OpenWithProgids entries for .sfc / .smc so
# YAZE appears in Windows "Open with" without hijacking default emulators.
set(CPACK_NSIS_EXTRA_INSTALL_COMMANDS "
  WriteRegStr SHCTX 'Software\\\\Classes\\\\.yaze' '' 'Yaze.Project'
  WriteRegStr SHCTX 'Software\\\\Classes\\\\.yazeproj' '' 'Yaze.Project'
  WriteRegStr SHCTX 'Software\\\\Classes\\\\Yaze.Project' '' 'Yaze Project'
  WriteRegStr SHCTX 'Software\\\\Classes\\\\Yaze.Project\\\\DefaultIcon' '' '$INSTDIR\\\\yaze.exe,0'
  WriteRegStr SHCTX 'Software\\\\Classes\\\\Yaze.Project\\\\shell\\\\open\\\\command' '' '\\\"$INSTDIR\\\\yaze.exe\\\" \\\"%1\\\"'

  WriteRegStr SHCTX 'Software\\\\Classes\\\\.yazeproposal' '' 'Yaze.Proposal'
  WriteRegStr SHCTX 'Software\\\\Classes\\\\Yaze.Proposal' '' 'Yaze Review Proposal'
  WriteRegStr SHCTX 'Software\\\\Classes\\\\Yaze.Proposal\\\\DefaultIcon' '' '$INSTDIR\\\\yaze.exe,0'
  WriteRegStr SHCTX 'Software\\\\Classes\\\\Yaze.Proposal\\\\shell\\\\open\\\\command' '' '\\\"$INSTDIR\\\\yaze.exe\\\" \\\"%1\\\"'

  WriteRegStr SHCTX 'Software\\\\Classes\\\\yaze-proposal' '' 'URL:Yaze Proposal Protocol'
  WriteRegStr SHCTX 'Software\\\\Classes\\\\yaze-proposal' 'URL Protocol' ''
  WriteRegStr SHCTX 'Software\\\\Classes\\\\yaze-proposal\\\\shell\\\\open\\\\command' '' '\\\"$INSTDIR\\\\yaze.exe\\\" \\\"%1\\\"'

  WriteRegStr SHCTX 'Software\\\\Classes\\\\Yaze.SnesRom' '' 'SNES ROM Image (Yaze)'
  WriteRegStr SHCTX 'Software\\\\Classes\\\\Yaze.SnesRom\\\\shell\\\\open\\\\command' '' '\\\"$INSTDIR\\\\yaze.exe\\\" \\\"%1\\\"'
  WriteRegStr SHCTX 'Software\\\\Classes\\\\.sfc\\\\OpenWithProgids' 'Yaze.SnesRom' ''
  WriteRegStr SHCTX 'Software\\\\Classes\\\\.smc\\\\OpenWithProgids' 'Yaze.SnesRom' ''

  System::Call 'shell32.dll::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'
")

set(CPACK_NSIS_EXTRA_UNINSTALL_COMMANDS "
  DeleteRegKey SHCTX 'Software\\\\Classes\\\\Yaze.Project'
  DeleteRegKey SHCTX 'Software\\\\Classes\\\\Yaze.Proposal'
  DeleteRegKey SHCTX 'Software\\\\Classes\\\\Yaze.SnesRom'
  DeleteRegKey SHCTX 'Software\\\\Classes\\\\yaze-proposal'
  DeleteRegValue SHCTX 'Software\\\\Classes\\\\.sfc\\\\OpenWithProgids' 'Yaze.SnesRom'
  DeleteRegValue SHCTX 'Software\\\\Classes\\\\.smc\\\\OpenWithProgids' 'Yaze.SnesRom'
  System::Call 'shell32.dll::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'
")

# CPack uses this filename for both the NSIS installer and ZIP archive.
set(_yaze_windows_target
    "${CMAKE_GENERATOR_PLATFORM};${CMAKE_SYSTEM_PROCESSOR}")
string(TOLOWER "${_yaze_windows_target}" _yaze_windows_target)
if(_yaze_windows_target MATCHES "arm64|aarch64")
    set(_yaze_windows_arch "arm64")
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(_yaze_windows_arch "x64")
else()
    set(_yaze_windows_arch "x86")
endif()
set(CPACK_PACKAGE_FILE_NAME
    "yaze-${CPACK_PACKAGE_VERSION}-windows-${_yaze_windows_arch}")
unset(_yaze_windows_arch)
unset(_yaze_windows_target)

# Authenticode signing is not configured here. The current release workflow
# emits unsigned Windows artifacts and treats signing as a separate release gate.
