cmake_minimum_required(VERSION 3.24)

project(linuxautoclicker
    VERSION 1.0.0
    DESCRIPTION "Capability-aware Wayland autoclicker and visual macro editor"
    LANGUAGES CXX
)

include(GNUInstallDirs)
include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

option(LAC_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Widgets DBus Network Test)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBEVDEV REQUIRED IMPORTED_TARGET libevdev)
pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)

add_library(lac_core
    include/linuxautoclicker/automation.h
    include/linuxautoclicker/coordinates.h
    include/linuxautoclicker/cursorposition.h
    include/linuxautoclicker/evdevrecorder.h
    include/linuxautoclicker/hotkeys.h
    include/linuxautoclicker/ipc.h
    include/linuxautoclicker/portalrecorder.h
    include/linuxautoclicker/script.h
    include/linuxautoclicker/scriptstore.h
    include/linuxautoclicker/wdotoolbackend.h
    src/coordinates.cpp
    src/cursorposition.cpp
    src/evdevrecorder.cpp
    src/hotkeys.cpp
    src/ipc.cpp
    src/portalrecorder.cpp
    src/script.cpp
    src/scriptstore.cpp
    src/wdotoolbackend.cpp
)
target_include_directories(lac_core PUBLIC include)
target_link_libraries(lac_core
    PUBLIC Qt6::Core Qt6::DBus Qt6::Network
    PRIVATE PkgConfig::LIBEVDEV PkgConfig::XKBCOMMON
)
target_compile_definitions(lac_core PUBLIC
    LAC_VERSION="${PROJECT_VERSION}"
    LAC_APP_ID="org.linuxautoclicker.App"
)

add_executable(linuxautoclicker
    src/main.cpp
    src/mainwindow.cpp
    src/mainwindow.h
)
target_link_libraries(linuxautoclicker PRIVATE lac_core Qt6::Widgets)

foreach(target lac_core linuxautoclicker)
    target_compile_options(${target} PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic;-Wconversion;-Wshadow>
    )
    if(LAC_WARNINGS_AS_ERRORS)
        target_compile_options(${target} PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang>:-Werror>
        )
    endif()
endforeach()

if(BUILD_TESTING)
    add_executable(lac_core_tests
        tests/test_core.cpp
        tests/test_playback.cpp
    )
    target_link_libraries(lac_core_tests PRIVATE lac_core Qt6::Test)
    target_compile_definitions(lac_core_tests PRIVATE
        LAC_TEST_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
    )
    add_test(NAME lac_core_tests COMMAND lac_core_tests)
    set_tests_properties(lac_core_tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    )
endif()

install(TARGETS linuxautoclicker RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES data/org.linuxautoclicker.App.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES data/org.linuxautoclicker.App.metainfo.xml
    DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES data/org.linuxautoclicker.App.svg
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES data/application-x-linuxautoclicker-script.xml
    DESTINATION ${CMAKE_INSTALL_DATADIR}/mime/packages)
install(FILES data/lac-script-schema-v1.json
    DESTINATION ${CMAKE_INSTALL_DATADIR}/linuxautoclicker/schema)
install(FILES data/linuxautoclicker-autostart.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/linuxautoclicker)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})

set(CPACK_PACKAGE_NAME "linuxautoclicker")
set(CPACK_PACKAGE_VENDOR "linuxautoclicker contributors")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_CONTACT "linuxautoclicker contributors")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_DEBIAN_PACKAGE_DEPENDS
    "libqt6widgets6, libqt6dbus6, libevdev2, libxkbcommon0, wdotool (>= 0.5.3)")
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "arm64")
endif()
set(CPACK_RPM_PACKAGE_REQUIRES
    "qt6-qtbase, libevdev, libxkbcommon, wdotool >= 0.5.3")
set(CPACK_PACKAGE_FILE_NAME
    "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_GENERATOR "DEB;RPM")
include(CPack)
