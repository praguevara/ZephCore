# ZephtaCore host unit test additions, included from tests/CMakeLists.txt via the # ZTC: seam.

target_sources(zephcore_unit PRIVATE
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
  unit/ztc_chat_tests.cpp
  unit/ztc_dispatcher_tests.cpp
  unit/ztc_lora_timing_tests.cpp
  unit/ztc_mt_contact_key_tests.cpp
  unit/ztc_policy_tests.cpp
  unit/ztc_prefs_json_tests.cpp
  unit/ztc_radio_tests.cpp
  unit/ztc_timesync_tests.cpp
  unit/ztc_bbs_tests.cpp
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
