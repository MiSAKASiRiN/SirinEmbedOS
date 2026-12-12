#include "SirinEmbedOS/IO/CAN/RouterLink.h"
#include "../can_startup.h"
#include "SirinEmbedOS/Services/INS.h"
#include "SirinEmbedOS/Services/RemoteControl/VT03/RouterLink.h"

extern "C" SRNOS_CANRouterLinkResult SRNOS_CANRouterLinkSubscribe(SRNOS_CANRouterLinkConsumer *) {
    return SRNOS_CAN_ROUTER_LINK_UNAVAILABLE;
}
extern "C" bool SRNOS_CANRouterLinkPollEvent(SRNOS_CANRouterLinkConsumer, SRNOS_CANRouterLinkEvent *) {
    return false;
}
extern "C" bool SRNOS_CANRouterLinkAcknowledgeReset(SRNOS_CANRouterLinkConsumer, uint32_t) {
    return false;
}
extern "C" bool SRNOS_CANRouterLinkAcknowledgeDeviceReset(SRNOS_CANRouterLinkConsumer, uint8_t, uint32_t, uint64_t) {
    return false;
}
extern "C" bool SRNOS_CANRouterLinkGetDeviceStatus(uint8_t, SRNOS_CANRouterLinkDeviceStatus *) {
    return false;
}
extern "C" bool SRNOS_CANRouterLinkReadTrace(uint32_t *, SRNOS_CANRouterLinkTrace *) {
    return false;
}

template <class T> static bool copy_disabled_status(T *out) {
    if (!SRNOS_CAN_ConfigurationFrozen() || !out)
        return false;
    *out = {};
    return true;
}
extern "C" bool SRNOS_CANRouterLinkGetStatus(SRNOS_CANRouterLinkStatus *out) {
    return copy_disabled_status(out);
}
extern "C" bool SRNOS_CANRouterLinkGetStreamStatus(SRNOS_CANRouterLinkStreamStatus *out) {
    return copy_disabled_status(out);
}
extern "C" bool SRNOS_CANRouterLinkGetPacketStatus(SRNOS_CANRouterLinkPacketStatus *out) {
    return copy_disabled_status(out);
}
extern "C" bool SRNOS_CANRouterLinkGetTraffic(SRNOS_CANRouterLinkTraffic *out) {
    return copy_disabled_status(out);
}

extern "C" bool SRNOS_VT03GetRouterLinkStatus(SRNOS_VT03RouterLinkStatus *) {
    return false;
}
extern "C" bool SRNOS_INSConfigureRemote(const SRNOS_INSRemoteConfig *) {
    return false;
}
extern "C" bool SRNOS_INSGetRemoteStatus(SRNOS_INSRemoteStatus *) {
    return false;
}
extern "C" bool SRNOS_INSGetAttitudeFrom(SRNOS_INSSource source, SRNOS_INSAttitude *out) {
    return source == SRNOS_INS_SOURCE_LOCAL && SRNOS_INSGetAttitude(out);
}
