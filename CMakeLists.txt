cmake_minimum_required(VERSION 3.20)

# Vela is a single-target freestanding ARM64 shim.  There is no menuconfig,
# no libc and no UI toolkit: the whole shim is the boot menu itself.
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

if(WIN32)
    set(CMAKE_MAKE_PROGRAM "E:/JetBrains/CLion 2024.3.3/bin/mingw/bin/mingw32-make.exe")
    set(CMAKE_C_COMPILER "E:/aarch64-gcc/bin/aarch64-none-elf-gcc.exe")
elseif(UNIX)
    set(CMAKE_C_COMPILER "/usr/bin/aarch64-linux-gnu-gcc")
endif()

find_program(VELA_OBJCOPY NAMES aarch64-linux-gnu-objcopy llvm-objcopy REQUIRED)

project(Vela C ASM)

set(CMAKE_EXE_LINKER_FLAGS
    "${CMAKE_EXE_LINKER_FLAGS} -shared -static -Wl,--build-id=none -Wl,-Bsymbolic -Wl,--no-dynamic-linker -Wl,--no-undefined -Wl,--gc-sections")
set(CMAKE_C_FLAGS
    "${CMAKE_C_FLAGS} -ffreestanding -nostdlib -mno-outline-atomics -g -fno-common -nostartfiles -mstrict-align -march=armv8-a -Os -std=gnu2x -fno-pic -fno-pie -fno-plt -ffunction-sections -fdata-sections -Wall")

set(VELA_LINK_ADDRESS    "0x40200000" CACHE STRING "Shim link address")
set(VELA_RUNTIME_SLOT_SIZE "0x400000" CACHE STRING "Reserved runtime slot")
set(VELA_KEYS ON CACHE BOOL "Enable PMIC volume/power key input")
set(VELA_UEFI_LOAD_ADDRESS "0xA7100000" CACHE STRING "Mu-Silicium FD load address")
set(VELA_UEFI_MAX_SIZE     "0x300000"   CACHE STRING "Mu-Silicium FD slot size")

# CrDK is only used as a header tree: prepare.py materialises the pinned
# revision with its verified patches, but no CrDK object is linked.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(CRDK_ROOT "${CMAKE_BINARY_DIR}/crdk")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/crdk_prepare.py"
        --source "${CMAKE_SOURCE_DIR}/third_party/CrDK" --output "${CRDK_ROOT}"
    RESULT_VARIABLE CRDK_STATUS)
if(NOT CRDK_STATUS EQUAL 0)
    message(FATAL_ERROR "Cannot prepare the pinned CrDK headers")
endif()

set(LINKER_SCRIPT "${CMAKE_BINARY_DIR}/vela.lds")
add_custom_command(
    OUTPUT "${LINKER_SCRIPT}"
    COMMAND ${CMAKE_C_COMPILER} -E -P -x c
        "${CMAKE_SOURCE_DIR}/src/boot/linker.lds" -o "${LINKER_SCRIPT}"
        -I"${CMAKE_SOURCE_DIR}/include" -D__LD_SCRIPT__
        -DVELA_LINK_ADDRESS=${VELA_LINK_ADDRESS}
        -DVELA_RUNTIME_SLOT_SIZE=${VELA_RUNTIME_SLOT_SIZE}
    DEPENDS "${CMAKE_SOURCE_DIR}/src/boot/linker.lds"
            "${CMAKE_SOURCE_DIR}/include/ld/arm64_ld.h"
    COMMENT "Preprocessing linker script")

add_executable(vela.elf
    src/boot/startup.S src/boot/relocation.c src/boot/mmu.c src/boot/psci.c
    src/core/manifest.c src/core/libc.c
    src/menu/menu.c src/menu/draw.c src/menu/icons.c
    src/display/framebuffer.c src/display/sde.c
    src/input/keys.c src/input/keymap.c src/input/pmic.c
    src/platform/fdt.c src/platform/spmi.c
    src/sensors/battery.c src/sensors/rtc.c
    third_party/libfdt/fdt.c
    third_party/libfdt/fdt_ro.c
    third_party/libfdt/fdt_check.c
    "${LINKER_SCRIPT}")
set_source_files_properties("${LINKER_SCRIPT}" PROPERTIES HEADER_FILE_ONLY TRUE)

set_target_properties(vela.elf PROPERTIES
    LINK_FLAGS "-T${LINKER_SCRIPT} -Wl,-Map=${CMAKE_BINARY_DIR}/vela.map")

target_include_directories(vela.elf PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/third_party/libfdt/include"
    "${CRDK_ROOT}/Include"
    "${CMAKE_SOURCE_DIR}/third_party/crdk-os")

target_compile_definitions(vela.elf PRIVATE
    VELA_MANIFEST_PROBE=1
    VELA_STANDALONE=0
    VELA_KEYS=$<BOOL:${VELA_KEYS}>
    VELA_LINK_ADDRESS=${VELA_LINK_ADDRESS}
    VELA_RUNTIME_SLOT_SIZE=${VELA_RUNTIME_SLOT_SIZE}
    CONFIG_VELA_UEFI_LOAD_ADDRESS=${VELA_UEFI_LOAD_ADDRESS}
    CONFIG_VELA_UEFI_MAX_SIZE=${VELA_UEFI_MAX_SIZE}
    CR_FREESTANDING=1)

target_compile_options(vela.elf PRIVATE -fno-builtin -fno-stack-protector)
target_link_libraries(vela.elf PRIVATE gcc)

add_custom_command(TARGET vela.elf POST_BUILD
    COMMAND ${VELA_OBJCOPY} -O binary vela.elf vela.bin
    COMMENT "Generating vela.bin")
