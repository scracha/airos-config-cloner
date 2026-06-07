cmake_minimum_required(VERSION 3.15)
project(airos_cloner C)

# If using vcpkg, set CMAKE_TOOLCHAIN_FILE to vcpkg.cmake
# cmake -B build -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake

set(CMAKE_C_STANDARD 11)

# Find dependencies
find_package(libssh2 CONFIG REQUIRED)
find_package(CURL CONFIG REQUIRED)

# Source files
set(SOURCES
    main.c
    gui.c
    ssh_ops.c
    credentials.c
    aircontrol2.c
    ping_check.c
    clone_logic.c
)

# Build as Windows GUI app (no console window)
add_executable(airos_cloner WIN32 ${SOURCES})

# Link libraries
target_link_libraries(airos_cloner PRIVATE
    libssh2::libssh2
    CURL::libcurl
    ws2_32
    iphlpapi
    crypt32
    comctl32
    comdlg32
)

# Compiler warnings
if(MSVC)
    target_compile_options(airos_cloner PRIVATE /W4)
else()
    target_compile_options(airos_cloner PRIVATE -Wall -Wextra)
endif()
