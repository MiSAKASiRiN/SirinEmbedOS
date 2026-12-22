#include "SirinEmbedOS/Kernel/Thread.h"
#include "can_router_core_internal.h"
#include "can_router_collections.hpp"
#include "../can_controller_internal.h"
#include "../can_channel_internal.h"
#include "../RouterLink/router_link_internal.h"
#include "SirinEmbedOS/Config.h"
#include "../FD/can_fd_internal.h"
#include "SirinEmbedOS/Core/Memory/MemorySections.h"

#include "FreeRTOS.h"
#include "cmsis_os2.h"
#include "stm32h7xx_hal.h"
#include "task.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

#ifndef SRNOS_CAN_ROUTER_MAX_ADAPTERS
#define SRNOS_CAN_ROUTER_MAX_ADAPTERS 64u
#endif

#ifndef SRNOS_CAN_ROUTER_MAX_RX_FILTERS_PER_ADAPTER
#define SRNOS_CAN_ROUTER_MAX_RX_FILTERS_PER_ADAPTER 16u
#endif

#ifndef SRNOS_CAN_ROUTER_GROUP_SHADOWS
#define SRNOS_CAN_ROUTER_GROUP_SHADOWS 24u
#endif

#ifndef SRNOS_CAN_ROUTER_POLL_TX_MAX
#define SRNOS_CAN_ROUTER_POLL_TX_MAX 4u
#endif

#ifndef SRNOS_CAN_ROUTER_URGENT_ATTEMPT_MAX
#define SRNOS_CAN_ROUTER_URGENT_ATTEMPT_MAX 16u
#endif

#ifndef SRNOS_CAN_ROUTER_PERIODIC_ATTEMPT_MAX
#define SRNOS_CAN_ROUTER_PERIODIC_ATTEMPT_MAX 16u
#endif

#ifndef SRNOS_CAN_ROUTER_PERIODIC_TX_FREE_RESERVE
#define SRNOS_CAN_ROUTER_PERIODIC_TX_FREE_RESERVE 2u
#endif

#ifndef SRNOS_CAN_ROUTER_PERIOD_MS_MIN
#define SRNOS_CAN_ROUTER_PERIOD_MS_MIN 1u
#endif

#ifndef SRNOS_CAN_ROUTER_PERIOD_MS_MAX
#define SRNOS_CAN_ROUTER_PERIOD_MS_MAX 1000u
#endif

#ifndef SRNOS_CAN_ROUTER_ONESHOT_DEFAULT_TTL_MS
#define SRNOS_CAN_ROUTER_ONESHOT_DEFAULT_TTL_MS 20u
#endif

typedef struct {
    void *obj;
    SRNOS_CANAdapterOps ops;
    uint16_t period_ms;
    uint8_t poll_mode;
    uint32_t next_due_ms;
} adapter_entry_t;

typedef struct {
    void *obj;
    void (*commit_tx)(void *obj,
                      SRNOS_CANTxKind kind,
                      const SRNOS_CANTxItem *item,
                      SRNOS_CANTxResult result);
} adapter_commit_ref_t;

typedef struct {
    bool valid;
    uint32_t group_id;
    uint8_t flags;
    uint8_t endian;
    bool endian_set;
    bool slot_valid[4];
    int16_t slot_val[4];
} group_shadow_t;

typedef struct {
    bool used;
    adapter_commit_ref_t adapter;
    SRNOS_CANTxItem item;
} group_slot_item_t;

typedef struct {
    bool valid;
    uint32_t group_id;
    uint8_t flags;
    uint8_t endian;
    bool endian_set;
    bool slot_used[4];
    int16_t slot_val[4];
    group_slot_item_t slot_item[4];
} group_acc_t;

/* Non-owning bounded views keep the local capacities intact while allowing
 * smaller remote storage. All bindings are initialized before freeze. */
namespace SRNOS::CAN::Detail {
template<class T> struct ArrayView {
    T *data;
    size_t size;
    T &operator[](size_t i) { return data[i]; }
    const T &operator[](size_t i) const { return data[i]; }
    T *begin() { return data; }
    T *end() { return data + size; }
};
} // namespace SRNOS::CAN::Detail

typedef struct {
    SRNOS::CAN::Detail::ArrayView<group_acc_t> groups;
    SRNOS_CANTxItem items[SRNOS_CAN_ROUTER_POLL_TX_MAX];
} tx_scratch_t;

typedef struct {
    SRNOS::CAN::Detail::ArrayView<adapter_entry_t> adapters;
    uint8_t adapter_count;
    SRNOS_CANRouterDetail::route_table_t routes;
    SRNOS_CANRouterDetail::oneshot_queue_t oneshot;
    SRNOS::CAN::Detail::ArrayView<group_shadow_t> shadows;
    tx_scratch_t tx_scratch;
    volatile SRNOS_CANRouterStats stats;
    uint32_t oneshot_seq;
    const SRNOS_CANRouterBackendOps *backend;
} SRNOS_CANRouterCtx;

namespace SRNOS::CAN::Detail {
template<size_t Adapters, size_t Groups, size_t Routes, size_t Oneshots> struct RouterStorage {
    SRNOS_CANRouterCtx context;
    adapter_entry_t adapters[Adapters];
    group_shadow_t shadows[Groups];
    group_acc_t groups[Groups];
    SRNOS_CANRouterDetail::route_entry_t routes[Routes];
    SRNOS_CANRouterDetail::oneshot_slot_t oneshots[Oneshots];
    uint8_t priority_heap[Oneshots];
    uint8_t expiry_heap[Oneshots];
    uint8_t free_stack[Oneshots];
};

template<size_t A, size_t G, size_t R, size_t Q>
static SRNOS_CANRouterCtx *bindStorage(RouterStorage<A, G, R, Q> &storage)
{
    auto &ctx = storage.context;
    ctx.adapters = {storage.adapters, A};
    ctx.routes.entries = storage.routes;
    ctx.routes.capacity = R;
    ctx.oneshot.slots = storage.oneshots;
    ctx.oneshot.priority_heap = storage.priority_heap;
    ctx.oneshot.expiry_heap = storage.expiry_heap;
    ctx.oneshot.free_stack = storage.free_stack;
    ctx.oneshot.capacity = Q;
    ctx.shadows = {storage.shadows, G};
    ctx.tx_scratch.groups = {storage.groups, G};
    return &ctx;
}
} // namespace SRNOS::CAN::Detail

/* Physical storage remains in explicitly cleared ITCM. Remote CPU-only
 * storage uses ordinary BSS; no DMA, heap, constructor or runtime allocation.
 * At most three Router channels remain after dedicating its link controller. */
SRNOS_ITCM_BSS static SRNOS::CAN::Detail::RouterStorage<SRNOS_CAN_ROUTER_MAX_ADAPTERS,
    SRNOS_CAN_ROUTER_GROUP_SHADOWS, SRNOS_CAN_ROUTER_ROUTE_CAPACITY,
    SRNOS_CAN_ROUTER_ONESHOT_Q_LEN> s_local[SRNOS_CAN_CONTROLLER_COUNT];
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
static SRNOS::CAN::Detail::RouterStorage<SRNOS_CAN_REMOTE_MAX_ADAPTERS,
    SRNOS_CAN_REMOTE_GROUP_SHADOWS, SRNOS_CAN_REMOTE_ROUTE_CAPACITY,
    SRNOS_CAN_REMOTE_ONESHOT_Q_LEN> s_remote[3];
static SRNOS_CANRouterCtx *s_remote_by_controller[SRNOS_CAN_CONTROLLER_COUNT];
static unsigned s_remote_count;
#endif

static_assert(SRNOS_CAN_ROUTER_PERIOD_MS_MAX <= UINT16_MAX);
static_assert(SRNOS_CAN_ROUTER_MAX_ADAPTERS > 0u && SRNOS_CAN_ROUTER_MAX_ADAPTERS <= 255u,
              "adapter count requires capacity in 1..255");
static_assert(SRNOS_CAN_ROUTER_GROUP_SHADOWS > 0u && SRNOS_CAN_ROUTER_GROUP_SHADOWS <= 255u,
              "group cursor requires capacity in 1..255");

static SRNOS_CANRouterCtx *ctx_of(SRNOS_CANChannel ch, bool create = false);

static bool s_configuration_frozen;
#if defined(__arm__) || defined(__thumb__)
static uint32_t s_boot_primask;
static unsigned s_boot_nesting;
#endif
static inline void enter_critical(void)
{
#if defined(__arm__) || defined(__thumb__)
    if (xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED) {
        const uint32_t mask = __get_PRIMASK();
        __disable_irq();
        if (s_boot_nesting++ == 0u) s_boot_primask = mask;
        return;
    }
#endif
    taskENTER_CRITICAL();
}

