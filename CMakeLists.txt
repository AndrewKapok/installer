cmake_minimum_required(VERSION 3.16)

project(winget_libaria2 LANGUAGES CXX)

option(BUILD_ARIA2_HELPER "Build the libaria2-backed installer downloader" ON)

set(ARIA2_ROOT "" CACHE PATH "libaria2 installation prefix")

if(NOT WIN32)
    message(FATAL_ERROR "The WinGet deployment tools require Windows.")
endif()

add_executable(winget-deployer
    src/deployer_main.cpp
    src/DeploymentManager.cpp
)
target_compile_features(winget-deployer PRIVATE cxx_std_17)
target_compile_definitions(winget-deployer PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    WINVER=0x0600
    _WIN32_WINNT=0x0600
)
target_link_libraries(winget-deployer PRIVATE advapi32 mpr ole32 shell32 user32 uuid)
if(MINGW)
    target_compile_options(winget-deployer PRIVATE -flto)
    target_link_options(winget-deployer PRIVATE -municode -static -flto)
endif()

if(BUILD_ARIA2_HELPER)
    find_path(ARIA2_INCLUDE_DIR
        NAMES aria2/aria2.h
        HINTS "${ARIA2_ROOT}"
        PATH_SUFFIXES include
    )
    find_library(ARIA2_LIBRARY
        NAMES aria2 libaria2
        HINTS "${ARIA2_ROOT}"
        PATH_SUFFIXES lib lib64
    )

    if(NOT ARIA2_INCLUDE_DIR OR NOT ARIA2_LIBRARY)
        message(FATAL_ERROR
            "A static libaria2 installation is required. Set ARIA2_ROOT to a prefix "
            "containing include/aria2/aria2.h and lib/libaria2.a.")
    endif()

    set(ENV{PKG_CONFIG_PATH} "${ARIA2_ROOT}/lib/pkgconfig")
    find_package(PkgConfig REQUIRED)
    execute_process(
        COMMAND "${PKG_CONFIG_EXECUTABLE}" --static --libs libaria2
        RESULT_VARIABLE ARIA2_PKG_CONFIG_RESULT
        OUTPUT_VARIABLE ARIA2_STATIC_LINK_FLAGS
        ERROR_VARIABLE ARIA2_PKG_CONFIG_ERROR
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(NOT ARIA2_PKG_CONFIG_RESULT EQUAL 0)
        message(FATAL_ERROR
            "Could not resolve static libaria2 dependencies with pkg-config: "
            "${ARIA2_PKG_CONFIG_ERROR}")
    endif()
    separate_arguments(ARIA2_STATIC_LINK_ITEMS NATIVE_COMMAND
        "${ARIA2_STATIC_LINK_FLAGS}")
    list(REMOVE_ITEM ARIA2_STATIC_LINK_ITEMS "-laria2")

    add_executable(winget-aria2-helper
        src/main.cpp
        src/PackageDownloader.cpp
    )
    target_compile_features(winget-aria2-helper PRIVATE cxx_std_17)
    target_compile_definitions(winget-aria2-helper PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        WINVER=0x0600
        _WIN32_WINNT=0x0600
    )
    target_include_directories(winget-aria2-helper PRIVATE "${ARIA2_INCLUDE_DIR}")
    target_link_libraries(winget-aria2-helper PRIVATE
        "${ARIA2_LIBRARY}" ${ARIA2_STATIC_LINK_ITEMS})
    if(MINGW)
        target_compile_options(winget-aria2-helper PRIVATE -flto)
        target_link_options(winget-aria2-helper PRIVATE -municode -static -flto)
    endif()
endif()

