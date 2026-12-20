#include "SirinEmbedOS/Config.h"
#include "thread_internal.h"
#include "referee_internal.h"
#include "SirinEmbedOS/Services/Referee/Startup.h"
#include "SirinEmbedOS/Services/Referee/Receiver/RefereeReceiver.h"
#include "cmsis_os2.h"
static bool configured,enabled,started;
int SRNOS_RefereeConfigure(SRNOS_SerialPortId port) {
 if(configured)return -1;
 if(port!=SRNOS_SERIAL_NONE){if(!SRNOS_RefereeBindChannel(SRNOS_SerialGetChannel(port))||!SRNOS_RefereeInit())return -1;enabled=true;}
 configured=true;return 0;
}
uint32_t SRNOS_RefereeHeapBudget(bool enabled) {
 return enabled && !SRNOS_REFEREE_STATIC_D1 ?
     SRNOS_REFEREE_WORKER_STACK_BYTES + SRNOS_REFEREE_WORKER_RESERVE_BYTES : 0u;
}
int SRNOS_RefereeStart(void) {
 if(!configured||started||osKernelGetState()!=osKernelReady)return -1;started=true;
 if(!enabled)return 0;
#if SRNOS_REFEREE_STATIC_D1
 static _Alignas(8) StackType_t stack[SRNOS_REFEREE_WORKER_STACK_BYTES / sizeof(StackType_t)];
 static StaticTask_t tcb;
#endif
 const osThreadAttr_t attr={
  .name="SRNOS_Referee",.stack_size=SRNOS_REFEREE_WORKER_STACK_BYTES,.priority=osPriorityHigh7,
#if SRNOS_REFEREE_STATIC_D1
  .stack_mem=stack,.cb_mem=&tcb,.cb_size=sizeof(tcb),
#endif
 };
 return SRNOS_KernelThreadNew(SRNOS_RefereeTask,NULL,&attr)?0:-1;
}
