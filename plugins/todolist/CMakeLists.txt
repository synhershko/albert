cmake_minimum_required(VERSION 3.16)
project(todolist VERSION 1.0.0)

find_package(Albert REQUIRED)
find_package(Qt6Keychain REQUIRED)
find_package(QCoro6 REQUIRED COMPONENTS Coro)

# Header-only optional extension contract; do not link/load Obsidian for Todoist.
albert_plugin(QT Core Widgets Network Concurrent
    INCLUDE PRIVATE ../obsidian/include
    LINK PRIVATE Qt6Keychain::Qt6Keychain QCoro6::Coro)

if (BUILD_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_executable(todolist_test tests/test.cpp src/task.cpp src/notestore.cpp src/todoistclient.cpp)
    target_include_directories(todolist_test PRIVATE src)
    target_link_libraries(todolist_test PRIVATE Qt6::Test Qt6::Network Qt6::Core)
    target_compile_features(todolist_test PRIVATE cxx_std_23)
    set_target_properties(todolist_test PROPERTIES AUTOMOC ON)
    add_test(NAME todolist_test COMMAND todolist_test)
    set_tests_properties(todolist_test PROPERTIES TIMEOUT 30)
endif()
