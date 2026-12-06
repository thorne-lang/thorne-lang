cmake_minimum_required(VERSION 3.16)
project(MyProject LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# --- core library ---
file(GLOB_RECURSE PROJECT_SOURCES CONFIGURE_DEPENDS src/*.cpp)

if(PROJECT_SOURCES)
    add_library(lang_core STATIC ${PROJECT_SOURCES})
    if(MSVC)
        target_compile_options(lang_core PRIVATE /W4)
    else()
        target_compile_options(lang_core PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
    endif()
else()
    add_library(lang_core INTERFACE)
endif()

target_include_directories(lang_core PUBLIC include)
target_compile_features(lang_core PUBLIC cxx_std_20)

# --- link LLVM ---
if(APPLE)
    list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew/opt/llvm" "/usr/local/opt/llvm")
endif()

if(DEFINED LLVM_ROOT)
    list(APPEND CMAKE_PREFIX_PATH "${LLVM_ROOT}")
endif()

option(USE_MINGW_DIRECT_LLVM "Link MinGW libLLVM*.dll.a directly without find_package" ON)

if(MINGW AND USE_MINGW_DIRECT_LLVM)
    get_filename_component(MINGW_BIN_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
    get_filename_component(MINGW_ROOT "${MINGW_BIN_DIR}" DIRECTORY)

    target_include_directories(lang_core PUBLIC "${MINGW_ROOT}/include")
    target_compile_definitions(lang_core PUBLIC
        __STDC_CONSTANT_MACROS
        __STDC_FORMAT_MACROS
        __STDC_LIMIT_MACROS
    )

    file(GLOB LLVM_MINGW_LIBS "${MINGW_ROOT}/lib/libLLVM*.dll.a")
    if(NOT LLVM_MINGW_LIBS)
        message(FATAL_ERROR
            "No libLLVM*.dll.a found under ${MINGW_ROOT}/lib. "
            "Set -DLLVM_ROOT=... or -DUSE_MINGW_DIRECT_LLVM=OFF to use find_package.")
    endif()
    target_link_libraries(lang_core PUBLIC -Wl,--start-group ${LLVM_MINGW_LIBS} -Wl,--end-group)
else()
    find_package(LLVM REQUIRED CONFIG)
    message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION} in ${LLVM_DIR}")

    target_include_directories(lang_core PUBLIC ${LLVM_INCLUDE_DIRS})
    separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
    target_compile_definitions(lang_core PUBLIC ${LLVM_DEFINITIONS_LIST})

    llvm_map_components_to_libnames(LLVM_LIBS
        core
        support
        irreader
        target
        mc
        native
        nativecodegen
    )
    target_link_libraries(lang_core PUBLIC ${LLVM_LIBS})
endif()

# --- executable ---
add_executable(compilator main.cpp)
target_link_libraries(compilator PRIVATE lang_core)
set_target_properties(compilator PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)