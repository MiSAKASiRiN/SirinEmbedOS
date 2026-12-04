#pragma once
#include "SirinEmbedOS/Config.h"
#if SRNOS_NETWORK_EXTENDED_ENABLE
#include "host_comm_internal.h"
#include "SirinEmbedOS/Services/Network.h"

/* Called once during system configuration, before workers start. */
void SRNOS_SirinLinkECMConfigure(const SRNOS_NetworkConfig *network);
bool SRNOS_SirinLinkECMEnabled(void);
const SRNOS_SirinLinkTransport *SRNOS_SirinLinkECMTransport(void);
bool SRNOS_SirinLinkECMLogSubmit(void *user, const uint8_t *data, size_t length);
#endif
