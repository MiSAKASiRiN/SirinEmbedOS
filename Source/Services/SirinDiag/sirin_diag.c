#include "SirinEmbedOS/Services/SirinDiag.h"
#include "SirinEmbedOS/Core/C/Endian.h"
#include "Services/Telemetry/telemetry_internal.h"
#include "SirinEmbedOS/Kernel/Thread.h"
#include "diag_internal.h"
#include <string.h>

enum {
    SRNOS_DIAG_SERVICE = 0x30,
    SRNOS_DIAG_INFO = 1,
    SRNOS_DIAG_LIST = 0x10,
    SRNOS_DIAG_READ = 0x11,
    SRNOS_DIAG_STATUS = 0x20,
    SRNOS_DIAG_WATCH = 0x21,
    SRNOS_DIAG_UPDATE = 0x22,
    SRNOS_DIAG_STATUS_BYTES = 128,
    SRNOS_DIAG_WATCH_LIMIT = 3
};
static const SRNOS_DiagConfig *catalog;
static uint32_t watched[SRNOS_DIAG_WATCH_LIMIT], next_update, sequence;
static uint16_t watch_period;
static unsigned watch_count;
static SRNOS_DiagRobotReader robot_reader;
void SRNOS_DiagInstallRobotReader(SRNOS_DiagRobotReader reader)
{
    robot_reader = reader;
}

