cmake_minimum_required(VERSION 3.10)
project(WinnerZ)

if(NOT CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE STREQUAL "")
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build." FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_definitions(-D_CRT_SECURE_NO_WARNINGS)

if(MSVC)
    add_compile_options(/bigobj)
    
    # Disable Whole Program Optimization (LTCG) to prevent "Generating Code..." crashes and OOM on 32-bit GitHub Actions
    string(REPLACE "/GL" "" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
    string(REPLACE "/GL" "" CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")
    string(REPLACE "/LTCG" "" CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE}")
    string(REPLACE "/LTCG" "" CMAKE_SHARED_LINKER_FLAGS_RELEASE "${CMAKE_SHARED_LINKER_FLAGS_RELEASE}")
    string(REPLACE "/LTCG" "" CMAKE_MODULE_LINKER_FLAGS_RELEASE "${CMAKE_MODULE_LINKER_FLAGS_RELEASE}")
    
    # Also for MinSizeRel and RelWithDebInfo just in case
    string(REPLACE "/GL" "" CMAKE_CXX_FLAGS_MINSIZEREL "${CMAKE_CXX_FLAGS_MINSIZEREL}")
    string(REPLACE "/GL" "" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
endif()

if(WIN32)
    option(WINNERZ_BUILD_PYTHON_WRAPPER "Build Python module (Pybind11)" ON)
else()
    option(WINNERZ_BUILD_PYTHON_WRAPPER "Build Python module (Pybind11)" ON)
endif()

# Use the pinned single-header copy shipped with the source tree so wheel
# builds do not need network access to fetch nlohmann/json.
add_library(winnerz_nlohmann_json INTERFACE)
target_include_directories(winnerz_nlohmann_json INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/third-party"
)

set(WINNERZ_FREETYPE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third-party/freetype-2.14.3")
if(EXISTS "${WINNERZ_FREETYPE_DIR}/CMakeLists.txt")
    set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)

    add_subdirectory("${WINNERZ_FREETYPE_DIR}" EXCLUDE_FROM_ALL)
    if(TARGET freetype)
        set_target_properties(freetype PROPERTIES POSITION_INDEPENDENT_CODE ON)
    endif()
endif()

include(FetchContent)
FetchContent_Declare(
    harfbuzz
    URL https://github.com/harfbuzz/harfbuzz/releases/download/8.3.0/harfbuzz-8.3.0.tar.xz
)
FetchContent_MakeAvailable(harfbuzz)

add_library(WinnerZ STATIC
    redactor/redactor.cpp
    src/preview_pdf.cpp
    extract_text/extractor_logic.cpp
    extract_text/glyph_position_index.hpp
    extract_text/glyph_deduplication.hpp
    extract_text/page_scene.cpp
    extract_text/page_layout_mode.cpp
    extract_text/scene_visible_geometry.cpp
    extract_text/paragraph_mode.cpp
    extract_text/pdf_engine.cpp
    extract_text/parse.cpp
    extract_text/xref.cpp
    extract_text/cmap_parse.cpp
    extract_text/cmap.cpp
    extract_text/cmap_table.cpp
    extract_text/unicode.cpp
    extract_text/type_3.cpp
    extract_text/decoder_inflate.cpp
    extract_text/bidi.cpp
    extract_text/bidi_std.cpp
    extract_text/ucdn.cpp
    extract_text/miniz.c
    extract_text/micro_ocr.cpp
    extract_text/pdf_font_metrics.cpp
)
set_target_properties(WinnerZ PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(WinnerZ PUBLIC cxx_std_20)
if(WIN32)
    target_compile_definitions(WinnerZ PUBLIC NOMINMAX)
endif()
find_package(ZLIB QUIET)
if(NOT ZLIB_FOUND)
    include(FetchContent)
    FetchContent_Declare(
        ZLIB
        URL https://github.com/madler/zlib/archive/refs/tags/v1.3.1.zip
    )
    FetchContent_MakeAvailable(ZLIB)
    if(TARGET zlibstatic)
        add_library(ZLIB::ZLIB ALIAS zlibstatic)
        set(ZLIB_FOUND TRUE)
        target_include_directories(WinnerZ PUBLIC "${zlib_SOURCE_DIR}" "${zlib_BINARY_DIR}")
    elseif(TARGET zlib)
        add_library(ZLIB::ZLIB ALIAS zlib)
        set(ZLIB_FOUND TRUE)
        target_include_directories(WinnerZ PUBLIC "${zlib_SOURCE_DIR}" "${zlib_BINARY_DIR}")
    endif()
endif()
target_include_directories(WinnerZ PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/redactor"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/extract_text"
)

# Optional standalone tests use the same include directories as the core.
option(WINNERZ_BUILD_TESTS "Build WinnerZ regression tests" OFF)
if(WINNERZ_BUILD_TESTS)
    enable_testing()
    foreach(test_name IN ITEMS glyph_position_index_test glyph_deduplication_test)
        add_executable(${test_name} tests/${test_name}.cpp)
        target_include_directories(${test_name} PRIVATE
            "$<TARGET_PROPERTY:WinnerZ,INTERFACE_INCLUDE_DIRECTORIES>")
        target_compile_features(${test_name} PRIVATE cxx_std_20)
        add_test(NAME ${test_name} COMMAND ${test_name})
    endforeach()
endif()

if(UNIX AND NOT APPLE)
    find_library(
        WINNERZ_LCMS2_LIB
        NAMES lcms2 lcms2.so.2 liblcms2.so.2
        PATHS /lib/x86_64-linux-gnu /usr/lib/x86_64-linux-gnu
    )
endif()

if(WINNERZ_LCMS2_LIB)
    target_link_libraries(WinnerZ PUBLIC "${WINNERZ_LCMS2_LIB}")
    target_compile_definitions(WinnerZ PRIVATE WINNERZ_USE_LCMS2=1)
else()
    target_compile_definitions(WinnerZ PRIVATE WINNERZ_USE_LCMS2=0)
endif()

set(PDFIUM_VERSION "7891")

if(WIN32)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64" OR CMAKE_GENERATOR_PLATFORM MATCHES "ARM64")
        set(PDFIUM_PLATFORM "win-arm64")
    elseif(CMAKE_SIZEOF_VOID_P EQUAL 4)
        set(PDFIUM_PLATFORM "win-x86")
    else()
        set(PDFIUM_PLATFORM "win-x64")
    endif()
    set(PDFIUM_LINK_LIB "pdfium.dll.lib")
    set(PDFIUM_SHARED_LIB "bin/pdfium.dll")
elseif(APPLE)
    if(CMAKE_OSX_ARCHITECTURES MATCHES "arm64" OR CMAKE_SYSTEM_PROCESSOR MATCHES "arm64")
        set(PDFIUM_PLATFORM "osx-arm64")
    else()
        set(PDFIUM_PLATFORM "osx-x64")
    endif()
    set(PDFIUM_LINK_LIB "libpdfium.dylib")
    set(PDFIUM_SHARED_LIB "lib/libpdfium.dylib")
else()
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
        set(PDFIUM_PLATFORM "linux-arm64")
    else()
        set(PDFIUM_PLATFORM "linux-x64")
    endif()
    set(PDFIUM_LINK_LIB "libpdfium.so")
    set(PDFIUM_SHARED_LIB "lib/libpdfium.so")
endif()

set(WINNERZ_PDFIUM_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third-party/${PDFIUM_PLATFORM}")
set(WINNERZ_PDFIUM_INCLUDE_DIR "${WINNERZ_PDFIUM_ROOT}/include")
if(WIN32)
    set(WINNERZ_PDFIUM_LIB "${WINNERZ_PDFIUM_ROOT}/lib/${PDFIUM_LINK_LIB}")
else()
    set(WINNERZ_PDFIUM_LIB "${WINNERZ_PDFIUM_ROOT}/${PDFIUM_SHARED_LIB}")
endif()
set(WINNERZ_PDFIUM_SHARED_FILE "${WINNERZ_PDFIUM_ROOT}/${PDFIUM_SHARED_LIB}")

if(NOT EXISTS "${WINNERZ_PDFIUM_INCLUDE_DIR}/fpdfview.h")
    message(FATAL_ERROR "Local PDFium headers are missing: ${WINNERZ_PDFIUM_INCLUDE_DIR}")
endif()
if(NOT EXISTS "${WINNERZ_PDFIUM_LIB}")
    message(FATAL_ERROR "Local PDFium link library is missing for ${PDFIUM_PLATFORM}: ${WINNERZ_PDFIUM_LIB}")
endif()
if(NOT EXISTS "${WINNERZ_PDFIUM_SHARED_FILE}")
    message(FATAL_ERROR "Local PDFium runtime library is missing for ${PDFIUM_PLATFORM}: ${WINNERZ_PDFIUM_SHARED_FILE}")
endif()
if(EXISTS "${WINNERZ_PDFIUM_ROOT}/VERSION")
    file(READ "${WINNERZ_PDFIUM_ROOT}/VERSION" WINNERZ_PDFIUM_PACKAGE_VERSION)
    string(FIND "${WINNERZ_PDFIUM_PACKAGE_VERSION}" "BUILD=${PDFIUM_VERSION}" WINNERZ_PDFIUM_VERSION_MATCH)
    if(WINNERZ_PDFIUM_VERSION_MATCH EQUAL -1)
        message(FATAL_ERROR
            "PDFium version mismatch in ${WINNERZ_PDFIUM_ROOT}/VERSION; expected build ${PDFIUM_VERSION}")
    endif()
endif()

# Never modify the vendored macOS binary in the source tree. Link and package a
# build-tree copy with a predictable install name instead.
if(APPLE)
    set(WINNERZ_PDFIUM_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}/pdfium/${PDFIUM_PLATFORM}")
    file(MAKE_DIRECTORY "${WINNERZ_PDFIUM_BUILD_DIR}/lib")
    set(WINNERZ_PDFIUM_SHARED_FILE "${WINNERZ_PDFIUM_BUILD_DIR}/lib/libpdfium.dylib")
    configure_file(
        "${WINNERZ_PDFIUM_ROOT}/${PDFIUM_SHARED_LIB}"
        "${WINNERZ_PDFIUM_SHARED_FILE}"
        COPYONLY
    )
    set(WINNERZ_PDFIUM_LIB "${WINNERZ_PDFIUM_SHARED_FILE}")
    execute_process(COMMAND install_name_tool -id "@rpath/libpdfium.dylib" "${WINNERZ_PDFIUM_SHARED_FILE}"
        RESULT_VARIABLE WINNERZ_PDFIUM_INSTALL_NAME_RESULT)
    if(NOT WINNERZ_PDFIUM_INSTALL_NAME_RESULT EQUAL 0)
        message(FATAL_ERROR "Failed to set install name on local PDFium copy: ${WINNERZ_PDFIUM_SHARED_FILE}")
    endif()
endif()

target_sources(WinnerZ PRIVATE src/drawing.cpp insert_text/insert.cpp)
target_include_directories(WinnerZ PUBLIC "${WINNERZ_PDFIUM_INCLUDE_DIR}")
target_link_libraries(WinnerZ PUBLIC "${WINNERZ_PDFIUM_LIB}")
target_compile_definitions(WinnerZ PUBLIC WINNERZ_USE_PDFIUM_PREVIEW=1)

if(TARGET freetype)
    target_link_libraries(WinnerZ PUBLIC winnerz_nlohmann_json freetype harfbuzz harfbuzz-subset)
    target_compile_definitions(WinnerZ PRIVATE WINEXTRACT_USE_FREETYPE=1)
else()
    target_link_libraries(WinnerZ PUBLIC winnerz_nlohmann_json harfbuzz)
endif()

if(ZLIB_FOUND)
    target_link_libraries(WinnerZ PUBLIC ZLIB::ZLIB)
    target_compile_definitions(WinnerZ PRIVATE WINNERZ_USE_ZLIB=1)
endif()


if(WINNERZ_BUILD_PYTHON_WRAPPER)
    set(PYBIND11_FINDPYTHON ON)
    find_package(pybind11 CONFIG QUIET)
    if(NOT pybind11_FOUND)
        include(FetchContent)
        FetchContent_Declare(
            pybind11
            URL https://github.com/pybind/pybind11/archive/refs/tags/v2.13.6.zip
        )
        FetchContent_MakeAvailable(pybind11)
    endif()

    pybind11_add_module(winnerz_core wrapper_python/winnerz_python_wrapper.cpp)
    target_compile_features(winnerz_core PRIVATE cxx_std_20)
    

    
    target_include_directories(winnerz_core PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}"
    )

    target_link_libraries(winnerz_core PRIVATE WinnerZ)
    
    add_custom_command(TARGET winnerz_core POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${WINNERZ_PDFIUM_SHARED_FILE}"
            "$<TARGET_FILE_DIR:winnerz_core>"
    )
    
    if(UNIX AND NOT APPLE)
        target_link_options(winnerz_core PRIVATE "-Wl,--allow-multiple-definition")
    elseif(MINGW)
        target_link_options(winnerz_core PRIVATE "-Wl,--allow-multiple-definition" "-static-libgcc" "-static-libstdc++")
    elseif(MSVC)
        target_link_options(winnerz_core PRIVATE "/FORCE:MULTIPLE")
    endif()
    
    if(APPLE)
        set_target_properties(winnerz_core PROPERTIES
            INSTALL_RPATH "@loader_path"
            BUILD_RPATH "@loader_path"
        )
        # Avoid build failure if the library name doesn't exactly match
        add_custom_command(TARGET winnerz_core POST_BUILD
            COMMAND install_name_tool -change "./libpdfium.dylib" "@loader_path/libpdfium.dylib" "$<TARGET_FILE:winnerz_core>" || true
            COMMAND install_name_tool -change "libpdfium.dylib" "@loader_path/libpdfium.dylib" "$<TARGET_FILE:winnerz_core>" || true
            COMMAND install_name_tool -change "@rpath/libpdfium.dylib" "@loader_path/libpdfium.dylib" "$<TARGET_FILE:winnerz_core>" || true
        )
    endif()

    set_target_properties(winnerz_core PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python"
        LIBRARY_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python"
        LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python"
        LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python"
        LIBRARY_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python"
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python"
        RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python"
    )

    if(UNIX AND NOT APPLE)
        set_target_properties(winnerz_core PROPERTIES
            PREFIX ""
            OUTPUT_NAME "winnerz_core"
            BUILD_RPATH "\$ORIGIN"
            INSTALL_RPATH "\$ORIGIN"
            BUILD_RPATH_USE_ORIGIN ON
        )

        file(GLOB WINNERZ_STALE_WINDOWS_ARTIFACTS
            "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python/winnerz_core*.pyd"
            "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/python/winnerz_core*.pdb"
        )

        if(WINNERZ_STALE_WINDOWS_ARTIFACTS)
            add_custom_command(TARGET winnerz_core POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E rm -f ${WINNERZ_STALE_WINDOWS_ARTIFACTS}
                VERBATIM
            )
        endif()
    endif()

    install(TARGETS winnerz_core DESTINATION winnerz)
    install(FILES winnerz/python/__init__.py DESTINATION winnerz)
    install(FILES winnerz/python/winnerz_core.pyi DESTINATION winnerz)
    install(FILES "${WINNERZ_PDFIUM_SHARED_FILE}" DESTINATION winnerz)
endif()

if(EMSCRIPTEN)
    # ─── WASM build using Emscripten Embind ───────────────────────────────────
    # Build command (run in WSL after sourcing emsdk_env.sh):
    #   mkdir -p build-wasm && cd build-wasm
    #   emcmake cmake .. -DWINNERZ_BUILD_PYTHON_WRAPPER=OFF
    #   emmake make winnerz_wasm -j4
    # Output goes to winnerz/js/winnerz_wasm.{js,wasm}
    # ─────────────────────────────────────────────────────────────────────────

    add_executable(winnerz_wasm wrapper_wasm/winnerz_wasm_embind.cpp)

    target_compile_features(winnerz_wasm PRIVATE cxx_std_20)

    target_include_directories(winnerz_wasm PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}"
    )

    target_link_libraries(winnerz_wasm PRIVATE WinnerZ)

    # Output: winnerz/js/winnerz_wasm.js  +  winnerz/js/winnerz_wasm.wasm
    set_target_properties(winnerz_wasm PROPERTIES
        OUTPUT_NAME "winnerz_wasm"
        SUFFIX ".js"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/js"
    )

    # Emscripten linker flags
    target_link_options(winnerz_wasm PRIVATE
        # Embind – exposes C++ classes to JS
        "-lembind"

        # Modularize output so it can be imported as an ES module or CommonJS
        "-sMODULARIZE=1"
        "-sEXPORT_NAME=createWinnerzModule"

        # WASM output
        "-sWASM=1"

        # Allow heap to grow for large PDFs (up to 512 MB)
        "-sALLOW_MEMORY_GROWTH=1"
        "-sMAXIMUM_MEMORY=536870912"  # 512 MB

        # Initial memory (16 MB)
        "-sINITIAL_MEMORY=16777216"

        # No main() entry point – this is a library
        "--no-entry"

        # Export the module factory
        "-sEXPORTED_RUNTIME_METHODS=['FS','HEAP8','HEAPU8']"

        # Disable filesystem (we load PDFs from memory)
        "-sFORCE_FILESYSTEM=0"

        # Enable exception handling (needed for std::runtime_error)
        "-fexceptions"
        "-sDISABLE_EXCEPTION_CATCHING=0"

        # Emscripten provided libraries (ports)
        "-sUSE_FREETYPE=1"
        "-sUSE_HARFBUZZ=1"
        "-sUSE_ZLIB=1"
        "-sUSE_LIBPNG=1"

        # Generate separate .wasm file (better browser caching)
        "-sSINGLE_FILE=0"
    )

    # Compile with exceptions enabled and Emscripten ports
    target_compile_options(winnerz_wasm PRIVATE 
        "-fexceptions"
        "-sUSE_FREETYPE=1"
        "-sUSE_HARFBUZZ=1"
        "-sUSE_ZLIB=1"
        "-sUSE_LIBPNG=1"
    )

    # In WASM, we do NOT use PDFium (no binaries), so skip pdfium features
    target_compile_definitions(winnerz_wasm PRIVATE
        WINNERZ_USE_PDFIUM_PREVIEW=0
        WINNERZ_WASM_BUILD=1
    )

    # Copy outputs to winnerz/js for distribution
    add_custom_command(TARGET winnerz_wasm POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/js"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE_DIR:winnerz_wasm>/winnerz_wasm.js"
            "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/js/winnerz_wasm.js"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE_DIR:winnerz_wasm>/winnerz_wasm.wasm"
            "${CMAKE_CURRENT_SOURCE_DIR}/winnerz/js/winnerz_wasm.wasm"
        VERBATIM
    )
endif()


