find_package(Qt6 REQUIRED COMPONENTS Test)

list(TRANSFORM THRONE_SQLITE_SOURCES PREPEND "${PROJECT_SOURCE_DIR}/")
add_executable(defguard_device_test
        device_test.cpp
        ${PROJECT_SOURCE_DIR}/src/configs/DefguardDevice.cpp
        ${PROJECT_SOURCE_DIR}/src/database/DefguardDevicesRepo.cpp
        ${PROJECT_SOURCE_DIR}/src/database/Database.cpp
        ${PROJECT_SOURCE_DIR}/src/global/Utils.cpp
        ${PROJECT_SOURCE_DIR}/src/global/LogBuffer.cpp
        ${PROJECT_SOURCE_DIR}/src/global/Logger.cpp
        ${PROJECT_SOURCE_DIR}/src/global/Notice.cpp
        $<$<PLATFORM_ID:Windows>:${PROJECT_SOURCE_DIR}/src/sys/windows/guihelper.cpp>
        ${THRONE_SQLITE_SOURCES})
set_target_properties(defguard_device_test PROPERTIES AUTOMOC ON)
target_compile_definitions(defguard_device_test PRIVATE ${THRONE_SQLITE_DEFINITIONS})
target_link_libraries(defguard_device_test PRIVATE Qt6::Test Qt6::Network Qt6::Widgets Threads::Threads ${PLATFORM_LIBRARIES})
target_include_directories(defguard_device_test PRIVATE ${PROJECT_SOURCE_DIR} ${PROJECT_BINARY_DIR})
add_test(NAME defguard_device COMMAND defguard_device_test)

add_executable(defguard_start_test start_test.cpp ${PROJECT_SOURCE_DIR}/src/configs/DefguardStart.cpp)
target_link_libraries(defguard_start_test PRIVATE Qt6::Core)
target_include_directories(defguard_start_test PRIVATE ${PROJECT_SOURCE_DIR})
add_test(NAME defguard_start COMMAND defguard_start_test)