static inline void exit_critical(void)
{
#if defined(__arm__) || defined(__thumb__)
    if (xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED) {
        if (--s_boot_nesting == 0u) __set_PRIMASK(s_boot_primask);
        return;
    }
#endif
    taskEXIT_CRITICAL();
}
extern "C" void SRNOS_CAN_FreezeConfiguration(void)
{
    enter_critical();
    for (auto &storage : s_local) SRNOS::CAN::Detail::bindStorage(storage);
    SRNOS_CANFDCoreFreeze();
    s_configuration_frozen = true;
    exit_critical();
}
extern "C" bool SRNOS_CAN_ConfigurationFrozen(void)
{
    return s_configuration_frozen;
}

static SRNOS_CANRouterCtx *ctx_of(SRNOS_CANChannel ch, bool create)
{
    if (ch >= 1u && ch <= SRNOS_CAN_CONTROLLER_COUNT) {
        auto &storage = s_local[ch - 1u];
        if (!storage.context.adapters.data && !s_configuration_frozen) SRNOS::CAN::Detail::bindStorage(storage);
        return &storage.context;
    }
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
    SRNOS_CANChannelInfo info;
    if (!SRNOS_CANChannelGetInfo(ch, &info) || info.location != SRNOS_CAN_CHANNEL_REMOTE ||
        info.access != SRNOS_CAN_CHANNEL_AVAILABLE) return nullptr;
    auto *&ctx = s_remote_by_controller[info.controller - 1u];
    if (!ctx && create && !s_configuration_frozen && s_remote_count < 3u)
        ctx = SRNOS::CAN::Detail::bindStorage(s_remote[s_remote_count++]);
    return ctx;
#else
    (void)create;
    return nullptr;
#endif
}

#if SRNOS_CAN_DEBUG
/* Debug reads must work with an unknown SID, including SID zero. Keep the
 * frozen route table immutable. End synchronizes with any callback in flight. */
static const SRNOS_CANDebugTap *s_debug_tap;

extern "C" int SRNOS_CANRouterCoreBeginDebugTap(const SRNOS_CANDebugTap *tap)
{
    if (!tap || !tap->receive || !tap->user || tap->channel < 1u ||
        tap->channel > SRNOS_CAN_CONTROLLER_COUNT) return -1;
    if (!s_configuration_frozen) return SRNOS_CAN_NOT_READY;
    const int access = SRNOS_CANChannelCheckClassic(tap->channel, false);
    if (access) return access;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
    if (SRNOS_CANRouterLinkOwnsDownstream(tap->channel)) return SRNOS_CAN_RESERVED;
#endif
    enter_critical();
    const bool busy = __atomic_load_n(&s_debug_tap, __ATOMIC_RELAXED) != nullptr;
    if (!busy) __atomic_store_n(&s_debug_tap, tap, __ATOMIC_RELEASE);
    exit_critical();
    return busy ? -2 : 0;
}

extern "C" void SRNOS_CANRouterCoreEndDebugTap(const SRNOS_CANDebugTap *tap)
{
    enter_critical();
    if (__atomic_load_n(&s_debug_tap, __ATOMIC_RELAXED) == tap)
        __atomic_store_n(&s_debug_tap, nullptr, __ATOMIC_RELEASE);
    exit_critical();
}
#endif

extern "C" bool SRNOS_CANRouterCoreHasRegistrations(SRNOS_CANChannel ch)
{
    const auto *ctx = ctx_of(ch);
    return ctx && (ctx->adapter_count || ctx->routes.count || ctx->oneshot.depth);
}

#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
/* Startup-only walk over the immutable registration metadata. A raw remote
 * subscription has no entity/rate declaration and cannot be exported safely. */
extern "C" bool SRNOS_CANRouterCoreVisitRemoteDescriptors(
    SRNOS_CANRouterDescriptorVisitor visitor, void *user)
{
    if (!visitor || s_configuration_frozen) return false;
    for (unsigned controller = 1u; controller <= SRNOS_CAN_CONTROLLER_COUNT; ++controller) {
        const auto ch = (SRNOS_CANChannel)(SRNOS_CAN_CH_REMOTE1 + controller - 1u);
        const auto *ctx = ctx_of(ch);
        if (!ctx) continue;
        for (unsigned i = 0u; i < ctx->routes.count; ++i) {
            if (ctx->routes.entries[i].kind == SRNOS_CANRouterDetail::route_kind_t::raw) return false;
        }
        for (unsigned i = 0u; i < ctx->adapter_count; ++i) {
            const auto &adapter = ctx->adapters[i];
            if (!adapter.ops.describe || !adapter.ops.transport_reset || !adapter.ops.on_rx_gap) return false;
            size_t index = 0u;
            for (; index < 16u; ++index) {
                SRNOS_CANRouteDescriptor descriptor{};
                if (!adapter.ops.describe(adapter.obj, index, &descriptor)) break;
                if (descriptor.direction == SRNOS_CAN_ROUTE_TX && descriptor.period_ms == 0u)
                    descriptor.period_ms = (uint16_t)adapter.period_ms;
                if (!visitor(ch, (uint8_t)i, &descriptor, user)) return false;
            }
            if (index == 0u) return false;
            SRNOS_CANRouteDescriptor extra{};
            if (index == 16u &&
                adapter.ops.describe(adapter.obj, index, &extra)) return false;
        }
    }
    return true;
}

extern "C" bool SRNOS_CANRouterCoreVisitRemoteStops(SRNOS_CANRouterStopVisitor visitor, void *user)
{
    if (!visitor || s_configuration_frozen) return false;
    for (unsigned controller = 1u; controller <= SRNOS_CAN_CONTROLLER_COUNT; ++controller) {
        const auto ch = (SRNOS_CANChannel)(SRNOS_CAN_CH_REMOTE1 + controller - 1u);
        const auto *ctx = ctx_of(ch);
        if (!ctx) continue;
        for (unsigned i = 0u; i < ctx->adapter_count; ++i) {
            const auto &entry = ctx->adapters[i];
            if (!entry.ops.describe || !entry.ops.transport_reset || !entry.ops.on_rx_gap) return false;
            bool has_tx = false;
            for (size_t index = 0u; index < 16u; ++index) {
                SRNOS_CANRouteDescriptor route{};
                if (!entry.ops.describe(entry.obj, index, &route)) break;
                has_tx |= route.direction == SRNOS_CAN_ROUTE_TX;
            }
            SRNOS_CANFrame stop{};
            if (!entry.ops.describe_stop || !entry.ops.describe_stop(entry.obj, &stop)) {
                if (has_tx) return false;
                continue;
            }
            if (stop.dlc > SRNOS_CAN_ROUTER_MAX_DATA_BYTES || (stop.flags & ~SRNOS_CAN_FRAME_FLAG_EXT) ||
                stop.id > ((stop.flags & SRNOS_CAN_FRAME_FLAG_EXT) ? 0x1fffffffu : 0x7ffu)) return false;
            if (!visitor(ch, (uint8_t)i, &stop, user)) return false;
        }
    }
    return true;
}

#endif
extern "C" bool SRNOS_CANRouterCoreConfigurationCompatible(SRNOS_CANChannel ch, const SRNOS_CANControllerConfig *config)
{
    const auto *ctx=ctx_of(ch);
    if(!ctx || !config)return false;
    if(config->mode==SRNOS_CAN_MODE_FD)
        return ctx->adapter_count==0u && ctx->routes.count==0u && ctx->oneshot.depth==0u;
    return config->mode==SRNOS_CAN_MODE_CLASSIC &&
        (ctx->adapter_count==0u || config->nominal_bitrate==1000000u);
}
extern "C" void SRNOS_CANRouterCoreNoteRxRejected(SRNOS_CANChannel ch)
{
    auto *ctx=ctx_of(ch);if(ctx)++ctx->stats.rx_dropped;
}

static const SRNOS_CANRouterBackendOps *backend_of(SRNOS_CANChannel ch)
{
    auto *ctx = ctx_of(ch);
    return ctx ? __atomic_load_n(&ctx->backend, __ATOMIC_ACQUIRE) : nullptr;
}

static uint32_t router_now_ms(SRNOS_CANChannel ch)
{
    const SRNOS_CANRouterBackendOps *backend = backend_of(ch);
    if (backend && backend->now_ms) {
        return backend->now_ms();
    }
    return SRNOS_TimeMs();
}

static bool time_reached(uint32_t now, uint32_t due)
{
    return ((int32_t)(now - due) >= 0);
}

