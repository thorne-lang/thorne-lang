cmake_minimum_required(VERSION 3.21)

set(VERSION "1.0.0")
set(ROOT "${CMAKE_CURRENT_LIST_DIR}")
if(NOT DEFINED BUILD_DIR)
    set(BUILD_DIR "${ROOT}/build")
endif()
set(STAGE_DIR "${ROOT}/dist/thorne")

if(WIN32)
    set(OS_TAG "win64")
elseif(APPLE)
    set(OS_TAG "macos")
else()
    set(OS_TAG "linux")
endif()
set(EXT_DIR "${ROOT}/vscode-ext")

message(STATUS "[1/4] Building thc (${OS_TAG})...")
execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${BUILD_DIR}"
    RESULT_VARIABLE RC
)
if(NOT RC EQUAL 0)
    message(FATAL_ERROR "Build failed")
endif()

message(STATUS "[2/4] Staging dist/thorne (bin + runtime libs + std)...")
file(REMOVE_RECURSE "${STAGE_DIR}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --prefix "${STAGE_DIR}"
    RESULT_VARIABLE RC
)
if(NOT RC EQUAL 0)
    message(FATAL_ERROR "Install staging failed")
endif()

if(APPLE)
    include("${ROOT}/cmake/BundleMacRuntime.cmake")
endif()

message(STATUS "[3/4] Packaging VS Code extension (thorne-lang-${VERSION}.vsix)...")
file(MAKE_DIRECTORY "${STAGE_DIR}/vscode")
set(OUT_VSIX "${STAGE_DIR}/vscode/thorne-lang-${VERSION}.vsix")
if(WIN32)
    set(NPM_CMD cmd /c npm)
    set(NULL_DEV "NUL")
else()
    set(NPM_CMD npm)
    set(NULL_DEV "/dev/null")
endif()

execute_process(
    COMMAND ${NPM_CMD} run package:vsix -- --allow-missing-repository -o "${OUT_VSIX}"
    WORKING_DIRECTORY "${EXT_DIR}"
    INPUT_FILE "${NULL_DEV}"
    RESULT_VARIABLE RC
)
if(NOT RC EQUAL 0 OR NOT EXISTS "${OUT_VSIX}")
    message(FATAL_ERROR "vsce failed to create ${OUT_VSIX}")
endif()

message(STATUS "[4/4] Creating release archive & installer...")
if(WIN32)
    set(ARCHIVE_OUT "${ROOT}/dist/Thorne-${VERSION}-win64.zip")
    file(GLOB STAGE_ITEMS RELATIVE "${STAGE_DIR}" "${STAGE_DIR}/*")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${ARCHIVE_OUT}" --format=zip -- ${STAGE_ITEMS}
        WORKING_DIRECTORY "${STAGE_DIR}" COMMAND_ERROR_IS_FATAL ANY)

    find_program(ISCC_EXE ISCC
        PATHS
            "C:/Program Files (x86)/Inno Setup 6"
            "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6"
    )
    if(ISCC_EXE AND EXISTS "${ROOT}/thorne.iss")
        execute_process(COMMAND "${ISCC_EXE}" "${ROOT}/thorne.iss" RESULT_VARIABLE RC)
        if(NOT RC EQUAL 0)
            message(FATAL_ERROR "Inno Setup failed")
        endif()
        message(STATUS "Created: ${ROOT}/dist/Thorne-Setup-${VERSION}.exe")
    endif()
    message(STATUS "Created: ${ARCHIVE_OUT}")
else()
    configure_file("${ROOT}/packaging/install.sh.in" "${STAGE_DIR}/install.sh" @ONLY NEWLINE_STYLE UNIX)
    file(CHMOD "${STAGE_DIR}/install.sh" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)

    set(ARCHIVE_OUT "${ROOT}/dist/Thorne-${VERSION}-${OS_TAG}.tar.gz")
    file(GLOB STAGE_ITEMS RELATIVE "${STAGE_DIR}" "${STAGE_DIR}/*")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar czf "${ARCHIVE_OUT}" --format=gnutar -- ${STAGE_ITEMS}
        WORKING_DIRECTORY "${STAGE_DIR}" COMMAND_ERROR_IS_FATAL ANY)
    message(STATUS "Created: ${ARCHIVE_OUT}")
endif()
