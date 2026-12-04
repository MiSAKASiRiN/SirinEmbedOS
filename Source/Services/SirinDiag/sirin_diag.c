#include "SirinEmbedOS/Config.h"
#include "SirinEmbedOS/Services/SirinDiag.h"

#if SRNOS_NETWORK_EXTENDED_ENABLE
#include "SirinEmbedOS/Kernel/System.h"
#include "SirinEmbedOS/Services/Network.h"
#include "SirinEmbedOS/Services/SirinLink/Codec/Protocol.h"
#include "SirinEmbedOS/Services/SirinLink/Codec/COBS.h"
#include <string.h>

#define DIAG_REPLAY 8u
static const SRNOS_DiagConfig *catalog;
static uint16_t Read16(const void *p) {
    const uint8_t *b = p;
    return (uint16_t)(b[0] | b[1] << 8);
}
static uint32_t Read32(const void *p) {
    const uint8_t *b = p;
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}
static uint64_t Read64(const void *p) {
    return Read32(p) | (uint64_t)Read32((const uint8_t *)p + 4) << 32;
}
static void Write16(void *p, uint16_t n) {
    uint8_t *b = p;
    b[0] = n;
    b[1] = n >> 8;
}
static void Write32(void *p, uint32_t n) {
    uint8_t *b = p;
    for (unsigned i = 0; i < 4; i++)
        b[i] = n >> (i * 8);
}
static void Write64(void *p, uint64_t n) {
    uint8_t *b = p;
    for (unsigned i = 0; i < 8; i++)
        b[i] = n >> (i * 8);
}
enum {
    OK = 0,
    BAD_LENGTH = 0x101,
    BAD_KIND = 0x102,
    BAD_FLAGS = 0x103,
    BAD_SERVICE = 0x104,
    BAD_MESSAGE = 0x105,
    BUSY = 0x106,
    CONFLICT = 0x107,
    INVALID = 0x108,
    NOT_FOUND = 0x109,
    RANGE = 0x10B,
    PROFILE = 0x201,
    SESSION_REQUIRED = 0x202,
    DESCRIPTOR_CHANGED = 0x205,
    UDP_REQUIRED = 0x20A
};
typedef struct {
    uint16_t request_n, response_n, event_n;
    uint8_t request[496], response[500], event[64];
} Replay;
typedef struct {
    uint32_t connection, last_ms, first_ms;
    uint8_t peer[4], encoded[498];
    uint16_t used;
    bool discarding, opened;
    Replay replay[DIAG_REPLAY];
    unsigned replay_next;
} Client;
static Client clients[SRNOS_TCP_CONNECTION_LIMIT];
static Client *owner;

