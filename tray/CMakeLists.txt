cmake_minimum_required(VERSION 3.20)
project(deepfilter-tray VERSION 0.1.0 LANGUAGES CXX)

set(QT_MIN_VERSION "6.6.0")
set(KF_MIN_VERSION "6.0.0")

find_package(ECM ${KF_MIN_VERSION} REQUIRED NO_MODULE)
set(CMAKE_MODULE_PATH ${ECM_MODULE_PATH})

include(KDEInstallDirs)
include(KDECMakeSettings)
include(KDECompilerSettings NO_POLICY_SCOPE)
include(FeatureSummary)

find_package(Qt6 ${QT_MIN_VERSION} REQUIRED COMPONENTS Core Gui Widgets Svg DBus)
set(CMAKE_AUTORCC ON)
find_package(KF6StatusNotifierItem ${KF_MIN_VERSION} REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3>=0.3.40)

add_executable(deepfilter-tray
    src/main.cpp
    src/configvalues.cpp
    src/configwriter.cpp
    src/presets.cpp
    src/controls.cpp
    src/livewidgets.cpp
    src/metricsclient.cpp
    src/pwcontrol.cpp
    src/tunerwindow.cpp
    icons/icons.qrc
)
target_compile_definitions(deepfilter-tray PRIVATE DFTRAY_VERSION="${PROJECT_VERSION}")
target_link_libraries(deepfilter-tray PRIVATE
    Qt6::Widgets
    Qt6::DBus
    KF6::StatusNotifierItem
    PkgConfig::PIPEWIRE
)

install(TARGETS deepfilter-tray ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})
install(FILES io.github.gongsearch.DeepFilterTray.desktop DESTINATION ${KDE_INSTALL_APPDIR})
install(FILES icons/deepfilter-tray.svg icons/deepfilter-tray-bypass.svg icons/deepfilter-tray-speech.svg
        DESTINATION ${KDE_INSTALL_ICONDIR}/hicolor/scalable/apps)

if (BUILD_TESTING)
    find_package(Qt6 ${QT_MIN_VERSION} REQUIRED COMPONENTS Test)
    add_executable(configwriter_test tests/configwriter_test.cpp src/configwriter.cpp)
    target_link_libraries(configwriter_test PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME configwriter_test COMMAND configwriter_test)
endif()

feature_summary(WHAT ALL FATAL_ON_MISSING_REQUIRED_PACKAGES)
