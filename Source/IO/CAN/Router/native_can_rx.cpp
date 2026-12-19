#include "thread_internal.h"
#include "native_can_backend_internal.h"

#include "IO/CAN/Native/fdcan_internal.h"
#include "../can_controller_internal.h"
#include "../FD/can_fd_internal.h"
#include "../RouterLink/router_link_internal.h"
#include "cmsis_os2.h"
#include "stm32h7xx_hal.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

#ifndef SRNOS_NATIVE_CAN_RX_BATCH
#define SRNOS_NATIVE_CAN_RX_BATCH 32u
#endif
static_assert(SRNOS_NATIVE_CAN_RX_BATCH>0 && SRNOS_NATIVE_CAN_RX_BATCH<=32, "native RX batch limit");

static void route_rx_frame(SRNOS_CANChannel ch, const SRNOS_FDCANRxFrame *in)
{
    if (!in) {
        return;
    }

    const bool fd = SRNOS_CANControllerIsFD(ch);
    /* The pinned HAL returns the unshifted 4-bit DLC. FDF is required even
     * for 0..8-byte FD frames; never reinterpret them as a Classic protocol. */
    const uint8_t length = in->dlc <= 15u ?
        SRNOS_CANFDDlcToLength((uint8_t)in->dlc) : 0xffu;
    if (length == 0xffu || (!fd && length > 8u) ||
        (in->attributes & FDCAN_REMOTE_FRAME) ||
        bool(in->attributes & FDCAN_FD_CAN) != fd) {
        if (fd) SRNOS_CANFDCoreNoteRxRejected(ch);
        else SRNOS_CANRouterCoreNoteRxRejected(ch);
        return;
    }
    if (fd) {
        SRNOS_CANFDFrame frame = {};
        frame.id = in->id;
        frame.length = length;
        if (in->attributes & FDCAN_EXTENDED_ID) frame.flags |= SRNOS_CANFD_FRAME_FLAG_EXT;
        if (in->attributes & FDCAN_BRS_ON) frame.flags |= SRNOS_CANFD_FRAME_FLAG_BRS;
        if (in->attributes & FDCAN_ESI_PASSIVE) frame.flags |= SRNOS_CANFD_FRAME_FLAG_ESI;
        std::memcpy(frame.data, in->data, length);
        const uint32_t now_ms = SRNOS_NativeCANBackendNowMs();
#if SRNOS_CAN_ROUTER_LINK_ROLE != SRNOS_CAN_ROUTER_LINK_ROLE_OFF
        if (SRNOS_CANRouterLinkReceive(ch, &frame, now_ms)) return;
#endif
        SRNOS_CANFDCoreOnRxFrame(ch, &frame, now_ms);
        return;
    }

    SRNOS_CANFrame frame = {};
    frame.id = in->id;
    frame.dlc = length;
    if (in->attributes & FDCAN_EXTENDED_ID) {
        frame.flags |= SRNOS_CAN_FRAME_FLAG_EXT;
    }
    std::memcpy(frame.data, in->data, length);

    SRNOS_CANRouterCoreOnRxFrame(ch, &frame, SRNOS_NativeCANBackendNowMs());
}

extern "C" void SRNOS_FDCANOnRxISR(uint8_t bus)
{
    SRNOS_NativeCANBackendSignalRx(bus);
}

extern "C" void SRNOS_NativeCANRxRouterWorker(void *argument)
{
    const SRNOS_CANChannel ch = (SRNOS_CANChannel)(uintptr_t)argument;
    SRNOS_NativeCANTaskCtx *ctx = SRNOS_NativeCANTaskCtxOf(ch);
    if (!ctx) {
        return;
    }

    SRNOS_NativeCANBackendEnsureBound(ch);

    __atomic_store_n(&ctx->rx_thread,xTaskGetCurrentTaskHandle(),__ATOMIC_RELEASE);

    (void)SRNOS_FDCANStart(ch);

    uint32_t flags=0;
    auto wait=[&]()->bool {
        (void)xTaskNotifyWait(0,UINT32_MAX,&flags,portMAX_DELAY);
        return true;
    };
    auto step=[&](){
        const bool by_isr = ((flags & osFlagsError) == 0u) &&
                            ((flags & SRNOS_NATIVE_CAN_EVT_RX) != 0u);
        if (SRNOS_CANControllerIsFD(ch)) SRNOS_CANFDCoreNoteRxWake(ch, by_isr);
        else SRNOS_CANRouterCoreNoteRxWake(ch, by_isr);

        const size_t total = SRNOS_FDCANRxDrain(ch, SRNOS_NATIVE_CAN_RX_BATCH, route_rx_frame);
        if(total == SRNOS_NATIVE_CAN_RX_BATCH) {
            /* Retain readiness after the bounded batch, including level IRQs
             * which need not produce another edge while data remains. */
            SRNOS_NativeCANBackendSignalRx(ch);
            (void)osThreadYield();
        }

    };
    /* Initial pass consumes frames accepted before this worker was registered. */
    SRNOS_KernelRunCpp(step,wait,0,false);
}
