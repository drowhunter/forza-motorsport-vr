# Assembles the ForzaMotorsportVR hand-out folder and a zip of it. Run by the
# dist target in CMakeLists.txt, never directly.
#
# Inputs: SOURCE_DIR, DIST_DIR, PACKAGE (folder and zip name), DLL, INSTALLER,
# VERSION, CONFIG.
#
# Layout of the package:
#   dxgi.dll, ForzaMotorsportVR-Setup.bat, README.md, LICENSE, VERSION.txt
#   setup\choose-game-folders.ps1  the setup's chooser (Steam / Game Pass copies)
#   forzavr.ini                the starting settings: logging off (the
#                              installer copies it only where none exists)
#   THIRD_PARTY\PureDarkAFW\   PDAFWPlugin.dll + PureDark's notice (one copy)
#   THIRD_PARTY\OFXR-Bridge\   OFXR's layer DLL, its GPL-3.0 notices and our
#                              explicit-layer manifest; the installer copies it
#                              to <game>\OFXR
# PDAFWPlugin.dll ships once, under PureDarkAFW: OFXR-Bridge's own copy (it
# loads it only for Luke Ross mods) is left out.

set(stage "${DIST_DIR}/${PACKAGE}")
set(zip "${DIST_DIR}/${PACKAGE}-${VERSION}.zip")

# Start clean so a file dropped from the package does not linger in it.
file(REMOVE_RECURSE "${stage}")
file(REMOVE "${zip}")
file(MAKE_DIRECTORY "${stage}")

file(COPY "${DLL}"
          "${INSTALLER}"
          "${SOURCE_DIR}/README.md"
          "${SOURCE_DIR}/LICENSE"
     DESTINATION "${stage}")
file(COPY "${SOURCE_DIR}/installer/setup/choose-game-folders.ps1" DESTINATION "${stage}/setup")

# Starting settings for a first install: logging off. Every other setting
# keeps the mod's default; the mod fills in the rest when it saves.
file(WRITE "${stage}/forzavr.ini" "log = 0\n")

# PureDark's plugin ships with its notice, which must stay with it. Those
# files are placed in THIRD_PARTY/PureDarkAFW locally (git-ignored); refuse to
# package the DLL without them.
set(afw "${SOURCE_DIR}/THIRD_PARTY/PureDarkAFW")
if(NOT EXISTS "${afw}/PDAFWPlugin.dll")
    message(FATAL_ERROR "dist: ${afw}/PDAFWPlugin.dll is missing")
endif()
file(GLOB afw_files LIST_DIRECTORIES false "${afw}/*")
set(afw_notices "")
set(afw_package_files "")
foreach(f IN LISTS afw_files)
    get_filename_component(name "${f}" NAME)
    # Our setup is the package's only installer: PureDark's helper scripts
    # are not part of the runtime component.
    if(name MATCHES "\\.bat$")
        continue()
    endif()
    list(APPEND afw_package_files "${f}")
    if(NOT name STREQUAL "PDAFWPlugin.dll" AND NOT name STREQUAL "README.txt")
        list(APPEND afw_notices "${name}")
    endif()
endforeach()
string(TOUPPER "${afw_notices}" afw_upper)
if(NOT afw_upper MATCHES "LICEN[CS]E|PDAFWPLUGIN\\.MD")
    message(FATAL_ERROR "dist: PureDark's licence/notice (LICENSE* or PDAFWPlugin.md) "
                        "is missing from ${afw}")
endif()
file(COPY ${afw_package_files} DESTINATION "${stage}/THIRD_PARTY/PureDarkAFW")
message(STATUS "dist: bundled PureDark AFW: PDAFWPlugin.dll ${afw_notices}")

# OFXR-Bridge for OFXR AER. THIRD_PARTY/OFXR-Bridge holds the unmodified
# files of an official 0.4.x release's ofxr folder plus its LICENSE
# (git-ignored). Only what OFXR AER in a D3D12 game uses is packaged: the
# layer DLL (FidelityFX optical flow is built in; NVIDIA flow uses the
# driver's nvofapi64.dll) and its notices. Left out: the Vulkan queue layer,
# the DLSS-G / DLSS-NR forwarders and runtime, the FSR 3.1 frame-generation
# runtime and PureDark's PDAFWPlugin.dll (packaged once, above).
set(ofxr "${SOURCE_DIR}/THIRD_PARTY/OFXR-Bridge")
if(NOT EXISTS "${ofxr}/XR_APILAYER_XRFrameBridge_diagnostic.dll")
    message(FATAL_ERROR "dist: ${ofxr}/XR_APILAYER_XRFrameBridge_diagnostic.dll is missing "
                        "(copy in the ofxr folder of an OFXR-Bridge 0.4.x release)")
endif()
file(GLOB ofxr_licence LIST_DIRECTORIES false "${ofxr}/LICENSE*")
if(NOT ofxr_licence)
    message(FATAL_ERROR "dist: OFXR-Bridge's LICENSE is missing from ${ofxr}; "
                        "it is GPL-3.0 and must ship with the layer")
endif()
set(ofxr_files "${ofxr}/XR_APILAYER_XRFrameBridge_diagnostic.dll" ${ofxr_licence})
foreach(name IN ITEMS README.txt THIRD_PARTY.md licenses)
    if(EXISTS "${ofxr}/${name}")
        list(APPEND ofxr_files "${ofxr}/${name}")
    endif()
endforeach()
file(COPY ${ofxr_files} DESTINATION "${stage}/THIRD_PARTY/OFXR-Bridge")
file(COPY "${SOURCE_DIR}/support/ofxr/ofxr_explicit.json"
     DESTINATION "${stage}/THIRD_PARTY/OFXR-Bridge")
file(GLOB_RECURSE stray "${stage}/THIRD_PARTY/OFXR-Bridge/PDAFWPlugin*")
if(stray)
    message(FATAL_ERROR "dist: a second PDAFWPlugin is in the OFXR folder: ${stray}")
endif()
message(STATUS "dist: bundled OFXR-Bridge into THIRD_PARTY/OFXR-Bridge")

# Which source this was built from. "+" marks uncommitted changes.
set(commit "unknown")
find_package(Git QUIET)
if(Git_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" describe --always --dirty=+ --exclude=*
        WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE described
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE result)
    if(result EQUAL 0)
        set(commit "${described}")
    endif()
endif()

string(TIMESTAMP today "%Y-%m-%d")
file(WRITE "${stage}/VERSION.txt"
     "${PACKAGE} ${VERSION}\nBuilt ${today} from commit ${commit} (${CONFIG}, x64)\n")

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E tar cf "${zip}" --format=zip "${PACKAGE}"
    WORKING_DIRECTORY "${DIST_DIR}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "could not write ${zip}")
endif()

message(STATUS "dist: ${stage}")
message(STATUS "dist: ${zip} (commit ${commit})")
