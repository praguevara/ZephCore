# Firmware over LoRa (CONFIG_ZEPHCORE_MESHFW, ADR 0022).
#
# Compiles the portable core and its adapter into the application, builds the
# loader (one flash page, no libc, no Zephyr) with the same compiler, and joins
# loader and application into the first-install images:
#   zephyr/zephcore-seed.uf2, .zip, .bin

set(_fw_core ${CMAKE_CURRENT_SOURCE_DIR}/lib/meshfw)
set(_fw_adapter ${CMAKE_CURRENT_SOURCE_DIR}/adapters/meshfw)

if(CONFIG_ZEPHCORE_MESHFW_MCUBOOT)
  set(_fw_flash ${_fw_adapter}/meshfw_mcuboot.c)
else()
  set(_fw_flash ${_fw_adapter}/meshfw_flash.c)
endif()
file(GLOB _fw_core_sources ${_fw_core}/*.c)
target_sources(app PRIVATE
  ${_fw_core_sources}
  ${_fw_adapter}/meshfw_keep.c
  ${_fw_flash}
  ${_fw_adapter}/ZephyrMeshfw.cpp
)
target_include_directories(app PRIVATE ${_fw_core} ${_fw_adapter})

# The core works in erase units of the flash, at least 4 KB.
dt_chosen(_fw_chosen PROPERTY "zephyr,flash")
dt_prop(_fw_erase PATH ${_fw_chosen} PROPERTY "erase-block-size")
if(_fw_erase GREATER 4096)
  target_compile_definitions(app PRIVATE MESHFW_PAGE=${_fw_erase})
endif()

string(REGEX MATCH "^([0-9]+)\\.([0-9]+)\\.([0-9]+)" _ "${ZEPHCORE_FIRMWARE_VERSION}")
math(EXPR _fw_version "(${CMAKE_MATCH_1} << 24) | (${CMAKE_MATCH_2} << 16) | (${CMAKE_MATCH_3} << 8)" OUTPUT_FORMAT HEXADECIMAL)
set_property(SOURCE ${_fw_flash} APPEND PROPERTY COMPILE_DEFINITIONS
  ZEPHCORE_MESHFW_VERSION=${_fw_version}u)
if(ZEPHCORE_MESHFW_TEST_KEYS)
  set_property(SOURCE ${_fw_adapter}/ZephyrMeshfw.cpp APPEND PROPERTY COMPILE_DEFINITIONS ZEPHCORE_MESHFW_TEST_KEYS=1)
endif()

if(CONFIG_ZEPHCORE_MESHFW_MCUBOOT)
  return()  # MCUboot is the loader, sysbuild makes the first-install images
endif()

# ---- Loader: linked at the first byte after the SoftDevice ----
dt_nodelabel(_fw_loader_node NODELABEL meshfw_loader REQUIRED)
dt_reg_addr(_fw_base PATH ${_fw_loader_node})
dt_nodelabel(_fw_slot_node NODELABEL meshfw_slot_a REQUIRED)
dt_reg_size(_fw_slot_size PATH ${_fw_slot_node})
math(EXPR _fw_pages "${_fw_slot_size} / 4096")
set(_fw_wdt "")
if(CONFIG_ZEPHCORE_MESHFW_TRIAL_WDT)
  set(_fw_wdt -DTRIAL_WDT_S=300u)
endif()
set(_fw_out ${CMAKE_BINARY_DIR}/zephyr)
add_custom_command(
  OUTPUT ${_fw_out}/meshfw-loader.elf ${_fw_out}/meshfw-loader.bin
  COMMAND ${CMAKE_C_COMPILER} -mcpu=cortex-m4 -mthumb -Os -Wall -Wextra -Werror -ffreestanding
    -ffunction-sections -fno-tree-loop-distribute-patterns -nostdlib
    -DZC_LOADER_ONLY -DZC_BASE=${_fw_base}u -DZC_MAXP=${_fw_pages}u ${_fw_wdt} -I${_fw_core}
    ${_fw_adapter}/loader/main_nrf.c ${_fw_core}/zcboot.c
    -Wl,--gc-sections,--defsym=ZC_BASE=${_fw_base} -T ${_fw_adapter}/loader/loader.ld
    -o ${_fw_out}/meshfw-loader.elf
  COMMAND ${CMAKE_OBJCOPY} -O binary ${_fw_out}/meshfw-loader.elf ${_fw_out}/meshfw-loader.bin
  DEPENDS ${_fw_adapter}/loader/main_nrf.c ${_fw_adapter}/loader/loader.ld ${_fw_core}/zcboot.c ${_fw_core}/zcboot.h
  COMMENT "Building the meshfw loader at ${_fw_base}"
  VERBATIM)

# ---- First-install images ----
add_custom_target(meshfw_seed ALL
  COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/meshfw/mkseed.py
    --loader ${_fw_out}/meshfw-loader.bin --app ${_fw_out}/zephyr.bin --base ${_fw_base}
    --out ${_fw_out}/zephcore-seed --sd-req ${CONFIG_ZEPHCORE_SD_FWID}
  DEPENDS ${_fw_out}/meshfw-loader.bin
  COMMENT "Joining loader and application: zephcore-seed.uf2"
  VERBATIM)
add_dependencies(meshfw_seed zephyr_final)
