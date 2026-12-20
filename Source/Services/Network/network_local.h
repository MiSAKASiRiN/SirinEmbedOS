#ifndef SRNOS_NETWORK_LOCAL_H
#define SRNOS_NETWORK_LOCAL_H
#include "SirinEmbedOS/Services/Network.h"
#include "lwip/netif.h"
bool SRNOS_NetworkLocalInitialize(const SRNOS_NetworkConfig *, struct netif *);
bool SRNOS_NetworkTCPInitialize(const SRNOS_NetworkConfig *config, struct netif *interface);
void SRNOS_NetworkTCPStep(void);
void SRNOS_NetworkTCPReset(void);
#endif
