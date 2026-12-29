#include "vt03_router_link_internal.h"
#include "SirinEmbedOS/Services/RemoteControl/VT03/RouterLink.h"
#include "IO/CAN/can_channel_internal.h"
#include "IO/CAN/RouterLink/router_link_packet_internal.h"
#include "IO/Serial/serial_internal.h"
#include "../Input/input_internal.h"
#include "../Message/message_internal.h"
#include "../VideoLink/video_link_internal.h"
#include "../VideoLink/codec.h"
#include "FreeRTOS.h"
#include "task.h"
#include <string.h>

/* One protocol endpoint, serviced by InputIO. All UART resources are reserved
 * before the scheduler; only the immutable first-map port selection is deferred.
 * No Message handler, parser or blocking UART operation runs in the CAN worker. */
static SRNOS_VT03RouterLinkStatus SRNOS_VT03RouterLinkState;
static SRNOS_CANRouterLinkConsumer SRNOS_VT03RouterLinkConsumer;
static uint32_t SRNOS_VT03RouterLinkPendingReset;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
static SRNOS_VT03Framer SRNOS_VT03RouterLinkFramer;
static SRNOS_SerialChannel *SRNOS_VT03RouterLinkChannel;
static SRNOS_SerialStats SRNOS_VT03RouterLinkSerialPrevious;
static uint32_t SRNOS_VT03RouterLinkFramerStarted;
static bool SRNOS_VT03RouterLinkInvalidatePending,SRNOS_VT03RouterLinkCancelRequested;
#else
static SRNOS_InputSource SRNOS_VT03RouterLinkSource;
static SRNOS_VT03RouterLinkPublish SRNOS_VT03RouterLinkPublishInput;
static uint16_t SRNOS_VT03RouterLinkOfflineMs,SRNOS_VT03RouterLinkLastSequence;
static bool SRNOS_VT03RouterLinkSeenSequence;
#endif

