cmake_minimum_required(VERSION 3.16)
project(claude VERSION 0.1.0)

find_package(Albert REQUIRED)
albert_plugin(QT Widgets)
target_sources(${PROJECT_NAME} PRIVATE
    ../../lib/airunner/pluginbase.cpp
    ../../lib/airunner/pluginbase.h
    ../../lib/airunner/runwindow.cpp
    ../../lib/airunner/runwindow.h
)
target_include_directories(${PROJECT_NAME} PRIVATE ../../lib/airunner)
