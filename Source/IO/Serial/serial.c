#include "SirinEmbedOS/Config.h"
#if SRNOS_REFEREE_STATIC_D1
#include "SirinEmbedOS/Kernel/System.h"
#endif
#include "thread_internal.h"
#include "serial_internal.h"
#include "cmsis_os2.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include <string.h>
#define SRNOS_SERIAL_RX_SIZE 1024u
#define SRNOS_SERIAL_TX_DEPTH 4u
typedef struct { uint16_t size; uint8_t bytes[SRNOS_SERIAL_MAX_WRITE]; } SRNOS_SerialPacket;
_Static_assert(SRNOS_SERIAL_TX_DEPTH * sizeof(SRNOS_SerialPacket) + 2u * sizeof(StaticQueue_t) + 64u <=
    SRNOS_SERIAL_CHANNEL_HEAP_RESERVE_BYTES, "Serial channel heap reserve must cover queue, mutex and allocator overhead");
uint32_t SRNOS_SerialHeapBudget(size_t channel_count)
{
 if(!channel_count)return 0u;
 if(channel_count>=SRNOS_SERIAL_PORT_COUNT)return UINT32_MAX;
 return SRNOS_SERIAL_WORKER_STACK_BYTES + SRNOS_SERIAL_WORKER_RESERVE_BYTES +
     (uint32_t)channel_count * SRNOS_SERIAL_CHANNEL_HEAP_RESERVE_BYTES;
}
struct SRNOS_SerialChannel {
 SRNOS_SerialConfig config;
 const void *owner;
 volatile bool configured;
 volatile bool active, tx_done, error, cancel_tx;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
 volatile bool start_pending;
#endif
 uint32_t tx_started_ms, recover_after_ms;
 volatile uint32_t last_activity_ms;
 volatile uint32_t rx_head, rx_tail;
 uint8_t rx[SRNOS_SERIAL_RX_SIZE];
 osMutexId_t gate;
 osMessageQueueId_t tx_queue;
 osSemaphoreId_t rx_event, tx_event;
 StaticSemaphore_t rx_event_storage, tx_event_storage;
 volatile SRNOS_SerialStats stats;
};
static SRNOS_SerialChannel channels[SRNOS_SERIAL_CHANNEL_COUNT];
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
/* Reserve one queue/mutex, not one set per candidate port. Semaphore control
 * blocks must stay at their original addresses after creation; the selected
 * channel retains these handles instead of copying live RTOS objects. */
