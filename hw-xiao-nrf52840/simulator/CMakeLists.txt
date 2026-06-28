cmake_minimum_required(VERSION 3.10)

project(midibox-simulator)

set(PROJ midibox-simulator)
set(CMAKE_EXPORT_COMPILE_COMMANDS 1)

set(SIM_COMMON_SRC_DIR "../../simulator/src")

include(${SIM_COMMON_SRC_DIR}/simulator.cmake)
