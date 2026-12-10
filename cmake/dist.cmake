# Assembles the folder you hand to someone for one game's mod, and a zip of it.
# Run by a dist-<game> target (gridvr_add_dist in CMakeLists.txt), never
# directly.
#
# Inputs: SOURCE_DIR, DIST_DIR, PACKAGE (folder and zip name), DLL, INSTALLER,
# GUIDE (the game's own README), VERSION, CONFIG, optional INSTALLER_TEMPLATE
# and INSTALLER_PROFILE.

set(stage "${DIST_DIR}/${PACKAGE}")
set(zip "${DIST_DIR}/${PACKAGE}-${VERSION}.zip")

# Start clean so a file dropped from the package does not linger in it.
file(REMOVE_RECURSE "${stage}")
file(REMOVE "${zip}")
file(MAKE_DIRECTORY "${stage}")

file(COPY "${DLL}"
          "${SOURCE_DIR}/README.md"
          "${SOURCE_DIR}/LICENSE"
     DESTINATION "${stage}")
if(INSTALLER_PROFILE STREQUAL "legends")
    # PureDark's plugin ships with its own licence and readme, which must stay
    # with it. Those files are placed in THIRD_PARTY/PureDarkAFW locally (they
    # are git-ignored); refuse to package the DLL without them.
    set(afw "${SOURCE_DIR}/THIRD_PARTY/PureDarkAFW")
    if(NOT EXISTS "${afw}/PDAFWPlugin.dll")
        message(FATAL_ERROR "dist: ${afw}/PDAFWPlugin.dll is missing")
    endif()
    file(GLOB afw_files LIST_DIRECTORIES false "${afw}/*")
    set(afw_notices "")
    set(afw_package_files "")
    foreach(f IN LISTS afw_files)
        get_filename_component(name "${f}" NAME)
        # The CodiesVR setup is the package's only installer. PureDark's
        # maintenance helper scripts are not part of the runtime component.
        if(name MATCHES "\\.bat$")
            continue()
        endif()
        list(APPEND afw_package_files "${f}")
        if(NOT name STREQUAL "PDAFWPlugin.dll" AND NOT name STREQUAL "README.txt")
            list(APPEND afw_notices "${name}")
        endif()
    endforeach()
    # PureDark's licence, or the PDAFWPlugin.md notice that has accompanied the
    # plugin in every CodiesVR release so far.
    string(TOUPPER "${afw_notices}" afw_upper)
    if(NOT afw_upper MATCHES "LICEN[CS]E|PDAFWPLUGIN\\.MD")
        message(FATAL_ERROR "dist: PureDark's licence/notice (LICENSE* or PDAFWPlugin.md) "
                            "is missing from ${afw}")
    endif()
    file(COPY ${afw_package_files} DESTINATION "${stage}/THIRD_PARTY/PureDarkAFW")
    message(STATUS "dist: bundled PureDark AFW: PDAFWPlugin.dll ${afw_notices}")
endif()
if(INSTALLER_TEMPLATE)
    if(NOT INSTALLER_PROFILE STREQUAL "legends" AND
       NOT INSTALLER_PROFILE STREQUAL "grid2019")
        message(FATAL_ERROR "Unknown GRID installer profile: ${INSTALLER_PROFILE}")
    endif()
    file(READ "${INSTALLER_TEMPLATE}" setup)
    string(REPLACE "set \"PROFILE=%~1\"" "set \"PROFILE=${INSTALLER_PROFILE}\"" setup "${setup}")
    string(REPLACE "set \"DETECT=%~2\"" "set \"DETECT=%~1\"" setup "${setup}")
    if(INSTALLER_PROFILE STREQUAL "legends")
        file(READ "${SOURCE_DIR}/installer/Install-OptiScaler.ps1" optional_setup)
        string(APPEND setup "\n# CODIESVR_OPTIONAL_INSTALLER_BEGIN\n${optional_setup}")
    endif()
    get_filename_component(installer_name "${INSTALLER}" NAME)
    file(WRITE "${stage}/${installer_name}" "${setup}")
else()
    file(COPY "${INSTALLER}" DESTINATION "${stage}")
endif()
# Same place relative to README.md as in the repository, so its link works.
file(COPY "${GUIDE}" DESTINATION "${stage}/docs")
if(PACKAGE STREQUAL "Dirt4VR")
    file(COPY "${SOURCE_DIR}/docs/dirt4/CHANGELOG.md" DESTINATION "${stage}/docs/dirt4")
endif()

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
