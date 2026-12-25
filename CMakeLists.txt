cmake_minimum_required(VERSION 3.21)
project(qtnostr LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 Multimedia DBus Test)
find_package(OpenSSL REQUIRED)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB qtnostr_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM qtnostr_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(qtnostr_core STATIC ${qtnostr_sources})
target_include_directories(qtnostr_core PUBLIC src)
target_link_libraries(qtnostr_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Multimedia
  Qt6::DBus OpenSSL::Crypto)
target_compile_options(qtnostr_core PUBLIC -Wall -Wextra)

add_executable(qtnostr src/main.cpp src/resources.qrc)
target_link_libraries(qtnostr PRIVATE qtnostr_core)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(qtnostr_tests tests/qtnostr_tests.cpp src/resources.qrc)
target_link_libraries(qtnostr_tests PRIVATE qtnostr_core Qt6::Test)
add_dependencies(qtnostr_tests qtnostr)
add_test(NAME qtnostr_tests COMMAND qtnostr_tests)
set_tests_properties(qtnostr_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS qtnostr RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/qtnostr.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/qtnostr.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/qtnostr)
