find_package(Qt6 REQUIRED COMPONENTS Test)

list(TRANSFORM THRONE_SQLITE_SOURCES PREPEND "${PROJECT_SOURCE_DIR}/")
add_library(defguard_test_store STATIC
        ${PROJECT_SOURCE_DIR}/src/configs/DefguardDevice.cpp
        ${PROJECT_SOURCE_DIR}/src/database/DefguardDevicesRepo.cpp
        ${PROJECT_SOURCE_DIR}/src/database/Database.cpp
        ${PROJECT_SOURCE_DIR}/src/global/Utils.cpp
        ${PROJECT_SOURCE_DIR}/src/global/LogBuffer.cpp
        ${PROJECT_SOURCE_DIR}/src/global/Logger.cpp
        ${PROJECT_SOURCE_DIR}/src/global/Notice.cpp
        $<$<PLATFORM_ID:Windows>:${PROJECT_SOURCE_DIR}/src/sys/windows/guihelper.cpp>
        ${THRONE_SQLITE_SOURCES})
target_compile_definitions(defguard_test_store PUBLIC ${THRONE_SQLITE_DEFINITIONS})
target_link_libraries(defguard_test_store PUBLIC Qt6::Network Qt6::Widgets Threads::Threads ${PLATFORM_LIBRARIES})
target_include_directories(defguard_test_store PUBLIC ${PROJECT_SOURCE_DIR} ${PROJECT_BINARY_DIR})

add_executable(defguard_device_test device_test.cpp)
set_target_properties(defguard_device_test PROPERTIES AUTOMOC ON)
target_link_libraries(defguard_device_test PRIVATE Qt6::Test defguard_test_store)
add_test(NAME defguard_device COMMAND defguard_device_test)

add_executable(defguard_enrollment_test
        enrollment_test.cpp
        ${PROJECT_SOURCE_DIR}/include/ui/profile/defguard_enrollment.h
        ${PROJECT_SOURCE_DIR}/src/ui/profile/defguard_enrollment.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/profile/defguard_widgets.cpp)
set_target_properties(defguard_enrollment_test PROPERTIES AUTOMOC ON)
target_link_libraries(defguard_enrollment_test PRIVATE Qt6::Test defguard_test_store)
add_test(NAME defguard_enrollment COMMAND defguard_enrollment_test)
set_tests_properties(defguard_enrollment PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(defguard_start_test start_test.cpp ${PROJECT_SOURCE_DIR}/src/configs/DefguardStart.cpp)
target_link_libraries(defguard_start_test PRIVATE Qt6::Core)
target_include_directories(defguard_start_test PRIVATE ${PROJECT_SOURCE_DIR})
add_test(NAME defguard_start COMMAND defguard_start_test)

add_executable(defguard_widgets_test
        widgets_test.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/profile/defguard_widgets.cpp
        ${PROJECT_SOURCE_DIR}/src/configs/DefguardDevice.cpp)
set_target_properties(defguard_widgets_test PROPERTIES AUTOMOC ON)
target_link_libraries(defguard_widgets_test PRIVATE Qt6::Test Qt6::Network Qt6::Widgets)
target_include_directories(defguard_widgets_test PRIVATE ${PROJECT_SOURCE_DIR})
add_test(NAME defguard_widgets COMMAND defguard_widgets_test)
set_tests_properties(defguard_widgets PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

function(defguard_config_test name)
    add_executable(defguard_${name}_test ${name}_test.cpp ${ARGN})
    target_include_directories(defguard_${name}_test PRIVATE ${PROJECT_SOURCE_DIR})
    target_link_libraries(defguard_${name}_test PRIVATE Qt6::Core Qt6::Network)
    add_test(NAME defguard_${name} COMMAND defguard_${name}_test)
endfunction()

set(defguard_tun_sources
        ${PROJECT_SOURCE_DIR}/src/configs/DefguardTun.cpp
        ${PROJECT_SOURCE_DIR}/src/configs/TunRanges.cpp)
defguard_config_test(ranges ${PROJECT_SOURCE_DIR}/src/configs/DefguardRanges.cpp)
defguard_config_test(tun ${defguard_tun_sources})
defguard_config_test(routes
        ${PROJECT_SOURCE_DIR}/src/configs/DefguardRoutes.cpp
        ${PROJECT_SOURCE_DIR}/src/configs/DefguardRanges.cpp
        ${PROJECT_SOURCE_DIR}/src/configs/DefguardStart.cpp
        ${defguard_tun_sources})
defguard_config_test(probes ${PROJECT_SOURCE_DIR}/src/configs/DefguardProbes.cpp)
target_link_libraries(defguard_probes_test PRIVATE myproto)
target_include_directories(defguard_probes_test PRIVATE ${PROJECT_BINARY_DIR})