static const SRNOS_DiagObject *SRNOS_DiagFindObject(uint8_t kind, uint32_t id)
{
    for (size_t i = 0; i < catalog->count; ++i) {
        const SRNOS_DiagObject *object = &catalog->objects[i];
        if (object->kind == kind && object->id == id) {
            return object;
        }
    }
    return NULL;
}
static void SRNOS_DiagEncodeStatus(uint32_t id, SRNOS_Memory_MutableByteSpan out)
{
    SRNOS_DiagStatus status = {.last_rx_us = UINT64_MAX, .last_valid_us = UINT64_MAX};
    catalog->status(id, &status);
    SRNOS_Endian_StoreLE32(out, 0, id);
    SRNOS_Endian_StoreLE32(out, 4, sequence++);
    SRNOS_Endian_StoreLE64(out, 8, SRNOS_TimeUs());
    SRNOS_Endian_StoreLE64(out, 16, status.last_rx_us);
    SRNOS_Endian_StoreLE64(out, 24, status.last_valid_us);
    out.data[32] = status.health;
    out.data[33] = status.rx_activity;
    out.data[34] = status.decoder_state;
    out.data[35] = status.selected_mode;
    SRNOS_Endian_StoreLE32(out, 36, status.flags);
    SRNOS_Endian_StoreLE16(out, 40, status.last_error);
    SRNOS_Endian_StoreLE16(out, 42, 0);
    SRNOS_Endian_StoreLE32(out, 44, status.queue_depth_bytes);
    SRNOS_Endian_StoreLE32(out, 48, status.stream_generation);
    SRNOS_Endian_StoreLE32(out, 52, status.counter_valid_mask & 0x1ffu);
    for (unsigned i = 0; i < 9; ++i) {
        SRNOS_Endian_StoreLE64(out, 56 + 8 * i,
                               (status.counter_valid_mask & (1u << i)) ? status.counters[i] : 0);
    }
}
static uint16_t SRNOS_DiagHandleRequest(void *user, const SRNOS_ProtocolView *r, uint8_t *data,
                                        size_t cap, size_t *length, uint8_t *flags)
{
    (void)user;
    const SRNOS_Memory_ByteSpan in = SRNOS_Memory_Bytes(r->payload, r->payload_len);
    SRNOS_Memory_MutableByteSpan out = SRNOS_Memory_MutableBytes(data, cap);
    uint16_t cursor, limit;
    uint32_t id, revision;
    *length = 0;
    *flags = 0;
    switch (r->header.message) {
    case SRNOS_DIAG_INFO:
        if (in.size) {
            return SRNOS_SIRIN_LINK_STATUS_BAD_LENGTH;
        }
        if (cap < 7) {
            return SRNOS_SIRIN_LINK_STATUS_INTERNAL_ERROR;
        }
        SRNOS_Endian_StoreLE32(out, 0, catalog->revision);
        SRNOS_Endian_StoreLE16(out, 4, catalog->count);
        data[6] = catalog->status != NULL;
        *length = 7;
        break;
    case SRNOS_DIAG_LIST: {
        if (in.size != 3) {
            return SRNOS_SIRIN_LINK_STATUS_BAD_LENGTH;
        }
        SRNOS_Endian_LoadLE16(in, 0, &cursor);
        if (cursor > catalog->count || !in.data[2]) {
            return SRNOS_SIRIN_LINK_STATUS_INVALID_ARGUMENT;
        }
        if (cap < 10) {
            return SRNOS_SIRIN_LINK_STATUS_INTERNAL_ERROR;
        }
        unsigned count = 0;
        while (cursor < catalog->count && count < in.data[2] && 3 + 7 * (count + 1) <= cap) {
            const SRNOS_DiagObject *o = &catalog->objects[cursor++];
            size_t pos = 3 + 7 * count++;
            data[pos] = o->kind;
            SRNOS_Endian_StoreLE32(out, pos + 1, o->id);
            SRNOS_Endian_StoreLE16(out, pos + 5,
                                   o->kind == SRNOS_DIAG_SIGNAL ? o->signal
                                                                : SRNOS_TELEMETRY_INVALID_HANDLE);
        }
        *flags = cursor < catalog->count;
        SRNOS_Endian_StoreLE16(out, 0, *flags ? cursor : UINT16_MAX);
        data[2] = count;
        *length = 3 + 7 * count;
        break;
    }
    case SRNOS_DIAG_READ: {
        if (in.size != 13) {
            return SRNOS_SIRIN_LINK_STATUS_BAD_LENGTH;
        }
        SRNOS_Endian_LoadLE32(in, 0, &revision);
        if (revision != catalog->revision) {
            return SRNOS_SIRIN_LINK_STATUS_CONFLICT;
        }
        SRNOS_Endian_LoadLE32(in, 5, &id);
        if (robot_reader && !id && (in.data[4] == 0x80 || in.data[4] == 0x81)) {
            SRNOS_Endian_LoadLE16(in, 9, &cursor);
            SRNOS_Endian_LoadLE16(in, 11, &limit);
            return robot_reader(in.data[4], cursor, limit, data, cap, length, flags);
        }
        const SRNOS_DiagObject *o = SRNOS_DiagFindObject(in.data[4], id);
        if (!o) {
            return SRNOS_SIRIN_LINK_STATUS_NOT_FOUND;
        }
        SRNOS_Endian_LoadLE16(in, 9, &cursor);
        SRNOS_Endian_LoadLE16(in, 11, &limit);
        if (!limit || cursor >= o->length) {
            return SRNOS_SIRIN_LINK_STATUS_OUT_OF_RANGE;
        }
        if (cap <= 8) {
            return SRNOS_SIRIN_LINK_STATUS_INTERNAL_ERROR;
        }
        size_t n = o->length - cursor;
        if (n > limit) {
            n = limit;
        }
        if (n > cap - 8) {
            n = cap - 8;
        }
        SRNOS_Endian_StoreLE16(out, 0, o->length);
        SRNOS_Endian_StoreLE16(out, 2, cursor);
        SRNOS_Endian_StoreLE32(out, 4, SRNOS_ProtocolCRC32((const uint8_t *)o->json, o->length));
        memcpy(data + 8, o->json + cursor, n);
        *length = 8 + n;
        *flags = cursor + n < o->length;
        break;
    }
    case SRNOS_DIAG_STATUS:
        if (in.size != 4) {
            return SRNOS_SIRIN_LINK_STATUS_BAD_LENGTH;
        }
        SRNOS_Endian_LoadLE32(in, 0, &id);
        if (!catalog->status || !SRNOS_DiagFindObject(SRNOS_DIAG_SOURCE, id)) {
            return SRNOS_SIRIN_LINK_STATUS_NOT_FOUND;
        }
        if (cap < SRNOS_DIAG_STATUS_BYTES) {
            return SRNOS_SIRIN_LINK_STATUS_INTERNAL_ERROR;
        }
        SRNOS_DiagEncodeStatus(id, out);
        *length = SRNOS_DIAG_STATUS_BYTES;
        break;
    case SRNOS_DIAG_WATCH: {
        if (in.size < 3 || in.data[2] > SRNOS_DIAG_WATCH_LIMIT || in.size != 3u + 4u * in.data[2]) {
            return SRNOS_SIRIN_LINK_STATUS_BAD_LENGTH;
        }
        SRNOS_Endian_LoadLE16(in, 0, &limit);
        unsigned count = in.data[2];
        if (!catalog->status || (count ? (limit < 1000 || limit > 10000) : limit != 0)) {
            return SRNOS_SIRIN_LINK_STATUS_INVALID_ARGUMENT;
        }
        uint32_t ids[SRNOS_DIAG_WATCH_LIMIT];
        for (unsigned i = 0; i < count; ++i) {
            SRNOS_Endian_LoadLE32(in, 3 + 4 * i, &ids[i]);
            if (!SRNOS_DiagFindObject(SRNOS_DIAG_SOURCE, ids[i])) {
                return SRNOS_SIRIN_LINK_STATUS_NOT_FOUND;
            }
            for (unsigned j = 0; j < i; ++j) {
                if (ids[j] == ids[i]) {
                    return SRNOS_SIRIN_LINK_STATUS_INVALID_ARGUMENT;
                }
            }
        }
        memcpy(watched, ids, count * sizeof(ids[0]));
        watch_count = count;
        watch_period = limit;
        next_update = SRNOS_TimeMs();
        break;
    }
    default:
        return SRNOS_SIRIN_LINK_STATUS_UNSUPPORTED_MESSAGE;
    }
    return SRNOS_SIRIN_LINK_STATUS_OK;
}
void SRNOS_DiagResetSession(void)
{
    watch_count = 0;
    sequence = 0;
}
void SRNOS_DiagPoll(uint32_t now_ms)
{
    if (!watch_count || (int32_t)(now_ms - next_update) < 0) {
        return;
    }
    next_update = now_ms + watch_period;
    for (unsigned i = 0; i < watch_count; ++i) {
        uint8_t record[SRNOS_DIAG_STATUS_BYTES];
        SRNOS_DiagEncodeStatus(watched[i], SRNOS_Memory_MutableBytes(record, sizeof(record)));
        (void)SRNOS_SirinLinkPublishEvent(SRNOS_DIAG_SERVICE, SRNOS_DIAG_UPDATE, i, sequence - 1,
                                          record, sizeof(record));
    }
}
SRNOS_SirinLinkResult SRNOS_DiagRegister(SRNOS_SirinLinkRegistration *reg,
                                         const SRNOS_DiagConfig *c)
{
    if (catalog || !reg || !c || !c->revision || !c->objects || !c->count ||
        c->count > SRNOS_DIAG_OBJECT_LIMIT) {
        return SRNOS_SIRIN_LINK_ERR_PARAM;
    }
    for (size_t i = 0; i < c->count; ++i) {
        const SRNOS_DiagObject *o = &c->objects[i];
        if (!o->json || !o->length || o->length > SRNOS_DIAG_JSON_BYTES ||
            (unsigned)o->kind > SRNOS_DIAG_SIGNAL ||
            (o->kind == SRNOS_DIAG_DEVICE ? o->id != 0 : !o->id) ||
            (o->kind == SRNOS_DIAG_SIGNAL && o->signal >= SRNOS_TelemetryCount())) {
            return SRNOS_SIRIN_LINK_ERR_PARAM;
        }
        if (i && (o->kind < c->objects[i - 1].kind ||
                  (o->kind == c->objects[i - 1].kind && o->id <= c->objects[i - 1].id))) {
            return SRNOS_SIRIN_LINK_ERR_PARAM;
        }
    }
    const uint8_t messages[] = {SRNOS_DIAG_INFO, SRNOS_DIAG_LIST, SRNOS_DIAG_READ,
                                SRNOS_DIAG_STATUS, SRNOS_DIAG_WATCH};
    const size_t handlers = c->status ? sizeof(messages) : 3;
    for (size_t i = 0; i < handlers; ++i) {
        SRNOS_SirinLinkResult r = SRNOS_SirinLinkRegisterHandler(
            reg, SRNOS_DIAG_SERVICE, messages[i],
            SRNOS_SIRIN_LINK_KIND_MASK(SRNOS_PROTOCOL_KIND_REQUEST), SRNOS_SIRIN_LINK_QOS_RELIABLE,
            SRNOS_DiagHandleRequest, NULL);
        if (r != SRNOS_SIRIN_LINK_OK) {
            return r;
        }
    }
    if (c->status) {
        SRNOS_SirinLinkResult r = SRNOS_SirinLinkRegisterTxTopic(
            reg, SRNOS_DIAG_SERVICE, SRNOS_DIAG_UPDATE, SRNOS_SIRIN_LINK_QOS_RELIABLE);
        if (r != SRNOS_SIRIN_LINK_OK) {
            return r;
        }
    }
    catalog = c;
    return SRNOS_SIRIN_LINK_OK;
}
