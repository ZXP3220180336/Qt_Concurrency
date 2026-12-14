cmake_minimum_required(VERSION 3.21)
project(concurrency_demo VERSION 1.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 6.2 REQUIRED COMPONENTS Widgets Concurrent)

add_library(concurrency_lessons
    src/common/lessonwidget.h src/common/lessonwidget.cpp
    src/demos/01_worker/workerwidget.h src/demos/01_worker/workerwidget.cpp
    src/demos/02_pool/poolwidget.h src/demos/02_pool/poolwidget.cpp
    src/demos/03_promise/promisewidget.h src/demos/03_promise/promisewidget.cpp
    src/demos/04_shared/sharedwidget.h src/demos/04_shared/sharedwidget.cpp
    src/demos/05_queue/boundedqueue.h
    src/demos/05_queue/devicesource.h src/demos/05_queue/devicesource.cpp
    src/demos/05_queue/deviceconsumer.h src/demos/05_queue/deviceconsumer.cpp
    src/demos/05_queue/queuewidget.h src/demos/05_queue/queuewidget.cpp
    src/demos/06_semaphore/semaphorewidget.h src/demos/06_semaphore/semaphorewidget.cpp
    src/demos/07_session/sessiontypes.h src/demos/07_session/sessiontypes.cpp
    src/demos/07_session/sdkadapter.h src/demos/07_session/mocksdk.cpp
    src/demos/07_session/callbackbridge.h src/demos/07_session/callbackbridge.cpp
    src/demos/07_session/sessionworker.h src/demos/07_session/sessionworker.cpp
    src/demos/07_session/sessioncontroller.h src/demos/07_session/sessioncontroller.cpp
    src/demos/07_session/sessionwidget.h src/demos/07_session/sessionwidget.cpp
)
target_include_directories(concurrency_lessons PUBLIC src)
target_link_libraries(concurrency_lessons PUBLIC Qt6::Widgets Qt6::Concurrent)
if(MSVC)
    target_compile_options(concurrency_lessons PUBLIC /utf-8)
    target_compile_options(concurrency_lessons PRIVATE /W4)
else()
    target_compile_options(concurrency_lessons PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_executable(concurrency_demo src/app/main.cpp)
target_link_libraries(concurrency_demo PRIVATE concurrency_lessons)

include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_executable(concurrency_tests tests/concurrencytests.cpp)
    target_link_libraries(concurrency_tests PRIVATE concurrency_lessons Qt6::Test)
    add_test(NAME concurrency_behaviour COMMAND concurrency_tests -platform offscreen
        -o test-results.txt,txt -o -,txt)
    set_tests_properties(concurrency_behaviour PROPERTIES TIMEOUT 60)
    add_executable(queue_tests tests/queuetests.cpp)
    target_link_libraries(queue_tests PRIVATE concurrency_lessons Qt6::Test)
    add_test(NAME callback_dual_queue COMMAND queue_tests -platform offscreen
        -o queue-test-results.txt,txt -o -,txt)
    set_tests_properties(callback_dual_queue PROPERTIES TIMEOUT 30)
    add_executable(session_tests tests/sessiontests.cpp)
    target_link_libraries(session_tests PRIVATE concurrency_lessons Qt6::Test)
    add_test(NAME server_session COMMAND session_tests -platform offscreen
        -o session-test-results.txt,txt -o -,txt)
    set_tests_properties(server_session PROPERTIES TIMEOUT 90)
endif()
