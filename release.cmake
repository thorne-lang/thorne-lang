cmake_minimum_required(VERSION 3.18)

set(VERSION "1.1.1")
set(ROOT "${CMAKE_CURRENT_LIST_DIR}")
set(BUILD_DIR "${ROOT}/build")
set(STAGE_DIR "${ROOT}/dist/thorne")

if(WIN32)
    file(TO_CMAKE_PATH "$ENV{USERPROFILE}" HOME_DIR)
    set(OS_TAG "win64")
else()
    set(HOME_DIR "$ENV{HOME}")
    if(APPLE)
        set(OS_TAG "macos")
    else()
        set(OS_TAG "linux")
    endif()
endif()

if(EXISTS "${ROOT}/vscode-ext/package.json")
    set(EXT_DIR "${ROOT}/vscode-ext")
else()
    set(EXT_ROOT "${HOME_DIR}/.vscode/extensions")
    file(GLOB EXT_CANDIDATES LIST_DIRECTORIES true "${EXT_ROOT}/*thorne-lang*")
    if(NOT EXT_CANDIDATES)
        message(FATAL_ERROR "No *thorne-lang* extension folder found in ${ROOT}/vscode-ext or ${EXT_ROOT}")
    endif()
    list(GET EXT_CANDIDATES -1 EXT_DIR)
endif()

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

message(STATUS "[3/4] Packaging VS Code extension (thorne-lang-${VERSION}.vsix)...")
file(MAKE_DIRECTORY "${STAGE_DIR}/vscode")
set(OUT_VSIX "${STAGE_DIR}/vscode/thorne-lang-${VERSION}.vsix")
file(REMOVE "${EXT_DIR}/.vsixmanifest")

if(WIN32)
    set(NPX_CMD cmd /c npx)
    set(NULL_DEV "NUL")
else()
    set(NPX_CMD npx)
    set(NULL_DEV "/dev/null")
endif()

execute_process(
    COMMAND ${NPX_CMD} --yes @vscode/vsce package --allow-missing-repository -o "${OUT_VSIX}"
    WORKING_DIRECTORY "${EXT_DIR}"
    INPUT_FILE "${NULL_DEV}"
    RESULT_VARIABLE RC
)
if(NOT EXISTS "${OUT_VSIX}")
    message(FATAL_ERROR "vsce failed to create ${OUT_VSIX}")
endif()

message(STATUS "[4/4] Creating release archive & installer...")
if(WIN32)
    set(ARCHIVE_OUT "${ROOT}/dist/Thorne-${VERSION}-win64.zip")
    file(GLOB STAGE_ITEMS RELATIVE "${STAGE_DIR}" "${STAGE_DIR}/*")
    file(ARCHIVE_CREATE OUTPUT "${ARCHIVE_OUT}" PATHS ${STAGE_ITEMS} WORKING_DIRECTORY "${STAGE_DIR}" FORMAT zip)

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
    file(WRITE "${STAGE_DIR}/install.sh"
"#!/usr/bin/env bash
set -e
INSTALL_DIR=\"\$HOME/.thorne\"
mkdir -p \"\$INSTALL_DIR\"
cp -r bin std vscode \"\$INSTALL_DIR/\"
chmod +x \"\$INSTALL_DIR/bin/thc\"
SHELL_RC=\"\$HOME/.bashrc\"
[[ \"\$SHELL\" == *\"zsh\"* ]] && SHELL_RC=\"\$HOME/.zshrc\"
if ! grep -q '\\.thorne/bin' \"\$SHELL_RC\" 2>/dev/null; then
  echo 'export PATH=\"\$HOME/.thorne/bin:\$PATH\"' >> \"\$SHELL_RC\"
fi
if command -v code >/dev/null 2>&1; then
  code --install-extension \"\$INSTALL_DIR/vscode/thorne-lang-${VERSION}.vsix\" || true
fi
echo \"Installed Thorne ${VERSION} to \$INSTALL_DIR! Restart your terminal and run: thc --version\"
")
    file(CHMOD "${STAGE_DIR}/install.sh" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)

    set(ARCHIVE_OUT "${ROOT}/dist/Thorne-${VERSION}-${OS_TAG}.tar.gz")
    file(GLOB STAGE_ITEMS RELATIVE "${STAGE_DIR}" "${STAGE_DIR}/*")
    file(ARCHIVE_CREATE OUTPUT "${ARCHIVE_OUT}" PATHS ${STAGE_ITEMS} WORKING_DIRECTORY "${STAGE_DIR}" FORMAT gnutar COMPRESSION GZip)
    message(STATUS "Created: ${ARCHIVE_OUT}")
endif()