static uint32_t clamp_period_ms(uint32_t period_ms)
{
    if (period_ms < SRNOS_CAN_ROUTER_PERIOD_MS_MIN) {
        period_ms = SRNOS_CAN_ROUTER_PERIOD_MS_MIN;
    }
    if (period_ms > SRNOS_CAN_ROUTER_PERIOD_MS_MAX) {
        period_ms = SRNOS_CAN_ROUTER_PERIOD_MS_MAX;
    }
    return period_ms;
}

static bool valid_id(uint32_t id, uint8_t flags)
{
    return !(flags & ~SRNOS_CAN_FRAME_FLAG_EXT) &&
           id <= ((flags & SRNOS_CAN_FRAME_FLAG_EXT) ? 0x1FFFFFFFu : 0x7FFu);
}

static bool prepare_frame(SRNOS_CANFrame *frame)
{
    if (!frame) {
        return false;
    }
    if (!valid_id(frame->id, frame->flags) || (frame->dlc > SRNOS_CAN_ROUTER_MAX_DATA_BYTES)) {
        return false;
    }
    for (uint8_t i = frame->dlc; i < SRNOS_CAN_ROUTER_MAX_DATA_BYTES; ++i) {
        frame->data[i] = 0u;
    }
    return true;
}

static bool valid_filter(const SRNOS_CANRxFilter *filter)
{
    return filter && valid_id(filter->id, filter->flags);
}

static void commit_item(const adapter_entry_t *adapter,
                        SRNOS_CANTxKind kind,
                        const SRNOS_CANTxItem *item,
                        SRNOS_CANTxResult result)
{
    if (adapter && adapter->obj && adapter->ops.commit_tx) {
        adapter->ops.commit_tx(adapter->obj, kind, item, result);
    }
}

static void commit_ref(const adapter_commit_ref_t *adapter,
                       SRNOS_CANTxKind kind,
                       const SRNOS_CANTxItem *item,
                       SRNOS_CANTxResult result)
{
    if (adapter && adapter->obj && adapter->commit_tx) {
        adapter->commit_tx(adapter->obj, kind, item, result);
    }
}

static void signal_tx(SRNOS_CANChannel ch)
{
    const SRNOS_CANRouterBackendOps *backend = backend_of(ch);
    if (backend && backend->signal_tx) {
        backend->signal_tx(ch);
    }
}

extern "C" void SRNOS_CANRouterCoreSetBackend(SRNOS_CANChannel ch, const SRNOS_CANRouterBackendOps *ops)
{
    auto *ctx = ctx_of(ch);
    if (ctx) __atomic_store_n(&ctx->backend, ops, __ATOMIC_RELEASE);
}

extern "C" bool SRNOS_CANRouterGetStats(SRNOS_CANChannel ch, SRNOS_CANRouterStats *out)
{
#if defined(__arm__) || defined(__thumb__)
    if(__get_IPSR()!=0 || osKernelGetState()!=osKernelRunning)return false;
#endif
    SRNOS_CANRouterCtx *ctx=ctx_of(ch);if(!ctx||!out)return false;
    enter_critical();std::memcpy(out,(const void *)&ctx->stats,sizeof(*out));exit_critical();
    return true;
}

extern "C" int SRNOS_CANRouterSubscribeRaw(SRNOS_CANChannel ch,
                                         SRNOS_CANRxFilter filter,
                                         SRNOS_CANRouterRxHandler cb,
                                         void *user)
{
    const int access = SRNOS_CANChannelCheckClassic(ch, false);
    if (access) return access;
    if (s_configuration_frozen) return SRNOS_CAN_FROZEN;
    SRNOS_CANRouterCtx *ctx = ctx_of(ch, true);
    if (!ctx || !cb || !valid_filter(&filter)) {
        return -1;
    }

    enter_critical();
    if (SRNOS_CANRouterDetail::route_raw_exists(ctx->routes, filter, cb, user)) {
        exit_critical();
        return 0;
    }
    SRNOS_CANRouterDetail::route_entry_t entry = {};
    entry.filter = filter;
    entry.kind = SRNOS_CANRouterDetail::route_kind_t::raw;
    entry.callback.raw = cb;
    entry.target = user;
    if (!SRNOS_CANRouterDetail::route_insert(ctx->routes, entry)) {
        ctx->stats.rx_route_capacity_rejects++;
        exit_critical();
        return -2;
    }
    ctx->stats.rx_route_count = ctx->routes.count;
    if (ctx->stats.rx_route_high_water < ctx->routes.count) {
        ctx->stats.rx_route_high_water = ctx->routes.count;
    }
    exit_critical();
    return 0;
}

extern "C" int SRNOS_CANRouterUnsubscribeRaw(SRNOS_CANChannel ch,
                                           SRNOS_CANRxFilter filter,
                                           SRNOS_CANRouterRxHandler cb,
                                           void *user)
{
    if (s_configuration_frozen) return SRNOS_CAN_FROZEN;
    SRNOS_CANRouterCtx *ctx = ctx_of(ch);
    if (!ctx || !cb || !valid_filter(&filter)) {
        return -1;
    }

    enter_critical();
    if (!SRNOS_CANRouterDetail::route_erase_raw(ctx->routes, filter, cb, user)) {
        exit_critical();
        return -2;
    }
    ctx->stats.rx_route_count = ctx->routes.count;
    exit_critical();
    return 0;
}

extern "C" int SRNOS_CANRouterAttachAdapter(SRNOS_CANChannel ch,
                                          void *obj,
                                          const SRNOS_CANAdapterOps *ops,
                                          uint32_t period_ms)
{
    return SRNOS_CANRouterCoreAttachAdapter(ch, obj, ops, period_ms, SRNOS_CAN_POLL_DEFAULT);
}

extern "C" int SRNOS_CANRouterCoreAttachAdapter(SRNOS_CANChannel ch, void *obj,
                                                const SRNOS_CANAdapterOps *ops, uint32_t period_ms,
                                                SRNOS_CANRouterPollMode mode)
{
    const int access = SRNOS_CANChannelCheckClassic(ch, true);
    if (access) return access;
    if (s_configuration_frozen) return SRNOS_CAN_FROZEN;
    SRNOS_CANRouterCtx *ctx = ctx_of(ch, true);
    if (!ctx || !obj || !ops || (!ops->on_rx && !ops->poll_tx && !ops->tick)) {
        return -1;
    }

    const size_t filter_count = ops->rx_filter_count ? ops->rx_filter_count(obj) : 0u;
    if ((filter_count > 0u) && (!ops->rx_filter_at || !ops->on_rx)) {
        return -1;
    }
    if (filter_count > SRNOS_CAN_ROUTER_MAX_RX_FILTERS_PER_ADAPTER) {
        return -3;
    }

    SRNOS_CANRxFilter filters[SRNOS_CAN_ROUTER_MAX_RX_FILTERS_PER_ADAPTER] = {};
    for (size_t i = 0; i < filter_count; ++i) {
        if (!ops->rx_filter_at(obj, i, &filters[i]) || !valid_filter(&filters[i])) {
            return -1;
        }
    }

    period_ms = clamp_period_ms(period_ms);
    const uint32_t now_ms = router_now_ms(ch);

    enter_critical();
    for (uint32_t i = 0; i < ctx->adapter_count; ++i) {
        if (ctx->adapters[i].obj == obj) {
            exit_critical();
            return -2;
        }
    }
    if (ctx->adapter_count >= ctx->adapters.size) {
        exit_critical();
        return -3;
    }
    if (filter_count > (size_t)(ctx->routes.capacity - ctx->routes.count)) {
        ctx->stats.rx_route_capacity_rejects++;
        exit_critical();
        return -4;
    }

    adapter_entry_t *entry = &ctx->adapters[ctx->adapter_count];
    entry->obj = obj;
    entry->ops = *ops;
    entry->period_ms = static_cast<uint16_t>(period_ms);
    entry->poll_mode = static_cast<uint8_t>(mode);
    entry->next_due_ms = now_ms;
    ctx->adapter_count++;
    for (size_t i = 0u; i < filter_count; ++i) {
        SRNOS_CANRouterDetail::route_entry_t route = {};
        route.filter = filters[i];
        route.kind = SRNOS_CANRouterDetail::route_kind_t::adapter;
        route.target = obj;
        route.callback.adapter = ops->on_rx;
        (void)SRNOS_CANRouterDetail::route_insert(ctx->routes, route);
    }
    ctx->stats.rx_route_count = ctx->routes.count;
    if (ctx->stats.rx_route_high_water < ctx->routes.count) {
        ctx->stats.rx_route_high_water = ctx->routes.count;
    }
    ctx->stats.tx_adapter_count = ctx->adapter_count;
    if (ctx->stats.tx_adapter_high_water < ctx->adapter_count) {
        ctx->stats.tx_adapter_high_water = ctx->adapter_count;
    }
    exit_critical();
    signal_tx(ch);
    return 0;
}

