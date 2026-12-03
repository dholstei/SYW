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

# libgit2 (>= 1.1): every git operation goes through it, so no git executable is needed at run time.
# vcpkg: `vcpkg install libgit2`; libgit2 1.9+ installs its own CMake package; otherwise pkg-config.
find_package(unofficial-libgit2 CONFIG QUIET)
if(TARGET unofficial::libgit2::libgit2)
    set(SYW_LIBGIT2 unofficial::libgit2::libgit2)
else()
    find_package(libgit2 CONFIG QUIET)
    if(TARGET libgit2::libgit2package)
        set(SYW_LIBGIT2 libgit2::libgit2package)
    else()
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(LIBGIT2 REQUIRED IMPORTED_TARGET libgit2>=1.1)
        set(SYW_LIBGIT2 PkgConfig::LIBGIT2)
    endif()
endif()
message(STATUS "Using libgit2 target ${SYW_LIBGIT2}")

qt_add_executable(SYW
    SYW.cpp SYW.h
    MainWindow.cpp MainWindow.h
    "${diff_dir}/diff_match_patch.cpp"
)
set_target_properties(SYW PROPERTIES AUTOMOC ON WIN32_EXECUTABLE ON)
target_compile_features(SYW PRIVATE cxx_std_17)
target_include_directories(SYW PRIVATE "${diff_dir}")
target_link_libraries(SYW PRIVATE Qt6::Widgets XmlCls ${SYW_LIBGIT2})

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