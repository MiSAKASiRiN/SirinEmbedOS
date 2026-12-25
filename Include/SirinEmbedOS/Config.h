#ifndef SRNOS_CONFIG_H
#define SRNOS_CONFIG_H

/* All SDK translation units receive the same application overrides. */
#ifdef SRNOS_CONFIG_HEADER
#include SRNOS_CONFIG_HEADER
#endif

#ifndef SRNOS_NETWORK_EXTENDED_ENABLE
#define SRNOS_NETWORK_EXTENDED_ENABLE 0
#endif
#if SRNOS_NETWORK_EXTENDED_ENABLE != 0 && SRNOS_NETWORK_EXTENDED_ENABLE != 1
#error "SRNOS_NETWORK_EXTENDED_ENABLE must be 0 or 1"
#endif

/* ADC cadence is independent of the 1 Hz task statistics window. */
#ifndef SRNOS_MONITOR_ADC_PERIOD_MS
#define SRNOS_MONITOR_ADC_PERIOD_MS 1000u
#endif
#if SRNOS_MONITOR_ADC_PERIOD_MS != 1 && SRNOS_MONITOR_ADC_PERIOD_MS != 10 && SRNOS_MONITOR_ADC_PERIOD_MS != 1000
#error "SRNOS_MONITOR_ADC_PERIOD_MS must be 1, 10 or 1000"
#endif

#ifndef SRNOS_NETWORK_POLL_MS
#define SRNOS_NETWORK_POLL_MS 5u
#endif
#if SRNOS_NETWORK_POLL_MS < 1 || SRNOS_NETWORK_POLL_MS > 5
#error "SRNOS_NETWORK_POLL_MS must be 1..5"
#endif

/* Maximum queued UDP datagrams drained per Network worker cycle. */
#ifndef SRNOS_UDP_TX_BURST
#define SRNOS_UDP_TX_BURST 1u
#endif
#if SRNOS_UDP_TX_BURST < 1 || SRNOS_UDP_TX_BURST > 4
#error "SRNOS_UDP_TX_BURST must be 1..4"
#endif

#define SRNOS_CAN_ROUTER_LINK_ROLE_OFF 0
#define SRNOS_CAN_ROUTER_LINK_ROLE_MASTER 1
#define SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER 2
#ifndef SRNOS_CAN_ROUTER_LINK_ROLE
#define SRNOS_CAN_ROUTER_LINK_ROLE SRNOS_CAN_ROUTER_LINK_ROLE_OFF
#endif
#if SRNOS_CAN_ROUTER_LINK_ROLE < SRNOS_CAN_ROUTER_LINK_ROLE_OFF || SRNOS_CAN_ROUTER_LINK_ROLE > SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
#error "Invalid SRNOS_CAN_ROUTER_LINK_ROLE"
#endif
#ifdef SRNOS_CAN_ROUTER_CLIENT_ENABLE
#error "Select SIRINEMBEDOS_CAN_ROUTER_LINK_ROLE in CMake"
#endif

/* Per remote Classic channel; up to three channels after link reservation.
 * Local CAN capacities are unchanged. All remote storage is statically
 * bounded independently of the local channels; no runtime allocation. */
#ifndef SRNOS_CAN_REMOTE_MAX_ADAPTERS
#define SRNOS_CAN_REMOTE_MAX_ADAPTERS 16U
#endif
#ifndef SRNOS_CAN_REMOTE_GROUP_SHADOWS
#define SRNOS_CAN_REMOTE_GROUP_SHADOWS 4U
#endif
#ifndef SRNOS_CAN_REMOTE_ROUTE_CAPACITY
#define SRNOS_CAN_REMOTE_ROUTE_CAPACITY 32U
#endif
#ifndef SRNOS_CAN_REMOTE_ONESHOT_Q_LEN
#define SRNOS_CAN_REMOTE_ONESHOT_Q_LEN 16U
#endif
#if SRNOS_CAN_REMOTE_ROUTE_CAPACITY < 1 || SRNOS_CAN_REMOTE_ROUTE_CAPACITY > 64
#error "Remote CAN route capacity must be 1..64"
#endif
#if SRNOS_CAN_REMOTE_ONESHOT_Q_LEN < 1 || SRNOS_CAN_REMOTE_ONESHOT_Q_LEN > 64
#error "Remote CAN oneshot capacity must be 1..64"
#endif
#if SRNOS_CAN_REMOTE_MAX_ADAPTERS < 1 || SRNOS_CAN_REMOTE_MAX_ADAPTERS > 64
#error "Remote CAN adapter capacity must be 1..64"
#endif
#if SRNOS_CAN_REMOTE_GROUP_SHADOWS < 1 || SRNOS_CAN_REMOTE_GROUP_SHADOWS > 24
#error "Remote CAN group capacity must be 1..24"
#endif

