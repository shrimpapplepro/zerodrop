#
# SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
#
# SPDX-License-Identifier: MIT
# Packaging and install layout for CardputerZero Debian builds.

include(GNUInstallDirs)

set(APP_DISPLAY_NAME "ZeroDrop" CACHE STRING "Human-readable application name used by launchers and package filename")
set(APP_DEBIAN_REVISION "m5stack1" CACHE STRING "Debian package revision/vendor suffix")
set(APP_DEBIAN_ARCHITECTURE "arm64" CACHE STRING "Debian package architecture")
set(APP_MAINTAINER "shrimpapplepro <96687059+shrimpapplepro@users.noreply.github.com>" CACHE STRING "Debian package maintainer")
set(APP_PACKAGE_DESCRIPTION "ZeroDrop - AirDrop for the CardputerZero: share files and links with iPhones, iPads and Macs nearby" CACHE STRING "Debian package summary")
set(APP_INSTALL_SYSTEMD_SERVICE OFF CACHE BOOL "Install a systemd service file for embedded deployments")
set(APP_SERVICE_USER "1000" CACHE STRING "Non-root user (name or uid) the systemd service runs as. uid 1000 is the desktop user on every image; its name is picked at first boot, so do not hardcode pi. Empty means root, which the AppStore rejects at publish")

# The upstream template ships a service with no User=, so it runs as root and
# `czdev publish` rejects the package. Run as APP_SERVICE_USER instead, with the
# groups a non-root process needs to open the framebuffer and the keypad evdev.
if(APP_SERVICE_USER)
    set(APP_SERVICE_ACCOUNT "User=${APP_SERVICE_USER}\nSupplementaryGroups=video input")
else()
    set(APP_SERVICE_ACCOUNT "# running as root -- not publishable to the AppStore")
endif()

set(APP_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/package")
configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/templates/app.desktop.in"
    "${APP_GENERATED_DIR}/${PROJECT_NAME}.desktop"
    @ONLY
)

if(APP_INSTALL_SYSTEMD_SERVICE)
    configure_file(
        "${CMAKE_CURRENT_LIST_DIR}/templates/app.service.in"
        "${APP_GENERATED_DIR}/${PROJECT_NAME}.service"
        @ONLY
    )
endif()

install(TARGETS ${PROJECT_NAME}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/zerodrop.conf"
    DESTINATION "/etc"
)

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/audio/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/${APP_NAME}/audio"
    PATTERN ".DS_Store" EXCLUDE
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/${APP_NAME}/fonts"
    PATTERN ".DS_Store" EXCLUDE
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/images/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/${APP_NAME}/images"
    PATTERN ".DS_Store" EXCLUDE
    PATTERN "cp0-*.png" EXCLUDE # the desktop simulator's frame
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/images/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/APPLaunch/share/images"
    FILES_MATCHING
    PATTERN "zerodrop*.png"
)

install(FILES "${APP_GENERATED_DIR}/${PROJECT_NAME}.desktop"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/APPLaunch/applications"
)

if(APP_INSTALL_SYSTEMD_SERVICE)
    install(FILES "${APP_GENERATED_DIR}/${PROJECT_NAME}.service"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/systemd/system"
    )
endif()

install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/README.md" "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE"
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/licenses/owly.txt"
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
    RENAME "owly-license.txt"
)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/licenses/libraries.txt"
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
    RENAME "libraries-licenses.txt"
)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/LICENSE.txt"
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
    RENAME "third-party-assets-license.txt"
)

set(CPACK_GENERATOR "DEB")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_OUTPUT_FILE_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/dist")
set(CPACK_PACKAGE_NAME "${APP_DISPLAY_NAME}")
set(CPACK_PACKAGE_VENDOR "M5Stack")
set(CPACK_PACKAGE_CONTACT "${APP_MAINTAINER}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${APP_PACKAGE_DESCRIPTION}")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "${APP_DISPLAY_NAME}_${PROJECT_VERSION}_${APP_DEBIAN_REVISION}_${APP_DEBIAN_ARCHITECTURE}")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/LICENSE.txt")

string(TOLOWER "${APP_DISPLAY_NAME}" APP_DEBIAN_PACKAGE_NAME)
string(REGEX REPLACE "[^a-z0-9+.-]" "-" APP_DEBIAN_PACKAGE_NAME "${APP_DEBIAN_PACKAGE_NAME}")
set(CPACK_DEBIAN_PACKAGE_NAME "${APP_DEBIAN_PACKAGE_NAME}")
set(CPACK_DEBIAN_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_DEBIAN_PACKAGE_RELEASE "${APP_DEBIAN_REVISION}")
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "${APP_DEBIAN_ARCHITECTURE}")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${APP_MAINTAINER}")
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(APP_DEBIAN_DEPENDS "libc6, libstdc++6, libgcc-s1, libfreetype6, libpng16-16, libjpeg62-turbo, zlib1g, bluez")
if(FMT_INCLUDE_DIR AND FMT_LIBRARY)
    string(APPEND APP_DEBIAN_DEPENDS ", libfmt10")
endif()
set(CPACK_DEBIAN_PACKAGE_DEPENDS "${APP_DEBIAN_DEPENDS}")
# Not a dependency: no package source has owly for arm64, so the app offers to
# install it (src/net/radio_setup.cpp).
set(CPACK_DEBIAN_PACKAGE_SUGGESTS "owly (>= 0.5.0)")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS OFF)
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION TRUE)

configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/templates/conffiles.in"
    "${APP_GENERATED_DIR}/conffiles"
    @ONLY
)
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA "${APP_GENERATED_DIR}/conffiles")

# Refuse to produce a .deb holding anything but Linux AArch64 executables: the
# staged tree before packaging, then the finished .deb itself.
if(NOT USE_DESKTOP)
    set(APP_REQUIRED_EXECUTABLES "${CMAKE_INSTALL_BINDIR}/${PROJECT_NAME};lib/zerodrop/zerodrop-daemon")
    list(TRANSFORM APP_REQUIRED_EXECUTABLES PREPEND "usr/")
    set(APP_DEVICE_CHECK "${CMAKE_CURRENT_LIST_DIR}/device-binary-check.cmake")
    file(WRITE "${APP_GENERATED_DIR}/cpack-check-staged.cmake"
        "include(\"${APP_DEVICE_CHECK}\")\n"
        "zerodrop_check_device_tree(\"\${CPACK_TEMPORARY_INSTALL_DIRECTORY}\" \"${APP_REQUIRED_EXECUTABLES}\")\n")
    file(WRITE "${APP_GENERATED_DIR}/cpack-check-deb.cmake"
        "include(\"${APP_DEVICE_CHECK}\")\n"
        "foreach(deb IN LISTS CPACK_PACKAGE_FILES)\n"
        "    zerodrop_check_deb(\"\${deb}\" \"${APP_REQUIRED_EXECUTABLES}\")\n"
        "    message(STATUS \"Checked \${deb}: Linux AArch64 executables only\")\n"
        "endforeach()\n")
    set(CPACK_PRE_BUILD_SCRIPTS "${APP_GENERATED_DIR}/cpack-check-staged.cmake")
    set(CPACK_POST_BUILD_SCRIPTS "${APP_GENERATED_DIR}/cpack-check-deb.cmake")
endif()

include(CPack)