static struct {
 SRNOS_SerialConfig config;
 const void *owner;
 SRNOS_SerialChannel *channel;
 uint8_t available_mask;
 osMutexId_t gate;
 osMessageQueueId_t tx_queue;
 osSemaphoreId_t rx_event, tx_event;
 StaticSemaphore_t rx_event_storage, tx_event_storage;
} deferred;
#endif
static bool frozen, started;
static osThreadId_t worker;
static uint32_t ticks(uint32_t ms) {
 if(ms==UINT32_MAX) return osWaitForever;
 return (uint32_t)(((uint64_t)ms*osKernelGetTickFreq()+999u)/1000u);
}
static uint32_t now_ms(void) { return (uint32_t)((uint64_t)osKernelGetTickCount()*1000u/osKernelGetTickFreq()); }
/* One deadline covers lock acquisition and the entire public operation. */
static bool timeout_valid(uint32_t ms) { return ms<=INT32_MAX || ms==UINT32_MAX; }
static uint32_t remaining(uint32_t start,uint32_t timeout) {
 if(timeout==UINT32_MAX)return UINT32_MAX;
 uint32_t elapsed=now_ms()-start;return elapsed>=timeout?0:timeout-elapsed;
}
static void notify(osSemaphoreId_t event) { if(event)(void)osSemaphoreRelease(event); }
static void wait_event(osSemaphoreId_t event,uint32_t timeout) {
 if(timeout)(void)osSemaphoreAcquire(event,ticks(timeout));
}
static bool task_context(void) { return !SRNOS_SerialBoardIsInISR() && osKernelGetState()==osKernelRunning; }
static bool valid(const SRNOS_SerialChannel *c) {
 for(size_t i=0;i<SRNOS_SERIAL_CHANNEL_COUNT;i++) if(c==&channels[i]) return c->configured;
 return false;
}
SRNOS_SerialStatus SRNOS_SerialValidate(const SRNOS_SerialConfig *cfg,size_t n) {
 if((n&&!cfg)||n>=SRNOS_SERIAL_PORT_COUNT) return SRNOS_SERIAL_ARGUMENT;
 uint32_t used=0;
 for(size_t i=0;i<n;i++) {
  const SRNOS_SerialConfig *c=&cfg[i];
  if(c->port<=SRNOS_SERIAL_NONE||c->port>=SRNOS_SERIAL_PORT_COUNT||!c->baud_rate||c->baud_rate>2000000u||
    (c->data_bits!=7&&c->data_bits!=8)||(c->stop_bits!=1&&c->stop_bits!=2)||
    c->parity>SRNOS_SERIAL_PARITY_ODD||c->parity<0||(!c->rx_enabled&&!c->tx_enabled)||
    c->mode!=(c->port==SRNOS_SERIAL_UART7?SRNOS_SERIAL_RS485:SRNOS_SERIAL_DUPLEX)) return SRNOS_SERIAL_ARGUMENT;
  if(used&(1u<<c->port)) return SRNOS_SERIAL_CONFLICT;
  used|=1u<<c->port;
 }
 return SRNOS_SERIAL_OK;
}
SRNOS_SerialStatus SRNOS_SerialConfigure(const SRNOS_SerialConfig *cfg,size_t n) {
 if(frozen) return SRNOS_SERIAL_FROZEN;
 SRNOS_SerialStatus s=SRNOS_SerialValidate(cfg,n); if(s) return s;
 for(size_t i=0;i<n;i++){
  SRNOS_SerialChannel *c=&channels[SRNOS_SerialPortIndex(cfg[i].port)];
  c->config=cfg[i];c->configured=true;
 }
 frozen=true; return SRNOS_SERIAL_OK;
}
static SRNOS_SerialChannel *lookup(SRNOS_SerialPortId p) {
 size_t index=SRNOS_SerialPortIndex(p);
 return index<SRNOS_SERIAL_CHANNEL_COUNT&&channels[index].configured?&channels[index]:NULL;
}
SRNOS_SerialChannel *SRNOS_SerialGetChannel(SRNOS_SerialPortId p) {
 SRNOS_SerialChannel *c=lookup(p);
 return !started&&c&&!c->owner?c:NULL;
}
const SRNOS_SerialConfig *SRNOS_SerialBoardConfig(SRNOS_SerialPortId p) {
 const SRNOS_SerialChannel *c=lookup(p);return c?&c->config:NULL;
}
const SRNOS_SerialConfig *SRNOS_SerialGetConfig(const SRNOS_SerialChannel *c) { return valid(c)?&c->config:NULL; }
SRNOS_SerialStatus SRNOS_SerialClaim(SRNOS_SerialChannel *c,const void *owner) {
 if(started) return SRNOS_SERIAL_FROZEN;
 if(!valid(c)||!owner) return SRNOS_SERIAL_ARGUMENT;
 if(c->owner&&c->owner!=owner) return SRNOS_SERIAL_CONFLICT;
 c->owner=owner;return SRNOS_SERIAL_OK;
}
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
static bool SRNOS_SerialConfigEqual(const SRNOS_SerialConfig *a,const SRNOS_SerialConfig *b) {
 return a->port==b->port && a->baud_rate==b->baud_rate && a->data_bits==b->data_bits &&
     a->stop_bits==b->stop_bits && a->parity==b->parity && a->mode==b->mode &&
     a->rx_enabled==b->rx_enabled && a->tx_enabled==b->tx_enabled && a->rx_inverted==b->rx_inverted;
}
SRNOS_SerialStatus SRNOS_SerialReserveDeferred(const SRNOS_SerialConfig *config,const void *owner,uint8_t *mask) {
 if(!config||!owner||!mask)return SRNOS_SERIAL_ARGUMENT;
 *mask=0;
 const osKernelState_t state=osKernelGetState();
 if(started||(state!=osKernelInactive&&state!=osKernelReady))return SRNOS_SERIAL_FROZEN;
 if(!frozen||SRNOS_SerialBoardIsInISR())return SRNOS_SERIAL_STATE;
 if(config->port!=SRNOS_SERIAL_NONE||config->mode!=SRNOS_SERIAL_DUPLEX||!config->rx_enabled||!config->tx_enabled)
  return SRNOS_SERIAL_ARGUMENT;
 SRNOS_SerialConfig candidate=*config;candidate.port=SRNOS_SERIAL_USART1;
 SRNOS_SerialStatus status=SRNOS_SerialValidate(&candidate,1);if(status)return status;
 if(deferred.owner) {
  if(deferred.owner!=owner||!SRNOS_SerialConfigEqual(config,&deferred.config))return SRNOS_SERIAL_CONFLICT;
  *mask=deferred.available_mask;return SRNOS_SERIAL_OK;
 }
 uint8_t available=0;
 for(unsigned i=0;i<SRNOS_SERIAL_CHANNEL_COUNT;i++)
  if(i!=SRNOS_SerialPortIndex(SRNOS_SERIAL_UART7)&&!channels[i].configured)available|=(uint8_t)(1u<<i);
 if(!available)return SRNOS_SERIAL_CONFLICT;
 deferred.config=*config;deferred.owner=owner;deferred.available_mask=available;
 *mask=available;return SRNOS_SERIAL_OK;
}
SRNOS_SerialStatus SRNOS_SerialActivateDeferred(const void *owner,SRNOS_SerialPortId port,SRNOS_SerialChannel **out) {
 if(!out)return SRNOS_SERIAL_ARGUMENT;
 *out=NULL;
 if(!started||!task_context())return SRNOS_SERIAL_STATE;
 size_t index=SRNOS_SerialPortIndex(port);
 if(!owner||index>=SRNOS_SERIAL_CHANNEL_COUNT)return SRNOS_SERIAL_ARGUMENT;
 SRNOS_SerialStatus result=SRNOS_SERIAL_OK;SRNOS_SerialChannel *selected=NULL;
 taskENTER_CRITICAL();
 if(owner!=deferred.owner||!(deferred.available_mask&(1u<<index)))result=SRNOS_SERIAL_CONFLICT;
 else if(deferred.channel) {
  if(deferred.channel->config.port!=port)result=SRNOS_SERIAL_FROZEN;
  else selected=deferred.channel;
 } else if(channels[index].configured)result=SRNOS_SERIAL_CONFLICT;
 else if(!deferred.gate||!deferred.tx_queue||!deferred.rx_event||!deferred.tx_event||!worker)result=SRNOS_SERIAL_STATE;
 else {
  selected=&channels[index];selected->config=deferred.config;selected->config.port=port;selected->owner=owner;
  selected->gate=deferred.gate;selected->tx_queue=deferred.tx_queue;
  selected->rx_event=deferred.rx_event;selected->tx_event=deferred.tx_event;
  selected->stats.last_error=SRNOS_SERIAL_STATE;selected->start_pending=true;
  /* Publish only after all fields/handles are usable by the worker/IRQ. */
  __atomic_store_n(&selected->configured,true,__ATOMIC_RELEASE);
  deferred.channel=selected;
 }
 taskEXIT_CRITICAL();
 if(selected){*out=selected;(void)osThreadFlagsSet(worker,1u);}
 return result;
}
#endif
size_t SRNOS_SerialDmaDelta(size_t *cursor,size_t pos,size_t size) {
 if(!cursor||!size||pos>size||*cursor>=size) return 0;
 pos%=size; size_t delta=(pos+size-*cursor)%size; *cursor=pos; return delta;
}
size_t SRNOS_SerialDmaAdvance(SRNOS_SerialDmaCursor *c,size_t pos,size_t size,bool complete) {
 if(!c||!size||pos>size||c->position>=size)return 0;
 pos%=size;size_t old=c->position;
 size_t n=SRNOS_SerialDmaDelta(&c->position,pos,size);
 if(pos<old)c->wrap_accounted=true;
 if(complete){if(!c->wrap_accounted)n+=size;c->wrap_accounted=false;}
 return n;
}
void SRNOS_SerialOnRx(SRNOS_SerialPortId p,const uint8_t *data,size_t len) {
 SRNOS_SerialChannel *c=lookup(p); if(!c)return;
 for(size_t i=0;i<len;i++) {
  uint32_t head=__atomic_load_n(&c->rx_head,__ATOMIC_RELAXED);
  uint32_t tail=__atomic_load_n(&c->rx_tail,__ATOMIC_ACQUIRE);
  if(head-tail==SRNOS_SERIAL_RX_SIZE){c->stats.rx_overflow++;continue;}
  c->rx[head%SRNOS_SERIAL_RX_SIZE]=data[i];__atomic_store_n(&c->rx_head,head+1u,__ATOMIC_RELEASE);
  c->stats.rx_bytes++;
 }
 c->last_activity_ms=now_ms();
 if(len)notify(c->rx_event);
}
void SRNOS_SerialOnTxComplete(SRNOS_SerialPortId p) {
 SRNOS_SerialChannel *c=lookup(p);if(!c)return;
 c->tx_done=true; c->last_activity_ms=now_ms();
 notify(c->tx_event);
 if(worker)osThreadFlagsSet(worker,1u);
}
void SRNOS_SerialOnError(SRNOS_SerialPortId p) {
 SRNOS_SerialChannel *c=lookup(p);if(!c)return;
 c->stats.hardware_errors++;c->stats.hardware_ready=false;c->stats.last_error=SRNOS_SERIAL_IO;if(!c->error)c->recover_after_ms=now_ms();c->error=true;notify(c->rx_event);notify(c->tx_event);if(worker)osThreadFlagsSet(worker,1u);
}
static void serial_service_step(void) {
 SRNOS_SerialPacket packet;
  for(size_t i=0;i<SRNOS_SERIAL_CHANNEL_COUNT;i++) {
   SRNOS_SerialChannel *c=&channels[i]; if(!c->configured)continue;
   uint32_t before=c->stats.tx_completed;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
   if(c->start_pending) {
    c->start_pending=false;
    if(SRNOS_SerialBoardStart(&c->config)){c->error=true;c->stats.last_error=SRNOS_SERIAL_IO;}
    else {c->stats.hardware_ready=true;c->stats.last_error=SRNOS_SERIAL_OK;}
   }
#endif
   if(c->cancel_tx) {
    if(c->active){SRNOS_SerialBoardAbortTx(c->config.port);c->active=false;c->stats.tx_errors++;c->stats.tx_completed++;}
    c->tx_done=false;
    while(osMessageQueueGet(c->tx_queue,&packet,NULL,0)==osOK){c->stats.tx_errors++;c->stats.tx_completed++;}
    c->cancel_tx=false;
   }
   if(c->error && (int32_t)(now_ms()-c->recover_after_ms)>=0) {
    c->error=false;
    if(c->active){SRNOS_SerialBoardAbortTx(c->config.port);c->active=false;c->stats.tx_errors++;c->stats.tx_completed++;}
    c->tx_done=false;
    if(SRNOS_SerialBoardRecover(c->config.port)){c->error=true;c->recover_after_ms=now_ms()+100u;c->stats.hardware_ready=false;c->stats.last_error=SRNOS_SERIAL_IO;}
    else {c->stats.recoveries++;c->stats.hardware_ready=true;c->stats.last_error=SRNOS_SERIAL_OK;}
   }
   if(c->active&&c->tx_done) {c->tx_done=false;c->active=false;c->stats.tx_completed++;}
   if(c->active && now_ms()-c->tx_started_ms > 100u+(SRNOS_SERIAL_MAX_WRITE*12000u/c->config.baud_rate)) {
    SRNOS_SerialBoardAbortTx(c->config.port); c->active=false;c->stats.tx_errors++;c->stats.tx_completed++;
   }
   if(!c->active)c->tx_done=false;
   if(!c->active&&!c->error&&osMessageQueueGet(c->tx_queue,&packet,NULL,0)==osOK) {
    c->tx_done=false;c->active=true;c->tx_started_ms=now_ms();
    if(SRNOS_SerialBoardTransmit(c->config.port,packet.bytes,packet.size)) {
     c->active=false;c->stats.tx_errors++;c->stats.tx_completed++;
    }
   }
   if(c->stats.tx_completed!=before)notify(c->tx_event);
  }
}
static void serial_step(void *arg){(void)arg;serial_service_step();}
static uint32_t serial_next_wait(void) {
 uint32_t now=now_ms(),wait=UINT32_MAX;
 for(size_t i=0;i<SRNOS_SERIAL_CHANNEL_COUNT;i++) {
  SRNOS_SerialChannel *c=&channels[i];if(!c->configured)continue;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
  if(c->start_pending)return 0;
#endif
  if(c->cancel_tx || c->tx_done || (!c->active&&!c->error&&osMessageQueueGetCount(c->tx_queue)))return 0;
  uint32_t deadline=0;
  if(c->error)deadline=c->recover_after_ms;
  else if(c->active)deadline=c->tx_started_ms+101u+(SRNOS_SERIAL_MAX_WRITE*12000u/c->config.baud_rate);
  else continue;
  int32_t left=(int32_t)(deadline-now);if(left<=0)return 0;
  if((uint32_t)left<wait)wait=(uint32_t)left;
 }
 return wait;
}
static bool serial_wait(void *arg){(void)arg;(void)osThreadFlagsWait(1u,osFlagsWaitAny,ticks(serial_next_wait()));return true;}
static void serial_worker(void *arg) {
 (void)arg;
 for(size_t i=0;i<SRNOS_SERIAL_CHANNEL_COUNT;i++) {
  if(channels[i].configured){
   if(SRNOS_SerialBoardStart(&channels[i].config)){channels[i].error=true;channels[i].stats.last_error=SRNOS_SERIAL_IO;}
   else {channels[i].stats.hardware_ready=true;channels[i].stats.last_error=SRNOS_SERIAL_OK;}
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
   channels[i].start_pending=false;
#endif
  }
 }
 const SRNOS_InternalLoop loop={serial_step,serial_wait,NULL,0,false};
 SRNOS_KernelRunLoop(&loop);
}
SRNOS_SerialStatus SRNOS_SerialStart(void) {
 if(started)return SRNOS_SERIAL_FROZEN;
 if(!frozen||osKernelGetState()!=osKernelReady)return SRNOS_SERIAL_STATE;
 for(size_t i=0;i<SRNOS_SERIAL_CHANNEL_COUNT;i++)if(channels[i].configured&&!channels[i].owner)return SRNOS_SERIAL_STATE;
#if SRNOS_REFEREE_STATIC_D1
 const SRNOS_SystemConfig *system=SRNOS_SystemGetConfig();
 if(!system)return SRNOS_SERIAL_STATE;
 static StaticSemaphore_t referee_gate;
 static StaticQueue_t referee_queue;
 static SRNOS_SerialPacket referee_packets[SRNOS_SERIAL_TX_DEPTH];
#endif
 started=true; bool any=false;
 const osMutexAttr_t mutex={.name="SRNOS_Serial",.attr_bits=osMutexRecursive|osMutexPrioInherit};
 for(size_t i=0;i<SRNOS_SERIAL_CHANNEL_COUNT;i++) {
  SRNOS_SerialChannel *c=&channels[i];if(!c->configured)continue;any=true;
  osMutexAttr_t gate_attr=mutex;
  osMessageQueueAttr_t tx_queue_attr={0};
#if SRNOS_REFEREE_STATIC_D1
  if(c->config.port==system->referee_port) {
   gate_attr.cb_mem=&referee_gate;
   gate_attr.cb_size=sizeof(referee_gate);
   tx_queue_attr.cb_mem=&referee_queue;
   tx_queue_attr.cb_size=sizeof(referee_queue);
   tx_queue_attr.mq_mem=referee_packets;
   tx_queue_attr.mq_size=sizeof(referee_packets);
  }
#endif
  c->gate=osMutexNew(&gate_attr);
  c->tx_queue=osMessageQueueNew(SRNOS_SERIAL_TX_DEPTH,sizeof(SRNOS_SerialPacket),&tx_queue_attr);
  const osSemaphoreAttr_t rx_attr={.cb_mem=&c->rx_event_storage,.cb_size=sizeof(c->rx_event_storage)};
  const osSemaphoreAttr_t tx_attr={.cb_mem=&c->tx_event_storage,.cb_size=sizeof(c->tx_event_storage)};
  c->rx_event=osSemaphoreNew(1,0,&rx_attr);c->tx_event=osSemaphoreNew(1,0,&tx_attr);
  if(!c->gate||!c->tx_queue||!c->rx_event||!c->tx_event)return SRNOS_SERIAL_IO;
 }
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
 if(deferred.owner) {
  any=true;
  deferred.gate=osMutexNew(&mutex);
  deferred.tx_queue=osMessageQueueNew(SRNOS_SERIAL_TX_DEPTH,sizeof(SRNOS_SerialPacket),NULL);
  const osSemaphoreAttr_t rx_attr={.cb_mem=&deferred.rx_event_storage,.cb_size=sizeof(deferred.rx_event_storage)};
  const osSemaphoreAttr_t tx_attr={.cb_mem=&deferred.tx_event_storage,.cb_size=sizeof(deferred.tx_event_storage)};
  deferred.rx_event=osSemaphoreNew(1,0,&rx_attr);deferred.tx_event=osSemaphoreNew(1,0,&tx_attr);
  if(!deferred.gate||!deferred.tx_queue||!deferred.rx_event||!deferred.tx_event)return SRNOS_SERIAL_IO;
 }
#endif
 if(any){const osThreadAttr_t attr={.name="SRNOS_Serial",.stack_size=SRNOS_SERIAL_WORKER_STACK_BYTES,.priority=osPriorityHigh7};
  worker=SRNOS_KernelThreadNew(serial_worker,NULL,&attr);if(!worker)return SRNOS_SERIAL_IO;}
 return SRNOS_SERIAL_OK;
}
static SRNOS_SerialStatus lock(SRNOS_SerialChannel *c,uint32_t timeout) {
 if(!valid(c)||!started||!task_context())return SRNOS_SERIAL_STATE;
 return osMutexAcquire(c->gate,ticks(timeout))==osOK?SRNOS_SERIAL_OK:SRNOS_SERIAL_TIMEOUT;
}
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
SRNOS_SerialStatus SRNOS_SerialCancelPending(SRNOS_SerialChannel *c) {
 SRNOS_SerialStatus status=lock(c,0);if(status)return status;
 c->cancel_tx=true;(void)osThreadFlagsSet(worker,1u);
 osMutexRelease(c->gate);return SRNOS_SERIAL_OK;
}
#endif
static size_t pop(SRNOS_SerialChannel *c,uint8_t *out,size_t n) {
 size_t i=0;uint32_t tail=__atomic_load_n(&c->rx_tail,__ATOMIC_RELAXED);
 uint32_t head=__atomic_load_n(&c->rx_head,__ATOMIC_ACQUIRE);
 while(i<n&&tail!=head){out[i++]=c->rx[tail%SRNOS_SERIAL_RX_SIZE];tail++;}
 __atomic_store_n(&c->rx_tail,tail,__ATOMIC_RELEASE);return i;
}
SRNOS_SerialStatus SRNOS_SerialRead(SRNOS_SerialChannel *c,void *out,size_t cap,size_t *received,uint32_t timeout) {
 if(!received||!out||!cap||!timeout_valid(timeout))return SRNOS_SERIAL_ARGUMENT;*received=0;
 uint32_t start=now_ms();
 for(;;){
  SRNOS_SerialStatus s=lock(c,remaining(start,timeout));if(s)return s;
  if(!c->config.rx_enabled){osMutexRelease(c->gate);return SRNOS_SERIAL_STATE;}
  *received=pop(c,out,cap);
  if(c->rx_head!=c->rx_tail)notify(c->rx_event);
  osMutexRelease(c->gate);
  if(*received)return SRNOS_SERIAL_OK;
  uint32_t left=remaining(start,timeout);if(!left)return SRNOS_SERIAL_TIMEOUT;
  /* Binary token persists if RX races the predicate check and wait. Read
   * releases the gate, so an idle receiver cannot block full-duplex TX. */
  wait_event(c->rx_event,left);
 }
}
SRNOS_SerialStatus SRNOS_SerialWrite(SRNOS_SerialChannel *c,const void *data,size_t n,uint32_t timeout) {
 if(!data||!n||n>SRNOS_SERIAL_MAX_WRITE||!timeout_valid(timeout))return SRNOS_SERIAL_ARGUMENT;
 uint32_t start=now_ms();SRNOS_SerialStatus s=lock(c,timeout);if(s)return s;
 if(!c->config.tx_enabled||c->cancel_tx){osMutexRelease(c->gate);return SRNOS_SERIAL_STATE;}
 SRNOS_SerialPacket p={.size=(uint16_t)n};memcpy(p.bytes,data,n);
 if(osMessageQueuePut(c->tx_queue,&p,0,ticks(remaining(start,timeout)))!=osOK)s=SRNOS_SERIAL_TIMEOUT;
 else {c->stats.tx_accepted++;osThreadFlagsSet(worker,1u);}
 osMutexRelease(c->gate);return s;
}
SRNOS_SerialStatus SRNOS_SerialFlush(SRNOS_SerialChannel *c,uint32_t timeout) {
 if(!timeout_valid(timeout))return SRNOS_SERIAL_ARGUMENT;
 uint32_t start=now_ms();SRNOS_SerialStatus s=lock(c,timeout);if(s)return s;
 while(c->stats.tx_completed!=c->stats.tx_accepted){
  uint32_t left=remaining(start,timeout);if(!left){s=SRNOS_SERIAL_TIMEOUT;break;}
  wait_event(c->tx_event,left);
 }
 if(!s&&c->stats.tx_errors)s=SRNOS_SERIAL_IO;
 osMutexRelease(c->gate);return s;
}
SRNOS_SerialStatus SRNOS_SerialDiscardRx(SRNOS_SerialChannel *c) {
 SRNOS_SerialStatus s=lock(c,0);if(s)return s;
 __atomic_store_n(&c->rx_tail,__atomic_load_n(&c->rx_head,__ATOMIC_ACQUIRE),__ATOMIC_RELEASE);
 osMutexRelease(c->gate);return SRNOS_SERIAL_OK;
}
SRNOS_SerialStatus SRNOS_SerialTransceive(SRNOS_SerialChannel *c,const SRNOS_SerialTransaction *t,size_t *received) {
 if(!t||!received||(t->rx_capacity&&!t->rx_data)||!timeout_valid(t->queue_timeout_ms)||
    !timeout_valid(t->response_timeout_ms))return SRNOS_SERIAL_ARGUMENT;
 *received=0;
 uint32_t queued=now_ms();SRNOS_SerialStatus s=lock(c,t->queue_timeout_ms);if(s)return s;
 if((t->rx_capacity&&!c->config.rx_enabled)||c->cancel_tx){osMutexRelease(c->gate);return SRNOS_SERIAL_STATE;}
 uint32_t errors=c->stats.tx_errors;
 s=SRNOS_SerialFlush(c,remaining(queued,t->queue_timeout_ms));
 if(s==SRNOS_SERIAL_IO&&c->stats.tx_errors==errors)s=SRNOS_SERIAL_OK;
 if(s)goto done;
 uint32_t silence=t->silence_us/1000u+(t->silence_us%1000u!=0);
 for(;;){
  uint32_t quiet=now_ms()-c->last_activity_ms;if(quiet>=silence)break;
  uint32_t left=remaining(queued,t->queue_timeout_ms);if(!left){s=SRNOS_SERIAL_TIMEOUT;goto done;}
  uint32_t until_quiet=silence-quiet;if(until_quiet<left)left=until_quiet;
  wait_event(c->rx_event,left);
 }
 SRNOS_SerialDiscardRx(c);
 s=SRNOS_SerialWrite(c,t->tx_data,t->tx_size,remaining(queued,t->queue_timeout_ms));if(s)goto done;
 s=SRNOS_SerialFlush(c,remaining(queued,t->queue_timeout_ms));
 if(s==SRNOS_SERIAL_TIMEOUT){c->cancel_tx=true;osThreadFlagsSet(worker,1u);}
 if(s==SRNOS_SERIAL_IO&&c->stats.tx_errors==errors)s=SRNOS_SERIAL_OK;
 if(s||!t->rx_capacity)goto done;
 uint32_t start=now_ms(),last=start;
 for(;;){
  size_t n=pop(c,(uint8_t*)t->rx_data+*received,t->rx_capacity-*received);*received+=n;if(n)last=now_ms();
  if(t->match){int m=t->match(t->rx_data,*received,t->match_context);if(m>0){if((size_t)m>*received)s=SRNOS_SERIAL_IO;else *received=(size_t)m;break;}if(m<0){s=SRNOS_SERIAL_IO;break;}}
  else if(*received&&now_ms()-last>=(silence>2?silence:2))break;
  if(*received==t->rx_capacity){s=SRNOS_SERIAL_OVERFLOW;break;}
  uint32_t left=remaining(start,t->response_timeout_ms);if(!left){s=SRNOS_SERIAL_TIMEOUT;break;}
  if(!t->match&&*received){uint32_t gap=(silence>2?silence:2)-(now_ms()-last);if(gap<left)left=gap;}
  wait_event(c->rx_event,left);
 }
 done:osMutexRelease(c->gate);return s;
}
SRNOS_SerialStatus SRNOS_SerialGetStats(SRNOS_SerialChannel *c,SRNOS_SerialStats *out) {
 if(!valid(c)||!out||!task_context())return SRNOS_SERIAL_ARGUMENT;
 taskENTER_CRITICAL();*out=c->stats;taskEXIT_CRITICAL();return SRNOS_SERIAL_OK;
}
SRNOS_SerialStatus SRNOS_SerialGetPortStats(SRNOS_SerialPortId port,SRNOS_SerialStats *out) {
 return SRNOS_SerialGetStats(lookup(port),out);
}