extern "C" int SRNOS_CANRouterDetachAdapter(SRNOS_CANChannel ch, void *obj)
{
    if (s_configuration_frozen) return SRNOS_CAN_FROZEN;
    SRNOS_CANRouterCtx *ctx = ctx_of(ch);
    if (!ctx || !obj) {
        return -1;
    }

    enter_critical();
    int32_t adapter_index = -1;
    for (uint32_t i = 0; i < ctx->adapter_count; ++i) {
        if (ctx->adapters[i].obj == obj) {
            adapter_index = (int32_t)i;
            break;
        }
    }
    if (adapter_index < 0) {
        exit_critical();
        return -2;
    }
    (void)SRNOS_CANRouterDetail::route_erase_adapter(ctx->routes, obj);
    const uint8_t last = (uint8_t)(ctx->adapter_count - 1u);
    if ((uint8_t)adapter_index != last) {
        ctx->adapters[adapter_index] = ctx->adapters[last];
    }
    memset(&ctx->adapters[last], 0, sizeof(ctx->adapters[last]));
    ctx->adapter_count--;
    ctx->stats.rx_route_count = ctx->routes.count;
    ctx->stats.tx_adapter_count = ctx->adapter_count;
    exit_critical();
    return 0;
}

static int post_oneshot(SRNOS_CANChannel ch,
                                        const SRNOS_CANFrame *frame,
                                        uint8_t priority,
                                        uint32_t ttl_ms)
{
    SRNOS_CANRouterCtx *ctx = ctx_of(ch);
    if (!ctx || !frame || ttl_ms > INT32_MAX) {
        return -1;
    }

    SRNOS_CANFrame copy = *frame;
    if (!prepare_frame(&copy)) {
        return -1;
    }
    if (!SRNOS_CANRouterLinkFilterTransmitFrame(ch, &copy)) return SRNOS_CAN_NOT_READY;
    if (ttl_ms == 0u) {
        ttl_ms = SRNOS_CAN_ROUTER_ONESHOT_DEFAULT_TTL_MS;
    }

    const uint32_t now_ms = router_now_ms(ch);
    enter_critical();
    /* Serialize with fault queue clearing after READY has been withdrawn. */
    if (!SRNOS_CANRouterLinkReadyForChannel(ch)) {
        exit_critical();
        return SRNOS_CAN_NOT_READY;
    }
    const uint32_t next_seq = ctx->oneshot_seq + 1u;
    const bool inserted = SRNOS_CANRouterDetail::oneshot_enqueue(ctx->oneshot,
                                                              copy,
                                                              priority,
                                                              now_ms + ttl_ms,
                                                              next_seq);
    if (!inserted) {
        ctx->stats.tx_oneshot_enqueue_full++;
        exit_critical();
        return -2;
    }
    ctx->oneshot_seq = next_seq;
    ctx->stats.tx_oneshot_enqueue_ok++;
    ctx->stats.tx_oneshot_depth = ctx->oneshot.depth;
    if (ctx->stats.tx_oneshot_high_water < ctx->oneshot.depth) {
        ctx->stats.tx_oneshot_high_water = ctx->oneshot.depth;
    }
    exit_critical();
    signal_tx(ch);
    return 0;
}

extern "C" int SRNOS_CANRouterPostOneshot(SRNOS_CANChannel ch,
                                        const SRNOS_CANFrame *frame,
                                        uint8_t priority,
                                        uint32_t ttl_ms)
{
    const int access = SRNOS_CANChannelCheckClassic(ch, false);
    if (access) return access;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
    if (SRNOS_CANRouterLinkOwnsDownstream(ch)) return SRNOS_CAN_RESERVED;
#endif
    if (SRNOS_CANChannelIsRemote(ch) &&
        (!SRNOS_CANRouterLinkReadyForChannel(ch) || !backend_of(ch))) return SRNOS_CAN_NOT_READY;
    return post_oneshot(ch, frame, priority, ttl_ms);
}

extern "C" int SRNOS_CANRouterCorePostForwarded(SRNOS_CANChannel ch,
                                             const SRNOS_CANFrame *frame,
                                             uint32_t ttl_ms)
{
    const int access = SRNOS_CANChannelCheckClassic(ch, false);
    if (access) return access;
    if (SRNOS_CANChannelIsRemote(ch)) return -1;
    return post_oneshot(ch, frame, 0u, ttl_ms);
}

extern "C" void SRNOS_CANRouterCoreNoteRxWake(SRNOS_CANChannel ch, bool by_isr)
{
    SRNOS_CANRouterCtx *ctx = ctx_of(ch);
    if (!ctx) {
        return;
    }
    if (by_isr) {
        ctx->stats.rx_wake_by_isr++;
    } else {
        ctx->stats.rx_wake_by_timeout++;
    }
}

extern "C" void SRNOS_CANRouterCoreNoteTxComplete(SRNOS_CANChannel ch)
{
    SRNOS_CANRouterCtx *ctx = ctx_of(ch);
    if (ctx) {
        ctx->stats.tx_complete_events++;
    }
}

template<class Route>
static void dispatch_rx_route(SRNOS_CANRouterCtx *ctx, SRNOS_CANChannel ch,
                              const SRNOS_CANFrame *frame, uint32_t now_ms,
                              const Route &route)
{
    if (route.kind == SRNOS_CANRouterDetail::route_kind_t::raw && route.callback.raw) {
        route.callback.raw(ch, frame, route.target);
        ctx->stats.rx_routed_raw++;
    } else if (route.kind == SRNOS_CANRouterDetail::route_kind_t::adapter &&
               route.target && route.callback.adapter) {
        route.callback.adapter(route.target, frame, now_ms);
        ctx->stats.rx_routed_adapter++;
    }
}

/* Configuration-time test/bring-up path permits callbacks to edit routes.
 * Keep its snapshot off the frozen runtime path and its task stack frame. */
static __attribute__((noinline)) void dispatch_unfrozen_rx(
    SRNOS_CANRouterCtx *ctx, SRNOS_CANChannel ch, const SRNOS_CANFrame *frame,
    const SRNOS_CANRxFilter &key, uint32_t now_ms)
{
    uint32_t lookup_steps = 0u;
    uint8_t count = 0u;
    SRNOS_CANRouterDetail::route_target_t snapshot[SRNOS_CAN_ROUTER_ROUTE_CAPACITY];
    enter_critical();
    size_t index = SRNOS_CANRouterDetail::route_lower_bound(ctx->routes, key, &lookup_steps);
    while (index < ctx->routes.count &&
           SRNOS_CANRouterDetail::same_key(ctx->routes.entries[index].filter, key)) {
        const auto &route = ctx->routes.entries[index++];
        snapshot[count++] = {route.kind, route.target, route.callback};
        lookup_steps++;
    }
    ctx->stats.rx_route_lookup_steps += lookup_steps;
    exit_critical();
    for (uint8_t i = 0u; i < count; ++i) {
        dispatch_rx_route(ctx, ch, frame, now_ms, snapshot[i]);
    }
    if (count == 0u) ctx->stats.rx_no_subscriber++;
}

extern "C" void SRNOS_CANRouterCoreOnRxFrame(SRNOS_CANChannel ch,
                                             const SRNOS_CANFrame *frame,
                                             uint32_t now_ms)
{
    if(SRNOS_CANChannelCheckClassic(ch, false)){SRNOS_CANRouterCoreNoteRxRejected(ch);return;}
    SRNOS_CANRouterCtx *ctx = ctx_of(ch);
    if (!ctx || !frame) {
        return;
    }

    SRNOS_CANFrame copy = *frame;
    if (!prepare_frame(&copy)) {
        ctx->stats.rx_dropped++;
        return;
    }

    ctx->stats.rx_pops++;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER
    if (!SRNOS_CANChannelIsRemote(ch)) SRNOS_CANRouterLinkObserveClassic(ch, &copy, now_ms);
#endif
    if (!SRNOS_CANRouterLinkReadyForChannel(ch)) {
        ctx->stats.rx_dropped++;
        return;
    }
#if SRNOS_CAN_DEBUG
    if (__atomic_load_n(&s_debug_tap, __ATOMIC_ACQUIRE)) {
        enter_critical();
        const auto *tap = __atomic_load_n(&s_debug_tap, __ATOMIC_ACQUIRE);
        if (tap && tap->channel == ch) tap->receive(tap->user, &copy, now_ms);
        exit_critical();
    }
#endif
    SRNOS_CANRxFilter key = {};
    key.id = copy.id;
    key.flags = (uint8_t)(copy.flags & SRNOS_CAN_FRAME_FLAG_EXT);
    if (!s_configuration_frozen) {
        dispatch_unfrozen_rx(ctx, ch, &copy, key, now_ms);
        return;
    }
    /* Freeze precedes scheduler start. Entries and callback lifetimes cannot
     * change at runtime, so receive dispatch needs neither a copy nor a lock. */
    uint32_t lookup_steps = 0u;
    size_t index = SRNOS_CANRouterDetail::route_lower_bound(ctx->routes, key, &lookup_steps);
    bool matched = false;
    while (index < ctx->routes.count &&
           SRNOS_CANRouterDetail::same_key(ctx->routes.entries[index].filter, key)) {
        lookup_steps++;
        matched = true;
        dispatch_rx_route(ctx, ch, &copy, now_ms, ctx->routes.entries[index++]);
    }
    ctx->stats.rx_route_lookup_steps += lookup_steps;
    if (!matched) {
        ctx->stats.rx_no_subscriber++;
    }
}

