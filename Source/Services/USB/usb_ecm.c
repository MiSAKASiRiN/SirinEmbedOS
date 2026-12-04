#include "SirinEmbedOS/Config.h"
#if SRNOS_NETWORK_EXTENDED_ENABLE
/* CDC ECM 1.2, Full Speed, fixed bounded storage. No USB IRQ allocation.
 * Exclusive alternative to the legacy dual ACM personality. */
#include "FreeRTOS.h"
#include "SirinEmbedOS/Kernel/System.h"
#include "task.h"
#include "usb_ecm.h"
#include "usbd_core.h"
#include "usbd_ctlreq.h"
#include "usbd_desc.h"
#include "usbd_ioreq.h"
#include <string.h>
#define SRNOS_ECM_FRAME 1514u
#define SRNOS_ECM_DEPTH 4u
static USBD_HandleTypeDef *device;
static uint8_t mac[6], host_mac[6], alt, filter, notification[16];
static uint8_t rx_packet[64], rx_assembly[SRNOS_ECM_FRAME],
    tx_buffer[SRNOS_ECM_DEPTH][SRNOS_ECM_FRAME];
static uint16_t rx_used, tx_lengths[SRNOS_ECM_DEPTH];
static uint32_t tx_head, tx_tail, tx_times[SRNOS_ECM_DEPTH];
static bool rx_overflow, tx_busy, tx_zlp, notify_busy;
static volatile uint32_t epoch, rx_head, rx_tail;
static SRNOS_EthernetFrame rx_queue[SRNOS_ECM_DEPTH];
static uint32_t rx_drops, tx_drops;
static uint8_t notify_pending;
/* Configuration: IAD + ECM control interface + Ethernet functional descriptors,
 * data alt 0 (no endpoints) and alt 1 (bulk IN/OUT). Device advertises host MAC. */
static uint8_t descriptor[] = {
    9,  2,    88,   0,    2,    1, 0,  0x80, 50,   8,    11, 0,    2, 2,  6,    0,    0,    9,
    4,  0,    0,    1,    2,    6, 0,  0,    5,    0x24, 0,  0x20, 1, 5,  0x24, 6,    0,    1,
    13, 0x24, 0x0F, 0x10, 0,    0, 0,  0,    0xEA, 5,    0,  0,    0, 7,  5,    0x82, 3,    16,
    0,  16,   9,    4,    1,    0, 0,  0x0A, 0,    0,    0,  9,    4, 1,  1,    2,    0x0A, 0,
    0,  0,    7,    5,    0x01, 2, 64, 0,    0,    7,    5,  0x81, 2, 64, 0,    0};
static uint8_t qualifier[] = {10, 6, 0, 2, 0xEF, 2, 1, 64, 1, 0};
static uint8_t device_descriptor[] = {18, 1,    0,    2, 0xEF, 2, 1, 64, 0,
                                      0,  0, 0, 0, 0,    1, 2, 3,  1};
