cmake_minimum_required(VERSION 3.19 FATAL_ERROR)
project(all)

if(QT_SCRCPY_ENABLE_TESTS)
    enable_testing()
endif()

add_subdirectory(QtScrcpy)
