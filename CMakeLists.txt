cmake_minimum_required(VERSION 3.21)
project(modbox VERSION 0.6.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# 6.5 brought the rounded corners the window uses.
find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 Sql Test)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB modbox_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM modbox_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(modbox_core STATIC ${modbox_sources})
target_include_directories(modbox_core PUBLIC src)
target_link_libraries(modbox_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Sql)
target_compile_options(modbox_core PUBLIC -Wall -Wextra)
target_compile_definitions(modbox_core PUBLIC MODBOX_VERSION="${PROJECT_VERSION}")

add_executable(modbox src/main.cpp src/resources.qrc)
target_link_libraries(modbox PRIVATE modbox_core)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(modbox_tests tests/modbox_tests.cpp src/resources.qrc)
target_link_libraries(modbox_tests PRIVATE modbox_core Qt6::Test)
add_dependencies(modbox_tests modbox)
target_compile_definitions(modbox_tests PRIVATE MODBOX_BINARY="$<TARGET_FILE:modbox>")
add_test(NAME modbox_tests COMMAND modbox_tests)
set_tests_properties(modbox_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
# Ids pasted onto a data folder with + can leave that folder. childFile() is the join.
add_test(NAME child_paths COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/check_child_paths.py)
# A Lutris slug is pasted into a command that sh -c runs. lutrisLaunchCommand() is the builder.
add_test(NAME lutris_commands COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/check_lutris_launch.py)
# QFile::copy follows symlinks. pathStaysInside() is the check before a dropped file is copied.
add_test(NAME plain_copies COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/check_plain_copies.py)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS modbox RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/modbox.desktop share/zz-modbox-nxm.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/io.github.auxxed.modbox.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES share/modbox.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
# The bar plugin, to copy from there. Not in share/modbox: under ~/.local that is the app's data folder.
install(DIRECTORY plugin DESTINATION ${CMAKE_INSTALL_DATADIR}/modbox-mod-manager)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/modbox)
