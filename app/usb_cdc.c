#include "stm32f1xx_hal.h"
#include "tusb.h"
#include "device/dcd.h"
#include "usb_cdc.h"

/*
 * USB CDC device descriptors.
 *
 * VID 0xCAFE / PID 0x4001 is a development identity for this local test
 * instrument. Assign a registered VID/PID before distributing hardware.
 */
#define FSYNC_USB_VID             0xCAFEu
#define FSYNC_USB_PID             0x4001u
#define FSYNC_USB_CONFIG_LEN      (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)

#define CDC_ITF_CONTROL           0u
#define CDC_EP_NOTIFY             0x81u
#define CDC_EP_OUT                0x02u
#define CDC_EP_IN                 0x82u
#define CDC_EP_SIZE               64u

static bool usb_ready;
static bool usb_host_active;
static uint32_t usb_last_rx_ms;
static uint16_t string_descriptor[32];
static char serial_string[25];

static tusb_desc_device_t const device_descriptor = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = FSYNC_USB_VID,
    .idProduct          = FSYNC_USB_PID,
    .bcdDevice          = 0x0100,
    .iManufacturer      = 1,
    .iProduct           = 2,
    .iSerialNumber      = 3,
    .bNumConfigurations = 1
};

static uint8_t const configuration_descriptor[] = {
    TUD_CONFIG_DESCRIPTOR(1, 2, 0, FSYNC_USB_CONFIG_LEN, 0, 100),
    TUD_CDC_DESCRIPTOR(CDC_ITF_CONTROL, 4, CDC_EP_NOTIFY, 8,
                       CDC_EP_OUT, CDC_EP_IN, CDC_EP_SIZE)
};

static void make_serial_string(void)
{
    static char const hex[] = "0123456789ABCDEF";
    volatile uint32_t const *uid = (volatile uint32_t const *)UID_BASE;

    /* STM32F1 exposes a 96-bit unique device ID. */
    for (unsigned word = 0; word < 3; word++) {
        uint32_t value = uid[word];
        for (unsigned digit = 0; digit < 8; digit++) {
            unsigned shift = (7u - digit) * 4u;
            serial_string[word * 8u + digit] = hex[(value >> shift) & 0x0Fu];
        }
    }
    serial_string[24] = '\0';
}

uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *)&device_descriptor;
}

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    if (index != 0u) return NULL;
    return configuration_descriptor;
}

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    char const *text = NULL;
    uint8_t length = 0;

    (void)langid;

    if (index == 0) {
        string_descriptor[0] = (uint16_t)((TUSB_DESC_STRING << 8) | 4u);
        string_descriptor[1] = 0x0409u; /* English (United States). */
        return string_descriptor;
    }

    switch (index) {
    case 1: text = "LunaRainy"; break;
    case 2: text = "FSYNC Generator"; break;
    case 3:
        make_serial_string();
        text = serial_string;
        break;
    case 4: text = "FSYNC CDC"; break;
    default: return NULL;
    }

    while (length < 31u && text[length] != '\0') {
        string_descriptor[1u + length] = (uint8_t)text[length];
        length++;
    }
    string_descriptor[0] = (uint16_t)((TUSB_DESC_STRING << 8) |
                                      (uint16_t)(2u * length + 2u));
    return string_descriptor;
}

/* TinyUSB's no-OS port needs a millisecond time source. Reuse the HAL tick. */
uint32_t tusb_time_millis_api(void)
{
    return HAL_GetTick();
}

/*
 * STM32F103 FSDEV has no internal D+ pull-up switch. The common Blue Pill
 * design uses a fixed external 1.5 kOhm D+ pull-up on the board, so connect
 * and disconnect are intentionally no-ops for this board.
 */
#if !defined(USB_BCDR_DPPU) && !defined(SYSCFG_PMC_USB_PU) && !defined(EXTEN_USBD_PU_EN)
void dcd_connect(uint8_t rhport)
{
    (void)rhport;
}

void dcd_disconnect(uint8_t rhport)
{
    (void)rhport;
}
#endif

/* STM32F103 has two USB FSDEV interrupt vectors. Both feed the same TinyUSB
 * interrupt handler, which drains all pending FSDEV status flags. */
void USB_HP_CAN1_TX_IRQHandler(void)
{
    tud_int_handler(0);
}

void USB_LP_CAN1_RX0_IRQHandler(void)
{
    tud_int_handler(0);
}

bool usb_cdc_init(void)
{
    /* PLL=72 MHz. USBPRE=0 selects PLL/1.5 = 48 MHz for USB Full-Speed. */
    CLEAR_BIT(RCC->CFGR, RCC_CFGR_USBPRE);
    /* USB D+/D- are dedicated pins on STM32F1; do not reconfigure them as GPIO.
     * HAL's F1 RCC wrapper has no USB helper, so enable the APB1 bit directly. */
    SET_BIT(RCC->APB1ENR, RCC_APB1ENR_USBEN);

    /* TIM3 stays highest priority so USB traffic cannot perturb FSYNC timing. */
    HAL_NVIC_SetPriority(USB_HP_CAN1_TX_IRQn, 3, 0);
    HAL_NVIC_SetPriority(USB_LP_CAN1_RX0_IRQn, 3, 0);

    const tusb_rhport_init_t init = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_FULL
    };
    usb_ready = tud_rhport_init(0, &init);
    return usb_ready;
}

void usb_cdc_task(void)
{
    if (usb_ready) {
        (void)tud_task();
        if (!tud_mounted()) {
            usb_host_active = false;
        } else if (usb_host_active && !tud_cdc_connected() &&
                   (HAL_GetTick() - usb_last_rx_ms) > 2000u) {
            /* If a terminal does not assert DTR, keep its reply path briefly
             * and then return unsolicited logs to the USART1 fallback. */
            usb_host_active = false;
        }
    }
}

bool usb_cdc_connected(void)
{
    return usb_ready && tud_mounted() && (tud_cdc_connected() || usb_host_active);
}

uint32_t usb_cdc_available(void)
{
    if (!usb_ready || !tud_mounted()) return 0u;
    uint32_t available = tud_cdc_available();
    /* Some serial terminals leave DTR low. Receiving a command still proves
     * that the host has opened the CDC data path, so route its response to USB. */
    if (available) {
        usb_host_active = true;
        usb_last_rx_ms = HAL_GetTick();
    }
    return available;
}

uint32_t usb_cdc_read(void *buffer, uint32_t size)
{
    return (usb_ready && tud_mounted()) ? tud_cdc_read(buffer, size) : 0u;
}

uint32_t usb_cdc_write(const void *buffer, uint32_t size)
{
    if (!usb_cdc_connected()) {
        return 0u;
    }

    uint32_t written = tud_cdc_write(buffer, size);
    (void)tud_cdc_write_flush();
    return written;
}
