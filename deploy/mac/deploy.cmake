# SPDX-FileCopyrightText: (C) 2024 Chris Rizzitello <sithlord48@gmail.com>
# SPDX-License-Identifier: MIT

# HACK This is set when the files is included so its the real path
# calling CMAKE_CURRENT_LIST_DIR after include would return the wrong scope var
set(MY_DIR ${CMAKE_CURRENT_LIST_DIR})
set(OSX_BUNDLE ${BUILD_OSX_BUNDLE})

set(OS_STRING "macos-${BUILD_ARCHITECTURE}")

if (OSX_BUNDLE)
  # The SVG image plugin may come from a separate Qt installation prefix.
  find_package(Qt6Svg QUIET GLOBAL)
  set(_deploy_extra_args "")
  if (TARGET Qt6::Svg)
    get_target_property(_qt_svg_binary Qt6::Svg LOCATION)
    if (_qt_svg_binary MATCHES "^(.+)/QtSvg[.]framework/")
      set(_deploy_extra_args "\"-libpath=${CMAKE_MATCH_1}\"")
      target_link_libraries(${CMAKE_PROJECT_PROPER_NAME} Qt6::Svg)
    endif()
  endif()
  if (APPLE_CODESIGN_DEV)
    set(_deploy_signing "-hardened-runtime -timestamp \"-codesign=${APPLE_CODESIGN_DEV}\"")
  else()
    set(_deploy_signing "-no-codesign")
  endif()
  install(CODE "execute_process(COMMAND
    ${DEPLOYQT}
    \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_PROJECT_PROPER_NAME}.app\"
    \"-executable=\${CMAKE_INSTALL_PREFIX}/${CMAKE_PROJECT_PROPER_NAME}.app/Contents/MacOS/${CMAKE_PROJECT_NAME}-core\"
    ${_deploy_signing} ${_deploy_extra_args}
    COMMAND_ERROR_IS_FATAL ANY
  )
  if (\"${APPLE_CODESIGN_DEV}\" STREQUAL \"\")
    execute_process(
      COMMAND /usr/bin/codesign --force --deep --sign -
        \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_PROJECT_PROPER_NAME}.app\"
      COMMAND_ERROR_IS_FATAL ANY
    )
  endif()
  execute_process(
    COMMAND /usr/bin/codesign --verify --deep --strict
      \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_PROJECT_PROPER_NAME}.app\"
    COMMAND_ERROR_IS_FATAL ANY
  )
  execute_process(
    COMMAND \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_PROJECT_PROPER_NAME}.app/Contents/MacOS/${CMAKE_PROJECT_NAME}-core\" --version
    COMMAND_ERROR_IS_FATAL ANY
  )
  execute_process(
    COMMAND \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_PROJECT_PROPER_NAME}.app/Contents/MacOS/${CMAKE_PROJECT_PROPER_NAME}\" --version
    COMMAND_ERROR_IS_FATAL ANY
  )")
  set(CPACK_PACKAGE_ICON "${MY_DIR}/dmg-volume.icns")
  set(CPACK_DMG_BACKGROUND_IMAGE "${MY_DIR}/dmg-background.tiff")
  set(CPACK_DMG_DS_STORE_SETUP_SCRIPT "${MY_DIR}/generate_ds_store.applescript")
  set(CPACK_DMG_VOLUME_NAME "${CMAKE_PROJECT_PROPER_NAME}")
  set(CPACK_DMG_SLA_USE_RESOURCE_FILE_LICENSE ON)
  set(CPACK_GENERATOR "DragNDrop")
endif()
