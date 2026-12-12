cmake_minimum_required(VERSION 3.21)
project(omablend LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 Quick3D DBus Test)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB omablend_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM omablend_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(omablend_core STATIC ${omablend_sources})
target_include_directories(omablend_core PUBLIC src)
target_link_libraries(omablend_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Quick3D Qt6::DBus)
target_compile_options(omablend_core PUBLIC -Wall -Wextra)

add_executable(omablend src/main.cpp src/resources.qrc)
target_link_libraries(omablend PRIVATE omablend_core)

# One test binary per part of the app: the window with the theme, the
# translator and the catalogs; the scene; and the viewport. Each loads the
# real QML, so each carries the resources.
enable_testing()
foreach(test omablend_tests scene_tests viewport_tests)
  add_executable(${test} tests/${test}.cpp src/resources.qrc)
  target_link_libraries(${test} PRIVATE omablend_core Qt6::Test)
  add_test(NAME ${test} COMMAND ${test})
  set_tests_properties(${test} PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
endforeach()

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS omablend RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/omablend.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/omablend.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/omablend)
