# ZephtaCore host unit test additions, included from tests/CMakeLists.txt via the # ZTC: seam.

# RX enable of the ESP32 USB Serial/JTAG driver, taken from its patch.
set(SERIAL_ESP32_USB_PATCH "${PRODUCTION}/patches/zephyr/0023-serial-esp32-usb-rx-enable-waiting-data.patch")
set(SERIAL_ESP32_USB_EXTRACT "${CMAKE_CURRENT_LIST_DIR}/support/extract_serial_esp32_usb.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${SERIAL_ESP32_USB_PATCH}" "${SERIAL_ESP32_USB_EXTRACT}")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${SERIAL_ESP32_USB_EXTRACT}"
  "${SERIAL_ESP32_USB_PATCH}" "${CMAKE_CURRENT_BINARY_DIR}/serial_esp32_usb.inc"
  COMMAND_ERROR_IS_FATAL ANY)

set(ZTC_SYNC_OPS "${PRODUCTION}/adapters/radio/radio_ops_sx126x.cpp")
set(ZTC_SYNC_EXTRACT "${CMAKE_CURRENT_LIST_DIR}/support/ztc_extract_sync.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${ZTC_SYNC_OPS}" "${ZTC_SYNC_EXTRACT}")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${ZTC_SYNC_EXTRACT}"
  "${SX126X_PATCH}" "${ZTC_SYNC_OPS}" "${CMAKE_CURRENT_BINARY_DIR}/ztc_sx_sync.inc"
  COMMAND_ERROR_IS_FATAL ANY)

set(ZTC_SX_HAL_EXTRACT "${CMAKE_CURRENT_LIST_DIR}/support/ztc_extract_sx_hal.py")
set(ZTC_LORA_RADIO_PATCH "${PRODUCTION}/patches/zephyr/0021-lora-radio-hooks.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${ZTC_SX_HAL_EXTRACT}" "${ZTC_LORA_RADIO_PATCH}")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${ZTC_SX_HAL_EXTRACT}"
  "${SX126X_PATCH}" "${ZTC_LORA_RADIO_PATCH}" "${CMAKE_CURRENT_BINARY_DIR}/ztc_sx_hal.inc"
  COMMAND_ERROR_IS_FATAL ANY)

target_sources(zephcore_unit PRIVATE
  unit/ztc_sx_hal_tests.cpp
  unit/ztc_sx_sync_tests.cpp
  unit/foreign_relay_tests.cpp
  unit/meshtastic_tests.cpp
  unit/neighbour_tests.cpp
  unit/offline_queue_tests.cpp
  unit/ping_tests.cpp
  unit/fw_tests.cpp
  unit/rxstats_tests.cpp
  unit/zcommand_tests.cpp
  unit/zinfo_tests.cpp
  unit/cli_parse_tests.cpp
  unit/cli_reply_tests.cpp
  unit/uidash_tests.cpp
  unit/rescue_tests.cpp
  unit/region_pages_tests.cpp
  unit/vroom_tests.cpp
  ${PRODUCTION}/helpers/SharedSecretCache.cpp
  unit/ztc_chat_tests.cpp
  unit/ztc_dispatcher_tests.cpp
  unit/ztc_esp32_usb_tests.cpp
  unit/ztc_lora_timing_tests.cpp
  unit/ztc_lr_sync_tests.cpp
  unit/ztc_lr_gate_tests.cpp
  unit/ztc_mt_contact_key_tests.cpp
  unit/ztc_policy_tests.cpp
  unit/ztc_prefs_json_tests.cpp
  unit/ztc_radio_tests.cpp
  unit/ztc_timesync_tests.cpp
  unit/ztc_bbs_tests.cpp
  unit/ztc_advert_default_tests.cpp
  unit/ztc_vsx_tests.cpp
  unit/ztc_settings_store_tests.cpp
  ${PRODUCTION}/adapters/datastore/SettingsStore.c
  ${PRODUCTION}/helpers/cli_parse.cpp
  ${PRODUCTION}/helpers/meshtastic/MtWire.cpp
  ${PRODUCTION}/helpers/meshtastic/MtBridge.cpp
  ${PRODUCTION}/helpers/meshtastic/MtTrace.cpp
  ${PRODUCTION}/helpers/meshtastic/MtPki.cpp
  ${PRODUCTION}/helpers/meshtastic/MtConfig.cpp
  ${PRODUCTION}/helpers/bbs/BbsStore.cpp
  ${PRODUCTION}/helpers/bbs/BbsEngine.cpp
  ${PRODUCTION}/helpers/bbs/BbsChess.cpp
  ${PRODUCTION}/helpers/bbs/BbsCheckers.cpp
  ${PRODUCTION}/helpers/bbs/BbsDoors.cpp
  ${PRODUCTION}/helpers/bbs/BbsFeeds.cpp
  ${PRODUCTION}/helpers/bbs/BbsMedia.cpp
)

target_compile_definitions(zephcore_unit PRIVATE
  CONFIG_ZEPHCORE_SECRET_CACHE_SIZE=16
  CONFIG_ZEPHTACORE_MESHTASTIC=1
  CONFIG_ZEPHTACORE_FOREIGN_TAIL_SLOTS=4
  CONFIG_ZEPHCORE_AUTO_SHUTDOWN_MILLIVOLTS=3200
  CONFIG_ZEPHCORE_REPEATER_ROOM=1
  CONFIG_ZEPHCORE_REPEATER_BBS=1
  CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA=1
  CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS=1
)

target_include_directories(zephcore_unit PRIVATE
  ${PRODUCTION}/helpers/meshtastic
  ${PRODUCTION}/helpers/ui
  ${PRODUCTION}/adapters/datastore
)

# Contact chunk conversion on the pinned LittleFS.
if(TARGET zephcore_fs_unit)
  target_sources(zephcore_fs_unit PRIVATE
    unit/ztc_contact_chunks_tests.cpp
    ${PRODUCTION}/adapters/datastore/ContactChunks.c
  )
endif()

set(ZTC_LR_DRIVER "${PRODUCTION}/patches/zephyr-new/drivers/lora/lr11xx/lr11xx_lora.c")
set(ZTC_LR_EXTRACT "${CMAKE_CURRENT_LIST_DIR}/support/ztc_extract_lr_tx.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ZTC_LR_DRIVER}" "${ZTC_LR_EXTRACT}")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${ZTC_LR_EXTRACT}"
  "${ZTC_LR_DRIVER}" "${CMAKE_CURRENT_BINARY_DIR}/ztc_lr_tx.inc" COMMAND_ERROR_IS_FATAL ANY)
target_sources(zephcore_unit PRIVATE support/ztc_lr_irq_bus.c support/ztc_lr_bus.c unit/ztc_lr_tx_tests.cpp)