static uint8_t string_buffer[128];
static uint8_t *get_config(uint16_t *n) {
    *n = sizeof(descriptor);
    return descriptor;
}
static uint8_t *get_qualifier(uint16_t *n) {
    *n = sizeof(qualifier);
    return qualifier;
}
static uint8_t *get_device(USBD_SpeedTypeDef speed, uint16_t *n) {
    (void)speed;
    *n = sizeof(device_descriptor);
    return device_descriptor;
}
static uint8_t *get_product(USBD_SpeedTypeDef speed, uint16_t *n) {
    (void)speed;
    USBD_GetString((uint8_t *)SRNOS_SystemGetConfig()->usb_ecm_identity.product, string_buffer, n);
    return string_buffer;
}
static uint8_t *get_manufacturer(USBD_SpeedTypeDef speed, uint16_t *n) {
    (void)speed;
    USBD_GetString((uint8_t *)SRNOS_SystemGetConfig()->usb_ecm_identity.manufacturer, string_buffer, n);
    return string_buffer;
}
static uint8_t *get_string(USBD_HandleTypeDef *d, uint8_t index, uint16_t *n) {
    (void)d;
    if (index != 0x10) {
        *n = 0;
        return NULL;
    }
    static const char hex[] = "0123456789ABCDEF";
    char s[13];
    for (unsigned i = 0; i < 6; i++) {
        s[i * 2] = hex[host_mac[i] >> 4];
        s[i * 2 + 1] = hex[host_mac[i] & 15];
    }
    s[12] = 0;
    USBD_GetString((uint8_t *)s, string_buffer, n);
    return string_buffer;
}
USBD_DescriptorsTypeDef SRNOS_USBECMDescriptors;
void SRNOS_USBECMPrepare(void) {
    uint8_t uid[12];
    SRNOS_SystemUniqueId(uid);
    mac[0] = 2;
    for (unsigned i = 1; i < 6; i++)
        mac[i] = uid[i - 1] ^ uid[i + 5];
    memcpy(host_mac, mac, 6);
    host_mac[0] = 6;
    const SRNOS_USBECMIdentity *id = &SRNOS_SystemGetConfig()->usb_ecm_identity;
    device_descriptor[8] = LOBYTE(id->vendor_id);
    device_descriptor[9] = HIBYTE(id->vendor_id);
    device_descriptor[10] = LOBYTE(id->product_id);
    device_descriptor[11] = HIBYTE(id->product_id);
    device_descriptor[12] = LOBYTE(id->device_release_bcd);
    device_descriptor[13] = HIBYTE(id->device_release_bcd);
    SRNOS_USBECMDescriptors = SRNOS_USBDescriptors;
    SRNOS_USBECMDescriptors.GetManufacturerStrDescriptor = get_manufacturer;
    SRNOS_USBECMDescriptors.GetDeviceDescriptor = get_device;
    SRNOS_USBECMDescriptors.GetProductStrDescriptor = get_product;
}
static void notify(void) {
    if (!device || notify_busy || !notify_pending)
        return;
    memset(notification, 0, sizeof(notification));
    notification[0] = 0xA1;
    if (notify_pending & 1) {
        notification[1] = 0;
        notification[2] = alt && filter;
        notify_pending &= ~1u;
    } else {
        notification[1] = 0x2A;
        notification[6] = 8;
        /* 12 Mbit/s is USB signalling rate, not a throughput guarantee. */
        uint32_t speed = 12000000;
        memcpy(notification + 8, &speed, 4);
        memcpy(notification + 12, &speed, 4);
        notify_pending &= ~2u;
    }
    notify_busy = true;
    if (USBD_LL_Transmit(device, 0x82, notification, notification[1] == 0 ? 8 : 16) != USBD_OK)
        notify_busy = false;
}
static void start_tx(void) {
    if (tx_busy || !device)
        return;
    while (tx_head != tx_tail) {
        unsigned slot = tx_tail % SRNOS_ECM_DEPTH;
        if ((uint32_t)(HAL_GetTick() - tx_times[slot]) > 100) {
            ++tx_tail;
            ++tx_drops;
            continue;
        }
        uint16_t n = tx_lengths[slot];
        tx_busy = true;
        tx_zlp = n % 64 == 0;
        if (USBD_LL_Transmit(device, 0x81, tx_buffer[slot], n) != USBD_OK) {
            tx_busy = false;
            ++tx_tail;
            ++tx_drops;
            continue;
        }
        break;
    }
}
static void endpoints(bool open) {
    if (open) {
        USBD_LL_OpenEP(device, 0x01, USBD_EP_TYPE_BULK, 64);
        USBD_LL_OpenEP(device, 0x81, USBD_EP_TYPE_BULK, 64);
        device->ep_out[1].is_used = 1;
        device->ep_in[1].is_used = 1;
        USBD_LL_PrepareReceive(device, 1, rx_packet, 64);
    } else {
        USBD_LL_CloseEP(device, 1);
        USBD_LL_CloseEP(device, 0x81);
        device->ep_out[1].is_used = 0;
        device->ep_in[1].is_used = 0;
    }
    tx_busy = false;
    tx_head = tx_tail = 0;
    rx_used = 0;
    rx_overflow = false;
    rx_tail = rx_head;
    ++epoch;
}
static uint8_t init(USBD_HandleTypeDef *d, uint8_t config) {
    (void)config;
    device = d;
    alt = filter = 0;
    tx_busy = notify_busy = false;
    notify_pending = 0;
    ++epoch;
    USBD_LL_OpenEP(d, 0x82, USBD_EP_TYPE_INTR, 16);
    d->ep_in[2].is_used = 1;
    return USBD_OK;
}
static uint8_t deinit(USBD_HandleTypeDef *d, uint8_t config) {
    (void)config;
    if (alt)
        endpoints(false);
    USBD_LL_CloseEP(d, 0x82);
    d->ep_in[2].is_used = 0;
    alt = filter = 0;
    device = NULL;
    tx_busy = notify_busy = false;
    ++epoch;
    return USBD_OK;
}
static uint8_t setup(USBD_HandleTypeDef *d, USBD_SetupReqTypedef *r) {
    if ((r->bmRequest & USB_REQ_TYPE_MASK) == USB_REQ_TYPE_CLASS) {
        if (r->bmRequest == 0x21 && r->bRequest == 0x43 && r->wIndex == 0 && r->wLength == 0 &&
            !(r->wValue & ~31u)) {
            filter = (uint8_t)r->wValue;
            notify_pending |= 3;
            notify();
            return USBD_OK;
        }
    } else if ((r->bmRequest & USB_REQ_TYPE_MASK) == USB_REQ_TYPE_STANDARD) {
        static uint8_t value[2];
        if (r->bRequest == USB_REQ_GET_STATUS) {
            value[0] = value[1] = 0;
            USBD_CtlSendData(d, value, 2);
            return USBD_OK;
        }
        if (r->bRequest == USB_REQ_GET_INTERFACE && r->wIndex < 2) {
            value[0] = r->wIndex ? alt : 0;
            USBD_CtlSendData(d, value, 1);
            return USBD_OK;
        }
        if (r->bRequest == USB_REQ_SET_INTERFACE && r->wIndex == 1 && r->wValue <= 1 &&
            r->wLength == 0) {
            if (alt)
                endpoints(false);
            alt = (uint8_t)r->wValue;
            if (alt)
                endpoints(true);
            notify_pending |= 3;
            notify();
            return USBD_OK;
        }
        if (r->bRequest == USB_REQ_SET_INTERFACE && r->wIndex == 0 && r->wValue == 0 &&
            r->wLength == 0)
            return USBD_OK;
        if (r->bRequest == USB_REQ_CLEAR_FEATURE)
            return USBD_OK;
    }
    USBD_CtlError(d, r);
    return USBD_FAIL;
}
static uint8_t data_out(USBD_HandleTypeDef *d, uint8_t ep) {
    if (ep != 1 || !alt)
        return USBD_OK;
    uint32_t n = USBD_LL_GetRxDataSize(d, 1);
    if (n > 64 || rx_used + n > SRNOS_ECM_FRAME)
        rx_overflow = true;
    else if (!rx_overflow) {
        memcpy(rx_assembly + rx_used, rx_packet, n);
        rx_used += (uint16_t)n;
    }
    if (n < 64) {
        if (!rx_overflow && rx_used >= 14 && rx_head - rx_tail < SRNOS_ECM_DEPTH) {
            SRNOS_EthernetFrame *f = &rx_queue[rx_head % SRNOS_ECM_DEPTH];
            f->length = rx_used;
            memcpy(f->data, rx_assembly, rx_used);
            __DMB();
            ++rx_head;
        } else if (rx_used || rx_overflow)
            ++rx_drops;
        rx_used = 0;
        rx_overflow = false;
    }
    USBD_LL_PrepareReceive(d, 1, rx_packet, 64);
    return USBD_OK;
}
static uint8_t data_in(USBD_HandleTypeDef *d, uint8_t ep) {
    if (ep == 2) {
        notify_busy = false;
        notify();
    }
    if (ep == 1 && tx_busy) {
        if (tx_zlp) {
            tx_zlp = false;
            if (USBD_LL_Transmit(d, 0x81, tx_buffer[tx_tail % SRNOS_ECM_DEPTH], 0) == USBD_OK)
                return USBD_OK;
            ++tx_drops;
        }
        tx_busy = false;
        ++tx_tail;
        start_tx();
    }
    return USBD_OK;
}
USBD_ClassTypeDef SRNOS_USBECMClass = {.Init = init,
                                       .DeInit = deinit,
                                       .Setup = setup,
                                       .DataIn = data_in,
                                       .DataOut = data_out,
                                       .GetHSConfigDescriptor = get_config,
                                       .GetFSConfigDescriptor = get_config,
                                       .GetOtherSpeedConfigDescriptor = get_config,
                                       .GetDeviceQualifierDescriptor = get_qualifier,
                                       .GetUsrStrDescriptor = get_string};
