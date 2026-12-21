#ifndef FSYNC_TUSB_CONFIG_H
#define FSYNC_TUSB_CONFIG_H

/* TinyUSB configuration for the STM32F103C8T6 USB Full-Speed device. */
#define CFG_TUSB_MCU                 OPT_MCU_STM32F1
#define CFG_TUSB_OS                  OPT_OS_NONE
#define CFG_TUSB_DEBUG               0

#define CFG_TUD_ENABLED              1
#define CFG_TUH_ENABLED              0

#define CFG_TUD_ENDPOINT0_SIZE       64
#define CFG_TUD_CDC                  1
#define CFG_TUD_CDC_NOTIFY           1

/* Application command lines are short; larger FIFOs absorb bursts of logs. */
#define CFG_TUD_CDC_RX_BUFSIZE       256
#define CFG_TUD_CDC_TX_BUFSIZE       1024
#define CFG_TUD_CDC_RX_EPSIZE        64
#define CFG_TUD_CDC_TX_EPSIZE        64

/* STM32F103 FSDEV has a 512-byte packet memory area (PMA). */
#define CFG_TUSB_FSDEV_PMA_SIZE      512

#endif /* FSYNC_TUSB_CONFIG_H */
