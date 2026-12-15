# Keep small Studio edits from relocating the kernel, radio stack and display
# libraries. Work on a build-local copy of the pinned Zephyr Cortex-M script.
# Use the same input order in both link passes and retain the original output
# sections, vector table, init tables, memory regions and startup copy ranges.
set(ks_arm_script "${ZEPHYR_BASE}/include/zephyr/arch/arm/cortex_m/scripts/linker.ld")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ks_arm_script}" "${LINKER_SCRIPT}")
file(READ "${LINKER_SCRIPT}" ks_soc)
if(NOT ks_soc MATCHES "#include <zephyr/arch/arm/cortex_m/scripts/linker.ld>" OR NOT CONFIG_SOC_NRF52840)
  message(FATAL_ERROR "Unexpected SoC linker script for Studio")
endif()
file(READ "${ks_arm_script}" ks_layout)
function(ks_before section rules)
  set(marker "*(.${section})")
  string(FIND "${ks_layout}" "${marker}" pos)
  if(pos EQUAL -1)
    message(FATAL_ERROR "Missing Zephyr linker input ${marker}")
  endif()
  string(REPLACE "${marker}" "${rules}\n${marker}" result "${ks_layout}")
  set(ks_layout "${result}" PARENT_SCOPE)
endfunction()

# The adapter and typing engine change frequently. Reserve modest room for
# growth and use erased bytes for gaps. Overflow can grow the application,
# subject to the original FLASH bounds.
ks_before(text [=[
  FILL(0xffffffff)
  HIDDEN(ks_layout_adapter = .);
  *libapp.a:adapter.c.obj(.text .text.*)
  . = MAX(., ks_layout_adapter + 16K);
  HIDDEN(ks_layout_typing = .);
  *libapp.a:locale_runtime.c.obj(.text .text.*)
  . = MAX(., ks_layout_typing + 17K);
  HIDDEN(ks_layout_features = .);
  *libapp.a:core.c.obj(.text .text.*)
  . = MAX(., ks_layout_features + 5K);
  *libapp.a:lighting_io.c.obj(.text .text.*)
  . = MAX(., ks_layout_features + 8K);
  *libzephyr.a:preset.c.obj(.text .text.*)
  . = MAX(., ks_layout_features + 11K);
  HIDDEN(ks_layout_transport = .);
  *libapp.a:split_central.c.obj(.text .text.*)
  . = MAX(., ks_layout_transport + 4K);
  *libapp.a:ks_*.c.obj(.text .text.*)
  . = MAX(., ks_layout_transport + 8K);
  HIDDEN(ks_layout_app = .);
  *libapp.a:*(.text .text.*)
  . = ALIGN(. + 512, 2048);
  HIDDEN(ks_layout_system = .);
]=])
# Keep strings from changing the addresses of constants in other archives.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
  target_compile_options(app PRIVATE $<$<COMPILE_LANGUAGE:C>:-fno-merge-constants>)
endif()
ks_before(rodata [=[
  FILL(0xffffffff)
  . = ALIGN(1024);
  HIDDEN(ks_layout_locales = .);
  *libapp.a:locale.c.obj(.rodata .rodata.*)
  . = ALIGN(. + 256, 1024);
  *libapp.a:adapter.c.obj(.rodata .rodata.*)
  . = ALIGN(. + 128, 512);
  *libapp.a:*(.rodata .rodata.*)
  . = ALIGN(1024);
  HIDDEN(ks_layout_tables = .);
]=])
# RAM addresses are embedded throughout the executable. Bound their movement
# too, while keeping normal initialization and zeroing semantics.
ks_before(data [=[
  *libapp.a:adapter.c.obj(.data .data.*)
  . = ALIGN(. + 64, 128);
  *libapp.a:lighting_io.c.obj(.data .data.*)
  . = ALIGN(64);
  *libapp.a:*(.data .data.*)
  . = ALIGN(. + 64, 256);
  HIDDEN(ks_layout_data = .);
]=])
ks_before(bss [=[
  HIDDEN(ks_layout_state = .);
  *libapp.a:adapter.c.obj(.bss .bss.*)
  . = MAX(., ks_layout_state + 79K);
  *libapp.a:lighting_io.c.obj(.bss .bss.*)
  . = MAX(., ks_layout_state + 79K + 640);
  *libapp.a:split_central.c.obj(.bss .bss.*)
  . = MAX(., ks_layout_state + 80K + 256);
  *libapp.a:*(.bss .bss.*)
  . = ALIGN(1024);
  HIDDEN(ks_layout_bss = .);
]=])
string(REPLACE "#include <zephyr/arch/arm/cortex_m/scripts/linker.ld>" "${ks_layout}" ks_layout "${ks_soc}")
set(ks_script "${CMAKE_CURRENT_BINARY_DIR}/studio-linker.ld")
file(CONFIGURE OUTPUT "${ks_script}" CONTENT "${ks_layout}" @ONLY)
set(LINKER_SCRIPT "${ks_script}" PARENT_SCOPE)
