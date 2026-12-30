cmake_minimum_required(VERSION 3.16)

project(smart_cat_edge VERSION 0.1.0 LANGUAGES CXX)

option(SMART_CAT_BUILD_TESTS "Build CTest unit tests" ON)
option(SMART_CAT_ENABLE_RKNN "Build the RKNN C API backend" OFF)
option(SMART_CAT_ENABLE_GPIOD "Build the libgpiod HX711 backend" OFF)
option(SMART_CAT_ENABLE_SQLITE "Build the SQLite transaction store" OFF)
set(SMART_CAT_RKNN_INCLUDE_DIR "" CACHE PATH "Directory containing rknn_api.h")
set(SMART_CAT_RKNN_LIBRARY "" CACHE FILEPATH "Path to librknnrt.so or librknn_api.so")
set(SMART_CAT_GPIOD_INCLUDE_DIR "" CACHE PATH "Directory containing gpiod.h")
set(SMART_CAT_GPIOD_LIBRARY "" CACHE FILEPATH "Path to libgpiod.so")
set(SMART_CAT_SQLITE_LIBRARY "" CACHE FILEPATH "Path to libsqlite3.so")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(smart_cat_core STATIC
    src/app.cpp
    src/hx711.cpp
    src/image.cpp
    src/syn6288.cpp
    src/transaction_hardware.cpp
    src/transaction_pipeline.cpp
    src/yolo_postprocess.cpp
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(smart_cat_core PRIVATE src/v4l2_camera_linux.cpp)
else()
    target_sources(smart_cat_core PRIVATE src/v4l2_camera_stub.cpp)
endif()

if(SMART_CAT_ENABLE_RKNN)
    if(NOT SMART_CAT_RKNN_INCLUDE_DIR OR NOT SMART_CAT_RKNN_LIBRARY)
        message(FATAL_ERROR "SMART_CAT_ENABLE_RKNN requires SMART_CAT_RKNN_INCLUDE_DIR and SMART_CAT_RKNN_LIBRARY")
    endif()
    target_sources(smart_cat_core PRIVATE src/rknn_detector_rknn.cpp)
    target_include_directories(smart_cat_core PRIVATE ${SMART_CAT_RKNN_INCLUDE_DIR})
    target_link_libraries(smart_cat_core PRIVATE ${SMART_CAT_RKNN_LIBRARY})
    target_compile_definitions(smart_cat_core PUBLIC SMART_CAT_ENABLE_RKNN=1)
else()
    target_sources(smart_cat_core PRIVATE src/rknn_detector_stub.cpp)
endif()

if(SMART_CAT_ENABLE_GPIOD)
    if(NOT SMART_CAT_GPIOD_INCLUDE_DIR OR NOT SMART_CAT_GPIOD_LIBRARY)
        message(FATAL_ERROR "SMART_CAT_ENABLE_GPIOD requires SMART_CAT_GPIOD_INCLUDE_DIR and SMART_CAT_GPIOD_LIBRARY")
    endif()
    target_sources(smart_cat_core PRIVATE src/hx711_gpiod_linux.cpp)
    target_include_directories(smart_cat_core PRIVATE ${SMART_CAT_GPIOD_INCLUDE_DIR})
    target_link_libraries(smart_cat_core PRIVATE ${SMART_CAT_GPIOD_LIBRARY})
    target_compile_definitions(smart_cat_core PUBLIC SMART_CAT_ENABLE_GPIOD=1)
else()
    target_sources(smart_cat_core PRIVATE src/hx711_stub.cpp)
endif()

if(SMART_CAT_ENABLE_SQLITE)
    if(NOT SMART_CAT_SQLITE_LIBRARY)
        message(FATAL_ERROR "SMART_CAT_ENABLE_SQLITE requires SMART_CAT_SQLITE_LIBRARY")
    endif()
    target_sources(smart_cat_core PRIVATE src/transaction_store_sqlite.cpp)
    target_link_libraries(smart_cat_core PRIVATE ${SMART_CAT_SQLITE_LIBRARY})
    target_compile_definitions(smart_cat_core PUBLIC SMART_CAT_ENABLE_SQLITE=1)
else()
    target_sources(smart_cat_core PRIVATE src/transaction_store_stub.cpp)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(smart_cat_core PRIVATE src/syn6288_uart_linux.cpp)
    target_sources(smart_cat_core PRIVATE src/mqtt_publisher_linux.cpp)
else()
    target_sources(smart_cat_core PRIVATE src/syn6288_uart_stub.cpp)
    target_sources(smart_cat_core PRIVATE src/mqtt_publisher_stub.cpp)
endif()

target_include_directories(smart_cat_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)

target_compile_definitions(smart_cat_core
    PUBLIC
        SMART_CAT_VERSION="${PROJECT_VERSION}"
)

if(MSVC)
    target_compile_options(smart_cat_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(smart_cat_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(smart_cat_edge
    src/main.cpp
)
target_link_libraries(smart_cat_edge PRIVATE smart_cat_core)

if(SMART_CAT_BUILD_TESTS)
    enable_testing()
    add_executable(smart_cat_core_test
        tests/test_core.cpp
    )
    target_link_libraries(smart_cat_core_test PRIVATE smart_cat_core)
    add_test(NAME smart_cat_core_test COMMAND smart_cat_core_test)
    add_executable(smart_cat_preprocess_test
        tests/test_preprocess.cpp
    )
    target_link_libraries(smart_cat_preprocess_test PRIVATE smart_cat_core)
    add_test(NAME smart_cat_preprocess_test COMMAND smart_cat_preprocess_test)
    add_executable(smart_cat_peripherals_test
        tests/test_peripherals.cpp
    )
    target_link_libraries(smart_cat_peripherals_test PRIVATE smart_cat_core)
    add_test(NAME smart_cat_peripherals_test COMMAND smart_cat_peripherals_test)
    add_executable(smart_cat_transaction_test
        tests/test_transaction_pipeline.cpp
    )
    target_link_libraries(smart_cat_transaction_test PRIVATE smart_cat_core)
    add_test(NAME smart_cat_transaction_test COMMAND smart_cat_transaction_test)
    if(SMART_CAT_ENABLE_SQLITE)
        add_executable(smart_cat_transaction_store_test
            tests/test_transaction_store.cpp
        )
        target_link_libraries(smart_cat_transaction_store_test PRIVATE smart_cat_core)
        add_test(NAME smart_cat_transaction_store_test COMMAND smart_cat_transaction_store_test)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(camera_linux_test tests/test_camera_linux.cpp)
        target_link_libraries(camera_linux_test PRIVATE smart_cat_core)
        # Only the test executable substitutes driver responses.
        target_link_options(camera_linux_test PRIVATE -Wl,--wrap=ioctl -Wl,--wrap=poll)
        foreach(scenario IN ITEMS capture freshness timeout reconnect cleanup malformed)
            add_test(NAME camera_${scenario} COMMAND camera_linux_test ${scenario})
            set_tests_properties(camera_${scenario} PROPERTIES TIMEOUT 10)
        endforeach()
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS smart_cat_edge RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
