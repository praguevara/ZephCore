# SPDX-License-Identifier: MIT
# ZephtaCore build additions, included from CMakeLists.txt via the # ZTC: seam.

if(CONFIG_ZEPHCORE_ROLE_REPEATER OR CONFIG_ZEPHCORE_ROLE_ROOM_SERVER OR CONFIG_ZEPHCORE_ROLE_FORWARDER OR CONFIG_ZEPHCORE_ROLE_SENSOR OR CONFIG_ZEPHCORE_ROLE_COMPANION)
  target_sources(app PRIVATE
    helpers/cli_parse.cpp
    helpers/CommonCLI_ztc.cpp
  )
endif()

if(CONFIG_ZEPHCORE_ROLE_COMPANION OR (CONFIG_ZEPHTACORE_MESHTASTIC AND (CONFIG_ZEPHCORE_ROLE_REPEATER OR CONFIG_ZEPHCORE_ROLE_ROOM_SERVER OR CONFIG_ZEPHCORE_ROLE_FORWARDER)))
  target_sources(app PRIVATE
    adapters/datastore/MtKeyFile.cpp
  )
endif()

if(CONFIG_ZEPHCORE_ROLE_COMPANION)
  target_sources(app PRIVATE
    helpers/SharedSecretCache.cpp
    adapters/datastore/ContactChunks.c
  )
endif()

if(CONFIG_SETTINGS_NVS)
  target_sources(app PRIVATE
    adapters/datastore/SettingsStore.c
  )
endif()

if(CONFIG_ZEPHTACORE_RESCUE_COPY AND (CONFIG_ZEPHCORE_ROLE_REPEATER OR CONFIG_ZEPHCORE_ROLE_ROOM_SERVER))
  target_sources(app PRIVATE
    adapters/datastore/RescueCopy.cpp
  )
endif()

if(CONFIG_ZEPHCORE_BATTERY_WAKE AND (CONFIG_ZEPHCORE_ROLE_REPEATER OR CONFIG_ZEPHCORE_ROLE_ROOM_SERVER OR CONFIG_ZEPHCORE_ROLE_FORWARDER OR CONFIG_ZEPHCORE_ROLE_SENSOR))
  target_sources(app PRIVATE
    app/PowerPolicy.cpp
  )
endif()

if(CONFIG_ZEPHTACORE_MESHTASTIC)
  target_sources(app PRIVATE
    app/MtRelayPort.cpp
    helpers/meshtastic/MtWire.cpp
    helpers/meshtastic/MtBridge.cpp
    helpers/meshtastic/MtTrace.cpp
    helpers/meshtastic/MtPki.cpp
    helpers/meshtastic/MtConfig.cpp
  )
endif()

if(CONFIG_ZEPHTACORE_MESHTASTIC AND CONFIG_ZEPHCORE_ROLE_REPEATER)
  target_sources(app PRIVATE
    app/RepeaterMeshtastic.cpp
  )
endif()

if(CONFIG_ZEPHCORE_REPEATER_ROOM AND CONFIG_ZEPHCORE_ROLE_REPEATER)
  target_sources(app PRIVATE
    app/RepeaterRoom.cpp
  )
endif()

if(CONFIG_ZEPHCORE_REPEATER_BBS AND CONFIG_ZEPHCORE_ROLE_REPEATER)
  target_sources(app PRIVATE
    app/RepeaterBbs.cpp
    app/BbsVolume.cpp
    helpers/bbs/BbsStore.cpp
    helpers/bbs/BbsEngine.cpp
  )
  if(CONFIG_BOOTLOADER_MCUBOOT AND NOT CONFIG_ZEPHCORE_BBS_QSPI)
    zephyr_linker_sources(SECTIONS ${CMAKE_CURRENT_SOURCE_DIR}/app/bbs_reservation.ld)
  endif()
  if(NOT CONFIG_ZEPHCORE_BBS_LITE)
    target_sources(app PRIVATE
      app/RepeaterBbsSync.cpp
      helpers/bbs/BbsChess.cpp
      helpers/bbs/BbsCheckers.cpp
      helpers/bbs/BbsDoors.cpp
    )
  endif()
  if(CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA)
    target_sources(app PRIVATE helpers/bbs/BbsMedia.cpp)
  endif()
  if(CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS)
    target_sources(app PRIVATE
      app/RepeaterBbsFeeds.cpp
      helpers/bbs/BbsFeeds.cpp
    )
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/adapters/wifi)
    if(NOT (CONFIG_ZEPHCORE_REPEATER_UPLINK AND CONFIG_MQTT_LIB))
      target_sources(app PRIVATE adapters/wifi/ZephyrWiFiStation.c)
    endif()
  endif()
endif()

if(CONFIG_ZEPHCORE_COMPANION_BBS_BLE)
  target_sources(app PRIVATE
    app/CompanionBbsModem.cpp
  )
endif()

if(CONFIG_ZEPHTACORE_MESHTASTIC AND CONFIG_ZEPHCORE_ROLE_COMPANION)
  target_sources(app PRIVATE
    app/CompanionMeshtastic.cpp
  )
endif()