#ifndef SRNOS_APP_STACK_BYTES
#define SRNOS_APP_STACK_BYTES 4096U
#endif
#ifndef SRNOS_APP_PRIORITY
/* CMSIS-RTOS2 osPriorityNormal; FreeRTOS priorities range from 0 to 55. */
#define SRNOS_APP_PRIORITY 24U
#endif
#ifndef SRNOS_CAN_TASKS_DTCM
#define SRNOS_CAN_TASKS_DTCM 0
#endif
#ifndef SRNOS_REFEREE_STATIC_D1
#define SRNOS_REFEREE_STATIC_D1 0
#endif
#if (SRNOS_CAN_TASKS_DTCM != 0 && SRNOS_CAN_TASKS_DTCM != 1) || \
    (SRNOS_REFEREE_STATIC_D1 != 0 && SRNOS_REFEREE_STATIC_D1 != 1)
#error "Static CAN and referee storage options must be 0 or 1"
#endif

#ifndef SRNOS_HEAP_DTCM_BYTES
#define SRNOS_HEAP_DTCM_BYTES (64U * 1024U)
#endif
#ifndef SRNOS_HEAP_D1_BYTES
#define SRNOS_HEAP_D1_BYTES (128U * 1024U)
#endif

/* Fixed capacity for recoverable runtime application objects. */
#ifndef SRNOS_APP_OBJECT_POOL_BYTES
#define SRNOS_APP_OBJECT_POOL_BYTES (32U * 1024U)
#endif
#ifndef SRNOS_APP_THREAD_LIMIT
#define SRNOS_APP_THREAD_LIMIT 8U
#endif
#ifndef SRNOS_APP_MUTEX_LIMIT
#define SRNOS_APP_MUTEX_LIMIT 8U
#endif
#ifndef SRNOS_APP_SEMAPHORE_LIMIT
#define SRNOS_APP_SEMAPHORE_LIMIT 8U
#endif
#ifndef SRNOS_APP_QUEUE_LIMIT
#define SRNOS_APP_QUEUE_LIMIT 8U
#endif
#ifndef SRNOS_APP_EVENT_LIMIT
#define SRNOS_APP_EVENT_LIMIT 8U
#endif
#if SRNOS_APP_OBJECT_POOL_BYTES < 4096 || SRNOS_APP_OBJECT_POOL_BYTES % 256
#error "Application object pool must be a multiple of 256 bytes and at least 4096"
#endif
#if SRNOS_APP_THREAD_LIMIT < 1 || SRNOS_APP_THREAD_LIMIT > 24
#error "Application thread capacity must be 1..24 (64 total trace slots)"
#endif

#if SRNOS_APP_STACK_BYTES < 1024 || (SRNOS_APP_STACK_BYTES % 8) != 0
#error "Application stack must be at least 1024 bytes and a multiple of 8"
#endif
#if SRNOS_APP_PRIORITY < 1 || SRNOS_APP_PRIORITY > 39
#error "Application priority must be in the range 1..39"
#endif
#if SRNOS_HEAP_DTCM_BYTES < 1024 || (SRNOS_HEAP_DTCM_BYTES % 32) != 0
#error "DTCM heap must be at least 1024 bytes and a multiple of 32"
#endif
#if SRNOS_HEAP_D1_BYTES < 1024 || (SRNOS_HEAP_D1_BYTES % 32) != 0
#error "D1 heap must be at least 1024 bytes and a multiple of 32"
#endif
#endif
