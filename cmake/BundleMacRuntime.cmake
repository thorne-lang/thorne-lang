# Used only on the staged, unsigned command-line distribution, never on a developer's installation.
include(BundleUtilities)
function(gp_item_default_embedded_path_override item result)
    set(${result} "@executable_path" PARENT_SCOPE)
endfunction()
set(BU_CHMOD_BUNDLE_ITEMS ON)
fixup_bundle("${STAGE_DIR}/bin/thc" "" "")

# install_name_tool changes the bytes covered by the original Mach-O signatures.
file(GLOB bundled_dylibs "${STAGE_DIR}/bin/*.dylib")
foreach(image IN LISTS bundled_dylibs)
    if(NOT IS_SYMLINK "${image}")
        execute_process(COMMAND /usr/bin/codesign --force --sign - "${image}"
                        COMMAND_ERROR_IS_FATAL ANY)
    endif()
endforeach()
execute_process(COMMAND /usr/bin/codesign --force --sign - "${STAGE_DIR}/bin/thc"
                COMMAND_ERROR_IS_FATAL ANY)
