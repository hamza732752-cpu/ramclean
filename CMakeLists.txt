cmake_minimum_required(VERSION 3.18)
project(ramclean LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(ramclean ramclean.cpp)

# ramclean.rc embeds ramclean.ico as icon resource 1 + VERSIONINFO.
add_executable(ramclean_ui WIN32 ramclean_ui.cpp ramclean.rc)

if(MSVC)
    foreach(tgt ramclean ramclean_ui)
        target_compile_options(${tgt} PRIVATE /W4 /permissive-)
    endforeach()
else()
    foreach(tgt ramclean ramclean_ui)
        target_compile_options(${tgt} PRIVATE -Wall -Wextra -Wpedantic)
        target_link_options(${tgt} PRIVATE -static)
    endforeach()
endif()

target_link_libraries(ramclean PRIVATE psapi advapi32 ntdll user32)
target_link_libraries(ramclean_ui PRIVATE psapi advapi32 ntdll gdiplus dwmapi gdi32 user32 ole32 winmm)
