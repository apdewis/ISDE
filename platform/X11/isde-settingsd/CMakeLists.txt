add_executable(isde-settingsd
    src/main.c
    src/xsettings.c
    src/theme.c
    src/input.c
    src/display.c
    src/power.c
    src/lock.c
    src/background.c
    ${CMAKE_SOURCE_DIR}/platform/common/dbus.c
    ${CMAKE_SOURCE_DIR}/platform/common/isde-config.c
    ${CMAKE_SOURCE_DIR}/platform/common/vendor/tomlc99/toml.c
    ${CMAKE_SOURCE_DIR}/platform/common/isde-xdg.c
    ${CMAKE_SOURCE_DIR}/platform/common/isde-theme.c
    ${CMAKE_SOURCE_DIR}/platform/X11/common/randr.c
    ${CMAKE_SOURCE_DIR}/platform/X11/common/dpms.c
)

target_include_directories(isde-settingsd PRIVATE
    ${CMAKE_SOURCE_DIR}/platform/common
    ${CMAKE_SOURCE_DIR}/platform/X11/common
)

target_compile_definitions(isde-settingsd PRIVATE _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)

target_link_libraries(isde-settingsd
    ISDE::ISW
    ISDE::XCB
    ISDE::XCB_RANDR
    ISDE::XCB_DPMS
    ISDE::XCB_XKB
    ISDE::XCB_SCREENSAVER
    ISDE::XCB_EWMH
    ISDE::XCB_ICCCM
    ISDE::CAIRO
    ISDE::CAIRO_XCB
    ISDE::FONTCONFIG
    ISDE::DBUS
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(isde-settingsd PRIVATE ISDE_HAVE_UDEV)
    target_link_libraries(isde-settingsd ISDE::UDEV)
endif()

install(TARGETS isde-settingsd RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
