#include "SirinEmbedOS/Services/RobotHealth.h"
#include "SirinEmbedOS/Core/C/Endian.h"
#include "SirinEmbedOS/Core/Memory/MemorySections.h"
#include "SirinEmbedOS/Kernel/System.h"
#include "SirinEmbedOS/Services/SystemMonitor.h"
#include "SirinEmbedOS/IO/CAN/FD/CANFD.h"
#include "diag_internal.h"
#include "FreeRTOS.h"
#include "task.h"
#include <string.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "27HD requires a little-endian target"
#endif

typedef struct {
    uint32_t ms, latched;
    SRNOS_RobotDomain sample;
} domain_t;
typedef struct {
    uint32_t ms;
    uint8_t domain, state, phase, kind;
    uint32_t inhibit, code;
} event_t;
typedef struct {
    char magic[4];
    uint16_t version, size;
    uint32_t sequence, profile_crc;
    uint64_t boot, sampled_us;
    uint32_t ms, valid, busy_ppm, heap_free, heap_min;
    float voltage_v, temperature_c;
    uint32_t can_drops, uart_errors, udp_drops, event_sequence;
    uint8_t device_count, domain_count, event_count, reserved;
    SRNOS_RobotDevice devices[SRNOS_ROBOT_DEVICE_MAX];
    domain_t domains[SRNOS_ROBOT_DOMAIN_MAX];
    event_t events[4];
} core_t;
typedef struct {
    core_t core;
    uint8_t uid[12];
    uint16_t total, offset;
    uint8_t fragment[512];
} frame_t;
_Static_assert(sizeof(core_t)==SRNOS_ROBOT_CORE_BYTES && offsetof(core_t,devices)==80 &&
               offsetof(core_t,domains)==272 && offsetof(core_t,events)==400 &&
               sizeof(frame_t)==SRNOS_ROBOT_FRAME_BYTES, "27HD v1 layout");

/* The app never owns a pointer into this storage. Keep the producer writes
 * small; assembly/CRC/network work is outside interrupt masking. */
static SRNOS_ITCM_BSS struct {
    const SRNOS_RobotProfile *profile;
    SRNOS_RobotDevice devices[SRNOS_ROBOT_DEVICE_MAX];
    uint32_t reported[SRNOS_ROBOT_DEVICE_MAX];
    domain_t domains[SRNOS_ROBOT_DOMAIN_MAX];
    event_t events[4];
    uint32_t event_sequence, sequence, crc, drops, last_ms;
    uint8_t uid[12], event_count, present;
    core_t published;
} health;
static SRNOS_DMA_NC_BUF_BSS frame_t packet;

static uint16_t read_robot(uint8_t kind, uint16_t cursor, uint16_t limit, uint8_t *data,
                           size_t cap, size_t *length, uint8_t *flags)
{
    const SRNOS_RobotProfile *p = health.profile;
    if (cap <= 8) return SRNOS_SIRIN_LINK_STATUS_INTERNAL_ERROR;
    uint16_t total = kind == 0x80 ? p->length : sizeof(core_t);
    if (!limit || cursor >= total) return SRNOS_SIRIN_LINK_STATUS_OUT_OF_RANGE;
    size_t n = total - cursor;
    if (n > limit) n = limit;
    if (n > cap - 8) n = cap - 8;
    uint32_t crc = health.crc;
    if (kind == 0x80) {
        memcpy(data + 8, p->json + cursor, n);
    } else {
        /* Live data must be read atomically in one response. */
        if (cursor || n != total) return SRNOS_SIRIN_LINK_STATUS_OUT_OF_RANGE;
        taskENTER_CRITICAL();
        const bool current = health.present && SRNOS_TimeMs() - health.last_ms <= 250u;
        if (current) memcpy(data + 8, &health.published, n);
        taskEXIT_CRITICAL();
        if (!current) return SRNOS_SIRIN_LINK_STATUS_NOT_FOUND;
        crc = SRNOS_ProtocolCRC32(data + 8, n);
    }
    SRNOS_Memory_MutableByteSpan out = SRNOS_Memory_MutableBytes(data, cap);
    SRNOS_Endian_StoreLE16(out, 0, total);
    SRNOS_Endian_StoreLE16(out, 2, cursor);
    SRNOS_Endian_StoreLE32(out, 4, crc);
    *length = n + 8;
    *flags = cursor + n < total;
    return SRNOS_SIRIN_LINK_STATUS_OK;
}

