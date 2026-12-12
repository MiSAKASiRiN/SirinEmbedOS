#include "can_controller_internal.h"
#include "can_channel_internal.h"
#include "Router/can_router_core_internal.h"
#include "FD/can_fd_internal.h"
#include <string.h>

#define SRNOS_CAN_DEFAULT_CONFIG { SRNOS_CAN_MODE_CLASSIC, 1000000u, 0u, false }
static SRNOS_CANControllerConfig saved[SRNOS_CAN_CONTROLLER_COUNT] = {
    SRNOS_CAN_DEFAULT_CONFIG, SRNOS_CAN_DEFAULT_CONFIG,
    SRNOS_CAN_DEFAULT_CONFIG, SRNOS_CAN_DEFAULT_CONFIG
};
static bool prepared;
#if SRNOS_CAN_ROUTER_LINK_ROLE != SRNOS_CAN_ROUTER_LINK_ROLE_OFF
static bool router_link_declared;
static SRNOS_CANRouterLinkConfig router_link_config;

const SRNOS_CANRouterLinkConfig *SRNOS_CANRouterLinkDeclaredConfig(void)
{
    return &router_link_config;
}

#endif
bool SRNOS_CANChannelIsRemote(SRNOS_CANChannel channel)
{
    return channel >= SRNOS_CAN_CH_REMOTE1 && channel <= SRNOS_CAN_CH_REMOTE4;
}

#if SRNOS_CAN_ROUTER_LINK_ROLE != SRNOS_CAN_ROUTER_LINK_ROLE_OFF
bool SRNOS_CANChannelIsRouterLink(SRNOS_CANChannel channel)
{
    return router_link_config.role != SRNOS_CAN_ROUTER_LINK_DISABLED && channel == router_link_config.local_controller;
}

#endif
bool SRNOS_CANChannelGetInfo(SRNOS_CANChannel channel, SRNOS_CANChannelInfo *out)
{
    if (!out) return false;
    SRNOS_CANChannelInfo info = {SRNOS_CAN_CHANNEL_LOCAL, channel, SRNOS_CAN_CHANNEL_AVAILABLE};
    if (SRNOS_CANChannelIsRemote(channel)) {
        info.location = SRNOS_CAN_CHANNEL_REMOTE;
        info.controller = (uint8_t)(channel - SRNOS_CAN_CH_REMOTE1 + 1u);
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
        if (router_link_config.role != SRNOS_CAN_ROUTER_LINK_MASTER) info.access = SRNOS_CAN_CHANNEL_DISABLED;
        else if (info.controller == router_link_config.router_controller) info.access = SRNOS_CAN_CHANNEL_ROUTER_LINK_RESERVED;
#else
        info.access = SRNOS_CAN_CHANNEL_DISABLED;
#endif
    } else {
        if (channel < 1u || channel > SRNOS_CAN_CONTROLLER_COUNT) return false;
        if (SRNOS_CANChannelIsRouterLink(channel)) info.access = SRNOS_CAN_CHANNEL_ROUTER_LINK_RESERVED;
    }
    *out = info;
    return true;
}

int SRNOS_CANChannelCheckClassic(SRNOS_CANChannel channel, bool adapter)
{
    SRNOS_CANChannelInfo info;
    if (!SRNOS_CANChannelGetInfo(channel, &info)) return SRNOS_CAN_MODE_MISMATCH;
    if (info.access == SRNOS_CAN_CHANNEL_ROUTER_LINK_RESERVED) return SRNOS_CAN_RESERVED;
    if (info.access == SRNOS_CAN_CHANNEL_DISABLED) return SRNOS_CAN_UNAVAILABLE;
    if (info.location == SRNOS_CAN_CHANNEL_REMOTE) return 0;
    return (adapter ? SRNOS_CANControllerAdapterAllowed(info.controller) :
                      SRNOS_CANControllerIsClassic(info.controller)) ? 0 : SRNOS_CAN_MODE_MISMATCH;
}

SRNOS_CANRouterLinkResult SRNOS_CANRouterLinkConfigure(const SRNOS_CANRouterLinkConfig *config)
{
    if (prepared || SRNOS_CAN_ConfigurationFrozen()) return SRNOS_CAN_ROUTER_LINK_FROZEN;
    if (!config || (config->role != SRNOS_CAN_ROUTER_LINK_MASTER && config->role != SRNOS_CAN_ROUTER_LINK_ROUTER) ||
        config->local_controller < 1u || config->local_controller > 3u ||
        (config->role == SRNOS_CAN_ROUTER_LINK_MASTER ?
            (config->router_controller < 1u || config->router_controller > 3u) :
            config->router_controller != 0u)) return SRNOS_CAN_ROUTER_LINK_INVALID;
#if SRNOS_CAN_ROUTER_LINK_ROLE != SRNOS_CAN_ROUTER_LINK_ROLE_OFF
    if (config->role != SRNOS_CAN_ROUTER_LINK_ROLE) return SRNOS_CAN_ROUTER_LINK_UNAVAILABLE;
    if (router_link_declared) {
        return config->role == router_link_config.role && config->local_controller == router_link_config.local_controller &&
               config->router_controller == router_link_config.router_controller ? SRNOS_CAN_ROUTER_LINK_OK : SRNOS_CAN_ROUTER_LINK_CONFLICT;
    }
    if (SRNOS_CANRouterCoreHasRegistrations(config->local_controller) ||
        SRNOS_CANFDCoreHasRegistrations(config->local_controller)) return SRNOS_CAN_ROUTER_LINK_CONFLICT;
    router_link_config = *config;
    router_link_declared = true;
    return SRNOS_CAN_ROUTER_LINK_OK;
#else
    return SRNOS_CAN_ROUTER_LINK_UNAVAILABLE;
#endif
}

