cmake_minimum_required(VERSION 3.21)

# ThinkieWinPro has SYW, XmlCls, libxml2, cpp-base64, and vcpkg in sibling directories.
# The vcpkg toolchain must be selected before project() initializes the compiler.
if(CMAKE_HOST_WIN32)
    if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL "")
        set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/../vcpkg/scripts/buildsystems/vcpkg.cmake"
            CACHE FILEPATH "vcpkg toolchain for XmlCls dependencies")
    endif()
    set(VCPKG_TARGET_TRIPLET "x64-windows-static-md" CACHE STRING "vcpkg target triplet")
endif()

if(CMAKE_GENERATOR STREQUAL "Ninja" AND NOT DEFINED CMAKE_BUILD_TYPE AND "$ENV{CMAKE_BUILD_TYPE}" STREQUAL "")
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build configuration")
endif()

project(SYW LANGUAGES C CXX)

if(WIN32)
    if(NOT MSVC OR NOT MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64")
        message(FATAL_ERROR "Configure from the x64 Native Tools Command Prompt for VS 2022.")
    endif()

    # Prefer the newest installed Qt 6 MSVC 2022 x64 kit. Set QT_KIT for another location.
    set(QT_KIT "" CACHE PATH "Qt kit root, e.g. C:/Qt/6.8.3/msvc2022_64")
    if(QT_KIT)
        set(Qt6_DIR "${QT_KIT}/lib/cmake/Qt6")
        if(NOT EXISTS "${Qt6_DIR}/Qt6Config.cmake")
            message(FATAL_ERROR "No Qt6Config.cmake in ${Qt6_DIR}. Check QT_KIT.")
        endif()
    elseif(NOT Qt6_DIR)
        file(GLOB qt_configs "C:/Qt/6.*/msvc2022_64/lib/cmake/Qt6/Qt6Config.cmake")
        if(qt_configs)
            list(SORT qt_configs COMPARE NATURAL ORDER DESCENDING)
            list(GET qt_configs 0 qt_config)
            get_filename_component(Qt6_DIR "${qt_config}" DIRECTORY)
        endif()
    endif()
endif()
find_package(Qt6 REQUIRED COMPONENTS Widgets)
message(STATUS "Using Qt ${Qt6_VERSION} from ${Qt6_DIR}")

set(diff_dir "${CMAKE_CURRENT_SOURCE_DIR}/extern/diff-match-patch/cpp")
if(NOT EXISTS "${diff_dir}/diff_match_patch.cpp")
    message(FATAL_ERROR "From the SYW directory, run: git submodule update --init --recursive")
endif()

set(XMLCLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../XmlCls" CACHE PATH "XmlCls source checkout")
if(NOT EXISTS "${XMLCLS_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Expected the XmlCls project in ${XMLCLS_DIR}. Check XMLCLS_DIR.")
endif()
add_subdirectory("${XMLCLS_DIR}" XmlCls EXCLUDE_FROM_ALL)
# XmlCls is a static library with no sources of its own (it links the XmlClsObjects object
# library), and Xcode makes no archive for such a target (see CMake's add_library(OBJECT) notes).
# Under Xcode (iPadOS) SYW therefore links XmlCls's object files directly.
if(CMAKE_GENERATOR STREQUAL "Xcode")
    set(xmlcls_link XmlClsObjects)
else()
    set(xmlcls_link XmlCls)
endif()

qt_add_executable(SYW
    SYW.cpp SYW.h
    MainWindow.cpp MainWindow.h
    "${diff_dir}/diff_match_patch.cpp"
)
set_target_properties(SYW PROPERTIES AUTOMOC ON WIN32_EXECUTABLE ON MACOSX_BUNDLE ON)
target_compile_features(SYW PRIVATE cxx_std_17)
target_include_directories(SYW PRIVATE "${diff_dir}")

# libgit2 (>= 1.1): every git operation goes through it, so no git executable is needed at run time.
# Linked statically on Windows and macOS.
target_compile_definitions(SYW PRIVATE
    GIT_STATIC
)

if(WIN32)
    set(LIBGIT2_ROOT "C:/Users/dghol/source/repos/libgit2" CACHE PATH "libgit2 source checkout with build/Release/git2.lib")
    set(libgit2_lib "${LIBGIT2_ROOT}/build/Release/git2.lib")
    if(NOT EXISTS "${libgit2_lib}")
        message(FATAL_ERROR "No libgit2 library ${libgit2_lib}. Check LIBGIT2_ROOT.")
    endif()
    target_include_directories(SYW PRIVATE "${LIBGIT2_ROOT}/include")
    target_link_libraries(SYW PRIVATE
        Qt6::Widgets
        ${xmlcls_link}
        "${libgit2_lib}"
        winhttp
        rpcrt4
    )
elseif(APPLE)
    # macOS and iPadOS (IOS). Static libgit2 built with USE_SSH=libssh2 and USE_HTTPS=OpenSSL (see
    # .github/workflows/macos.sh and ipados.sh), so its own dependencies are linked here: libssh2, OpenSSL,
    # and zlib and iconv from the SDK.
    if(IOS)
        # Qt's iOS Info.plist template plus the keys that show SYW's Documents folder in the Files app;
        # Qt fills in its @...@ entries, CMake the ${...} ones. iPad only.
        set_target_properties(SYW PROPERTIES
            MACOSX_BUNDLE_GUI_IDENTIFIER "com.github.dholstei.SYW"
            MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/ios/Info.plist.in"
            XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "2")
    endif()
    set(LIBGIT2_ROOT "" CACHE PATH "libgit2 install prefix (lib/libgit2.a, include/git2.h)")
    set(LIBSSH2_ROOT "" CACHE PATH "libssh2 install prefix (lib/libssh2.a)")
    foreach(f "${LIBGIT2_ROOT}/lib/libgit2.a" "${LIBGIT2_ROOT}/include/git2.h" "${LIBSSH2_ROOT}/lib/libssh2.a")
        if(NOT EXISTS "${f}")
            message(FATAL_ERROR "Missing ${f}. Set LIBGIT2_ROOT and LIBSSH2_ROOT to the static install prefixes.")
        endif()
    endforeach()
    find_package(OpenSSL REQUIRED COMPONENTS SSL Crypto)
    find_package(ZLIB REQUIRED)
    find_package(Iconv REQUIRED)
    target_include_directories(SYW PRIVATE "${LIBGIT2_ROOT}/include")
    target_link_libraries(SYW PRIVATE
        Qt6::Widgets
        ${xmlcls_link}
        "${LIBGIT2_ROOT}/lib/libgit2.a"
        "${LIBSSH2_ROOT}/lib/libssh2.a"
        OpenSSL::SSL
        OpenSSL::Crypto
        ZLIB::ZLIB
        Iconv::Iconv
    )
else()
    message(FATAL_ERROR "The CMake build supports Windows and macOS; on Linux use the Makefile.")
endif()

if(MSVC)
    target_compile_options(SYW PRIVATE /utf-8 /Zc:__cplusplus)
    # Copy linked DLLs (including shared libxml2), then deploy Qt's platform plugins.
    add_custom_command(TARGET SYW POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                $<TARGET_RUNTIME_DLLS:SYW> "$<TARGET_FILE_DIR:SYW>"
        COMMAND "$<TARGET_FILE_DIR:Qt6::qmake>/windeployqt.exe"
                "$<IF:$<CONFIG:Debug>,--debug,--release>" "$<TARGET_FILE:SYW>"
        COMMAND_EXPAND_LISTS VERBATIM)
endif()