static bool backend_try_accept(SRNOS_CANRouterCtx *ctx,
                               SRNOS_CANChannel ch,
                               const SRNOS_CANFrame *frame,
                               SRNOS_CANRouterTxClass tx_class)
{
    const SRNOS_CANRouterBackendOps *backend = backend_of(ch);
    if (!backend || !backend->try_push || !frame || !SRNOS_CANRouterLinkCanTransmitFrame(ch, frame)) {
        return false;
    }

    SRNOS_CANFrame copy = *frame;
    if (!prepare_frame(&copy)) {
        return false;
    }

    uint8_t free_level = 1u;
    if (backend->get_tx_free) {
        free_level = backend->get_tx_free(ch);
    }

    if (free_level == 0u) {
        ctx->stats.tx_backend_busy++;
        return false;
    }
    if ((tx_class == SRNOS_CAN_ROUTER_TX_CLASS_PERIODIC) &&
        (free_level <= SRNOS_CAN_ROUTER_PERIODIC_TX_FREE_RESERVE)) {
        ctx->stats.tx_backend_busy++;
        return false;
    }

    /* get_tx_free may yield in an external backend. Recheck the actual frame:
     * while stopping, only the frozen downstream stop whitelist may pass. */
    if (!SRNOS_CANRouterLinkFilterTransmitFrame(ch, &copy)) return false;
    const bool ok = backend->try_push(ch, &copy, tx_class);
    if (!ok) {
        ctx->stats.tx_backend_busy++;
    }
    return ok;
}

static void expire_oneshots_locked(SRNOS_CANRouterCtx *ctx, uint32_t now_ms)
{
    const size_t expired = SRNOS_CANRouterDetail::oneshot_expire(ctx->oneshot, now_ms);
    ctx->stats.tx_oneshot_expired += expired;
    ctx->stats.tx_oneshot_depth = ctx->oneshot.depth;
}

static bool drain_oneshots(SRNOS_CANRouterCtx *ctx, SRNOS_CANChannel ch, uint32_t now_ms)
{
    uint32_t attempts = 0u;
    while (attempts < SRNOS_CAN_ROUTER_URGENT_ATTEMPT_MAX) {
        SRNOS_CANRouterDetail::oneshot_slot_t item = {};
        uint8_t index = 0u;
        enter_critical();
        expire_oneshots_locked(ctx, now_ms);
        const bool found = SRNOS_CANRouterDetail::oneshot_peek(ctx->oneshot, &index, &item);
        exit_critical();

        if (!found) {
            return true;
        }

        if (!backend_try_accept(ctx, ch, &item.frame, SRNOS_CAN_ROUTER_TX_CLASS_URGENT)) {
            return false;
        }

        enter_critical();
        if (SRNOS_CANRouterDetail::oneshot_remove_if_seq(ctx->oneshot, index, item.seq)) {
            ctx->stats.tx_urgent_accepted++;
            ctx->stats.tx_oneshot_depth = ctx->oneshot.depth;
        }
        exit_critical();
        attempts++;
    }
    return true;
}

static group_shadow_t *find_or_alloc_shadow(SRNOS_CANRouterCtx *ctx,
                                            uint32_t group_id,
                                            uint8_t flags,
                                            uint8_t endian)
{
    for (uint32_t i = 0; i < ctx->shadows.size; ++i) {
        group_shadow_t *s = &ctx->shadows[i];
        if (s->valid && s->group_id == group_id && s->flags == flags) {
            if (!s->endian_set) {
                s->endian = endian;
                s->endian_set = true;
            }
            return s;
        }
    }
    for (uint32_t i = 0; i < ctx->shadows.size; ++i) {
        group_shadow_t *s = &ctx->shadows[i];
        if (!s->valid) {
            memset(s, 0, sizeof(*s));
            s->valid = true;
            s->group_id = group_id;
            s->flags = flags;
            s->endian = endian;
            s->endian_set = true;
            return s;
        }
    }
    return nullptr;
}

static group_shadow_t *find_shadow(SRNOS_CANRouterCtx *ctx, uint32_t group_id, uint8_t flags)
{
    for (uint32_t i = 0; i < ctx->shadows.size; ++i) {
        group_shadow_t *s = &ctx->shadows[i];
        if (s->valid && s->group_id == group_id && s->flags == flags) {
            return s;
        }
    }
    return nullptr;
}

static group_acc_t *find_or_alloc_group(SRNOS::CAN::Detail::ArrayView<group_acc_t> groups,
                                        uint32_t group_id,
                                        uint8_t flags,
                                        uint8_t endian)
{
    for (uint32_t i = 0; i < groups.size; ++i) {
        group_acc_t *g = &groups[i];
        if (g->valid && g->group_id == group_id && g->flags == flags) {
            if (!g->endian_set) {
                g->endian = endian;
                g->endian_set = true;
            }
            return g;
        }
    }
    for (uint32_t i = 0; i < groups.size; ++i) {
        group_acc_t *g = &groups[i];
        if (!g->valid) {
            memset(g, 0, sizeof(*g));
            g->valid = true;
            g->group_id = group_id;
            g->flags = flags;
            g->endian = endian;
            g->endian_set = true;
            return g;
        }
    }
    return nullptr;
}

static bool add_group_item(SRNOS::CAN::Detail::ArrayView<group_acc_t> groups,
                           const adapter_entry_t *adapter,
                           const SRNOS_CANTxItem *item,
                           SRNOS_CANTxKind kind)
{
    if (!item || item->group_i16.slot > 3u ||
        !valid_id(item->group_i16.group_id, item->group_i16.flags) ||
        (item->group_i16.endian != SRNOS_CAN_TX_ENDIAN_BE &&
         item->group_i16.endian != SRNOS_CAN_TX_ENDIAN_LE)) {
        commit_item(adapter, kind, item, SRNOS_CAN_TX_RESULT_DROPPED);
        return false;
    }

    const uint8_t flags = item->group_i16.flags;
    const uint32_t group_id = item->group_i16.group_id;
    const uint8_t endian = item->group_i16.endian;
    group_acc_t *g = find_or_alloc_group(groups, group_id, flags, endian);
    if (!g || (g->endian_set && g->endian != endian)) {
        commit_item(adapter, kind, item, SRNOS_CAN_TX_RESULT_DROPPED);
        return false;
    }

    const uint8_t slot = item->group_i16.slot;
    if (g->slot_item[slot].used) {
        commit_ref(&g->slot_item[slot].adapter,
                   kind,
                   &g->slot_item[slot].item,
                   SRNOS_CAN_TX_RESULT_DROPPED);
    }

    g->slot_used[slot] = true;
    g->slot_val[slot] = item->group_i16.value;
    g->slot_item[slot].used = true;
    g->slot_item[slot].adapter.obj = adapter->obj;
    g->slot_item[slot].adapter.commit_tx = adapter->ops.commit_tx;
    g->slot_item[slot].item = *item;
    return true;
}

static void compose_group_frame(SRNOS_CANRouterCtx *ctx,
                                const group_acc_t *g,
                                SRNOS_CANFrame *out)
{
    memset(out, 0, sizeof(*out));
    out->id = g->group_id;
    out->flags = g->flags;
    out->dlc = 8u;

    const group_shadow_t *shadow = find_shadow(ctx, g->group_id, g->flags);
    const bool le = (g->endian == SRNOS_CAN_TX_ENDIAN_LE);
    for (uint8_t slot = 0; slot < 4u; ++slot) {
        int16_t value = 0;
        if (g->slot_used[slot]) {
            value = g->slot_val[slot];
        } else if (shadow && shadow->slot_valid[slot]) {
            value = shadow->slot_val[slot];
        }

        const uint16_t u = (uint16_t)value;
        if (le) {
            out->data[2u * slot + 0u] = (uint8_t)(u & 0xFFu);
            out->data[2u * slot + 1u] = (uint8_t)((u >> 8) & 0xFFu);
        } else {
            out->data[2u * slot + 0u] = (uint8_t)((u >> 8) & 0xFFu);
            out->data[2u * slot + 1u] = (uint8_t)(u & 0xFFu);
        }
    }
}

