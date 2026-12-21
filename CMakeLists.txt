cmake_minimum_required(VERSION 3.20)
option(FSYNC_HOST "Build native scheduler and command tests only" OFF)
if(NOT FSYNC_HOST AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/arm.cmake")
endif()
project(fsync LANGUAGES C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(core app/engine.c app/command.c)
if(FSYNC_HOST)
  enable_testing()
  add_executable(test_fsync tests/test.c ${core})
  target_include_directories(test_fsync PRIVATE app)
  target_compile_options(test_fsync PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME scheduler_commands COMMAND test_fsync)
  return()
endif()
enable_language(ASM)
set(cpu -mcpu=cortex-m3 -mthumb -mfloat-abi=soft)
set(linker "${CMAKE_CURRENT_SOURCE_DIR}/stm32f103c8.ld")
file(GLOB drivers CONFIGURE_DEPENDS vendor/hal/Src/*.c)
set(tinyusb_sources
  vendor/tinyusb/src/tusb.c
  vendor/tinyusb/src/common/tusb_fifo.c
  vendor/tinyusb/src/device/usbd.c
  vendor/tinyusb/src/class/cdc/cdc_device.c
  vendor/tinyusb/src/portable/st/stm32_fsdev/dcd_stm32_fsdev.c
  vendor/tinyusb/src/portable/st/stm32_fsdev/fsdev_common.c)
add_library(st OBJECT ${drivers} vendor/device/system_stm32f1xx.c
                         vendor/device/startup_stm32f103xb.s ${tinyusb_sources})
target_include_directories(st PUBLIC app vendor/hal/Inc vendor/device vendor/core
                                     vendor/tinyusb/src)
target_compile_definitions(st PUBLIC STM32F103xB USE_HAL_DRIVER USER_VECT_TAB_ADDRESS)
# TinyUSB osal_none.h queue copy requires -fno-strict-aliasing on GCC.
target_compile_options(st PUBLIC -fno-strict-aliasing ${cpu} -Os -g3 -ffunction-sections -fdata-sections
                       -ffile-prefix-map=${CMAKE_SOURCE_DIR}=. --specs=nano.specs)
add_executable(fsync app/main.c app/usb_cdc.c ${core})
target_link_libraries(fsync PRIVATE st)
target_compile_options(fsync PRIVATE -Wall -Wextra -Werror -fstack-usage)
set_target_properties(fsync PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${linker}")
target_link_options(fsync PRIVATE ${cpu} --specs=nano.specs -nostartfiles
  -T${linker} -Wl,--gc-sections,-Map=fsync.map,--print-memory-usage)
add_custom_command(TARGET fsync POST_BUILD
  COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:fsync> fsync.bin
  COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:fsync> fsync.hex
  COMMAND ${ARM_SIZE} $<TARGET_FILE:fsync>
  BYPRODUCTS fsync.bin fsync.hex fsync.map
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)

