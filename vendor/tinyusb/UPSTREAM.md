# TinyUSB vendored subset

This directory vendors the TinyUSB device stack and STM32 FSDEV device controller driver.

- Upstream: https://github.com/hathach/tinyusb
- Pinned upstream commit: 90a3b7cea80c662d453fc393b436f22398c6a482
- Upstream commit date: 2026-12-20
- License: MIT; see LICENSE.

Only the files required for one USB CDC ACM device on STM32F103 (USB FSDEV, 512-byte PMA) are included, plus TinyUSB's shared core and the private host header included unconditionally by that core. The STM32F1 board glue, clock setup, descriptors, and application transport adapter live in `app/usb_cdc.c` and `app/tusb_config.h`.


## Local compatibility patch

- `src/portable/st/stm32_fsdev/fsdev_common.c`: replace GNU `asm("NOP")` with the CMSIS `__NOP()` intrinsic so the source builds with this project’s strict `-std=c11` configuration. No USB protocol or timing behavior is intentionally changed.
- `CFG_TUSB_FSDEV_PMA_SIZE` is not overridden in the application config; TinyUSB selects 512 bytes for the STM32F103xB target in `common/tusb_mcu.h`.
