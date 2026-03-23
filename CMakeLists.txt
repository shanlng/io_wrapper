cmake_minimum_required(VERSION 3.16)
project(xr_io VERSION 1.0.0 LANGUAGES CXX)

# ─── Optional ROS2 / ament integration ───────────────────────────────────────
# When built inside a colcon workspace, ament_cmake is available and we export
# the library so that other ament packages can find it via
#   find_package(xr_io REQUIRED)
# When built standalone (plain cmake), ament is silently skipped.
find_package(ament_cmake QUIET)

# ─── C++ Standard ────────────────────────────────────────────────────────────
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ─── Build options ────────────────────────────────────────────────────────────
option(XR_IO_BUILD_TESTS    "Build unit tests"    ON)
option(XR_IO_BUILD_EXAMPLES "Build example programs" ON)

# ─── Library ──────────────────────────────────────────────────────────────────
add_library(xr_io STATIC
    src/io_manager.cpp
    src/socketcan_device.cpp
    src/serial_device.cpp
)

set_target_properties(xr_io PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(xr_io
    PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_options(xr_io PRIVATE
    -Wall -Wextra -Wpedantic
    $<$<CONFIG:Release>:-O3>
    $<$<CONFIG:Debug>:-O0 -g>
)

# epoll/eventfd are provided by glibc; link pthread for std::thread.
target_link_libraries(xr_io PUBLIC pthread)

# ─── Tests ────────────────────────────────────────────────────────────────────
if(XR_IO_BUILD_TESTS)
    enable_testing()

    add_executable(test_io_manager test/test_io_manager.cpp)
    target_link_libraries(test_io_manager PRIVATE xr_io)
    add_test(NAME test_io_manager COMMAND test_io_manager)
endif()

# ─── Examples ─────────────────────────────────────────────────────────────────
if(XR_IO_BUILD_EXAMPLES)
    add_executable(can_loopback example/can_loopback.cpp)
    target_link_libraries(can_loopback PRIVATE xr_io)
    if(ament_cmake_FOUND)
        install(TARGETS can_loopback DESTINATION lib/${PROJECT_NAME})
    endif()
endif()

# ─── Install ──────────────────────────────────────────────────────────────────
install(TARGETS xr_io
    EXPORT export_xr_io
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(DIRECTORY include/ DESTINATION include)

# ─── ament exports (only when building inside a colcon workspace) ─────────────
if(ament_cmake_FOUND)
    ament_export_targets(export_xr_io HAS_LIBRARY_TARGET)
    ament_export_include_directories(include)
    ament_export_libraries(xr_io)
    ament_package()
endif()
