#include "SirinEmbedOS/Config.h"
#if SRNOS_NETWORK_EXTENDED_ENABLE
#include "Kernel/thread_internal.h"
#include "lwip/tcp.h"
#include "network_local.h"
#include <string.h>
typedef struct {
    struct tcp_pcb *pcb;
    SRNOS_TCPStatus status;
    uint8_t rx[SRNOS_TCP_BUFFER_BYTES], tx[SRNOS_TCP_BUFFER_BYTES];
    uint32_t rh, rt, th, tt, consumed, close_ms;
    bool closing;
} SRNOS_TCPChannel;
static SRNOS_TCPChannel channels[SRNOS_TCP_CONNECTION_LIMIT];
static uint32_t generation;
static bool shared_ports;
static SRNOS_TCPChannel *lookup(uint32_t id) {
    for (unsigned i = 0; i < SRNOS_TCP_CONNECTION_LIMIT; i++)
        if (id && channels[i].status.connection == id)
            return &channels[i];
    return NULL;
}
/* At most two contiguous copies per ring operation while IRQs are masked. */
static unsigned first_span(uint32_t cursor, unsigned length) {
    unsigned remaining = SRNOS_TCP_BUFFER_BYTES - cursor % SRNOS_TCP_BUFFER_BYTES;
    return length < remaining ? length : remaining;
}
static void clear(SRNOS_TCPChannel *c) {
    taskENTER_CRITICAL();
    c->pcb = NULL;
    c->status.connection = 0;
    c->rh = c->rt = c->th = c->tt = c->consumed = 0;
    c->closing = false;
    taskEXIT_CRITICAL();
}
static void error(void *arg, err_t e) {
    (void)e;
    clear(arg);
}
static err_t received(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t e) {
    SRNOS_TCPChannel *c = arg;
    if (!p) {
        tcp_arg(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_recv(pcb, NULL);
        clear(c);
        if (tcp_close(pcb) != ERR_OK) {
            tcp_abort(pcb);
            return ERR_ABRT;
        }
        return ERR_OK;
    }
    if (e != ERR_OK)
        return e;
    taskENTER_CRITICAL();
    if (p->tot_len > SRNOS_TCP_BUFFER_BYTES - (c->rh - c->rt) || c->closing) {
        taskEXIT_CRITICAL();
        return ERR_MEM;
    }
    unsigned first = first_span(c->rh, p->tot_len);
    pbuf_copy_partial(p, &c->rx[c->rh % SRNOS_TCP_BUFFER_BYTES], first, 0);
    if (first < p->tot_len)
        pbuf_copy_partial(p, c->rx, p->tot_len - first, first);
    c->rh += p->tot_len;
    taskEXIT_CRITICAL();
    pbuf_free(p);
    return ERR_OK;
}
static err_t accepted(void *arg, struct tcp_pcb *pcb, err_t err) {
    if (err != ERR_OK)
        return err;
    for (unsigned i = 0; i < SRNOS_TCP_CONNECTION_LIMIT; i++)
        if (!channels[i].pcb && (!shared_ports || i == (uintptr_t)arg)) {
            SRNOS_TCPChannel *c = &channels[i];
            clear(c);
            taskENTER_CRITICAL();
            c->pcb = pcb;
            if (!++generation)
                ++generation;
            c->status.connection = generation;
            memcpy(c->status.peer_address, &ip_2_ip4(&pcb->remote_ip)->addr, 4);
            c->status.peer_port = pcb->remote_port;
            taskEXIT_CRITICAL();
            tcp_arg(pcb, c);
            tcp_err(pcb, error);
            tcp_recv(pcb, received);
            tcp_nagle_disable(pcb);
            return ERR_OK;
        }
    tcp_abort(pcb);
    return ERR_ABRT;
}
static struct tcp_pcb *SRNOS_NetworkTCPListenOn(uint16_t port, unsigned slot, struct netif *interface) {
    struct tcp_pcb *p = tcp_new();
    if (!p)
        return NULL;
    tcp_bind_netif(p, interface);
    if (tcp_bind(p, netif_ip_addr4(interface), port) != ERR_OK) {
        tcp_abort(p);
        return NULL;
    }
    struct tcp_pcb *listener = tcp_listen(p);
    if (!listener) {
        tcp_abort(p);
        return NULL;
    }
    tcp_arg(listener, (void *)(uintptr_t)slot);
    tcp_accept(listener, accepted);
    return listener;
}
bool SRNOS_NetworkTCPInitialize(const SRNOS_NetworkConfig *config, struct netif *interface) {
    shared_ports = config->sirin_link_udp_port != 0;
    if (!config->tcp_port) return true;
    struct tcp_pcb *control = SRNOS_NetworkTCPListenOn(config->tcp_port, 0, interface);
    if (!control) return false;
    if (config->log_tcp_port && !SRNOS_NetworkTCPListenOn(config->log_tcp_port, 1, interface)) {
        tcp_close(control);
        return false;
    }
    return true;
}
void SRNOS_NetworkTCPReset(void) {
    for (unsigned i = 0; i < SRNOS_TCP_CONNECTION_LIMIT; i++) {
        SRNOS_TCPChannel *c = &channels[i];
        if (c->pcb) {
            struct tcp_pcb *p = c->pcb;
            tcp_arg(p, NULL);
            tcp_err(p, NULL);
            clear(c);
            tcp_abort(p);
        }
    }
}
void SRNOS_NetworkTCPStep(void) {
    for (unsigned i = 0; i < SRNOS_TCP_CONNECTION_LIMIT; i++) {
        SRNOS_TCPChannel *c = &channels[i];
        struct tcp_pcb *p = c->pcb;
        if (!p)
            continue;
        taskENTER_CRITICAL();
        uint32_t consumed = c->consumed;
        c->consumed = 0;
        unsigned n = c->th - c->tt;
        unsigned offset = c->tt % SRNOS_TCP_BUFFER_BYTES;
        if (n > SRNOS_TCP_BUFFER_BYTES - offset)
            n = SRNOS_TCP_BUFFER_BYTES - offset;
        if (n > tcp_sndbuf(p))
            n = tcp_sndbuf(p);
        taskEXIT_CRITICAL();
        if (consumed)
            tcp_recved(p, (u16_t)consumed);
        if (n && tcp_write(p, c->tx + offset, n, TCP_WRITE_FLAG_COPY) == ERR_OK) {
            taskENTER_CRITICAL();
            c->tt += n;
            taskEXIT_CRITICAL();
        }
        (void)tcp_output(p);
        if (c->closing && ((c->th == c->tt) || (uint32_t)(SRNOS_TimeMs() - c->close_ms) > 2000)) {
            tcp_arg(p, NULL);
            tcp_err(p, NULL);
            tcp_recv(p, NULL);
            bool drained = c->th == c->tt;
            clear(c);
            if (!drained || tcp_close(p) != ERR_OK)
                tcp_abort(p);
        }
    }
}
bool SRNOS_TCPGetStatus(unsigned slot, SRNOS_TCPStatus *out) {
    if (slot >= SRNOS_TCP_CONNECTION_LIMIT || !out || !SRNOS_KernelTaskContext())
        return false;
    taskENTER_CRITICAL();
    SRNOS_TCPChannel *c = &channels[slot];
    *out = c->status;
    out->readable = (uint16_t)(c->rh - c->rt);
    out->writable = (uint16_t)(SRNOS_TCP_BUFFER_BYTES - (c->th - c->tt));
    taskEXIT_CRITICAL();
    return true;
}
uint16_t SRNOS_TCPRead(uint32_t id, void *data, uint16_t n) {
    if (!data || !SRNOS_KernelTaskContext())
        return 0;
    taskENTER_CRITICAL();
    SRNOS_TCPChannel *c = lookup(id);
    if (!c || c->closing) {
        taskEXIT_CRITICAL();
        return 0;
    }
    if (n > c->rh - c->rt)
        n = c->rh - c->rt;
    unsigned first = first_span(c->rt, n);
    memcpy(data, &c->rx[c->rt % SRNOS_TCP_BUFFER_BYTES], first);
    memcpy((uint8_t *)data + first, c->rx, n - first);
    c->rt += n;
    c->consumed += n;
    taskEXIT_CRITICAL();
    return n;
}
uint16_t SRNOS_TCPWrite(uint32_t id, const void *data, uint16_t n) {
    if (!data || !n || !SRNOS_KernelTaskContext())
        return 0;
    taskENTER_CRITICAL();
    SRNOS_TCPChannel *c = lookup(id);
    if (!c || c->closing || n > SRNOS_TCP_BUFFER_BYTES - (c->th - c->tt)) {
        taskEXIT_CRITICAL();
        return 0;
    }
    unsigned first = first_span(c->th, n);
    memcpy(&c->tx[c->th % SRNOS_TCP_BUFFER_BYTES], data, first);
    memcpy(c->tx, (const uint8_t *)data + first, n - first);
    c->th += n;
    taskEXIT_CRITICAL();
    return n;
}
void SRNOS_TCPClose(uint32_t id) {
    if (!SRNOS_KernelTaskContext())
        return;
    taskENTER_CRITICAL();
    SRNOS_TCPChannel *c = lookup(id);
    if (c && !c->closing) {
        c->closing = true;
        c->close_ms = SRNOS_TimeMs();
    }
    taskEXIT_CRITICAL();
}

#else
#include "network_local.h"
bool SRNOS_NetworkTCPInitialize(const SRNOS_NetworkConfig *config, struct netif *interface) {
    (void)interface;
    return config->tcp_port == 0;
}
void SRNOS_NetworkTCPStep(void) {}
void SRNOS_NetworkTCPReset(void) {}
bool SRNOS_TCPGetStatus(unsigned slot, SRNOS_TCPStatus *s) {
    (void)slot;
    (void)s;
    return false;
}
uint16_t SRNOS_TCPRead(uint32_t id, void *d, uint16_t n) {
    (void)id;
    (void)d;
    (void)n;
    return 0;
}
uint16_t SRNOS_TCPWrite(uint32_t id, const void *d, uint16_t n) {
    (void)id;
    (void)d;
    (void)n;
    return 0;
}
void SRNOS_TCPClose(uint32_t id) {
    (void)id;
}
#endif