SRNOS_SirinLinkResult SRNOS_RobotRegister(SRNOS_SirinLinkRegistration *reg,
    const SRNOS_DiagConfig *catalog, const SRNOS_RobotProfile *p)
{
    if (health.profile || !p || !p->json || !p->length || p->length > SRNOS_ROBOT_PROFILE_MAX ||
        p->device_count > SRNOS_ROBOT_DEVICE_MAX || p->domain_count > SRNOS_ROBOT_DOMAIN_MAX ||
        !SRNOS_SystemUniqueId(health.uid)) return SRNOS_SIRIN_LINK_ERR_PARAM;
    SRNOS_SirinLinkResult result = SRNOS_DiagRegister(reg, catalog);
    if (result != SRNOS_SIRIN_LINK_OK) return result;
    health.profile = p;
    health.crc = SRNOS_ProtocolCRC32((const uint8_t *)p->json, p->length);
    SRNOS_DiagInstallRobotReader(read_robot);
    return result;
}

/* Caller holds a short task critical section. Types: state, inhibit, fault,
 * warning, device loss, device recovery, device fault. Count survives overflow. */
static void record(uint32_t ms, unsigned slot, uint8_t state, uint8_t phase, uint8_t kind,
                   uint32_t inhibit, uint32_t code)
{
    event_t *e = &health.events[health.event_sequence++ % 4u];
    *e = (event_t){ms, (uint8_t)slot, state, phase, kind, inhibit, code};
    if (health.event_count < 4) ++health.event_count;
}

void SRNOS_RobotReportDevice(unsigned slot, uint32_t now, const SRNOS_RobotDevice *d)
{
    if (!health.profile || !d || slot >= health.profile->device_count ||
        d->presence > SRNOS_ROBOT_DISABLED) return;
    taskENTER_CRITICAL();
    SRNOS_RobotDevice *old = &health.devices[slot];
    if (old->presence == SRNOS_ROBOT_ONLINE && d->presence == SRNOS_ROBOT_OFFLINE)
        record(now,slot,d->presence,0,5,0,d->code);
    if (old->presence == SRNOS_ROBOT_OFFLINE && d->presence == SRNOS_ROBOT_ONLINE)
        record(now,slot,d->presence,0,6,0,d->code);
    if ((d->flags & SRNOS_ROBOT_FAULT) &&
        (!(old->flags & SRNOS_ROBOT_FAULT) || old->code != d->code))
        record(now,slot,d->presence,0,7,0,d->code);
    *old = *d;
    health.reported[slot] = now;
    taskEXIT_CRITICAL();
}

void SRNOS_RobotReportDomain(unsigned slot, uint32_t now, const SRNOS_RobotDomain *d)
{
    if (!health.profile || !d || slot >= health.profile->domain_count) return;
    taskENTER_CRITICAL();
    domain_t *s = &health.domains[slot];
    const SRNOS_RobotDomain *old = &s->sample;
    uint8_t kind = 0;
    if (d->fault != old->fault) kind = 3;
    else if (d->warning != old->warning) kind = 4;
    else if (d->inhibit != old->inhibit) kind = 2;
    else if (old->state != d->state || old->phase != d->phase || old->known != d->known ||
             old->owner != d->owner) kind = 1;
    if (kind) record(now,slot,d->state,d->phase,kind,d->inhibit,kind == 4 ? d->warning : d->fault);
    s->ms = now;
    s->latched |= d->fault;
    s->sample = *d;
    taskEXIT_CRITICAL();
}

