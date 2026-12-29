# MicroTeX (cLaTeXMath line, MIT) built as a small static library with its Qt
# backend. Upstream's CMakeLists is not used: it hard-codes global flags and
# builds sample executables. tinyxml2 (zlib license) is compiled in as well.
include(FetchContent)

# SOURCE_SUBDIR points at a missing directory so MakeAvailable only downloads.
FetchContent_Declare(
    microtex_src
    GIT_REPOSITORY https://github.com/NanoMichael/MicroTeX.git
    GIT_TAG 0e3707f6dafebb121d98b53c64364d16fefe481d
    SOURCE_SUBDIR no-cmake
)
FetchContent_Declare(
    tinyxml2_src
    GIT_REPOSITORY https://github.com/leethomason/tinyxml2.git
    # 10.0.0, by commit: a tag can be moved to other code.
    GIT_TAG 321ea883b7190d4e85cae5512a12e5eaa8f8731f
    SOURCE_SUBDIR no-cmake
)
FetchContent_MakeAvailable(microtex_src tinyxml2_src)

set(_mt ${microtex_src_SOURCE_DIR})

# Upstream frees asprintf()'s buffer (from malloc) with delete in
# LaTeX::queryResourceLocation, which runs at every start of the math worker:
# undefined behaviour, which AddressSanitizer stops the worker for. Changed
# in the downloaded source, once.
file(READ ${_mt}/src/latex.cpp _mt_latex)
string(FIND "${_mt_latex}" "delete userdata_fallback;" _mt_bad_free)
if(NOT _mt_bad_free EQUAL -1)
    string(REPLACE "delete userdata_fallback;" "free(userdata_fallback);" _mt_latex "${_mt_latex}")
    file(WRITE ${_mt}/src/latex.cpp "${_mt_latex}")
endif()

# Its search in the fonts' tables starts with a row too many: a character
# greater than all in a table (such as those of \text{sinc}) was compared
# with what comes after the table. Changed there too, once.
file(READ ${_mt}/src/utils/indexed_arr.h _mt_search)
string(FIND "${_mt_search}" "h = _rows;" _mt_row_too_many)
if(NOT _mt_row_too_many EQUAL -1)
    string(REPLACE "h = _rows;" "h = (int)_rows - 1;" _mt_search "${_mt_search}")
    file(WRITE ${_mt}/src/utils/indexed_arr.h "${_mt_search}")
endif()
file(GLOB_RECURSE _mt_sources CONFIGURE_DEPENDS
    ${_mt}/src/atom/*.cpp
    ${_mt}/src/box/*.cpp
    ${_mt}/src/core/*.cpp
    ${_mt}/src/fonts/*.cpp
    ${_mt}/src/utils/*.cpp
    ${_mt}/src/res/*.cpp
)
add_library(microtex STATIC
    ${_mt_sources}
    ${_mt}/src/latex.cpp
    ${_mt}/src/render.cpp
    ${_mt}/src/platform/qt/graphic_qt.cpp
    ${tinyxml2_src_SOURCE_DIR}/tinyxml2.cpp
)
target_include_directories(microtex SYSTEM PUBLIC ${_mt}/src)
target_include_directories(microtex SYSTEM PRIVATE ${tinyxml2_src_SOURCE_DIR})
target_compile_definitions(microtex PUBLIC BUILD_QT)
target_compile_features(microtex PUBLIC cxx_std_17)
target_link_libraries(microtex PRIVATE Qt6::Gui)
if(MSVC)
    target_compile_options(microtex PRIVATE /w /utf-8)
else()
    target_compile_options(microtex PRIVATE -w)
endif()
set_target_properties(microtex PROPERTIES AUTOMOC OFF POSITION_INDEPENDENT_CODE ON)

# Runtime resources (fonts and XML). Copied into the build tree for development
# runs and tests; installed to share/visnotepad/microtex/res.
set(VN_MICROTEX_RES_BUILD ${CMAKE_BINARY_DIR}/microtex/res)
# res/greek and res/cyrillic are GPL-3.0 and are left out. They only serve
# literal Greek/Cyrillic letters inside \text{}, which then use a system font
# (\alpha and friends come from the Computer Modern fonts and still work).
add_custom_target(microtex_res ALL
    COMMAND ${CMAKE_COMMAND} -E rm -rf ${VN_MICROTEX_RES_BUILD}
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${_mt}/res ${VN_MICROTEX_RES_BUILD}
    COMMAND ${CMAKE_COMMAND} -E rm -rf ${VN_MICROTEX_RES_BUILD}/greek ${VN_MICROTEX_RES_BUILD}/cyrillic
    COMMENT "Copying MicroTeX resources (without the GPL Greek/Cyrillic packages)"
)
add_dependencies(microtex microtex_res)
set(VN_MICROTEX_RES_SOURCE ${_mt}/res)
