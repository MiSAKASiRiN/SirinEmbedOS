#ifndef SRNOS_CAN_ROUTER_CORE_INTERNAL_H
#define SRNOS_CAN_ROUTER_CORE_INTERNAL_H

#include "SirinEmbedOS/IO/CAN/Router/CAN.h"
#include "SirinEmbedOS/IO/CAN/Controller.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SRNOS_CAN_ROUTER_TX_CLASS_URGENT = 0,
    SRNOS_CAN_ROUTER_TX_CLASS_PERIODIC = 1,
} SRNOS_CANRouterTxClass;

typedef struct {
    bool (*start)(SRNOS_CANChannel ch);
    uint8_t (*get_tx_free)(SRNOS_CANChannel ch);
    bool (*try_push)(SRNOS_CANChannel ch, const SRNOS_CANFrame *frame, SRNOS_CANRouterTxClass tx_class);
    void (*signal_tx)(SRNOS_CANChannel ch);
    uint32_t (*now_ms)(void);
    /* Optional pure/short read: retry deadline after transient backend I/O
     * rejection, UINT32_MAX otherwise. Called only with pending oneshots. */
    uint32_t (*retry_wait_ms)(SRNOS_CANChannel ch, uint32_t now_ms);
} SRNOS_CANRouterBackendOps;

/* Built-in writers initialize every returned item. Public adapters retain
 * zeroed scratch space and both poll kinds on native and remote workers. */
typedef enum {
    SRNOS_CAN_POLL_DEFAULT,
    SRNOS_CAN_POLL_COMPLETE_ITEMS,
    SRNOS_CAN_POLL_PERIODIC_ONLY
} SRNOS_CANRouterPollMode;

int SRNOS_CANRouterCoreAttachAdapter(SRNOS_CANChannel ch, void *obj, const SRNOS_CANAdapterOps *ops,
                                     uint32_t period_ms, SRNOS_CANRouterPollMode mode);
bool SRNOS_CANRouterCoreConfigurationCompatible(SRNOS_CANChannel ch, const SRNOS_CANControllerConfig *config);
bool SRNOS_CANRouterCoreHasRegistrations(SRNOS_CANChannel ch);
#if SRNOS_CAN_DEBUG
/* One scoped, non-consuming observer. Caller owns the descriptor until End.
 * Callback runs under the router critical section: bounded copy only. */
typedef struct {
    SRNOS_CANChannel channel;
    void (*receive)(void *user, const SRNOS_CANFrame *frame, uint32_t now_ms);
    void *user;
} SRNOS_CANDebugTap;
int SRNOS_CANRouterCoreBeginDebugTap(const SRNOS_CANDebugTap *tap);
void SRNOS_CANRouterCoreEndDebugTap(const SRNOS_CANDebugTap *tap);
#endif
/* Startup-only: callbacks see stack copies, and must not retain the pointer. */
typedef bool (*SRNOS_CANRouterDescriptorVisitor)(SRNOS_CANChannel channel,
                                               uint8_t adapter_index,
                                               const SRNOS_CANRouteDescriptor *descriptor,
                                               void *user);
bool SRNOS_CANRouterCoreVisitRemoteDescriptors(SRNOS_CANRouterDescriptorVisitor visitor, void *user);
typedef bool (*SRNOS_CANRouterStopVisitor)(SRNOS_CANChannel channel,
                                         uint8_t adapter_index,
                                         const SRNOS_CANFrame *frame,
                                         void *user);
/* Startup-only, same adapter indexes as the route visitor. Every transmitting
 * adapter must provide one static Classic stop frame; no pending state is read. */
bool SRNOS_CANRouterCoreVisitRemoteStops(SRNOS_CANRouterStopVisitor visitor, void *user);
/* Fault/session transition: withdraw READY before clearing the queued work. */
void SRNOS_CANRouterCoreClearQueued(SRNOS_CANChannel ch);
/* After closing an entity's admission gate: remove only queued raw frames
 * matching one frozen TX descriptor, or permanently zero its shared group
 * slot in queued frames/shadows/accumulators. Peers keep their queue order,
 * expiry and slots. Native and remote channels are supported; no adapter
 * callback or hardware cancellation is performed. The caller owns the
 * transition and must drain/cancel already submitted hardware separately. */
void SRNOS_CANRouterCoreClearForwardedRoute(SRNOS_CANChannel ch,
                                           const SRNOS_CANRouteDescriptor *route);
/* Remote only, owning link worker after withdrawing READY: clear queue/group
 * shadows and cached adapter outputs, invalidate feedback. A READY channel or
 * a local channel is left untouched. No backend transmission is performed. */
void SRNOS_CANRouterCoreResetRemote(SRNOS_CANChannel ch);
/* Owning link worker after closing this adapter/entity's admission gate.
 * Clears only this remote adapter's cached output/feedback and queued TX
 * descriptors. Shared group frames/shadows retain all other adapters' slots.
 * Does not reset the channel, transmit STOP, or clear RouterLink/hardware queues;
 * those belong to the caller's entity transition. Registration is frozen. */
void SRNOS_CANRouterCoreResetRemoteAdapter(SRNOS_CANChannel ch, uint8_t adapter_index);
/* Before dispatching a remote sample after a source sequence gap. Match the
 * immutable RX descriptor, including payload predicate, and invalidate only
 * matching adapters' feedback baseline; do not clear commands or queues. */
void SRNOS_CANRouterCoreNoteRxGap(SRNOS_CANChannel ch, const SRNOS_CANFrame *frame);
/* RouterLink-only injection into a validated physical downstream route. */
int SRNOS_CANRouterCorePostForwarded(SRNOS_CANChannel ch, const SRNOS_CANFrame *frame, uint32_t ttl_ms);
void SRNOS_CANRouterCoreNoteRxRejected(SRNOS_CANChannel ch);
void SRNOS_CAN_FreezeConfiguration(void);
bool SRNOS_CAN_ConfigurationFrozen(void);
void SRNOS_CAN_PrepareResources(void);
void SRNOS_CANRouterCoreSetBackend(SRNOS_CANChannel ch, const SRNOS_CANRouterBackendOps *ops);
void SRNOS_CANRouterCoreOnRxFrame(SRNOS_CANChannel ch, const SRNOS_CANFrame *frame, uint32_t now_ms);
/* Remaining ms until work, UINT32_MAX when idle. Adapter urgent poll/tick
 * retains its existing 1 ms contract; TX-complete and enqueue wake earlier. */
uint32_t SRNOS_CANRouterCoreNextTxWait(SRNOS_CANChannel ch, uint32_t now_ms);
bool SRNOS_CANRouterCoreStepTx(SRNOS_CANChannel ch, uint32_t now_ms);
void SRNOS_CANRouterCoreDrainTx(SRNOS_CANChannel ch, uint32_t now_ms);
/* Owning TX worker, including while not READY: invoke only adapter tick
 * callbacks to age feedback state. Never polls, transmits or dispatches RX. */
void SRNOS_CANRouterCoreTickAdapters(SRNOS_CANChannel ch, uint32_t now_ms);

void SRNOS_CANRouterCoreNoteRxWake(SRNOS_CANChannel ch, bool by_isr);
void SRNOS_CANRouterCoreNoteTxComplete(SRNOS_CANChannel ch);

#ifdef __cplusplus
}
#endif

#endif /* SRNOS_CAN_ROUTER_CORE_INTERNAL_H */
