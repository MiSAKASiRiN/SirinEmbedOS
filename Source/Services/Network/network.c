#include "network_internal.h"
#include "network_ntp.h"
#include "SirinEmbedOS/Kernel/System.h"
#include "network_local.h"
#include "Services/USB/usb_ecm.h"
#include "IO/Ethernet/ethernet_internal.h"
#include "Kernel/thread_internal.h"
#include "queue.h"
#include "lwip/init.h"
#include "lwip/udp.h"
#include "lwip/etharp.h"
#include "lwip/timeouts.h"
#include "netif/ethernet.h"
#include "SirinEmbedOS/Services/SirinLink/Codec/Protocol.h"
#include <stddef.h>
#include <string.h>

typedef struct {
    uint32_t epoch, queued_ms;
    uint8_t destination[4], port_index;
    uint16_t port, length;
} tx_header_t;
typedef struct { tx_header_t header; uint8_t data[SRNOS_UDP_PAYLOAD_MAX]; } tx_item_t;
typedef struct { tx_header_t header; uint8_t data[SRNOS_PROTOCOL_MAX_RAW_LEN]; } message_tx_t;
_Static_assert(offsetof(tx_item_t,data)==offsetof(message_tx_t,data) &&
               sizeof(message_tx_t)<=sizeof(tx_item_t), "Message queue prefix");
typedef struct { uint32_t epoch; SRNOS_UDPDatagram datagram; } rx_item_t;
static SRNOS_NetworkConfig configuration;
typedef struct {
    struct netif interface;
    SRNOS_NetworkStatus current, published;
    uint32_t accepted, next_arp;
    bool usb, pending;
    QueueHandle_t tx_queue;
    StaticQueue_t tx_control;
} network_path_t;
typedef struct {
    network_path_t path;
    uint8_t storage[SRNOS_UDP_TX_DEPTH * sizeof(message_tx_t)];
} message_lan_t;
static network_path_t primary;
static message_lan_t *lan;
static bool prepared, initialized;
static network_path_t *message_path(void) { return lan ? &lan->path : &primary; }
static network_path_t *port_path(unsigned index)
{ return index==SRNOS_UDP_PORT_LIMIT ? message_path() : &primary; }
static struct udp_pcb *ports[SRNOS_UDP_PORT_LIMIT+1];
static struct {
    uint16_t port;
    SRNOS_NetworkDatagramHandler handler;
    void *user;
} listener;

uint32_t SRNOS_NetworkHeapBudget(const SRNOS_NetworkConfig *config)
{
    if (!config || !config->enabled) return 0;
    /* One worker and lwIP arena. Reserve a single startup allocation for LAN. */
    return SRNOS_NETWORK_STACK_BYTES + 1024u +
        (config->message_lan.enabled ? sizeof(message_lan_t) + 32u : 0u);
}

bool SRNOS_NetworkBindDatagramHandler(uint16_t port,
    SRNOS_NetworkDatagramHandler handler, void *user)
{
    if (prepared || listener.port || !port || !handler || xPortIsInsideInterrupt() ||
        xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) return false;
    listener.port = port;
    listener.handler = handler;
    listener.user = user;
    return true;
}
static QueueHandle_t rx_queue[SRNOS_UDP_PORT_LIMIT];
static StaticQueue_t rx_control[SRNOS_UDP_PORT_LIMIT];
static uint8_t tx_storage[SRNOS_UDP_TX_DEPTH * sizeof(tx_item_t)];
static uint8_t rx_storage[SRNOS_UDP_PORT_LIMIT][sizeof(rx_item_t)];
static bool rx_latched[SRNOS_UDP_PORT_LIMIT];
static TaskHandle_t worker;
/* These scratch buffers are owned exclusively by the Network worker. */
static tx_item_t tx_item;
static SRNOS_EthernetFrame rx_frame;
static uint8_t tx_frame[SRNOS_ETHERNET_FRAME_MAX];
/* Selector snapshot: worker-owned, avoids another 1.5 KiB on its stack. */
static rx_item_t rx_previous;

