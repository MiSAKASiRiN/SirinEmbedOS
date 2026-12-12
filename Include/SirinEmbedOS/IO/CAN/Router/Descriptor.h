#ifndef SRNOS_CAN_ROUTE_DESCRIPTOR_H
#define SRNOS_CAN_ROUTE_DESCRIPTOR_H

#include <stdint.h>

typedef enum {
    SRNOS_CAN_ROUTE_RX = 1,
    SRNOS_CAN_ROUTE_TX = 2
} SRNOS_CANRouteDirection;

typedef enum {
    SRNOS_CAN_ROUTE_PERIODIC = 0,
    SRNOS_CAN_ROUTE_EVENT = 1
} SRNOS_CANRouteDelivery;

#define SRNOS_CAN_ROUTE_RAW_SLOT 0xffu

/* Startup-only route metadata, not a wire-format struct. RX/TX are relative
 * to the adapter on the master. One adapter's records identify one entity.
 * flags uses the Classic CAN EXT bit; length is the exact payload size 0..8.
 * RX period_ms is a declared budget interval (motor default: 1 ms), not a
 * sampled rate or a command to the device. TX zero inherits registration.
 * match_mask=0 means no payload predicate; otherwise match_offset<length and
 * (data[match_offset] & match_mask)==match_value identifies this RX entity.
 * group_slot=RAW_SLOT denotes a raw frame; 0..3 denotes a periodic TX group
 * int16 slot. Current motor group adapters use big-endian payload values.
 * Describe callbacks only copy immutable registration metadata: no I/O,
 * polling, pending-command consumption or control output is permitted. */
typedef struct {
    uint32_t id;
    uint16_t period_ms;
    uint8_t direction;
    uint8_t flags;
    uint8_t length;
    uint8_t match_offset;
    uint8_t match_mask;
    uint8_t match_value;
    uint8_t group_slot;
    uint8_t delivery;
} SRNOS_CANRouteDescriptor;

#endif