bool SRNOS_USBECMStatus(SRNOS_EthernetStatus *s) {
    if (!s)
        return false;
    taskENTER_CRITICAL();
    memset(s, 0, sizeof(*s));
    s->state = device && device->dev_state == USBD_STATE_CONFIGURED && alt && filter
                   ? SRNOS_ETHERNET_LINK_UP
                   : SRNOS_ETHERNET_LINK_DOWN;
    s->link_epoch = epoch;
    memcpy(s->mac, mac, 6);
    taskEXIT_CRITICAL();
    return true;
}
SRNOS_EthernetResult SRNOS_USBECMReceive(SRNOS_EthernetFrame *f) {
    taskENTER_CRITICAL();
    if (rx_head == rx_tail) {
        taskEXIT_CRITICAL();
        return SRNOS_ETHERNET_EMPTY;
    }
    *f = rx_queue[rx_tail % SRNOS_ECM_DEPTH];
    ++rx_tail;
    taskEXIT_CRITICAL();
    return SRNOS_ETHERNET_OK;
}
SRNOS_EthernetResult SRNOS_USBECMSend(const void *p, uint16_t n, uint32_t expected) {
    if (!p || n < 14 || n > SRNOS_ECM_FRAME)
        return SRNOS_ETHERNET_INVALID;
    taskENTER_CRITICAL();
    if (!device || device->dev_state != USBD_STATE_CONFIGURED || !alt || !filter ||
        epoch != expected) {
        taskEXIT_CRITICAL();
        return SRNOS_ETHERNET_NOT_READY;
    }
    if (tx_head - tx_tail == SRNOS_ECM_DEPTH) {
        ++tx_drops;
        taskEXIT_CRITICAL();
        return SRNOS_ETHERNET_FULL;
    }
    unsigned slot = tx_head % SRNOS_ECM_DEPTH;
    memcpy(tx_buffer[slot], p, n);
    tx_lengths[slot] = n;
    tx_times[slot] = HAL_GetTick();
    ++tx_head;
    start_tx();
    taskEXIT_CRITICAL();
    return SRNOS_ETHERNET_OK;
}

#else
#include "usb_ecm.h"
bool SRNOS_USBECMStatus(SRNOS_EthernetStatus *s) {
    (void)s;
    return false;
}
SRNOS_EthernetResult SRNOS_USBECMSend(const void *p, uint16_t n, uint32_t e) {
    (void)p;
    (void)n;
    (void)e;
    return SRNOS_ETHERNET_NOT_READY;
}
SRNOS_EthernetResult SRNOS_USBECMReceive(SRNOS_EthernetFrame *f) {
    (void)f;
    return SRNOS_ETHERNET_NOT_READY;
}
#endif
