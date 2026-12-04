#include "vt03_link_internal.h"
#include "SirinEmbedOS/Services/RemoteControl/VT03/Link.h"
#include "IO/CAN/can_channel_internal.h"
#include "IO/CAN/Link/link_packet_internal.h"
#include "../Input/input_internal.h"
#include "../Message/message_internal.h"
#include "../VideoLink/video_link_internal.h"
#include "../VideoLink/codec.h"
#include "FreeRTOS.h"
#include "task.h"
static SRNOS_VT03LinkStatus SRNOS_VT03LinkState;
static SRNOS_CANLinkConsumer SRNOS_VT03LinkConsumer;
static SRNOS_InputSource SRNOS_VT03LinkSource;
static SRNOS_VT03LinkPublish SRNOS_VT03LinkPublishInput;
static uint16_t SRNOS_VT03LinkOfflineMs, SRNOS_VT03LinkLastSequence;
static uint32_t SRNOS_VT03LinkPendingReset;
static bool SRNOS_VT03LinkSeenSequence;

static bool SRNOS_VT03LinkTaskContext(void) {
    return xPortIsInsideInterrupt() != pdTRUE && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
}
bool SRNOS_VT03LinkConfigValid(const SRNOS_RemoteControlConfig *c) {
    if (!c)
        return false;
    const SRNOS_CANLinkRole role = SRNOS_CANLinkDeclaredConfig()->role;
    if (c->vt03_router_port)
        return role == SRNOS_CAN_LINK_MASTER && !c->vt03_port && c->video_link_enabled &&
               c->vt03_router_port > SRNOS_SERIAL_NONE && c->vt03_router_port < SRNOS_SERIAL_PORT_COUNT &&
               c->vt03_router_port != SRNOS_SERIAL_UART7;
    return true;
}
static SRNOS_SerialStatus SRNOS_VT03LinkSendVideo(const uint8_t *frame, size_t length) {
    if (length != 309u)
        return SRNOS_SERIAL_ARGUMENT;
    const SRNOS_CANLinkPacketResult r = SRNOS_CANLinkPacketWrite(frame, (uint16_t)length);
    return r == SRNOS_CAN_LINK_PACKET_OK     ? SRNOS_SERIAL_OK
           : r == SRNOS_CAN_LINK_PACKET_FULL ? SRNOS_SERIAL_TIMEOUT
                                             : SRNOS_SERIAL_STATE;
}
bool SRNOS_VT03LinkPrepare(const SRNOS_RemoteControlConfig *c, SRNOS_InputSource source,
                           SRNOS_VT03LinkPublish publish) {
    if (!SRNOS_VT03LinkConfigValid(c))
        return false;
    if (!c->vt03_router_port)
        return true;
    if (SRNOS_VT03LinkState.configured)
        return false;
    SRNOS_CANLinkPacketBinding binding = {.kind = SRNOS_CAN_LINK_PACKET_VT03,
                                          .flags = SRNOS_CAN_LINK_PACKET_DUPLEX};
    if (!publish || !SRNOS_VideoLinkPrepareRemote(SRNOS_VT03LinkSendVideo))
        return false;
    binding.requested_port = (uint8_t)c->vt03_router_port;
    SRNOS_VT03LinkSource = source;
    SRNOS_VT03LinkPublishInput = publish;
    SRNOS_VT03LinkState.port = c->vt03_router_port;
    if (!SRNOS_CANLinkBindPacket(&binding) ||
        SRNOS_CANLinkSubscribe(&SRNOS_VT03LinkConsumer) != SRNOS_CAN_LINK_OK)
        return false;
    SRNOS_VT03LinkOfflineMs = c->offline_ms;
    SRNOS_VT03LinkState.configured = true;
    return true;
}
static void SRNOS_VT03LinkInvalidateInput(void) {
    (void)SRNOS_InputInvalidate(SRNOS_VT03LinkSource, SRNOS_INPUT_FRAME_LOST);
    SRNOS_SirinRMTInvalidateTransport(SRNOS_MESSAGE_VIDEO, 0);
    SRNOS_MessageDiscardTransport(SRNOS_MESSAGE_VIDEO, 0);
    SRNOS_VideoLinkResetRemote();
}
static bool SRNOS_VT03LinkCurrent(const SRNOS_CANLinkPacketContext *context) {
    SRNOS_CANLinkStatus s;
    return SRNOS_CANLinkGetStatus(&s) && s.business_ready && s.session == context->session &&
           s.generation == context->generation && s.generation == SRNOS_VT03LinkState.generation;
}
static bool SRNOS_VT03LinkValidateA5(const uint8_t *frame, uint16_t length, uint16_t command,
                                     uint16_t payload) {
    return length == payload + 9u && frame[0] == 0xa5u && SRNOS_VideoLinkU16(frame + 1) == payload &&
           SRNOS_VideoLinkU16(frame + 5) == command && SRNOS_VideoLinkCRC(frame, 4, 0xff, 0x8c) == frame[4] &&
           SRNOS_VideoLinkCRC(frame, length - 2u, 0xffff, 0x8408) == SRNOS_VideoLinkU16(frame + length - 2u);
}
void SRNOS_VT03LinkStep(void) {
    if (!SRNOS_VT03LinkState.configured)
        return;
    SRNOS_CANLinkEvent event;
    for (unsigned i = 0; i < 8 && SRNOS_CANLinkPollEvent(SRNOS_VT03LinkConsumer, &event); ++i) {
        if (event.kind == SRNOS_CAN_LINK_EVENT_DEVICE_RESET_REQUIRED) {
            /* A downstream actuator has no ownership over VT input/session. */
            (void)SRNOS_CANLinkAcknowledgeDeviceReset(SRNOS_VT03LinkConsumer, event.entity, event.generation,
                                                      event.session);
            continue;
        }
        if (event.kind != SRNOS_CAN_LINK_EVENT_RESET_REQUIRED)
            continue;
        if (event.generation != SRNOS_VT03LinkState.generation) {
            SRNOS_VT03LinkState.ready = false;
            SRNOS_VT03LinkState.generation = event.generation;
            ++SRNOS_VT03LinkState.resets;
            SRNOS_VT03LinkPendingReset = event.generation;
            SRNOS_VT03LinkSeenSequence = false;
            SRNOS_VT03LinkInvalidateInput();
        }
    }
    if (SRNOS_VT03LinkPendingReset) {
        if (SRNOS_CANLinkAcknowledgeReset(SRNOS_VT03LinkConsumer, SRNOS_VT03LinkPendingReset))
            SRNOS_VT03LinkPendingReset = 0;
    }
    SRNOS_CANLinkStatus link;
    SRNOS_CANLinkPacketStatus packet;
    bool ready = !SRNOS_VT03LinkPendingReset && SRNOS_CANLinkGetStatus(&link) && link.business_ready &&
                 link.generation == SRNOS_VT03LinkState.generation && SRNOS_CANLinkGetPacketStatus(&packet) &&
                 packet.active;
    SRNOS_VT03LinkState.ready = ready;
    if (!ready)
        return;
    uint8_t frame[SRNOS_CAN_LINK_PACKET_MAX_BYTES];
    for (unsigned budget = 0; budget < SRNOS_CAN_LINK_PACKET_QUEUE_DEPTH; ++budget) {
        uint16_t length = 0;
        SRNOS_CANLinkPacketContext context;
        if (SRNOS_CANLinkPacketRead(frame, sizeof(frame), &length, &context) != SRNOS_CAN_LINK_PACKET_OK)
            break;
        if (!SRNOS_VT03LinkCurrent(&context)) {
            ++SRNOS_VT03LinkState.dropped;
            break;
        }
        if (SRNOS_VT03LinkSeenSequence && (uint16_t)(context.sequence - SRNOS_VT03LinkLastSequence) != 1u)
            SRNOS_VT03LinkInvalidateInput();
        SRNOS_VT03LinkSeenSequence = true;
        SRNOS_VT03LinkLastSequence = context.sequence;
        if (length == 1 && frame[0] == 0) {
            SRNOS_VT03LinkInvalidateInput();
            continue;
        }
        if (context.age_ms >= SRNOS_VT03LinkOfflineMs) {
            ++SRNOS_VT03LinkState.dropped;
            SRNOS_VT03LinkInvalidateInput();
            continue;
        }
        SRNOS_VT03Dec decoded;
        if (length == 21u && SRNOS_VT03Decode21(frame, &decoded)) {
            SRNOS_VT03LinkPublishInput(&decoded, context.received_ms);
            ++SRNOS_VT03LinkState.rc_received;
        } else if (SRNOS_VT03LinkValidateA5(frame, length, 0x0311u, 30u)) {
            SRNOS_VideoLinkOnFrameAt(0x0311u, frame + 7, 30, frame[3], NULL, context.received_ms);
            ++SRNOS_VT03LinkState.video_received;
        } else
            ++SRNOS_VT03LinkState.invalid;
    }
}
bool SRNOS_VT03GetLinkStatus(SRNOS_VT03LinkStatus *out) {
    if (!out || !SRNOS_VT03LinkTaskContext())
        return false;
    taskENTER_CRITICAL();
    *out = SRNOS_VT03LinkState;
    taskEXIT_CRITICAL();
    return true;
}
