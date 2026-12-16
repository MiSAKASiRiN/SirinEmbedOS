#include "cycle_internal.h"
#include "thread_internal.h"
#include "monitor_internal.h"
#include "SirinEmbedOS/Config.h"
#include "Devices/monitor_adc_board.h"
#include "SirinEmbedOS/Diagnostics/Time/Time.h"
#include "cmsis_os2.h"
#include "FreeRTOS.h"
#include "task.h"

static SRNOS_SystemMonitorSnapshot state;
static SRNOS_MonitorBaseline baselines[SRNOS_MONITOR_MAX_TASKS];
static bool prepared,started,enabled,calibrated,quarantined;
static SRNOS_MonitorCalibration calibration;
/* Ceil to ticks, never busy-wait. Period and conversion timeout are short. */
static uint32_t ticks_for(uint64_t us)
{
    uint64_t ticks=(us*osKernelGetTickFreq()+999999)/1000000;
    return ticks?(uint32_t)ticks:1u;
}
static void adc_failure(bool timeout)
{
    ++state.adc.errors;
    if(timeout) ++state.adc.timeouts;
    state.adc.valid_fields=0;
    state.adc.state=SRNOS_MONITOR_ADC_ERROR;
    if (!SRNOS_BoardADCStop()) {
        quarantined=true; state.adc.state=SRNOS_MONITOR_ADC_QUARANTINED;
    } else { ++state.adc.recoveries; calibrated=false; }
}
static void sample_adc(void)
{
    if (quarantined) return;
    if (!calibrated) {
        uint16_t c[3];
        if (!SRNOS_BoardADCInitialize(osThreadGetId(),c)) { adc_failure(false); return; }
        calibration=(SRNOS_MonitorCalibration){c[0],c[1],c[2]}; calibrated=true;
    }
    if (!SRNOS_BoardADCStart()) { adc_failure(false); return; }
    (void)osThreadFlagsWait(SRNOS_BOARD_ADC_EVENT,osFlagsWaitAny,ticks_for(10000));
    SRNOS_BoardADCResult result;
    bool completed=SRNOS_BoardADCTake(&result);
    /* A delayed task can observe an on-time IRQ after the wait's deadline.
     * Its IRQ timestamp, rather than our scheduling time, decides timeout. */
    bool timeout=!completed || result.end_us<result.start_us || result.end_us-result.start_us>10000;
    if (timeout || result.error) { adc_failure(timeout); return; }
    if (!SRNOS_BoardADCStop()) {
        quarantined=true; ++state.adc.errors; state.adc.valid_fields=0;
        state.adc.state=SRNOS_MONITOR_ADC_QUARANTINED; return;
    }
    SRNOS_MonitorConvert(&state.adc,result.raw,&calibration,result.start_us,result.end_us);
}
typedef struct {
    uint64_t deadline, retry_us;
    uint32_t next_tick;
    uint8_t next_slot;
} monitor_loop_t;