static uint64_t session;
static uint8_t token[16];
static uint32_t generation, datagram_sequence, status_sequences[SRNOS_DIAG_SOURCE_LIMIT + 1u];
static uint16_t udp_port, rates[SRNOS_DIAG_SIGNAL_LIMIT], watch_period;
static uint8_t watches[SRNOS_DIAG_WATCH_LIMIT], watch_count;
static uint64_t next_sample[SRNOS_DIAG_SIGNAL_LIMIT], next_status, next_change;
static uint32_t last_sample[SRNOS_DIAG_SIGNAL_LIMIT];
static bool has_sample[SRNOS_DIAG_SIGNAL_LIMIT];
static uint8_t last_health[SRNOS_DIAG_WATCH_LIMIT][8];
static uint64_t emitted;
static uint32_t entropy[8];
static unsigned entropy_n;
/* Owned by the single Diagnostic task; no buffers escape calls. */
static uint8_t wire[500], body[480], request[496], udp_wire[532];
static char json[SRNOS_DIAG_JSON_BYTES];
static Replay *recording;
static void clear_session(void) {
    owner = NULL;
    session = 0;
    udp_port = 0;
    watch_count = 0;
    memset(rates, 0, sizeof(rates));
    memset(has_sample, 0, sizeof(has_sample));
}
static bool send_wire(Client *c, const uint8_t *p, uint16_t n) {
    if (SRNOS_TCPWrite(c->connection, p, n) == n)
        return true;
    SRNOS_TCPClose(c->connection);
    if (c == owner)
        clear_session();
    return false;
}
static void send_frame(Client *c, uint8_t kind, uint8_t svc, uint8_t msg, uint32_t seq,
                       const void *p, size_t n, uint8_t flags) {
    size_t enc;
    if (SRNOS_ProtocolPack(kind, flags, svc, msg, seq, p, n, wire, sizeof(wire), &enc) != SRNOS_PROTOCOL_OK)
        return;
    if (recording && kind == 1) {
        recording->response_n = (uint16_t)enc;
        memcpy(recording->response, wire, enc);
    }
    if (recording && kind == 2 && svc == 0x30 && msg == 5 && enc <= sizeof(recording->event)) {
        recording->event_n = (uint16_t)enc;
        memcpy(recording->event, wire, enc);
    }
    (void)send_wire(c, wire, (uint16_t)enc);
}
static void response(Client *c, uint8_t svc, uint8_t msg, uint32_t seq, uint16_t error, size_t n,
                     uint8_t flags) {
    /* Callers write successful response body at body+2. */
    if (error) {
        n = svc == 0x30 ? 8 : 0;
        if (n)
            memset(body + 2, 0, n);
        flags = 0;
    }
    Write16(body, error);
    send_frame(c, 1, svc, msg, seq, body, n + 2, flags);
}
static void event(uint8_t msg, const void *p, size_t n) {
    if (owner)
        send_frame(owner, 2, 0x30, msg, 0, p, n, 0);
}
static void mutate(uint8_t svc, uint8_t msg, uint32_t seq, uint8_t reason) {
    uint8_t p[24] = {0};
    Write64(p, session);
    Write32(p + 8, generation);
    Write32(p + 12, generation + 1);
    Write32(p + 16, seq);
    p[20] = svc;
    p[21] = msg;
    p[22] = reason;
    ++generation;
    datagram_sequence = 0;
    memset(has_sample, 0, sizeof(has_sample));
    memset(next_sample, 0, sizeof(next_sample));
    event(5, p, sizeof(p));
}
/* Slot zero is the device aggregate. Project source IDs may be sparse. */
static int source_slot(uint32_t id) {
    if (!id) return 0;
    for (size_t i = 0; i < catalog->source_count; ++i)
        if (catalog->source_ids[i] == id) return (int)i + 1;
    return -1;
}
static void status_body(unsigned slot, uint8_t *out) {
    uint32_t id = slot ? catalog->source_ids[slot - 1] : 0;
    Write32(out, generation);
    uint8_t *record = out + 4;
    SRNOS_DiagStatus status = {.last_rx_us = UINT64_MAX, .last_valid_us = UINT64_MAX};
    if (slot) {
        catalog->status(id, &status);
    } else {
        status.health = 2; /* TCP session online. */
        status.selected_mode = 2;
        status.flags = 1;
        status.counter_valid_mask = 1u << 7;
        status.counters[7] = emitted;
    }
    Write32(record, id);
    Write32(record + 4, status_sequences[slot]++);
    Write64(record + 8, SRNOS_TimeUs());
    Write64(record + 16, status.last_rx_us);
    Write64(record + 24, status.last_valid_us);
    record[32] = status.health;
    record[33] = status.rx_activity;
    record[34] = status.decoder_state;
    record[35] = status.selected_mode;
    Write32(record + 36, status.flags);
    Write16(record + 40, status.last_error);
    Write16(record + 42, 0);
    Write32(record + 44, status.queue_depth_bytes);
    Write32(record + 48, status.stream_generation);
    Write32(record + 52, status.counter_valid_mask & 0x1ffu);
    for (unsigned i = 0; i < 9; ++i)
        Write64(record + 56 + 8*i, (status.counter_valid_mask & (1u << i)) ? status.counters[i] : 0);
}
static unsigned object_count(uint8_t kind) {
    if (kind == 0) return 1;
    if (kind == 1) return catalog->source_count;
    if (kind == 2) return catalog->signal_count;
    return 0;
}
static uint32_t object_id(uint8_t kind, size_t index) {
    if (kind == 1) return catalog->source_ids[index];
    if (kind == 2) return catalog->signals[index].object_id;
    return 0;
}
static bool has_object(uint8_t kind, uint32_t id) {
    for (unsigned i = 0; i < object_count(kind); ++i)
        if (object_id(kind, i) == id) return true;
    return false;
}
static void handle(Client *c, const uint8_t *r, size_t raw_n) {
    uint8_t svc = r[4], msg = r[5];
    uint32_t seq = Read32(r + 8);
    const uint8_t *p = r + 12;
    size_t n = raw_n - 16;
    uint8_t *b = body + 2;
    uint16_t err = OK;
    size_t count = 0;
    uint8_t flags = 0;
    if (r[2] != 0) {
        err = BAD_KIND;
        goto done;
    }
    if (r[3]) {
        err = BAD_FLAGS;
        goto done;
    }
    if (svc == 0 && msg == 1) {
        if (n) {
            err = BAD_LENGTH;
            goto done;
        }
        b[0] = 2;
        b[1] = 3;
        Write16(b + 2, 480);
        Write32(b + 4, 0x3F);
        b[8] = 8;
        b[9] = 8;
        Write16(b + 10, 0xF);
        count = 12;
        goto done;
    }
    if (svc == 0 && msg == 4) {
        if (n > sizeof(body) - 2) err = BAD_LENGTH;
        else { memcpy(b, p, n); count = n; }
        goto done;
    }
    if (svc == 0x30 && msg == 1) {
        if (n != 12) {
            err = BAD_LENGTH;
            goto done;
        }
        if (owner || c->opened) {
            err = BUSY;
            goto done;
        }
        if (Read16(p) > 1 || Read16(p + 2) < 1) {
            err = PROFILE;
            goto done;
        }
        if (entropy_n < 6) {
            err = BUSY;
            goto done;
        }
        session = (uint64_t)entropy[--entropy_n] << 32;
        session |= entropy[--entropy_n];
        if (!session) {
            err = BUSY;
            goto done;
        }
        for (unsigned i = 0; i < 4; i++)
            Write32(token + i * 4, entropy[--entropy_n]);
        owner = c;
        c->opened = true;
        generation = 1;
        udp_port = 0;
        datagram_sequence = 0;
        emitted = 0;
        memset(status_sequences, 0, sizeof(status_sequences));
        memset(b, 0, 80);
        Write16(b, 1);
        b[2] = 1;
        Write64(b + 4, session);
        Write64(b + 12, SRNOS_SystemBootId());
        memcpy(b + 20, token, 16);
        Write16(b + 36, catalog->udp_port);
        Write32(b + 40, generation);
        Write32(b + 44, catalog->descriptor_revision);
        Write32(b + 48, catalog->catalog_hash);
        Write32(b + 52, 1);
        Write16(b + 56, 480);
        Write16(b + 58, 532);
        Write32(b + 60, 10000);
        Write64(b + 64, SRNOS_TimeUs());
        memcpy(b + 72, p + 4, 8);
        count = 80;
        goto done;
    }
    if (!c->opened || c != owner) {
        err = SESSION_REQUIRED;
        goto done;
    }
    if (svc == 0x30) {
        switch (msg) {
        case 2:
            if (n != 8) {
                err = BAD_LENGTH;
                break;
            }
            memcpy(b, p, 8);
            Write64(b + 8, SRNOS_TimeUs());
            Write64(b + 16, SRNOS_TimeUs());
            Write32(b + 24, generation);
            count = 28;
            break;
        case 3:
            if (n) {
                err = BAD_LENGTH;
                break;
            }
            response(c, svc, msg, seq, OK, 0, 0);
            clear_session();
            SRNOS_TCPClose(c->connection);
            return;
        case 0x10: {
            if (n != 8) {
                err = BAD_LENGTH;
                break;
            }
            if (Read32(p) != catalog->descriptor_revision) {
                err = DESCRIPTOR_CHANGED;
                break;
            }
            uint16_t cursor = Read16(p + 4);
            uint8_t limit = p[6], filter = p[7];
            if (!limit || limit > 93 || (filter > 3 && filter != 255)) {
                err = INVALID;
                break;
            }
            unsigned total = 0;
            for (uint8_t k = 0; k <= 2; ++k)
                if (filter == 255 || filter == k) total += object_count(k);
            if (cursor > total) {
                err = INVALID;
                break;
            }
            unsigned take = total - cursor;
            if (take > limit)
                take = limit;
            flags = cursor + take < total;
            Write32(b, catalog->descriptor_revision);
            Write16(b + 4, total);
            Write16(b + 6, flags ? cursor + take : 0xFFFF);
            b[8] = take;
            unsigned skip = cursor, written = 0;
            for (uint8_t k = 0; k <= 2 && written < take; ++k) {
                if (filter != 255 && filter != k) continue;
                unsigned length = object_count(k);
                if (skip >= length) { skip -= length; continue; }
                for (unsigned i = skip; i < length && written < take; ++i, ++written) {
                    b[9 + written * 5] = k;
                    Write32(b + 10 + written * 5, object_id(k, i));
                }
                skip = 0;
            }
            count = 9 + take * 5;
            break;
        }
        case 0x11: {
            if (n != 15) {
                err = BAD_LENGTH;
                break;
            }
            if (Read32(p) != catalog->descriptor_revision) {
                err = DESCRIPTOR_CHANGED;
                break;
            }
            uint8_t kind = p[4];
            uint32_t id = Read32(p + 5), offset = Read32(p + 9);
            uint16_t limit = Read16(p + 13);
            size_t total = has_object(kind, id) ? catalog->describe(kind, id, json, sizeof(json)) : 0;
            if (!total || total > sizeof(json)) {
                err = NOT_FOUND;
                break;
            }
            if (!limit || limit > 455 || offset >= total) {
                err = INVALID;
                break;
            }
            size_t take = total - offset;
            if (take > limit)
                take = limit;
            Write32(b, catalog->descriptor_revision);
            b[4] = kind;
            Write32(b + 5, id);
            Write32(b + 9, total);
            Write32(b + 13, offset);
            Write16(b + 17, take);
            Write32(b + 19, SRNOS_ProtocolCRC32((const uint8_t *)json, total));
            memcpy(b + 23, json + offset, take);
            count = 23 + take;
            flags = offset + take < total;
            break;
        }
        case 0x20: {
            if (n != 4) {
                err = BAD_LENGTH;
                break;
            }
            int slot = source_slot(Read32(p));
            if (slot < 0) {
                err = NOT_FOUND;
                break;
            }
            status_body((unsigned)slot, b);
            count = 132;
            break;
        }
        case 0x21: {
            if (n < 4) {
                err = BAD_LENGTH;
                break;
            }
            unsigned period = Read16(p), num = Read16(p + 2);
            if (num > SRNOS_DIAG_WATCH_LIMIT || n != 4 + num * 4) {
                err = BAD_LENGTH;
                break;
            }
            if (num ? (period < 1000 || period > 10000) : period != 0) {
                err = INVALID;
                break;
            }
            uint8_t slots[SRNOS_DIAG_WATCH_LIMIT];
            for (unsigned i = 0; i < num; i++) {
                uint32_t id = Read32(p + 4 + i * 4);
                int slot = source_slot(id);
                if (slot < 0) {
                    err = NOT_FOUND;
                    break;
                }
                if (memchr(slots, slot, i)) {
                    err = INVALID;
                    break;
                }
                slots[i] = (uint8_t)slot;
            }
            if (err)
                break;
            memcpy(watches, slots, num);
            watch_count = num;
            watch_period = period;
            next_status = 0;
            next_change = 0;
            memset(last_health, 255, sizeof(last_health));
            memcpy(b, p, 4);
            count = 4;
            break;
        }
        default:
            err = BAD_MESSAGE;
            break;
        }
    } else if (svc == 4) {
        if (msg == 0x10) {
            if (n != 3) {
                err = BAD_LENGTH;
                goto done;
            }
            unsigned cursor = Read16(p), limit = p[2];
            if (!limit || cursor > catalog->signal_count) {
                err = INVALID;
                goto done;
            }
            Write32(b, catalog->catalog_hash);
            Write16(b + 4, catalog->signal_count);
            count = 9;
            unsigned num = 0;
            for (; cursor < catalog->signal_count && num < limit; cursor++) {
                const SRNOS_DiagSignal *s = &catalog->signals[cursor];
                unsigned names = strlen(s->name), units = strlen(s->unit),
                         size = 11 + names + units;
                if (count + size > 478)
                    break;
                uint8_t *d = b + count;
                Write16(d, cursor);
                d[2] = s->type;
                d[3] = s->type == SRNOS_TELEMETRY_BOOL ? 1 : 4;
                Write16(d + 4, s->max_hz);
                Write16(d + 6, rates[cursor]);
                d[8] = rates[cursor] ? 2 : 0;
                d[9] = names;
                d[10] = units;
                memcpy(d + 11, s->name, names);
                memcpy(d + 11 + names, s->unit, units);
                count += size;
                num++;
            }
            flags = cursor < catalog->signal_count;
            Write16(b + 6, flags ? cursor : 0xFFFF);
            b[8] = num;
        } else if (msg == 0x11 || msg == 0x13 || msg == 0x14) {
            if (n < 4) {
                err = BAD_LENGTH;
                goto done;
            }
            if (Read32(p) != catalog->catalog_hash) {
                err = CONFLICT;
                goto done;
            }
            if (!udp_port) {
                err = CONFLICT;
                goto done;
            }
            uint16_t desired[SRNOS_DIAG_SIGNAL_LIMIT];
            memcpy(desired, rates, sizeof(desired));
            if (msg == 0x14) {
                if (n != 4) {
                    err = BAD_LENGTH;
                    goto done;
                }
                memset(desired, 0, sizeof(desired));
            } else {
                if (n < 5 || !p[4] || p[4] > catalog->signal_count ||
                    n != 5 + p[4] * (msg == 0x11 ? 4u : 2u)) {
                    err = BAD_LENGTH;
                    goto done;
                }
                uint32_t seen = 0;
                for (unsigned i = 0; i < p[4]; i++) {
                    unsigned at = 5 + i * (msg == 0x11 ? 4 : 2), index = Read16(p + at);
                    if (index >= catalog->signal_count) {
                        err = NOT_FOUND;
                        break;
                    }
                    if (seen & (1u << index)) {
                        err = INVALID;
                        break;
                    }
                    seen |= 1u << index;
                    if (msg == 0x11) {
                        unsigned hz = Read16(p + at + 2);
                        if (hz < 5 || hz % 5 || hz > catalog->signals[index].max_hz) {
                            err = RANGE;
                            break;
                        }
                        desired[index] = hz;
                    } else {
                        if (!desired[index]) {
                            err = NOT_FOUND;
                            break;
                        }
                        desired[index] = 0;
                    }
                }
                if (err)
                    goto done;
            }
            unsigned active = 0, total = 0;
            for (unsigned i = 0; i < catalog->signal_count; i++)
                if (desired[i]) {
                    active++;
                    total += desired[i];
                }
            if (active > SRNOS_DIAG_ACTIVE_LIMIT || total > SRNOS_DIAG_RATE_LIMIT_HZ) {
                err = RANGE;
                goto done;
            }
            if (generation == UINT32_MAX) {
                SRNOS_TCPClose(c->connection);
                clear_session();
                return;
            }
            memcpy(rates, desired, sizeof(rates));
            mutate(svc, msg, seq, 1);
            Write32(b, catalog->catalog_hash);
            b[4] = active;
            Write16(b + 5, total);
            count = 7;
        } else
            err = BAD_MESSAGE;
    } else
        err = BAD_SERVICE;
done:
    response(c, svc, msg, seq, err, count, flags);
}
static bool valid_frame(const uint8_t *b, size_t n) {
    return n >= 16 && n <= SRNOS_PROTOCOL_MAX_RAW_LEN && b[0] == SRNOS_PROTOCOL_MAGIC &&
           b[1] == SRNOS_PROTOCOL_VERSION && Read16(b + 6) == n - 16 &&
           Read32(b + n - 4) == SRNOS_ProtocolCRC32(b, n - 4);
}
static void dispatch(Client *c, size_t n) {
    if (!valid_frame(request, n))
        return;
    c->last_ms = SRNOS_TimeMs();
    for (unsigned i = 0; i < DIAG_REPLAY; i++) {
        Replay *cache = &c->replay[i];
        if (!cache->request_n)
            continue;
        if (request[4] == cache->request[4] && request[5] == cache->request[5] &&
            Read32(request + 8) == Read32(cache->request + 8)) {
            if (n != cache->request_n || memcmp(request, cache->request, n))
                response(c, request[4], request[5], Read32(request + 8), CONFLICT, 0, 0);
            else {
                if (cache->event_n)
                    (void)send_wire(c, cache->event, cache->event_n);
                if (cache->response_n)
                    (void)send_wire(c, cache->response, cache->response_n);
            }
            return;
        }
    }
    Replay *cache = &c->replay[c->replay_next++ % DIAG_REPLAY];
    memset(cache, 0, sizeof(*cache));
    memcpy(cache->request, request, n);
    cache->request_n = n;
    recording = cache;
    handle(c, request, n);
    recording = NULL;
}
static void receive_probe(void) {
    SRNOS_UDPDatagram d;
    if (SRNOS_UDPReceive(catalog->udp_port, &d) != SRNOS_NETWORK_OK || !owner)
        return;
    const uint8_t *p = d.data;
    if (d.length != 68 || memcmp(p, "SDG1\1\1\x20\0", 8) || Read64(p + 8) != session ||
        Read32(p + 16) != generation || Read16(p + 24) != 32 || Read16(p + 26) || Read32(p + 28) ||
        Read32(p + 64) != SRNOS_ProtocolCRC32(p, 64) || !valid_frame(p + 32, 32) || p[34] != 2 || p[35] ||
        p[36] != 0x30 || p[37] != 6 || Read32(p + 40) != Read32(p + 20) ||
        memcmp(p + 44, token, 16) || memcmp(d.source_address, owner->peer, 4) ||
        (udp_port && udp_port != d.source_port))
        return;
    udp_port = d.source_port;
    uint8_t answer[8] = {0};
    Write32(answer, generation);
    Write16(answer + 4, udp_port);
    event(4, answer, sizeof(answer));
}
static void send_samples(void) {
    if (!owner || !udp_port)
        return;
    if (datagram_sequence == UINT32_MAX) {
        SRNOS_TCPClose(owner->connection);
        clear_session();
        return;
    }
    uint64_t now = SRNOS_TimeUs();
    memset(body, 0, 16);
    Write32(body, catalog->catalog_hash);
    unsigned n = 16, count = 0;
    uint8_t indexes[SRNOS_DIAG_ACTIVE_LIMIT];
    uint32_t sequences[SRNOS_DIAG_ACTIVE_LIMIT];
    for (unsigned i = 0; i < catalog->signal_count && count < SRNOS_DIAG_ACTIVE_LIMIT; i++) {
        if (!rates[i] || now < next_sample[i])
            continue;
        next_sample[i] = now + 1000000u / rates[i];
        SRNOS_DiagSample sample;
        if (!catalog->sample(i, &sample)) continue;
        if (!sample.sample_time_us || (has_sample[i] && last_sample[i] == sample.sequence))
            continue;
        uint8_t *d = body + n;
        Write16(d, i);
        d[2] = catalog->signals[i].type;
        uint64_t observed = SRNOS_TimeUs();
        d[3] = sample.valid && observed >= sample.sample_time_us &&
               observed - sample.sample_time_us <= catalog->signals[i].stale_us;
        Write32(d + 4, sample.sequence);
        Write64(d + 8, sample.sample_time_us);
        if (catalog->signals[i].type == SRNOS_TELEMETRY_BOOL) {
            d[16] = sample.value_bits != 0;
            n += 17;
        } else {
            Write32(d + 16, sample.value_bits);
            n += 20;
        }
        sequences[count] = sample.sequence;
        indexes[count++] = i;
    }
    if (!count)
        return;
    Write64(body + 4, SRNOS_TimeUs());
    body[12] = count;
    size_t inner;
    if (SRNOS_ProtocolPackRaw(2, 0, 4, 0x12, datagram_sequence, body, n, udp_wire + 32,
                              sizeof(udp_wire) - 36, &inner) != SRNOS_PROTOCOL_OK) return;
    memset(udp_wire, 0, 32);
    memcpy(udp_wire, "SDG1", 4);
    udp_wire[4] = 1;
    Write16(udp_wire + 6, 32);
    Write64(udp_wire + 8, session);
    Write32(udp_wire + 16, generation);
    Write32(udp_wire + 20, datagram_sequence++);
    Write16(udp_wire + 24, inner);
    Write32(udp_wire + 32 + inner, SRNOS_ProtocolCRC32(udp_wire, 32 + inner));
    if (emitted != UINT64_MAX)
        ++emitted; /* Protocol counter is attempts, including local queue rejection. */
    if (SRNOS_UDPSend(catalog->udp_port, owner->peer, udp_port, udp_wire, 36 + inner) == SRNOS_NETWORK_OK) {
        for (unsigned j = 0; j < count; j++) {
            unsigned i = indexes[j];
            has_sample[i] = true;
            last_sample[i] = sequences[j];
        }
    }
}
static void send_status(void) {
    if (!owner || !watch_count)
        return;
    uint64_t now = SRNOS_TimeUs();
    if (now < next_change && now < next_status)
        return;
    bool periodic = now >= next_status;
    next_change = now + 100000;
    if (periodic)
        next_status = now + (uint64_t)watch_period * 1000;
    for (unsigned i = 0; i < watch_count && owner; i++) {
        unsigned id = watches[i];
        status_body(id, body);
        bool changed = memcmp(last_health[i], body + 4 + 32, 8) != 0;
        if (periodic || changed) {
            memcpy(last_health[i], body + 4 + 32, 8);
            event(0x22, body, 132);
        }
    }
}
bool SRNOS_DiagInitialize(const SRNOS_DiagConfig *c) {
    if (catalog || !c || !c->descriptor_revision || !c->udp_port || !c->describe ||
        c->source_count > SRNOS_DIAG_SOURCE_LIMIT || c->signal_count > SRNOS_DIAG_SIGNAL_LIMIT ||
        (c->source_count && (!c->source_ids || !c->status)) || (c->signal_count && (!c->signals || !c->sample)))
        return false;
    const SRNOS_SystemConfig *system = SRNOS_SystemGetConfig();
    if (!system || !system->network.enabled || !system->network.tcp_port) return false;
    bool listening = false;
    for (unsigned i = 0; i < system->network.udp_port_count; ++i)
        if (system->network.udp_ports[i] == c->udp_port) listening = true;
    if (!listening) return false;
    for (size_t i = 0; i < c->source_count; ++i)
        if (!c->source_ids[i] || (i && c->source_ids[i-1] >= c->source_ids[i])) return false;
    for (size_t i = 0; i < c->signal_count; ++i) {
        const SRNOS_DiagSignal *s = &c->signals[i];
        if (!s->object_id || (i && c->signals[i-1].object_id >= s->object_id) ||
            !s->name || !*s->name || strlen(s->name) > 63 || !s->unit || strlen(s->unit) > 15 ||
            s->type < SRNOS_TELEMETRY_FLOAT32 || s->type > SRNOS_TELEMETRY_BOOL ||
            s->max_hz < 5 || s->max_hz > 1000 || s->max_hz % 5) return false;
    }
    catalog = c;
    return true;
}
void SRNOS_DiagStep(void) {
    if (!catalog)
        return;
    uint32_t random;
    if (entropy_n < 8 && SRNOS_SystemRandomWord(&random))
        entropy[entropy_n++] = random;
    for (unsigned i = 0; i < SRNOS_TCP_CONNECTION_LIMIT; i++) {
        SRNOS_TCPStatus s;
        if (!SRNOS_TCPGetStatus(i, &s))
            continue;
        Client *c = &clients[i];
        if (c->connection != s.connection) {
            if (c == owner)
                clear_session();
            memset(c, 0, sizeof(*c));
            c->connection = s.connection;
            c->first_ms = c->last_ms = SRNOS_TimeMs();
            memcpy(c->peer, s.peer_address, 4);
        }
        if (!c->connection)
            continue;
        if ((uint32_t)(SRNOS_TimeMs() - (c->opened ? c->last_ms : c->first_ms)) >
            (c->opened ? 10000u : 5000u)) {
            if (c == owner)
                clear_session();
            SRNOS_TCPClose(c->connection);
            continue;
        }
        /* Bound work per step; TCP flow control retains unread bytes. */
        for (unsigned consumed = 0, frames = 0; consumed < 512 && frames < 4; consumed++) {
            uint8_t byte;
            if (!SRNOS_TCPRead(c->connection, &byte, 1))
                break;
            if (!byte) {
                if (c->used && !c->discarding) {
                    size_t n;
                    if (SRNOS_COBSDecode(c->encoded, c->used, request, sizeof(request), &n) == SRNOS_COBS_OK)
                        dispatch(c, n);
                    frames++;
                }
                c->used = 0;
                c->discarding = false;
            } else if (!c->discarding) {
                if (c->used == sizeof(c->encoded)) {
                    c->discarding = true;
                    c->used = 0;
                } else
                    c->encoded[c->used++] = byte;
            }
        }
    }
    receive_probe();
    send_status();
    send_samples();
}

#else
bool SRNOS_DiagInitialize(const SRNOS_DiagConfig *config) {
    (void)config;
    return false;
}
void SRNOS_DiagStep(void) {}
#endif