static void system_status(core_t *c)
{
    SRNOS_SystemMonitorSnapshot s;
    if (SRNOS_SystemMonitorGetSnapshot(&s)) {
        if ((s.flags & (SRNOS_MONITOR_CPU_VALID | SRNOS_MONITOR_STALE)) == SRNOS_MONITOR_CPU_VALID) {
            c->busy_ppm = s.busy_ppm;
            c->valid |= 1;
        }
        if (!(s.adc.quality & SRNOS_MONITOR_ADC_STALE)) {
            if (s.adc.valid_fields & SRNOS_MONITOR_VOLTAGE_VALID) {
                c->voltage_v = s.adc.voltage_v;
                c->valid |= 2;
            }
            if (s.adc.valid_fields & SRNOS_MONITOR_TEMPERATURE_VALID) {
                c->temperature_c = s.adc.temperature_c;
                c->valid |= 4;
            }
        }
    }
    SRNOS_KernelResources r;
    if (SRNOS_KernelGetResources(&r) == SRNOS_OK) {
        c->heap_free = r.kernel_free_bytes;
        c->heap_min = r.kernel_minimum_free_bytes;
        c->valid |= 8;
    }
    for (unsigned ch = 1; ch <= SRNOS_CAN_CONTROLLER_COUNT; ++ch) {
        SRNOS_CANControllerConfig cfg;
        if (!SRNOS_CANControllerGetConfig(ch,&cfg)) continue;
        if (cfg.mode == SRNOS_CAN_MODE_FD) {
            SRNOS_CANFDStats f;
            if (!SRNOS_CANFDGetStats(ch,&f)) continue;
            c->can_drops += f.rx_rejected + f.tx_expired + f.tx_queue_full;
        } else {
            SRNOS_CANRouterStats b;
            if (!SRNOS_CANRouterGetStats(ch,&b)) continue;
            c->can_drops += b.rx_dropped + b.tx_periodic_dropped + b.tx_oneshot_expired;
        }
        c->valid |= 16;
    }
    for (unsigned port = 1; port < SRNOS_SERIAL_PORT_COUNT; ++port) {
        SRNOS_SerialStats stats;
        if (SRNOS_SerialGetPortStats((SRNOS_SerialPortId)port, &stats) == SRNOS_SERIAL_OK) {
            c->uart_errors += stats.rx_overflow + stats.hardware_errors + stats.tx_errors;
            c->valid |= 32;
        }
    }
}

void SRNOS_RobotPublish(uint16_t source_port, const uint8_t peer[4])
{
    const SRNOS_RobotProfile *p = health.profile;
    if (!p) return;
    core_t *c = &packet.core;
    memset(c, 0, sizeof(*c));
    memcpy(c->magic, "27HD", 4);
    c->version = 1;
    c->size = sizeof(packet);
    c->sequence = health.sequence++;
    c->profile_crc = health.crc;
    c->boot = SRNOS_SystemBootId();
    c->device_count = p->device_count;
    c->domain_count = p->domain_count;
    c->udp_drops = health.drops;
    system_status(c);
    /* One bounded copy of the observations, independent of control frequency. */
    uint32_t reported[SRNOS_ROBOT_DEVICE_MAX];
    taskENTER_CRITICAL();
    c->ms = SRNOS_TimeMs();
    c->sampled_us = SRNOS_TimeUs();
    memcpy(reported,health.reported,sizeof(reported));
    memcpy(c->devices,health.devices,sizeof(c->devices));
    memcpy(c->domains,health.domains,sizeof(c->domains));
    c->event_sequence = health.event_sequence;
    c->event_count = health.event_count;
    memcpy(c->events,health.events,sizeof(c->events));
    taskEXIT_CRITICAL();
    for (unsigned i = 0; i < c->device_count; ++i) {
        SRNOS_RobotDevice *d = &c->devices[i];
        uint32_t age = c->ms - reported[i];
        if (age > 150u || !d->presence) *d = (SRNOS_RobotDevice){.age_ms=UINT32_MAX};
        else if (d->age_ms < UINT32_MAX - age) d->age_ms += age;
    }
    for (unsigned i = 0; i < c->domain_count; ++i) {
        domain_t *d = &c->domains[i];
        if (c->ms - d->ms > 150u) memset(&d->sample, 0, sizeof(d->sample));
    }
    taskENTER_CRITICAL();
    health.published = *c;
    health.last_ms = c->ms;
    health.present = 1;
    taskEXIT_CRITICAL();
    if (!source_port || !peer) return;
    memcpy(packet.uid,health.uid,sizeof(packet.uid));
    packet.total = p->length;
    const unsigned chunk = sizeof(packet.fragment);
    const unsigned count = (p->length + chunk - 1u) / chunk;
    /* Rotate starting fragment on each sweep to avoid aliasing decimated previews. */
    packet.offset = (uint16_t)(((c->sequence + c->sequence / count) % count) * chunk);
    size_t n = p->length - packet.offset;
    if (n > chunk) n = chunk;
    memcpy(packet.fragment, p->json + packet.offset, n);
    memset(packet.fragment+n,0,chunk-n);
    if (SRNOS_UDPSend(source_port, peer, SRNOS_ROBOT_PORT, &packet, sizeof(packet)) != SRNOS_NETWORK_OK)
        ++health.drops;
}