static bool SRNOS_VT03RouterLinkTaskContext(void) {
    return xPortIsInsideInterrupt()!=pdTRUE && xTaskGetSchedulerState()==taskSCHEDULER_RUNNING;
}
bool SRNOS_VT03RouterLinkConfigValid(const SRNOS_RemoteControlConfig *c) {
    if(!c)return false;
    const SRNOS_CANRouterLinkRole role=SRNOS_CANRouterLinkDeclaredConfig()->role;
    if(c->vt03_export_enabled)
        return role==SRNOS_CAN_ROUTER_LINK_ROUTER && !c->vt03_port && !c->vt03_router_port &&
            c->video_link_enabled && !(c->sirinrmt_transports&SRNOS_MESSAGE_VIDEO);
    if(c->vt03_router_port)
        return role==SRNOS_CAN_ROUTER_LINK_MASTER && !c->vt03_port && c->video_link_enabled &&
            c->vt03_router_port>SRNOS_SERIAL_NONE && c->vt03_router_port<SRNOS_SERIAL_PORT_COUNT &&
            c->vt03_router_port!=SRNOS_SERIAL_UART7;
    return true;
}
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
static SRNOS_SerialStatus SRNOS_VT03RouterLinkSendVideo(const uint8_t *frame,size_t length) {
    if(length!=309u)return SRNOS_SERIAL_ARGUMENT;
    const SRNOS_CANRouterLinkPacketResult r=SRNOS_CANRouterLinkPacketWrite(frame,(uint16_t)length);
    return r==SRNOS_CAN_ROUTER_LINK_PACKET_OK?SRNOS_SERIAL_OK:
        r==SRNOS_CAN_ROUTER_LINK_PACKET_FULL?SRNOS_SERIAL_TIMEOUT:SRNOS_SERIAL_STATE;
}
#endif
bool SRNOS_VT03RouterLinkPrepare(const SRNOS_RemoteControlConfig *c,SRNOS_InputSource source,
                         SRNOS_VT03RouterLinkPublish publish) {
    if(!SRNOS_VT03RouterLinkConfigValid(c))return false;
    if(!c->vt03_router_port&&!c->vt03_export_enabled)return true;
    if(SRNOS_VT03RouterLinkState.configured)return false;
    SRNOS_CANRouterLinkPacketBinding binding={.kind=SRNOS_CAN_ROUTER_LINK_PACKET_VT03,
        .flags=SRNOS_CAN_ROUTER_LINK_PACKET_DUPLEX};
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
    (void)source; (void)publish;
    const SRNOS_SerialConfig uart={.port=SRNOS_SERIAL_NONE,.baud_rate=921600u,
        .data_bits=8,.stop_bits=1,.parity=SRNOS_SERIAL_PARITY_NONE,
        .mode=SRNOS_SERIAL_DUPLEX,.rx_enabled=true,.tx_enabled=true};
    if(SRNOS_SerialReserveDeferred(&uart,&SRNOS_VT03RouterLinkState,&binding.available_port_mask)!=SRNOS_SERIAL_OK)return false;
    SRNOS_VT03RouterLinkState.available_port_mask=binding.available_port_mask;
#else
    if(!publish || !SRNOS_VideoLinkPrepareRemote(SRNOS_VT03RouterLinkSendVideo))return false;
    binding.requested_port=(uint8_t)c->vt03_router_port;
    SRNOS_VT03RouterLinkOfflineMs=c->offline_ms;
    SRNOS_VT03RouterLinkSource=source;SRNOS_VT03RouterLinkPublishInput=publish;
    SRNOS_VT03RouterLinkState.port=c->vt03_router_port;
#endif
    if(!SRNOS_CANRouterLinkBindPacket(&binding) ||
       SRNOS_CANRouterLinkSubscribe(&SRNOS_VT03RouterLinkConsumer)!=SRNOS_CAN_ROUTER_LINK_OK)return false;
    SRNOS_VT03RouterLinkState.configured=true;SRNOS_VT03RouterLinkState.exporting=c->vt03_export_enabled;
    return true;
}
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
static void SRNOS_VT03RouterLinkInvalidateInput(void) {
    (void)SRNOS_InputInvalidate(SRNOS_VT03RouterLinkSource,SRNOS_INPUT_FRAME_LOST);
    SRNOS_SirinRMTInvalidateTransport(SRNOS_MESSAGE_VIDEO,0);
    SRNOS_MessageDiscardTransport(SRNOS_MESSAGE_VIDEO,0);
    SRNOS_VideoLinkResetRemote();
}
#endif
static bool SRNOS_VT03RouterLinkCurrent(const SRNOS_CANRouterLinkPacketContext *context) {
    SRNOS_CANRouterLinkStatus s;
    return SRNOS_CANRouterLinkGetStatus(&s) && s.business_ready && s.session==context->session &&
        s.generation==context->generation && s.generation==SRNOS_VT03RouterLinkState.generation;
}
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
static void SRNOS_VT03RouterLinkForwardA5(uint16_t command,const uint8_t *data,uint16_t length,
                                  uint8_t sequence,void *unused) {
    (void)unused;
    if(command!=0x0311u || !SRNOS_VideoLinkDownlinkSize(length)){++SRNOS_VT03RouterLinkState.invalid;return;}
    if(!SRNOS_VT03RouterLinkState.ready || SRNOS_VT03RouterLinkInvalidatePending)return;
    uint8_t frame[9u+SRNOS_VIDEO_LINK_DOWNLINK_MAX_BYTES];
    const uint16_t size=(uint16_t)SRNOS_VideoLinkEncode(command,data,length,sequence,frame);
    if(SRNOS_CANRouterLinkPacketWrite(frame,size)==SRNOS_CAN_ROUTER_LINK_PACKET_OK)++SRNOS_VT03RouterLinkState.video_forwarded;
    else {++SRNOS_VT03RouterLinkState.dropped;SRNOS_VT03RouterLinkInvalidatePending=true;}
}
#endif
static bool SRNOS_VT03RouterLinkValidateA5(const uint8_t *frame,uint16_t length,uint16_t command,uint16_t payload) {
    return length==payload+9u && frame[0]==0xa5u && SRNOS_VideoLinkU16(frame+1)==payload &&
        SRNOS_VideoLinkU16(frame+5)==command &&
        SRNOS_VideoLinkCRC(frame,4,0xff,0x8c)==frame[4] &&
        SRNOS_VideoLinkCRC(frame,length-2u,0xffff,0x8408)==SRNOS_VideoLinkU16(frame+length-2u);
}
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
static bool SRNOS_VT03RouterLinkCheckUART(void) {
    SRNOS_SerialStats current;
    if(SRNOS_SerialGetStats(SRNOS_VT03RouterLinkChannel,&current)!=SRNOS_SERIAL_OK)return false;
    const bool discontinuity=current.hardware_errors!=SRNOS_VT03RouterLinkSerialPrevious.hardware_errors ||
       current.recoveries!=SRNOS_VT03RouterLinkSerialPrevious.recoveries ||
       current.rx_overflow!=SRNOS_VT03RouterLinkSerialPrevious.rx_overflow;
    if(discontinuity) {
        SRNOS_VT03RouterLinkFramer.len=0;SRNOS_VT03RouterLinkInvalidatePending=true;
        ++SRNOS_VT03RouterLinkState.serial_resets;(void)SRNOS_SerialDiscardRx(SRNOS_VT03RouterLinkChannel);
    }
    SRNOS_VT03RouterLinkSerialPrevious=current;
    return discontinuity;
}
static void SRNOS_VT03RouterLinkSendInvalidation(void) {
    if(SRNOS_VT03RouterLinkInvalidatePending) {
        /* An ordered one-byte discontinuity record never decodes as UART data.
         * Do not enqueue newer inputs until this marker has been admitted. */
        const uint8_t reset=0;
        if(SRNOS_CANRouterLinkPacketWrite(&reset,1)==SRNOS_CAN_ROUTER_LINK_PACKET_OK)SRNOS_VT03RouterLinkInvalidatePending=false;
    }
}
static void SRNOS_VT03RouterLinkPollUART(uint32_t now) {
    (void)SRNOS_VT03RouterLinkCheckUART();SRNOS_VT03RouterLinkSendInvalidation();
    if(SRNOS_VT03RouterLinkFramer.len && now-SRNOS_VT03RouterLinkFramerStarted>=10u) {
        SRNOS_VT03RouterLinkFramer.len=0;++SRNOS_VT03RouterLinkState.dropped;
    }
    if(!SRNOS_VT03RouterLinkFramer.len)SRNOS_VT03RouterLinkFramerStarted=now;
    uint8_t bytes[128];SRNOS_VT03Raw frames[8];
    for(unsigned budget=0;budget<8;++budget) {
        size_t count=0;
        if(SRNOS_SerialRead(SRNOS_VT03RouterLinkChannel,bytes,sizeof(bytes),&count,0)!=SRNOS_SERIAL_OK)break;
        /* Error/overflow IRQ can occur during the copy. As in local VT03,
         * discard that batch and partial framing before publishing anything. */
        if(SRNOS_VT03RouterLinkCheckUART()){SRNOS_VT03RouterLinkSendInvalidation();break;}
        uint32_t dropped=0;
        size_t n=SRNOS_VT03FramerFeed(&SRNOS_VT03RouterLinkFramer,bytes,count,frames,8,&dropped);
        if(dropped)++SRNOS_VT03RouterLinkState.invalid;
        for(size_t i=0;i<n;++i) {
            if(SRNOS_VT03RouterLinkInvalidatePending){++SRNOS_VT03RouterLinkState.dropped;continue;}
            if(SRNOS_CANRouterLinkPacketWrite(frames[i].b,21)==SRNOS_CAN_ROUTER_LINK_PACKET_OK)++SRNOS_VT03RouterLinkState.rc_forwarded;
            else {++SRNOS_VT03RouterLinkState.dropped;SRNOS_VT03RouterLinkInvalidatePending=true;}
        }
    }
}
#endif
void SRNOS_VT03RouterLinkStep(uint32_t now) {
    if(!SRNOS_VT03RouterLinkState.configured)return;
    SRNOS_CANRouterLinkEvent event;
    for(unsigned i=0;i<8 && SRNOS_CANRouterLinkPollEvent(SRNOS_VT03RouterLinkConsumer,&event);++i) {
        if(event.kind==SRNOS_CAN_ROUTER_LINK_EVENT_DEVICE_RESET_REQUIRED) {
            /* A downstream actuator has no ownership over VT input/session. */
            (void)SRNOS_CANRouterLinkAcknowledgeDeviceReset(SRNOS_VT03RouterLinkConsumer,event.entity,event.generation,event.session);
            continue;
        }
        if(event.kind!=SRNOS_CAN_ROUTER_LINK_EVENT_RESET_REQUIRED)continue;
        if(event.generation!=SRNOS_VT03RouterLinkState.generation) {
            SRNOS_VT03RouterLinkState.ready=false;SRNOS_VT03RouterLinkState.generation=event.generation;
            ++SRNOS_VT03RouterLinkState.resets;SRNOS_VT03RouterLinkPendingReset=event.generation;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
            SRNOS_VT03RouterLinkFramer.len=0;
            SRNOS_VT03RouterLinkInvalidatePending=false;
            SRNOS_VT03RouterLinkCancelRequested=false;
#else
            SRNOS_VT03RouterLinkSeenSequence=false;
            SRNOS_VT03RouterLinkInvalidateInput();
#endif
        }
    }
    if(SRNOS_VT03RouterLinkPendingReset) {
        bool cleaned=true;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
        if(SRNOS_VT03RouterLinkChannel) {
            if(!SRNOS_VT03RouterLinkCancelRequested)
                SRNOS_VT03RouterLinkCancelRequested=SRNOS_SerialCancelPending(SRNOS_VT03RouterLinkChannel)==SRNOS_SERIAL_OK;
            SRNOS_SerialStats serial;
            cleaned=SRNOS_VT03RouterLinkCancelRequested &&
                SRNOS_SerialGetStats(SRNOS_VT03RouterLinkChannel,&serial)==SRNOS_SERIAL_OK &&
                serial.tx_completed==serial.tx_accepted;
            cleaned=SRNOS_SerialDiscardRx(SRNOS_VT03RouterLinkChannel)==SRNOS_SERIAL_OK && cleaned;
        }
#endif
        if(cleaned && SRNOS_CANRouterLinkAcknowledgeReset(SRNOS_VT03RouterLinkConsumer,SRNOS_VT03RouterLinkPendingReset))
            SRNOS_VT03RouterLinkPendingReset=0;
    }
    SRNOS_CANRouterLinkStatus router_link;SRNOS_CANRouterLinkPacketStatus packet;
    bool ready=!SRNOS_VT03RouterLinkPendingReset && SRNOS_CANRouterLinkGetStatus(&router_link) &&
        router_link.business_ready && router_link.generation==SRNOS_VT03RouterLinkState.generation &&
        SRNOS_CANRouterLinkGetPacketStatus(&packet) && packet.active;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
    if(ready) {
        if(!SRNOS_VT03RouterLinkChannel) {
            if(SRNOS_SerialActivateDeferred(&SRNOS_VT03RouterLinkState,(SRNOS_SerialPortId)packet.port,
                                           &SRNOS_VT03RouterLinkChannel)!=SRNOS_SERIAL_OK)ready=false;
            else {
                SRNOS_VT03RouterLinkState.port=(SRNOS_SerialPortId)packet.port;
                SRNOS_VT03RouterLinkFramer.a5_callback=SRNOS_VT03RouterLinkForwardA5;
            }
        }
        if(SRNOS_VT03RouterLinkChannel) {
            (void)SRNOS_VT03RouterLinkCheckUART();
            /* A UART outage must invalidate the remote source over the still
             * running RouterLink; do not wait for UART recovery or offline_ms. */
            SRNOS_VT03RouterLinkSendInvalidation();
        }
        SRNOS_SerialStats serial;
        ready=ready && SRNOS_SerialGetStats(SRNOS_VT03RouterLinkChannel,&serial)==SRNOS_SERIAL_OK && serial.hardware_ready;
    }
#endif
    SRNOS_VT03RouterLinkState.ready=ready;
    if(!ready) {
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
        if(SRNOS_VT03RouterLinkChannel)(void)SRNOS_SerialDiscardRx(SRNOS_VT03RouterLinkChannel);
        SRNOS_VT03RouterLinkFramer.len=0;
#endif
        return;
    }
    uint8_t frame[SRNOS_CAN_ROUTER_LINK_PACKET_MAX_BYTES];
    for(unsigned budget=0;budget<SRNOS_CAN_ROUTER_LINK_PACKET_QUEUE_DEPTH;++budget) {
        uint16_t length=0;SRNOS_CANRouterLinkPacketContext context;
        if(SRNOS_CANRouterLinkPacketRead(frame,sizeof(frame),&length,&context)!=SRNOS_CAN_ROUTER_LINK_PACKET_OK)break;
        if(!SRNOS_VT03RouterLinkCurrent(&context)){++SRNOS_VT03RouterLinkState.dropped;break;}
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
        if(!SRNOS_VT03RouterLinkValidateA5(frame,length,0x0310u,300u)){++SRNOS_VT03RouterLinkState.invalid;continue;}
        if(SRNOS_SerialWrite(SRNOS_VT03RouterLinkChannel,frame,length,0)==SRNOS_SERIAL_OK)++SRNOS_VT03RouterLinkState.uart_tx_accepted;
        else ++SRNOS_VT03RouterLinkState.dropped;
#else
        if(SRNOS_VT03RouterLinkSeenSequence && (uint16_t)(context.sequence-SRNOS_VT03RouterLinkLastSequence)!=1u)
            SRNOS_VT03RouterLinkInvalidateInput();
        SRNOS_VT03RouterLinkSeenSequence=true;SRNOS_VT03RouterLinkLastSequence=context.sequence;
        if(length==1 && frame[0]==0){SRNOS_VT03RouterLinkInvalidateInput();continue;}
        if(context.age_ms>=SRNOS_VT03RouterLinkOfflineMs){++SRNOS_VT03RouterLinkState.dropped;SRNOS_VT03RouterLinkInvalidateInput();continue;}
        SRNOS_VT03Dec decoded;
        if(length==21u && SRNOS_VT03Decode21(frame,&decoded)) {
            SRNOS_VT03RouterLinkPublishInput(&decoded,context.received_ms);++SRNOS_VT03RouterLinkState.rc_received;
        } else if(length>=9u && SRNOS_VideoLinkDownlinkSize(length-9u) &&
                  SRNOS_VT03RouterLinkValidateA5(frame,length,0x0311u,(uint16_t)(length-9u))) {
            SRNOS_VideoLinkOnFrameAt(0x0311u,frame+7,(uint16_t)(length-9u),frame[3],NULL,context.received_ms);
            ++SRNOS_VT03RouterLinkState.video_received;
        } else ++SRNOS_VT03RouterLinkState.invalid;
#endif
    }
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
    SRNOS_VT03RouterLinkPollUART(now);
#else
    (void)now;
#endif
}
bool SRNOS_VT03GetRouterLinkStatus(SRNOS_VT03RouterLinkStatus *out) {
    if(!out || !SRNOS_VT03RouterLinkTaskContext())return false;
    taskENTER_CRITICAL();*out=SRNOS_VT03RouterLinkState;taskEXIT_CRITICAL();return true;
}