static void commit_group(SRNOS_CANRouterCtx *ctx,
                         group_acc_t *g,
                         SRNOS_CANTxKind kind,
                         SRNOS_CANTxResult result)
{
    group_shadow_t *shadow = nullptr;
    if (result == SRNOS_CAN_TX_RESULT_ACCEPTED) {
        shadow = find_or_alloc_shadow(ctx, g->group_id, g->flags, g->endian);
    }

    for (uint8_t slot = 0; slot < 4u; ++slot) {
        if (!g->slot_item[slot].used) {
            continue;
        }
        commit_ref(&g->slot_item[slot].adapter, kind, &g->slot_item[slot].item, result);
        if (shadow && result == SRNOS_CAN_TX_RESULT_ACCEPTED) {
            shadow->slot_valid[slot] = true;
            shadow->slot_val[slot] = g->slot_val[slot];
        }
    }
}

static bool transmit_raw_item(SRNOS_CANRouterCtx *ctx,
                              SRNOS_CANChannel ch,
                              const adapter_entry_t *adapter,
                              SRNOS_CANTxKind kind,
                              const SRNOS_CANTxItem *item)
{
    if (!item) {
        return true;
    }

    SRNOS_CANFrame frame = item->frame;
    if (!prepare_frame(&frame)) {
        commit_item(adapter, kind, item, SRNOS_CAN_TX_RESULT_DROPPED);
        if (kind == SRNOS_CAN_TX_KIND_PERIODIC) {
            ctx->stats.tx_periodic_dropped++;
        }
        return true;
    }

    const SRNOS_CANRouterTxClass tx_class = (kind == SRNOS_CAN_TX_KIND_URGENT) ?
                                           SRNOS_CAN_ROUTER_TX_CLASS_URGENT :
                                           SRNOS_CAN_ROUTER_TX_CLASS_PERIODIC;
    if (!backend_try_accept(ctx, ch, &frame, tx_class)) {
        if (kind == SRNOS_CAN_TX_KIND_URGENT) {
            return false;
        }
        commit_item(adapter, kind, item, SRNOS_CAN_TX_RESULT_DROPPED);
        ctx->stats.tx_periodic_dropped++;
        return true;
    }

    commit_item(adapter, kind, item, SRNOS_CAN_TX_RESULT_ACCEPTED);
    if (kind == SRNOS_CAN_TX_KIND_URGENT) {
        ctx->stats.tx_urgent_accepted++;
    } else {
        ctx->stats.tx_periodic_accepted++;
    }
    return true;
}

/* CAN4's single worker interleaves RX between individual TX attempts. Cursor
 * storage stays in ordinary BSS, leaving the ITCM queue layout unchanged.
 * Polled items and group accumulators survive a scheduling budget boundary. */
struct SRNOS_CANTxCursor {
    uint8_t phase, adapter_index, item_index, item_count, group_index, oneshot_count;
    uint32_t cycle_ms, tick_ms;
    bool tick_valid, periodic_scanned;
    adapter_entry_t adapter;
};
static constexpr unsigned cursor_count = SRNOS_CAN_CONTROLLER_COUNT *
    (SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER ? 2u : 1u);
static SRNOS_CANTxCursor s_step[cursor_count];

static SRNOS_CANTxCursor &tx_cursor(SRNOS_CANChannel ch)
{
    return s_step[SRNOS_CANChannelIsRemote(ch) ?
        SRNOS_CAN_CONTROLLER_COUNT + ch - SRNOS_CAN_CH_REMOTE1 : ch - 1u];
}

static bool drain_adapter_urgent(SRNOS_CANRouterCtx *ctx, SRNOS_CANChannel ch, uint32_t now_ms)
{
    uint32_t attempts = 0u;
    SRNOS_CANTxItem *items = ctx->tx_scratch.items;

    for (unsigned i = 0; i < ctx->adapter_count; ++i) {
        const auto &adapter = ctx->adapters[i];
        if (!adapter.ops.poll_tx || adapter.poll_mode == SRNOS_CAN_POLL_PERIODIC_ONLY) continue;
        if (!SRNOS_CANRouterLinkReadyForChannel(ch)) return false;
        if (adapter.poll_mode == SRNOS_CAN_POLL_DEFAULT)
            memset(items, 0, sizeof(ctx->tx_scratch.items));
        const size_t n = adapter.ops.poll_tx(adapter.obj,
                                             SRNOS_CAN_TX_KIND_URGENT,
                                             items,
                                             SRNOS_CAN_ROUTER_POLL_TX_MAX,
                                             now_ms);
        for (size_t k = 0; k < n && k < SRNOS_CAN_ROUTER_POLL_TX_MAX; ++k) {
            attempts++;
            if (items[k].format == SRNOS_CAN_TX_FORMAT_RAW_FRAME) {
                if (!transmit_raw_item(ctx, ch, &adapter, SRNOS_CAN_TX_KIND_URGENT, &items[k])) {
                    return false;
                }
            } else if (items[k].format == SRNOS_CAN_TX_FORMAT_GROUP_I16) {
                auto groups = ctx->tx_scratch.groups;
                for (auto &group : ctx->tx_scratch.groups) group.valid = false;
                if (!add_group_item(groups, &adapter, &items[k], SRNOS_CAN_TX_KIND_URGENT)) {
                    continue;
                }
                SRNOS_CANFrame frame = {};
                compose_group_frame(ctx, &groups[0], &frame);
                if (!backend_try_accept(ctx, ch, &frame, SRNOS_CAN_ROUTER_TX_CLASS_URGENT)) {
                    return false;
                }
                commit_group(ctx, &groups[0], SRNOS_CAN_TX_KIND_URGENT, SRNOS_CAN_TX_RESULT_ACCEPTED);
                ctx->stats.tx_urgent_accepted++;
            } else {
                commit_item(&adapter, SRNOS_CAN_TX_KIND_URGENT, &items[k], SRNOS_CAN_TX_RESULT_DROPPED);
            }

            if (attempts >= SRNOS_CAN_ROUTER_URGENT_ATTEMPT_MAX) {
                return true;
            }
        }
    }
    return true;
}

/* Registration freezes before workers start. The channel's TX worker owns
 * the due dates and cursor. New urgent requests can arrive within a tick. */
static void run_adapter_ticks(SRNOS_CANRouterCtx *ctx, SRNOS_CANTxCursor &cursor, uint32_t now_ms)
{
    if (cursor.tick_valid && cursor.tick_ms == now_ms) return;
    cursor.tick_valid = true;
    cursor.tick_ms = now_ms;
    cursor.periodic_scanned = false;
    for (unsigned i = 0; i < ctx->adapter_count; ++i) {
        const auto &adapter = ctx->adapters[i];
        if (adapter.ops.tick) adapter.ops.tick(adapter.obj, now_ms);
    }
}

/* The link owner calls this while its remote transport is unavailable.
 * Advancing feedback validity must not reopen polling, transmission or RX. */
extern "C" void SRNOS_CANRouterCoreTickAdapters(SRNOS_CANChannel ch, uint32_t now_ms)
{
    if (SRNOS_CANChannelCheckClassic(ch, false)) return;
    auto *ctx = ctx_of(ch);
    if (ctx && ctx->adapter_count != 0u) run_adapter_ticks(ctx, tx_cursor(ch), now_ms);
}

