#ifndef FSYNC_USB_CDC_H
#define FSYNC_USB_CDC_H

#include <stdbool.h>
#include <stdint.h>

/* USB CDC is an additional console transport. USART1 remains available as a
 * fallback, and both transports feed the same command parser. */
bool usb_cdc_init(void);
void usb_cdc_task(void);
bool usb_cdc_connected(void);
uint32_t usb_cdc_available(void);
uint32_t usb_cdc_read(void *buffer, uint32_t size);
uint32_t usb_cdc_write(const void *buffer, uint32_t size);

#endif /* FSYNC_USB_CDC_H */
