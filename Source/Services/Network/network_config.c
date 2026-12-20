#include "network_internal.h"
#include "SirinEmbedOS/Config.h"
#include <string.h>
static uint32_t address_value(const uint8_t a[4])
{ return (uint32_t)a[0]<<24 | (uint32_t)a[1]<<16 | (uint32_t)a[2]<<8 | a[3]; }
static bool unicast(uint32_t ip)
{ return (ip >> 24) != 0 && (ip >> 24) != 127 && (ip >> 24) < 224; }
bool SRNOS_NetworkDestinationValid(const SRNOS_NetworkConfig *c, const uint8_t ip[4])
{
    if (!c || !ip) return false;
    uint32_t a=address_value(ip), mask=address_value(c->netmask), own=address_value(c->address);
    if (!unicast(a) || a==own) return false;
    if ((a & mask)==(own & mask)) return (a & ~mask)!=0 && (a & ~mask)!=~mask;
    return address_value(c->gateway)!=0;
}
static bool valid_subnet(uint32_t ip, uint32_t mask)
{
    uint32_t host=~mask;
    return unicast(ip) && mask && host>=3 && !(host & (host+1)) &&
        (ip & host) && (ip & host)!=host;
}
bool SRNOS_MessageLANDestinationValid(const SRNOS_NetworkConfig *c, const uint8_t ip[4])
{
    if (!c || !ip || !c->message_lan.enabled) return false;
    uint32_t a=address_value(ip), own=address_value(c->message_lan.address);
    uint32_t mask=address_value(c->message_lan.netmask);
    return valid_subnet(a,mask) && a!=own && (a & mask)==(own & mask);
}
bool SRNOS_NetworkConfigValid(const SRNOS_NetworkConfig *c)
{
    if (!c || c->udp_port_count > SRNOS_UDP_PORT_LIMIT) return false;
    if (c->sirin_link_udp_port || c->log_tcp_port) {
        if (!c->enabled || !c->usb_ecm || !c->tcp_port || !c->sirin_link_udp_port ||
            c->log_tcp_port == c->tcp_port) return false;
        bool declared = false;
        for (unsigned i=0; i<c->udp_port_count; ++i) {
            if (c->udp_ports[i] == c->sirin_link_udp_port)
                declared = c->udp_rx_select[i] == NULL;
        }
        if (!declared) return false;
    }
    if (!c->enabled) return !c->message_lan.enabled && !c->ntp.enabled && !c->usb_ecm && !c->dhcp_server && !c->tcp_port && !c->mdns_hostname[0];
    if (!SRNOS_NETWORK_EXTENDED_ENABLE && (c->usb_ecm || c->dhcp_server || c->tcp_port || c->mdns_hostname[0])) return false;
    if (c->mdns_hostname[63] || c->mdns_instance[63] || c->mdns_service[31]) return false;
    if (c->mdns_hostname[0] && (!c->usb_ecm || !c->tcp_port || !c->mdns_instance[0] || c->mdns_service[0]!='_')) return false;
    size_t txt_bytes = 0;
    for (unsigned i = 0; i < 5; ++i) {
        const char *end = memchr(c->mdns_txt[i], 0, sizeof(c->mdns_txt[i]));
        if (!end) return false;
        size_t length = (size_t)(end - c->mdns_txt[i]);
        /* lwIP encodes each TXT item with mdns_domain_add_label(). */
        if (length > 63) return false;
        if (length) txt_bytes += 1 + length;
    }
    if (txt_bytes > 255) return false;
    if (c->dhcp_server && (!c->usb_ecm || !SRNOS_NetworkDestinationValid(c,c->dhcp_peer) || address_value(c->gateway))) return false;
    uint32_t ip=address_value(c->address), mask=address_value(c->netmask);
    uint32_t gateway=address_value(c->gateway);
    /* Conventional /1../30 subnets only, with host and broadcast addresses. */
    if (!valid_subnet(ip,mask)) return false;
    if (c->message_lan.enabled) {
        uint32_t lan=address_value(c->message_lan.address);
        uint32_t lan_mask=address_value(c->message_lan.netmask);
        if (!c->usb_ecm || gateway || !valid_subnet(lan,lan_mask) ||
            !((ip ^ lan) & mask & lan_mask)) return false;
    }
    if (gateway && (!valid_subnet(gateway,mask) || gateway==ip ||
        (gateway & mask)!=(ip & mask))) return false;
    for (unsigned i=0;i<c->udp_port_count;++i) {
        if (!c->udp_ports[i] || (c->dhcp_server && c->udp_ports[i]==67) || (c->mdns_hostname[0] && c->udp_ports[i]==5353)) return false;
        for (unsigned j=0;j<i;++j) if (c->udp_ports[i]==c->udp_ports[j]) return false;
    }
    if (c->ntp.enabled && (!(c->message_lan.enabled ?
        SRNOS_MessageLANDestinationValid(c,c->ntp.server_address) :
        SRNOS_NetworkDestinationValid(c,c->ntp.server_address)) ||
        (c->ntp.poll_interval_ms && (c->ntp.poll_interval_ms<15000u ||
            c->ntp.poll_interval_ms>86400000u)))) return false;
    return true;
}
