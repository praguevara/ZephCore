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
set_property(SOURCE ${_fw_core}/zcboot.c APPEND PROPERTY COMPILE_DEFINITIONS ZC_COPY_EXTERN)

# The core works in erase units of the flash, at least 4 KB.
dt_chosen(_fw_chosen PROPERTY "zephyr,flash")
if(_fw_chosen)
  dt_prop(_fw_erase PATH ${_fw_chosen} PROPERTY "erase-block-size")
endif()
if(_fw_erase GREATER 4096)
  target_compile_definitions(app PRIVATE MESHFW_PAGE=${_fw_erase})
endif()

# x.y.z-zephcore, or x.y.z-ztc.N of ZephtaCore: another product, and N goes into the revision (lib/meshfw/meshfw_text.c).
set(_fw_product zephcore)
set(_fw_revision ${CONFIG_ZEPHCORE_MESHFW_REVISION})
if(ZEPHCORE_FIRMWARE_VERSION MATCHES "-ztc\\.([0-9]+)$")
  set(_fw_product zephtacore)
  math(EXPR _fw_revision "100 + 10 * ${CMAKE_MATCH_1} + ${_fw_revision}")
  if(CONFIG_ZEPHCORE_MESHFW_REVISION GREATER 9 OR _fw_revision GREATER 255)
    message(FATAL_ERROR "${ZEPHCORE_FIRMWARE_VERSION}, own release ${CONFIG_ZEPHCORE_MESHFW_REVISION}: no number for this version")
  endif()
endif()
string(REGEX MATCH "^([0-9]+)\\.([0-9]+)\\.([0-9]+)" _ "${ZEPHCORE_FIRMWARE_VERSION}")
math(EXPR _fw_version "(${CMAKE_MATCH_1} << 24) | (${CMAKE_MATCH_2} << 16) | (${CMAKE_MATCH_3} << 8) | ${_fw_revision}" OUTPUT_FORMAT HEXADECIMAL)
set_property(SOURCE ${_fw_flash} APPEND PROPERTY COMPILE_DEFINITIONS
  ZEPHCORE_MESHFW_VERSION=${_fw_version}u ZEPHCORE_MESHFW_PRODUCT="${_fw_product}")

if(CONFIG_ZEPHCORE_MESHFW_MCUBOOT)
  return()  # MCUboot is the loader, sysbuild makes the first-install images
endif()

# ---- Loader: linked at the first byte after the SoftDevice ----
dt_nodelabel(_fw_loader_node NODELABEL meshfw_loader REQUIRED)
dt_reg_addr(_fw_base PATH ${_fw_loader_node})
dt_nodelabel(_fw_slot_node NODELABEL meshfw_slot_a REQUIRED)
dt_reg_size(_fw_slot_size PATH ${_fw_slot_node})
math(EXPR _fw_pages "${_fw_slot_size} / 4096")

# Slot B: behind slot A, or in the external flash, which the loader drives through the pins of the QSPI.
dt_nodelabel(_fw_ext_store NODELABEL meshfw_store)
if(_fw_ext_store)
  dt_nodelabel(_fw_b_node NODELABEL meshfw_slot_b REQUIRED)
  dt_reg_addr(_fw_b_offset PATH ${_fw_b_node})
  math(EXPR _fw_b "0x12000000 + ${_fw_b_offset}" OUTPUT_FORMAT HEXADECIMAL)
  set(_fw_ext_defs -DZC_EXT_BASE=0x12000000u)
  dt_nodelabel(_fw_qspi_pins NODELABEL qspi_default REQUIRED)
  dt_prop(_fw_psels PATH "${_fw_qspi_pins}/group1" PROPERTY psels)
  set(_fw_functions 29 30 31 32 33 34) # NRF_FUN_QSPI_* of dt-bindings/pinctrl/nrf-pinctrl.h
  set(_fw_names SCK CS IO0 IO1 IO2 IO3)
  foreach(_fw_psel IN LISTS _fw_psels)
    math(EXPR _fw_function "${_fw_psel} >> 24")
    math(EXPR _fw_pin "${_fw_psel} & 0x1FF")
    list(FIND _fw_functions ${_fw_function} _fw_i)
    if(_fw_i GREATER -1)
      list(GET _fw_names ${_fw_i} _fw_name)
      list(APPEND _fw_ext_defs -DZC_EXT_${_fw_name}=${_fw_pin}u)
    endif()
  endforeach()
  list(LENGTH _fw_ext_defs _fw_n)
  if(NOT _fw_n EQUAL 7)
    message(FATAL_ERROR "meshfw_ext: the six QSPI pins are not all in qspi_default/group1: ${_fw_ext_defs}")
  endif()
else()
  math(EXPR _fw_b "${_fw_base} + 12288 + ${_fw_slot_size}" OUTPUT_FORMAT HEXADECIMAL)
endif()
set(_fw_out ${CMAKE_BINARY_DIR}/zephyr)
add_custom_command(
  OUTPUT ${_fw_out}/meshfw-loader.elf ${_fw_out}/meshfw-loader.bin
  COMMAND ${CMAKE_C_COMPILER} -mcpu=cortex-m4 -mthumb -Os -Wall -Wextra -Werror -ffreestanding
    -ffunction-sections -fno-tree-loop-distribute-patterns -nostdlib
    -DZC_LOADER_ONLY -DZC_COPY_EXTERN -DZC_BASE=${_fw_base}u -DZC_MAXP=${_fw_pages}u -DZC_SLOT_B=${_fw_b}u
    ${_fw_ext_defs} -I${_fw_core}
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
    --loader ${_fw_out}/meshfw-loader.bin --app ${_fw_out}/zephyr.bin --base ${_fw_base} --slot ${_fw_slot_size}
    --out ${_fw_out}/zephcore-seed --sd-req ${CONFIG_ZEPHCORE_SD_FWID}
  DEPENDS ${_fw_out}/meshfw-loader.bin
  COMMENT "Joining loader and application: zephcore-seed.uf2"
  VERBATIM)
add_dependencies(meshfw_seed zephyr_final)