bool SRNOS_CANRouterLinkGetConfig(SRNOS_CANRouterLinkConfig *out)
{
    if (!out || !SRNOS_CAN_ConfigurationFrozen()) return false;
#if SRNOS_CAN_ROUTER_LINK_ROLE != SRNOS_CAN_ROUTER_LINK_ROLE_OFF
    *out = router_link_config;
#else
    *out = (SRNOS_CANRouterLinkConfig){0};
#endif
    return true;
}

#if SRNOS_CAN_ROUTER_LINK_ROLE != SRNOS_CAN_ROUTER_LINK_ROLE_OFF
bool SRNOS_CANRouterLinkControllersValid(const SRNOS_CANControllerConfig configs[SRNOS_CAN_CONTROLLER_COUNT])
{
    if (!configs) return false;
    if (!router_link_declared) return true;
    const uint8_t ch = router_link_config.local_controller;
    return configs[ch - 1u].mode == SRNOS_CAN_MODE_FD && configs[ch - 1u].brs &&
           !SRNOS_CANRouterCoreHasRegistrations(ch) && !SRNOS_CANFDCoreHasRegistrations(ch);
}

#endif
static bool nominal_rate(uint32_t rate)
{
    return rate==125000u || rate==250000u || rate==500000u || rate==1000000u;
}
bool SRNOS_CANControllerConfigValid(uint8_t channel, const SRNOS_CANControllerConfig *c)
{
    if(channel<1u || channel>SRNOS_CAN_CONTROLLER_COUNT || !c || !nominal_rate(c->nominal_bitrate))return false;
    if(c->mode==SRNOS_CAN_MODE_CLASSIC)return !c->brs && c->data_bitrate==0u;
    if(c->mode!=SRNOS_CAN_MODE_FD)return false;
    if(!c->brs)return c->data_bitrate==c->nominal_bitrate;
    return c->data_bitrate>=c->nominal_bitrate &&
        (c->data_bitrate==500000u || c->data_bitrate==1000000u ||
         c->data_bitrate==2000000u || c->data_bitrate==4000000u ||
         c->data_bitrate==5000000u || c->data_bitrate==8000000u);
}
bool SRNOS_CANControllerPrepare(const SRNOS_CANControllerConfig configs[SRNOS_CAN_CONTROLLER_COUNT])
{
    if(!configs || prepared || SRNOS_CAN_ConfigurationFrozen() || !SRNOS_CANRouterLinkControllersValid(configs))return false;
    for(uint8_t ch=1u;ch<=SRNOS_CAN_CONTROLLER_COUNT;++ch) {
        const SRNOS_CANControllerConfig *c=&configs[ch-1u];
        if(!SRNOS_CANControllerConfigValid(ch,c) ||
           !SRNOS_CANRouterCoreConfigurationCompatible(ch,c) ||
           (c->mode==SRNOS_CAN_MODE_CLASSIC && SRNOS_CANFDCoreHasRegistrations(ch)))return false;
    }
    memcpy(saved,configs,sizeof(saved));
    prepared=true;
    return true;
}
const SRNOS_CANControllerConfig *SRNOS_CANControllerConfigOf(uint8_t channel)
{
    return channel>=1u && channel<=SRNOS_CAN_CONTROLLER_COUNT?&saved[channel-1u]:NULL;
}
bool SRNOS_CANControllerGetConfig(uint8_t channel, SRNOS_CANControllerConfig *out)
{
    const SRNOS_CANControllerConfig *c=SRNOS_CANControllerConfigOf(channel);
    if(!out || !c || !SRNOS_CAN_ConfigurationFrozen())return false;
    *out=*c;return true;
}
bool SRNOS_CANControllerIsClassic(uint8_t channel)
{
    const SRNOS_CANControllerConfig *c=SRNOS_CANControllerConfigOf(channel);
    return c && c->mode==SRNOS_CAN_MODE_CLASSIC;
}
bool SRNOS_CANControllerIsFD(uint8_t channel)
{
    const SRNOS_CANControllerConfig *c=SRNOS_CANControllerConfigOf(channel);
    return c && c->mode==SRNOS_CAN_MODE_FD;
}
bool SRNOS_CANControllerAdapterAllowed(uint8_t channel)
{
    const SRNOS_CANControllerConfig *c=SRNOS_CANControllerConfigOf(channel);
    return c && c->mode==SRNOS_CAN_MODE_CLASSIC && c->nominal_bitrate==1000000u;
}
uint8_t SRNOS_CANFDLengthToDlc(uint8_t length)
{
    if(length<=8u)return length;
    switch(length) {
    case 12:return 9;case 16:return 10;case 20:return 11;case 24:return 12;
    case 32:return 13;case 48:return 14;case 64:return 15;default:return 0xff;
    }
}
uint8_t SRNOS_CANFDDlcToLength(uint8_t dlc)
{
    static const uint8_t lengths[16]={0,1,2,3,4,5,6,7,8,12,16,20,24,32,48,64};
    return dlc<16u?lengths[dlc]:0xff;
}