static uint8_t sample_tasks(uint8_t first)
{
    if (first==1) {
        state.task_count=0; state.flags&=~SRNOS_MONITOR_CPU_VALID;
    }
    uint32_t hz=SRNOS_TimeGetCpuHz();
    for (uint8_t slot=first;slot<=SRNOS_MONITOR_MAX_TASKS;slot++) {
        SRNOS_RuntimeSample raw;
        SRNOS_MonitorTask record;
        SRNOS_RuntimeSampleSlot(slot,&raw);
        SRNOS_MonitorTaskUpdate(&record,&baselines[slot-1],&raw,hz);
        if(raw.active) SRNOS_CycleSample(slot,raw.generation,&record.cycle);
        if(record.flags&SRNOS_MONITOR_TASK_ACTIVE) ++state.task_count;
        if(record.flags&SRNOS_MONITOR_TASK_CPU_VALID) {
            if(record.flags&SRNOS_MONITOR_TASK_IDLE) {
                state.idle_ppm=record.cpu_ppm; state.busy_ppm=1000000u-record.cpu_ppm;
                state.flags|=SRNOS_MONITOR_CPU_VALID;
            }
            if(record.flags&SRNOS_MONITOR_TASK_SELF) state.monitor_cpu_ppm=record.cpu_ppm;
        }
        SRNOS_MonitorPublishTask(&record);
        if(slot%4==0 && slot<SRNOS_MONITOR_MAX_TASKS) {
            if (SRNOS_MONITOR_ADC_PERIOD_MS<1000u) return slot+1;
            (void)osDelay(1);
        }
    }
    uint32_t maximum=SRNOS_RuntimeMaxCriticalCycles();
    if(SRNOS_CycleMaxCriticalCycles()>maximum) maximum=SRNOS_CycleMaxCriticalCycles();
    if(SRNOS_MonitorMaxCopyCycles()>maximum) maximum=SRNOS_MonitorMaxCopyCycles();
    if(hz) state.max_critical_us=(uint32_t)(((uint64_t)maximum*1000000u+hz-1)/hz);
    state.slot_overflows=SRNOS_RuntimeOverflows();
    return 0;
}
static bool monitor_wait(void *arg)
{
    monitor_loop_t *c=arg;
    if (SRNOS_MONITOR_ADC_PERIOD_MS<1000u) {
        /* Absolute RTOS ticks keep conversion time out of the sample period. */
        if ((int32_t)(c->next_tick-osKernelGetTickCount())>0) (void)osDelayUntil(c->next_tick);
        return true;
    }
    for(;;) {
        uint64_t now=SRNOS_TimeGetUptimeUs();if(now>=c->deadline)return true;
        (void)osDelay(ticks_for(c->deadline-now));
    }
}
static void monitor_step(void *arg)
{
    monitor_loop_t *c=arg;
    const uint64_t start=SRNOS_TimeGetUptimeUs();
    if (SRNOS_MONITOR_ADC_PERIOD_MS<1000u) {
        c->next_tick=osKernelGetTickCount()+SRNOS_MONITOR_ADC_PERIOD_MS;
        if (!quarantined && start>=c->retry_us) {
            sample_adc();
            SRNOS_MonitorPublishADC(&state.adc);
            if (state.adc.state!=SRNOS_MONITOR_ADC_READY)
                c->retry_us=SRNOS_TimeGetUptimeUs()+SRNOS_MONITOR_PERIOD_US;
        }
    } else sample_adc();
    if (!c->next_slot) {
        if (start<c->deadline) return;
        const uint64_t late=start-c->deadline;
        if(late>state.max_wake_late_us)state.max_wake_late_us=late>UINT32_MAX?UINT32_MAX:(uint32_t)late;
        c->next_slot=1;
    }
    c->next_slot=sample_tasks(c->next_slot);
    if (c->next_slot) return;
    const uint64_t now=SRNOS_TimeGetUptimeUs();
    c->deadline=SRNOS_MonitorNextDeadline(c->deadline,now,&state.skipped_cycles);
    if(SRNOS_MONITOR_ADC_PERIOD_MS==1000u && c->deadline<start+SRNOS_MONITOR_PERIOD_US)
        c->deadline=start+SRNOS_MONITOR_PERIOD_US;
    state.updated_us=now;++state.sequence;SRNOS_MonitorPublish(&state);
}
static void worker(void *unused)
{
    (void)unused;
    monitor_loop_t context={.deadline=SRNOS_TimeGetUptimeUs(),.next_tick=osKernelGetTickCount()};
    const SRNOS_InternalLoop loop={monitor_step,monitor_wait,&context,SRNOS_MONITOR_ADC_PERIOD_MS,true};
    SRNOS_KernelRunLoop(&loop);
}
bool SRNOS_SystemMonitorPrepare(bool enable)
{
    if(prepared || osKernelGetState()!=osKernelInactive) return false;
    SRNOS_TimeInit(0); if(!SRNOS_TimeIsReady()) return false;
    enabled=enable; prepared=true;
    state.flags=enable?SRNOS_MONITOR_ENABLED:0;
    state.adc.state=enable?SRNOS_MONITOR_ADC_STARTING:SRNOS_MONITOR_ADC_DISABLED;
    SRNOS_MonitorPublish(&state); return true;
}
uint32_t SRNOS_SystemMonitorHeapBudget(bool enabled)
{
    return enabled ? SRNOS_MONITOR_WORKER_STACK_BYTES + SRNOS_MONITOR_WORKER_RESERVE_BYTES : 0u;
}
bool SRNOS_SystemMonitorStart(void)
{
    if(!prepared || started || osKernelGetState()!=osKernelReady) return false;
    if(enabled) {
        const osThreadAttr_t attr={.name="SRNOS_Monitor",.stack_size=SRNOS_MONITOR_WORKER_STACK_BYTES,
            .priority=SRNOS_MONITOR_ADC_PERIOD_MS==1u ? osPriorityBelowNormal : osPriorityLow};
        if(!SRNOS_KernelThreadNew(worker,NULL,&attr)) return false;
    }
    started=true; return true;
}
