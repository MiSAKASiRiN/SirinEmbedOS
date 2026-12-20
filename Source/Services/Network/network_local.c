#include "SirinEmbedOS/Config.h"
#if SRNOS_NETWORK_EXTENDED_ENABLE
/* Direct-link DHCP (single lease) and Bonjour. No gateway, DNS or forwarding. */
#include "lwip/apps/mdns.h"
#include "lwip/udp.h"
#include "network_local.h"
#include <string.h>
static const SRNOS_NetworkConfig *config;
static struct netif *interface;
static uint8_t request[576], reply[320];
static void option(uint16_t *offset, uint8_t code, const void *data, uint8_t n) {
    reply[(*offset)++] = code;
    reply[(*offset)++] = n;
    memcpy(reply + *offset, data, n);
    *offset += n;
}
static void dhcp(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr,
                 u16_t port) {
    (void)arg;
    (void)addr;
    if (!p)
        return;
    unsigned length = p->tot_len;
    if (port != 68 || length < 240 || length > sizeof(request)) {
        pbuf_free(p);
        return;
    }
    pbuf_copy_partial(p, request, length, 0);
    pbuf_free(p);
    if (request[0] != 1 || request[1] != 1 || request[2] != 6 || request[3] ||
        memcmp(request + 24, "\0\0\0\0", 4) || memcmp(request + 236, "\x63\x82\x53\x63", 4))
        return;
    uint8_t type = 0;
    const uint8_t *wanted = NULL, *server = NULL;
    bool ended = false;
    for (unsigned i = 240; i < length;) {
        uint8_t code = request[i++];
        if (code == 255) {
            ended = true;
            break;
        }
        if (!code)
            continue;
        if (i >= length)
            return;
        unsigned n = request[i++];
        if (n > length - i)
            return;
        if (code == 53) {
            if (n != 1 || type)
                return;
            type = request[i];
        }
        if (code == 50) {
            if (n != 4 || wanted)
                return;
            wanted = request + i;
        }
        if (code == 54) {
            if (n != 4 || server)
                return;
            server = request + i;
        }
        i += n;
    }
    if (!ended || (type != 1 && type != 3 && type != 8))
        return;
    if (server && memcmp(server, config->address, 4))
        return;
    uint8_t response = type == 1 ? 2 : 5;
    if (type == 3) {
        const uint8_t *ip = wanted ? wanted : request + 12;
        if (memcmp(ip, config->dhcp_peer, 4))
            response = 6;
    }
    memset(reply, 0, sizeof(reply));
    reply[0] = 2;
    reply[1] = 1;
    reply[2] = 6;
    memcpy(reply + 4, request + 4, 4);
    reply[10] = 0x80;
    memcpy(reply + 28, request + 28, 16);
    memcpy(reply + 20, config->address, 4);
    if (response != 6 && type != 8)
        memcpy(reply + 16, config->dhcp_peer, 4);
    memcpy(reply + 236, request + 236, 4);
    uint16_t n = 240;
    option(&n, 53, &response, 1);
    option(&n, 54, config->address, 4);
    if (response != 6) {
        option(&n, 1, config->netmask, 4);
        if (type != 8) {
            const uint8_t lease[] = {0, 0, 14, 16};
            option(&n, 51, lease, 4);
        }
    }
    reply[n++] = 255;
    if (n < 300)
        n = 300;
    struct pbuf *out = pbuf_alloc(PBUF_TRANSPORT, n, PBUF_RAM);
    if (!out)
        return;
    pbuf_take(out, reply, n);
    ip_addr_t broadcast;
    IP_ADDR4(&broadcast, 255, 255, 255, 255);
    (void)udp_sendto_if(pcb, out, &broadcast, 68, interface);
    pbuf_free(out);
}
static void txt(struct mdns_service *service, void *arg) {
    (void)arg;
    for (unsigned i = 0; i < 5; i++)
        if (config->mdns_txt[i][0])
            (void)mdns_resp_add_service_txtitem(service, config->mdns_txt[i],
                                                (uint8_t)strlen(config->mdns_txt[i]));
}
bool SRNOS_NetworkLocalInitialize(const SRNOS_NetworkConfig *c, struct netif *n) {
    config = c;
    interface = n;
    if (c->dhcp_server) {
        struct udp_pcb *p = udp_new();
        if (!p)
            return false;
        ip_set_option(p, SOF_BROADCAST);
        if (udp_bind(p, IP_ADDR_ANY, 67) != ERR_OK) {
            udp_remove(p);
            return false;
        }
        udp_bind_netif(p, n);
        udp_recv(p, dhcp, NULL);
    }
    if (c->mdns_hostname[0]) {
        mdns_resp_init();
        if (mdns_resp_add_netif(n, c->mdns_hostname) != ERR_OK)
            return false;
        if (mdns_resp_add_service(n, c->mdns_instance, c->mdns_service, DNSSD_PROTO_TCP,
                                  c->tcp_port, txt, NULL) < 0)
            return false;
    }
    return true;
}

#else
#include "network_local.h"
bool SRNOS_NetworkLocalInitialize(const SRNOS_NetworkConfig *c, struct netif *n) {
    (void)n;
    return !c->dhcp_server && !c->mdns_hostname[0];
}
#endif