static void drain_periodic(SRNOS_CANRouterCtx *ctx, SRNOS_CANChannel ch, uint32_t now_ms, SRNOS_CANTxCursor &cursor)
{
    uint32_t attempts = 0u;
    auto groups = ctx->tx_scratch.groups;
    SRNOS_CANTxItem *items = ctx->tx_scratch.items;

    bool have_groups = false;

    for (unsigned i = 0; i < ctx->adapter_count; ++i) {
        auto &adapter = ctx->adapters[i];
        if (!adapter.ops.poll_tx || !time_reached(now_ms, adapter.next_due_ms)) continue;
        if (!SRNOS_CANRouterLinkReadyForChannel(ch)) return;
        adapter.next_due_ms = now_ms + adapter.period_ms;
        if (adapter.poll_mode == SRNOS_CAN_POLL_DEFAULT)
            memset(items, 0, sizeof(ctx->tx_scratch.items));
        const size_t n = adapter.ops.poll_tx(adapter.obj,
                                             SRNOS_CAN_TX_KIND_PERIODIC,
                                             items,
                                             SRNOS_CAN_ROUTER_POLL_TX_MAX,
                                             now_ms);
        for (size_t k = 0; k < n && k < SRNOS_CAN_ROUTER_POLL_TX_MAX; ++k) {
            if (items[k].format == SRNOS_CAN_TX_FORMAT_RAW_FRAME) {
                (void)transmit_raw_item(ctx, ch, &adapter, SRNOS_CAN_TX_KIND_PERIODIC, &items[k]);
                attempts++;
            } else if (items[k].format == SRNOS_CAN_TX_FORMAT_GROUP_I16) {
                if (!have_groups) {
                    for (auto &group : ctx->tx_scratch.groups) group.valid = false;
                    have_groups = true;
                }
                (void)add_group_item(groups, &adapter, &items[k], SRNOS_CAN_TX_KIND_PERIODIC);
            } else {
                commit_item(&adapter, SRNOS_CAN_TX_KIND_PERIODIC, &items[k], SRNOS_CAN_TX_RESULT_DROPPED);
                ctx->stats.tx_periodic_dropped++;
            }
            if (attempts >= SRNOS_CAN_ROUTER_PERIODIC_ATTEMPT_MAX) {
                break;
            }
        }
        if (attempts >= SRNOS_CAN_ROUTER_PERIODIC_ATTEMPT_MAX) {
            break;
        }
    }

    /* An exhausted batch can leave due adapters for a same-tick retry. */
    if (attempts < SRNOS_CAN_ROUTER_PERIODIC_ATTEMPT_MAX) cursor.periodic_scanned = true;
    if (!have_groups) return;
    for (uint32_t i = 0; i < groups.size; ++i) {
        group_acc_t *g = &groups[i];
        if (!g->valid) {
            continue;
        }
        SRNOS_CANFrame frame = {};
        compose_group_frame(ctx, g, &frame);
        if (backend_try_accept(ctx, ch, &frame, SRNOS_CAN_ROUTER_TX_CLASS_PERIODIC)) {
            commit_group(ctx, g, SRNOS_CAN_TX_KIND_PERIODIC, SRNOS_CAN_TX_RESULT_ACCEPTED);
            ctx->stats.tx_periodic_accepted++;
        } else {
            commit_group(ctx, g, SRNOS_CAN_TX_KIND_PERIODIC, SRNOS_CAN_TX_RESULT_DROPPED);
            ctx->stats.tx_periodic_dropped++;
        }
        attempts++;
        if (attempts >= SRNOS_CAN_ROUTER_PERIODIC_ATTEMPT_MAX) {
            break;
        }
    }
}

extern "C" void SRNOS_CANRouterCoreDrainTx(SRNOS_CANChannel ch, uint32_t now_ms)
{
    if(SRNOS_CANChannelCheckClassic(ch, false) || !SRNOS_CANRouterLinkReadyForChannel(ch))return;
    SRNOS_CANRouterCtx *ctx = ctx_of(ch);
    if (!ctx) {
        return;
    }

    auto &cursor = tx_cursor(ch);
    if (ctx->adapter_count != 0u) run_adapter_ticks(ctx, cursor, now_ms);

    if (!drain_oneshots(ctx, ch, now_ms)) {
        return;
    }
    /* Raw/oneshot-only applications must not clear 24 group accumulators on
     * every hardware completion. Registered adapters keep their 1 ms contract. */
    if (ctx->adapter_count == 0u) return;
    if (!drain_adapter_urgent(ctx, ch, now_ms)) {
        return;
    }
    if (!cursor.periodic_scanned) drain_periodic(ctx, ch, now_ms, cursor);
}

extern "C" uint32_t SRNOS_CANRouterCoreNextTxWait(SRNOS_CANChannel ch, uint32_t now_ms)
{
    auto *ctx=ctx_of(ch);if(!ctx)return UINT32_MAX;
    uint32_t wait=UINT32_MAX;
    enter_critical();
    /* No public urgent-ready notification exists for adapters, so changing
     * this cadence would silently delay parent application commands. */
    for(unsigned i=0;i<ctx->adapter_count;i++) {
        const auto &a=ctx->adapters[i];
        if(a.ops.tick || a.ops.poll_tx){wait=1;break;}
    }
    if(ctx->oneshot.expiry_size) {
        uint32_t deadline=ctx->oneshot.slots[ctx->oneshot.expiry_heap[0]].deadline_ms;
        int32_t delta=(int32_t)(deadline-now_ms);
        uint32_t expiry=delta<=0?0:(uint32_t)delta;
        if(expiry<wait)wait=expiry;
        const auto *backend=backend_of(ch);
        if(backend && backend->retry_wait_ms) {
            uint32_t retry=backend->retry_wait_ms(ch,now_ms);
            if(retry<wait)wait=retry;
        }
        /* Full hardware FIFO wakes via TX completion; never spin at full. */
    }
    exit_critical();return wait;
}

/* The link withdraws READY before clearing. The physical worker may hold a
 * copied item; backend_try_accept checks READY again before the submission.
 * Sequence numbers deliberately survive a clear to prevent slot ABA. */
extern "C" void SRNOS_CANRouterCoreClearQueued(SRNOS_CANChannel ch)
{
    auto *ctx = ctx_of(ch);
    if (!ctx) return;
    auto &cursor = tx_cursor(ch);
    enter_critical();
    ctx->oneshot.initialized = false;
    SRNOS_CANRouterDetail::oneshot_init(ctx->oneshot);
    ctx->stats.tx_oneshot_depth = 0u;
    cursor = {};
    for (auto &shadow : ctx->shadows) std::memset(&shadow, 0, sizeof(shadow));
    for (auto &group : ctx->tx_scratch.groups) std::memset(&group, 0, sizeof(group));
    std::memset(ctx->tx_scratch.items, 0, sizeof(ctx->tx_scratch.items));
    exit_critical();
}

#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
extern "C" void SRNOS_CANRouterCoreResetRemote(SRNOS_CANChannel ch)
{
    if (!SRNOS_CANChannelIsRemote(ch) || SRNOS_CANRouterLinkReadyForChannel(ch)) return;
    auto *ctx = ctx_of(ch);
    if (!ctx) return;
    SRNOS_CANRouterCoreClearQueued(ch);
    /* Registration is immutable at runtime. The link worker owns remote TX;
     * invoke adapter hooks without holding the routing critical section. */
    for (unsigned i = 0u; i < ctx->adapter_count; ++i) {
        auto &entry = ctx->adapters[i];
        if (entry.ops.transport_reset) entry.ops.transport_reset(entry.obj);
        entry.next_due_ms = 0u;
    }
}

#endif
extern "C" void SRNOS_CANRouterCoreClearForwardedRoute(SRNOS_CANChannel ch,
                                                      const SRNOS_CANRouteDescriptor *route)
{
    auto *ctx = ctx_of(ch);
    if (!ctx || !route || route->direction != SRNOS_CAN_ROUTE_TX || route->length > 8u) return;
    const bool grouped = route->group_slot < 4u && route->length == 8u;
    enter_critical();
    for (uint8_t slot = 0u; slot < ctx->oneshot.capacity; ++slot) {
        auto &queued = ctx->oneshot.slots[slot];
        auto &frame = queued.frame;
        if (!queued.used || route->id != frame.id || route->flags != frame.flags ||
            route->length != frame.dlc) continue;
        if (route->match_mask && (route->match_offset >= frame.dlc ||
            (frame.data[route->match_offset] & route->match_mask) != route->match_value)) continue;
        if (grouped) {
            frame.data[2u * route->group_slot] = 0u;
            frame.data[2u * route->group_slot + 1u] = 0u;
        } else {
            (void)SRNOS_CANRouterDetail::oneshot_remove_if_seq(ctx->oneshot, slot, queued.seq);
        }
    }
    if (grouped) {
        const uint8_t slot = route->group_slot;
        for (auto &shadow : ctx->shadows) {
            if (!shadow.valid || shadow.group_id != route->id || shadow.flags != route->flags) continue;
            shadow.slot_valid[slot] = true;
            shadow.slot_val[slot] = 0;
        }
        for (auto &group : ctx->tx_scratch.groups) {
            if (!group.valid || group.group_id != route->id || group.flags != route->flags) continue;
            group.slot_used[slot] = true;
            group.slot_val[slot] = 0;
            group.slot_item[slot] = {};
        }
    }
    ctx->stats.tx_oneshot_depth = ctx->oneshot.depth;
    exit_critical();
}

