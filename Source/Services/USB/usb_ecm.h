#ifndef SRNOS_USB_ECM_H
#define SRNOS_USB_ECM_H
#include "SirinEmbedOS/IO/Ethernet/Ethernet.h"
#include "usbd_def.h"
extern USBD_ClassTypeDef SRNOS_USBECMClass;
extern USBD_DescriptorsTypeDef SRNOS_USBECMDescriptors;
void SRNOS_USBECMPrepare(void);
bool SRNOS_USBECMStatus(SRNOS_EthernetStatus *out);
SRNOS_EthernetResult SRNOS_USBECMSend(const void *, uint16_t, uint32_t);
SRNOS_EthernetResult SRNOS_USBECMReceive(SRNOS_EthernetFrame *);
#endif