/* lwIP NO_SYS port ABI: called exclusively by the Network worker. */
u32_t sys_now(void) { return SRNOS_TimeMs(); }
static void publish(network_path_t *path)
{
    SRNOS_NTPGetStatus(&path->current.ntp);
    taskENTER_CRITICAL();
    path->published = path->current;
    taskEXIT_CRITICAL();
}
static bool snapshot(const network_path_t *path, SRNOS_NetworkStatus *status)
{
    if (!status || !SRNOS_KernelTaskContext()) return false;
    taskENTER_CRITICAL();
    *status = path->published;
    status->udp_accepted = path->accepted;
    taskEXIT_CRITICAL();
    return true;
}
bool SRNOS_NetworkGetStatus(SRNOS_NetworkStatus *status)
{ return snapshot(&primary,status); }
bool SRNOS_NetworkGetMessageLANStatus(SRNOS_NetworkStatus *status)
{ return lan && snapshot(&lan->path,status); }
static int port_index(uint16_t port)
{
    if(listener.port&&port==listener.port)return SRNOS_UDP_PORT_LIMIT;
    for (unsigned i=0;i<configuration.udp_port_count;++i)
        if (configuration.udp_ports[i]==port) return (int)i;
    return -1;
}
static bool link_status(const network_path_t *path, SRNOS_EthernetStatus *out)
{ return path->usb ? SRNOS_USBECMStatus(out) : SRNOS_EthernetGetStatus(out); }
static bool live_status(const network_path_t *path, SRNOS_NetworkStatus *status)
{
    SRNOS_EthernetStatus eth;
    return snapshot(path,status) && status->ready && status->link_up &&
        link_status(path,&eth) && eth.state==SRNOS_ETHERNET_LINK_UP &&
        eth.link_epoch==status->link_epoch;
}
/* Keep the full UDP copy off the smaller Message producer's stack. */
static __attribute__((noinline)) BaseType_t enqueue_udp(const tx_header_t *header, const void *data)
{
    tx_item_t item={.header=*header};
    if (header->length) memcpy(item.data,data,header->length);
    return xQueueSend(primary.tx_queue,&item,0);
}
static __attribute__((noinline)) BaseType_t enqueue_message(const tx_header_t *header, const void *data)
{
    message_tx_t item={.header=*header};
    if (header->length) memcpy(item.data,data,header->length);
    return xQueueSend(lan->path.tx_queue,&item,0);
}
SRNOS_NetworkResult SRNOS_UDPSend(uint16_t local_port, const uint8_t destination[4],
    uint16_t destination_port, const void *data, uint16_t length)
{
    if (!SRNOS_KernelTaskContext()) return SRNOS_NETWORK_CONTEXT;
    int index=port_index(local_port);
    if (index<0 || !destination_port || (!data && length) || length>SRNOS_UDP_PAYLOAD_MAX)
        return SRNOS_NETWORK_INVALID;
    network_path_t *path=port_path((unsigned)index);
    if (path!=&primary) {
        if (length>SRNOS_PROTOCOL_MAX_RAW_LEN || !SRNOS_MessageLANDestinationValid(&configuration,destination))
            return SRNOS_NETWORK_INVALID;
    } else if (!SRNOS_NetworkDestinationValid(&configuration,destination)) return SRNOS_NETWORK_INVALID;
    SRNOS_NetworkStatus status;
    if (!live_status(path,&status)) return SRNOS_NETWORK_NOT_READY;
    tx_header_t header = {.epoch=status.link_epoch, .queued_ms=SRNOS_TimeMs(),
        .port_index=(uint8_t)index, .port=destination_port, .length=length};
    memcpy(header.destination,destination,4);
    BaseType_t queued=path==&primary ? enqueue_udp(&header,data) : enqueue_message(&header,data);
    if (queued!=pdPASS) return SRNOS_NETWORK_FULL;
    taskENTER_CRITICAL(); ++path->accepted; taskEXIT_CRITICAL();
    return SRNOS_NETWORK_OK;
}
SRNOS_NetworkResult SRNOS_UDPReceive(uint16_t local_port, SRNOS_UDPDatagram *datagram)
{
    if (!SRNOS_KernelTaskContext()) return SRNOS_NETWORK_CONTEXT;
    int index=port_index(local_port);
    if (index<0 || (unsigned)index>=SRNOS_UDP_PORT_LIMIT || !datagram) return SRNOS_NETWORK_INVALID;
    SRNOS_NetworkStatus status;
    const bool live=live_status(&primary,&status);
    rx_item_t item;
    /* Consume the slot and latch as one operation. No callback runs here. */
    taskENTER_CRITICAL();
    bool latched=rx_latched[index];
    if (!live && !latched) { taskEXIT_CRITICAL(); return SRNOS_NETWORK_NOT_READY; }
    bool received=rx_queue[index] && xQueueReceive(rx_queue[index],&item,0)==pdPASS;
    if (received) rx_latched[index]=false;
    taskEXIT_CRITICAL();
    if (!received) return SRNOS_NETWORK_EMPTY;
    if (!latched && (item.epoch!=status.link_epoch ||
        (uint32_t)(SRNOS_TimeMs()-item.datagram.received_ms)>SRNOS_UDP_LIFETIME_MS))
        return SRNOS_NETWORK_EMPTY;
    *datagram=item.datagram;
    return SRNOS_NETWORK_OK;
}
static err_t link_output(struct netif *netif, struct pbuf *p)
{
    network_path_t *path=netif->state;
    if (!path->current.link_up) return ERR_IF;
    if (p->tot_len>sizeof(tx_frame) || pbuf_copy_partial(p,tx_frame,p->tot_len,0)!=p->tot_len)
        return ERR_BUF;
    if ((path->usb ? SRNOS_USBECMSend(tx_frame,p->tot_len,path->current.link_epoch) : SRNOS_EthernetNetworkSend(tx_frame,p->tot_len,path->current.link_epoch))!=SRNOS_ETHERNET_OK) {
        ++path->current.tx_errors;
        return ERR_IF;
    }
    ++path->current.tx_frames;
    return ERR_OK;
}
static err_t interface_init(struct netif *netif)
{
    network_path_t *path=netif->state;
    netif->name[0]=path->usb ? 'u' : 'e'; netif->name[1]='0';
    netif->mtu=1500;
    netif->hwaddr_len=6;
    netif->flags=NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | (path->usb ? NETIF_FLAG_IGMP : 0);
    netif->output=etharp_output;
    netif->linkoutput=link_output;
    return ERR_OK;
}
static void udp_received(void *argument, struct udp_pcb *pcb, struct pbuf *p,
    const ip_addr_t *address, u16_t port)
{
    (void)pcb;
    unsigned index=(unsigned)(uintptr_t)argument;
    network_path_t *path=port_path(index);
    rx_item_t item={.epoch=path->current.link_epoch};
    memcpy(item.datagram.source_address,&ip_2_ip4(address)->addr,4);
    if (ip_current_input_netif()!=&path->interface ||
        memcmp(&ip_2_ip4(ip_current_dest_addr())->addr, path->current.address, 4) ||
        p->tot_len>SRNOS_UDP_PAYLOAD_MAX || !port ||
        !(path==&primary ? SRNOS_NetworkDestinationValid(&configuration,item.datagram.source_address)
                         : SRNOS_MessageLANDestinationValid(&configuration,item.datagram.source_address))) {
        ++path->current.udp_rx_dropped;
    } else {
        item.datagram.source_port=port;
        item.datagram.length=p->tot_len;
        item.datagram.received_ms=SRNOS_TimeMs();
        pbuf_copy_partial(p,item.datagram.data,p->tot_len,0);
        ++path->current.udp_received;
        if(index==SRNOS_UDP_PORT_LIMIT) {
            if(!listener.handler(listener.user,listener.port,&item.datagram))
                ++path->current.udp_rx_dropped;
            pbuf_free(p);return;
        }
        SRNOS_UDPReceiveAction action=SRNOS_UDP_RX_KEEP_FIRST;
        if (configuration.udp_rx_select[index]) {
            bool queued=xQueuePeek(rx_queue[index],&rx_previous,0)==pdPASS;
            action=configuration.udp_rx_select[index](&item.datagram,
                queued ? &rx_previous.datagram : NULL);
        }
        taskENTER_CRITICAL();
        if (action==SRNOS_UDP_RX_LATCH ||
            (action==SRNOS_UDP_RX_LATEST && !rx_latched[index])) {
            if (uxQueueMessagesWaiting(rx_queue[index])) ++path->current.udp_rx_replaced;
            SRNOS_ASSERT(xQueueOverwrite(rx_queue[index],&item)==pdPASS);
            rx_latched[index]=action==SRNOS_UDP_RX_LATCH;
            if (rx_latched[index]) ++path->current.udp_rx_latched;
        } else if (action!=SRNOS_UDP_RX_KEEP_FIRST || rx_latched[index] ||
                   xQueueSend(rx_queue[index],&item,0)!=pdPASS) {
            ++path->current.udp_rx_dropped;
        }
        taskEXIT_CRITICAL();
    }
    pbuf_free(p);
}
static void ip_address(ip4_addr_t *out, const uint8_t in[4])
{ IP4_ADDR(out,in[0],in[1],in[2],in[3]); }
static bool add_interface(network_path_t *path)
{
    ip4_addr_t address, mask, gateway;
    ip_address(&address,path->current.address);
    ip_address(&mask,path->current.netmask);
    ip_address(&gateway,path->current.gateway);
    return netif_add(&path->interface,&address,&mask,&gateway,path,interface_init,ethernet_input)!=NULL;
}
static bool bind_port(unsigned index, uint16_t port)
{
    struct netif *n=&port_path(index)->interface;
    ports[index]=udp_new();
    if (!ports[index] || udp_bind(ports[index],netif_ip_addr4(n),port)!=ERR_OK) return false;
    udp_bind_netif(ports[index],n);
    udp_recv(ports[index],udp_received,(void *)(uintptr_t)index);
    return true;
}
static bool initialize(void)
{
    lwip_init();
    if (!add_interface(&primary) || (lan && !add_interface(&lan->path))) return false;
    netif_set_default(&primary.interface);
    for (unsigned i=0;i<configuration.udp_port_count;++i)
        if (!bind_port(i,configuration.udp_ports[i])) return false;
    if (listener.port && !bind_port(SRNOS_UDP_PORT_LIMIT,listener.port)) return false;
    return SRNOS_NTPInitialize(&configuration.ntp,&message_path()->interface) &&
        SRNOS_NetworkTCPInitialize(&configuration,&primary.interface) &&
        SRNOS_NetworkLocalInitialize(&configuration,&primary.interface);
}
static void flush(network_path_t *path)
{
    path->pending=false;
    for (unsigned i=0;i<SRNOS_UDP_TX_DEPTH;++i)
        if (xQueueReceive(path->tx_queue,&tx_item,0)==pdPASS) ++path->current.udp_tx_dropped;
    if (path!=&primary) return; /* Application RX slots and TCP belong to primary. */
    SRNOS_NetworkTCPReset();
    for (unsigned i=0;i<configuration.udp_port_count;++i) {
        taskENTER_CRITICAL();
        if (!rx_latched[i] && xQueueReceive(rx_queue[i],&rx_previous,0)==pdPASS)
            ++path->current.udp_rx_dropped;
        taskEXIT_CRITICAL();
    }
}
/* lwIP can accept a local unicast address on a different netif. Check
 * ingress first, including TCP, while admitting ECM discovery and DHCP. */