#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
extern "C" void SRNOS_CANRouterCoreResetRemoteAdapter(SRNOS_CANChannel ch,
                                                     uint8_t adapter_index)
{
    if (!SRNOS_CANChannelIsRemote(ch)) return;
    auto *ctx = ctx_of(ch);
    if (!ctx || adapter_index >= ctx->adapter_count) return;
    auto &entry = ctx->adapters[adapter_index];
    /* Describe and transport_reset are adapter callbacks; do not run them
     * under the routing lock. The link worker owns remote TX, so no other
     * worker can resume a copied remote batch during this transition. */
    if (entry.ops.describe) {
        for (size_t index = 0u; index < 16u; ++index) {
            SRNOS_CANRouteDescriptor route{};
            if (!entry.ops.describe(entry.obj, index, &route)) break;
            SRNOS_CANRouterCoreClearForwardedRoute(ch, &route);
        }
    }
    enter_critical();
    auto &cursor = tx_cursor(ch);
    cursor.periodic_scanned = false;
    if (cursor.adapter.obj == entry.obj) {
        /* adapter_index already points to the next adapter. Preserve that
         * cursor and accumulated peer groups; discard only this polled batch. */
        cursor.item_index = cursor.item_count = 0u;
        cursor.adapter = {};
        std::memset(ctx->tx_scratch.items, 0, sizeof(ctx->tx_scratch.items));
    }
    entry.next_due_ms = 0u;
    exit_critical();
    if (entry.ops.transport_reset) entry.ops.transport_reset(entry.obj);
}

extern "C" void SRNOS_CANRouterCoreNoteRxGap(SRNOS_CANChannel ch, const SRNOS_CANFrame *frame)
{
    if (!SRNOS_CANChannelIsRemote(ch) || !frame || frame->dlc > 8u) return;
    const auto *ctx = ctx_of(ch);
    if (!ctx) return;
    for (unsigned i = 0u; i < ctx->adapter_count; ++i) {
        const auto &entry = ctx->adapters[i];
        if (!entry.ops.describe || !entry.ops.on_rx_gap) continue;
        for (size_t index = 0u; index < 16u; ++index) {
            SRNOS_CANRouteDescriptor route{};
            if (!entry.ops.describe(entry.obj, index, &route)) break;
            if (route.direction != SRNOS_CAN_ROUTE_RX || route.id != frame->id ||
                route.flags != frame->flags || route.length != frame->dlc) continue;
            if (route.match_mask && (route.match_offset >= frame->dlc ||
                (frame->data[route.match_offset] & route.match_mask) != route.match_value)) continue;
            entry.ops.on_rx_gap(entry.obj);
            break;
        }
    }
}

#endif
extern "C" bool SRNOS_CANRouterCoreStepTx(SRNOS_CANChannel ch,uint32_t now_ms)
{
    auto *ctx=ctx_of(ch);
    if(!ctx || SRNOS_CANChannelCheckClassic(ch, false) != 0 || !SRNOS_CANRouterLinkReadyForChannel(ch))return false;
    auto &s=tx_cursor(ch);
    if(ctx->adapter_count)run_adapter_ticks(ctx,s,now_ms);
    /* Queued oneshots retain their priority and expiry semantics on every
     * step; they can preempt a suspended adapter batch without overwriting it. */
rescan:
    SRNOS_CANRouterDetail::oneshot_slot_t one{};uint8_t index=0;
    enter_critical();expire_oneshots_locked(ctx,now_ms);
    bool found=(!ctx->adapter_count || (!s.phase && s.oneshot_count<SRNOS_CAN_ROUTER_URGENT_ATTEMPT_MAX)) &&
        SRNOS_CANRouterDetail::oneshot_peek(ctx->oneshot,&index,&one);
    exit_critical();
    if(found) {
        if(!backend_try_accept(ctx,ch,&one.frame,SRNOS_CAN_ROUTER_TX_CLASS_URGENT))return false;
        enter_critical();
        if(SRNOS_CANRouterDetail::oneshot_remove_if_seq(ctx->oneshot,index,one.seq)) {
            ++ctx->stats.tx_urgent_accepted;ctx->stats.tx_oneshot_depth=ctx->oneshot.depth;
        }
        exit_critical();if(ctx->adapter_count)++s.oneshot_count;return true;
    }
    if(!ctx->adapter_count)return false;
    if(!s.phase) {s.phase=1;s.adapter_index=s.item_count=s.item_index=0;s.cycle_ms=now_ms;}
    /* Frozen registration bounds this traversal to 2*64 adapters and 24
     * groups; each call submits at most one physical CAN frame. */
    for(;;) {
        if(s.phase==3) {
            while(s.group_index<ctx->tx_scratch.groups.size) {
                auto &g=ctx->tx_scratch.groups[s.group_index++];
                if(!g.valid)continue;
                SRNOS_CANFrame frame{};compose_group_frame(ctx,&g,&frame);
                bool ok=backend_try_accept(ctx,ch,&frame,SRNOS_CAN_ROUTER_TX_CLASS_PERIODIC);
                commit_group(ctx,&g,SRNOS_CAN_TX_KIND_PERIODIC,ok?SRNOS_CAN_TX_RESULT_ACCEPTED:SRNOS_CAN_TX_RESULT_DROPPED);
                if(ok)++ctx->stats.tx_periodic_accepted;else ++ctx->stats.tx_periodic_dropped;
                g.valid=false;return true;
            }
            s.phase=0;s.oneshot_count=0;
            /* Budget boundaries must not turn retained oneshots into a
             * synthetic idle/1ms wait after servicing adapters. */
            enter_critical();bool queued=ctx->oneshot.depth!=0;exit_critical();
            if(queued)goto rescan;
            return false;
        }
        SRNOS_CANTxKind kind=s.phase==1?SRNOS_CAN_TX_KIND_URGENT:SRNOS_CAN_TX_KIND_PERIODIC;
        if(s.item_index<s.item_count) {
            auto &item=ctx->tx_scratch.items[s.item_index];
            if(item.format==SRNOS_CAN_TX_FORMAT_RAW_FRAME) {
                if(!transmit_raw_item(ctx,ch,&s.adapter,kind,&item))return false;
                ++s.item_index;return true;
            }
            if(item.format==SRNOS_CAN_TX_FORMAT_GROUP_I16) {
                if(s.phase==1) {
                    auto groups=ctx->tx_scratch.groups;
                    for(auto &g:ctx->tx_scratch.groups)g.valid=false;
                    if(add_group_item(groups,&s.adapter,&item,kind)) {
                        SRNOS_CANFrame frame{};compose_group_frame(ctx,&groups[0],&frame);
                        if(!backend_try_accept(ctx,ch,&frame,SRNOS_CAN_ROUTER_TX_CLASS_URGENT))return false;
                        commit_group(ctx,&groups[0],kind,SRNOS_CAN_TX_RESULT_ACCEPTED);
                        ++ctx->stats.tx_urgent_accepted;
                    }
                    ++s.item_index;return true;
                }
                (void)add_group_item(ctx->tx_scratch.groups,&s.adapter,&item,kind);
            } else {
                commit_item(&s.adapter,kind,&item,SRNOS_CAN_TX_RESULT_DROPPED);
                if(s.phase==2)++ctx->stats.tx_periodic_dropped;
            }
            ++s.item_index;continue;
        }
        s.item_index=s.item_count=0;
        if(s.adapter_index==ctx->adapter_count) {
            if(s.phase==1) {
                s.phase=2;s.adapter_index=0;
                for(auto &g:ctx->tx_scratch.groups)g.valid=false;
            } else {s.phase=3;s.group_index=0;}
            continue;
        }
        auto &entry=ctx->adapters[s.adapter_index++];
        if(!entry.ops.poll_tx || (s.phase==1 && entry.poll_mode==SRNOS_CAN_POLL_PERIODIC_ONLY) ||
           (s.phase==2 && !time_reached(now_ms,entry.next_due_ms)))continue;
        if(s.phase==2)entry.next_due_ms=now_ms+entry.period_ms;
        s.adapter=entry;
        if (!SRNOS_CANRouterLinkReadyForChannel(ch)) return false;
        size_t n=entry.ops.poll_tx(entry.obj,kind,ctx->tx_scratch.items,SRNOS_CAN_ROUTER_POLL_TX_MAX,s.cycle_ms);
        s.item_count=(uint8_t)(n>SRNOS_CAN_ROUTER_POLL_TX_MAX?SRNOS_CAN_ROUTER_POLL_TX_MAX:n);
    }
}
