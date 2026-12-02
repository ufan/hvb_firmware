cmake_minimum_required(VERSION 3.20)
project(psb_demo_app)
add_subdirectory(cli)
add_subdirectory(tui)

if(BUILD_GUI)
    add_subdirectory(gui)
endif()
