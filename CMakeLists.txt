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
target_compile_definitions(winget-deployer PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(winget-deployer PRIVATE advapi32 mpr ole32 shell32 user32 uuid)
if(MINGW)
    target_link_options(winget-deployer PRIVATE -municode)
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
    find_file(ARIA2_RUNTIME_DLL
        NAMES aria2.dll libaria2.dll libaria2-0.dll
        HINTS "${ARIA2_ROOT}"
        PATH_SUFFIXES bin
    )

    if(NOT ARIA2_INCLUDE_DIR OR NOT ARIA2_LIBRARY OR NOT ARIA2_RUNTIME_DLL)
        message(FATAL_ERROR
            "A shared libaria2 installation is required. Set ARIA2_ROOT to a prefix "
            "containing include/aria2/aria2.h, a libaria2 import library in lib/, "
            "and the matching runtime DLL in bin/.")
    endif()

    add_executable(winget-aria2-helper
        src/main.cpp
        src/PackageDownloader.cpp
    )
    target_compile_features(winget-aria2-helper PRIVATE cxx_std_17)
    target_include_directories(winget-aria2-helper PRIVATE "${ARIA2_INCLUDE_DIR}")
    target_link_libraries(winget-aria2-helper PRIVATE "${ARIA2_LIBRARY}")
    if(MINGW)
        target_link_options(winget-aria2-helper PRIVATE -municode)
    endif()

    add_custom_command(TARGET winget-aria2-helper POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${ARIA2_RUNTIME_DLL}" "$<TARGET_FILE_DIR:winget-aria2-helper>"
        VERBATIM
    )
endif()