static bool accept_frame(const network_path_t *path, const SRNOS_EthernetFrame *frame)
{
    if (frame->length<14) return false;
    const uint8_t *f=frame->data;
    unsigned type=(unsigned)f[12]<<8 | f[13];
    if (type==0x0806) return true;
    if (type!=0x0800 || frame->length<34) return false;
    const uint8_t *source=f+26, *destination=f+30;
    if (memcmp(destination,path->current.address,4)) {
        if (!path->usb) return false;
        if (lan && destination[0]<224 && memcmp(destination,"\0\0\0\0",4)) return false;
    }
    if (lan) {
        if (!path->usb && !SRNOS_MessageLANDestinationValid(&configuration,source)) return false;
        if (path->usb && memcmp(source,"\0\0\0\0",4) &&
            !SRNOS_NetworkDestinationValid(&configuration,source)) return false;
    }
    return f[23]==1 || f[23]==17 || (path->usb && f[23]==2) ||
        (path==&primary && configuration.tcp_port && f[23]==6);
}
static void receive_frames(network_path_t *path)
{
    for (unsigned i=0;i<4;++i) {
        SRNOS_EthernetResult result=path->usb ? SRNOS_USBECMReceive(&rx_frame)
                                              : SRNOS_EthernetNetworkReceive(&rx_frame);
        if (result!=SRNOS_ETHERNET_OK) break;
        ++path->current.rx_frames;
        if (!accept_frame(path,&rx_frame)) { ++path->current.rx_dropped; continue; }
        struct pbuf *p=pbuf_alloc(PBUF_RAW,rx_frame.length,PBUF_RAM);
        if (!p) { ++path->current.rx_dropped; continue; }
        pbuf_take(p,rx_frame.data,rx_frame.length);
        if (path->interface.input(p,&path->interface)!=ERR_OK) { pbuf_free(p); ++path->current.rx_dropped; }
    }
}
static void pop_datagram(network_path_t *path)
{
    /* This worker is the only consumer. Producers never overwrite a queued head. */
    SRNOS_ASSERT(xQueueReceive(path->tx_queue,&tx_item,0)==pdPASS);
    path->pending=false;
}
static bool send_datagram(network_path_t *path)
{
    /* Leave the head in its own queue during ARP resolution. Both paths can
     * wait independently while sharing one full-size copy buffer. */
    if (xQueuePeek(path->tx_queue,&tx_item,0)!=pdPASS) return false;
    if (!path->pending) {
        path->pending=true;
        path->next_arp=SRNOS_TimeMs();
    }
    uint32_t now=SRNOS_TimeMs();
    const tx_header_t *header=&tx_item.header;
    if (header->epoch!=path->current.link_epoch || (uint32_t)(now-header->queued_ms)>SRNOS_UDP_LIFETIME_MS) {
        pop_datagram(path); ++path->current.udp_tx_dropped; return true;
    }
    ip_addr_t destination;
    ip_address(ip_2_ip4(&destination),header->destination);
    const ip4_addr_t *neighbor=ip_2_ip4(&destination);
    if (!ip4_addr_netcmp(neighbor,netif_ip4_addr(&path->interface),netif_ip4_netmask(&path->interface)))
        neighbor=netif_ip4_gw(&path->interface);
    struct eth_addr *mac;
    const ip4_addr_t *resolved;
    if (etharp_find_addr(&path->interface,neighbor,&mac,&resolved)<0) {
        /* Resolve before udp_sendto: no application payload retained by lwIP's
         * longer ARP queue timeout. One pending item bounds head-of-line delay. */
        if ((int32_t)(now-path->next_arp)>=0) { (void)etharp_request(&path->interface,neighbor); path->next_arp=now+20u; }
        return false;
    }
    struct pbuf *p=pbuf_alloc(PBUF_TRANSPORT,header->length,PBUF_RAM);
    if (!p) { ++path->current.udp_tx_dropped; pop_datagram(path); return false; }
    pbuf_take(p,tx_item.data,header->length);
    if (udp_sendto_if(ports[header->port_index],p,&destination,header->port,&path->interface)==ERR_OK) ++path->current.udp_submitted;
    else ++path->current.udp_tx_dropped;
    pbuf_free(p);
    pop_datagram(path);
    return true;
}
static void update_link(network_path_t *path)
{
    SRNOS_EthernetStatus eth={0};
    bool up=link_status(path,&eth) && eth.state==SRNOS_ETHERNET_LINK_UP;
    if (eth.link_epoch==path->current.link_epoch && up==path->current.link_up) return;
    path->current.link_up=false;
    publish(path);
    struct netif *n=&path->interface;
    netif_set_down(n);
    netif_set_link_down(n);
    etharp_cleanup_netif(n);
    flush(path);
    path->current.link_epoch=eth.link_epoch;
    path->current.link_up=up;
    if (up) {
        path->current.ready=true;
        memcpy(n->hwaddr,eth.mac,6);
        netif_set_link_up(n);
        netif_set_up(n);
    }
}
static void service(network_path_t *path)
{
    if (path->current.link_up) {
        receive_frames(path);
        if (path==&primary) SRNOS_NetworkTCPStep();
        for (unsigned i=0;i<SRNOS_UDP_TX_BURST;++i)
            if (!send_datagram(path)) break;
    }
}
static void step(void *context)
{
    (void)context;
    if (!initialized) {
        SRNOS_ASSERT(initialize());
        initialized=true;
    }
    update_link(&primary);
    if (lan) update_link(&lan->path);
    network_path_t *ntp=message_path();
    SRNOS_NTPStep(ntp->current.link_up,ntp->current.link_epoch);
    if (lan) service(&lan->path);
    service(&primary);
    sys_check_timeouts();
    if (lan) publish(&lan->path);
    publish(&primary);
}
static bool wait_next(void *context)
{
    (void)context;
    vTaskDelay(pdMS_TO_TICKS(SRNOS_NETWORK_POLL_MS)); /* RunLoop period is metrics only, not a delay. */
    return true;
}
static void entry(void *context)
{
    (void)context;
    const SRNOS_InternalLoop loop={step,wait_next,NULL,0,false};
    SRNOS_KernelRunLoop(&loop);
}
bool SRNOS_NetworkPrepare(const SRNOS_NetworkConfig *config)
{
    if (prepared || !SRNOS_NetworkConfigValid(config)) return false;
    if(listener.port) {
        if (!config->enabled || (config->dhcp_server && listener.port == 67) ||
            (config->mdns_hostname[0] && listener.port == 5353)) return false;
        for(unsigned i=0;i<config->udp_port_count;i++)if(config->udp_ports[i]==listener.port)return false;
    }
    if (config->message_lan.enabled && !listener.port) return false;
    if (config->enabled && (!config->usb_ecm || config->message_lan.enabled) &&
        !SRNOS_EthernetClaimNetwork()) return false;
    configuration=*config;
    primary.usb=config->usb_ecm;
    primary.current.enabled=config->enabled;
    memcpy(primary.current.address,config->address,4);
    memcpy(primary.current.netmask,config->netmask,4);
    memcpy(primary.current.gateway,config->gateway,4);
    primary.published=primary.current;
    prepared=true;
    return true;
}
bool SRNOS_NetworkStart(void)
{
    if (!prepared) return false;
    if (!configuration.enabled) return true;
    if (worker) return false;
    primary.tx_queue=xQueueCreateStatic(SRNOS_UDP_TX_DEPTH,sizeof(tx_item_t),tx_storage,&primary.tx_control);
    if (!primary.tx_queue) return false;
    if (configuration.message_lan.enabled) {
        lan=pvPortMalloc(sizeof(*lan));
        if (!lan) return false;
        memset(lan,0,sizeof(*lan));
        network_path_t *path=&lan->path;
        path->current.enabled=true;
        memcpy(path->current.address,configuration.message_lan.address,4);
        memcpy(path->current.netmask,configuration.message_lan.netmask,4);
        path->published=path->current;
        path->tx_queue=xQueueCreateStatic(SRNOS_UDP_TX_DEPTH,sizeof(message_tx_t),lan->storage,&path->tx_control);
        if (!path->tx_queue) return false;
    }
    for (unsigned i=0;i<configuration.udp_port_count;++i) {
        rx_queue[i]=xQueueCreateStatic(1,sizeof(rx_item_t),rx_storage[i],&rx_control[i]);
        if (!rx_queue[i]) return false;
    }
    const osThreadAttr_t attributes={.name="SRNOS_Network",.stack_size=SRNOS_NETWORK_STACK_BYTES,.priority=15};
    worker=(TaskHandle_t)SRNOS_KernelThreadNew(entry,NULL,&attributes);
    return worker!=NULL;
}

/* Jitter only; session tokens use hardware RNG directly, never this fallback. */
uint32_t SRNOS_NetworkRandom(void)
{
    static uint32_t state;
    uint32_t word;
    if (SRNOS_SystemRandomWord(&word)) {
        state = word;
    } else {
        if (!state) state = (uint32_t)SRNOS_SystemBootId() | 1u;
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
    }
    return state;
}
