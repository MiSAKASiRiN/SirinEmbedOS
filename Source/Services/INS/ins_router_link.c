#include "SirinEmbedOS/Config.h"
#include "ins_internal.h"
#include "ins_router_link_internal.h"
#include "IO/CAN/can_channel_internal.h"
#include "SirinEmbedOS/Kernel/System.h"
#include "SirinEmbedOS/Diagnostics/Time/Time.h"
#include "SirinEmbedOS/Core/C/Endian.h"
#include "SirinEmbedOS/Core/C/CRC32.h"
#include "stm32h7xx.h"
#include <math.h>
#include <string.h>
#include <limits.h>

_Static_assert(sizeof(float)==4,"INS RouterLink requires binary32 floats");
_Static_assert(SRNOS_CAN_ROUTER_LINK_STREAM_BYTES==104,"INS RouterLink codec size");
static bool SRNOS_INSRouterLinkPrepared;
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
static SRNOS_INSRemoteConfig SRNOS_INSRemoteRequest;
static SRNOS_INSRemoteStatus SRNOS_INSRemoteState;
static SRNOS_INSAttitude SRNOS_INSRemoteAttitude;

static uint32_t SRNOS_INSRouterLinkEnter(void) {
    uint32_t key=__get_PRIMASK();__disable_irq();return key;
}
static void SRNOS_INSRouterLinkLeave(uint32_t key) {__set_PRIMASK(key);}
#endif
static void SRNOS_INSRouterLinkPut16(uint8_t *p,size_t offset,uint16_t value) {
    (void)SRNOS_Endian_StoreLE16(SRNOS_Memory_MutableBytes(p,104),offset,value);
}
static void SRNOS_INSRouterLinkPut32(uint8_t *p,size_t offset,uint32_t value) {
    (void)SRNOS_Endian_StoreLE32(SRNOS_Memory_MutableBytes(p,104),offset,value);
}
static void SRNOS_INSRouterLinkPut64(uint8_t *p,size_t offset,uint64_t value) {
    (void)SRNOS_Endian_StoreLE64(SRNOS_Memory_MutableBytes(p,104),offset,value);
}
static uint16_t SRNOS_INSRouterLinkGet16(const uint8_t *p,size_t offset) {
    uint16_t value=0;(void)SRNOS_Endian_LoadLE16(SRNOS_Memory_Bytes(p,104),offset,&value);return value;
}
static uint32_t SRNOS_INSRouterLinkGet32(const uint8_t *p,size_t offset) {
    uint32_t value=0;(void)SRNOS_Endian_LoadLE32(SRNOS_Memory_Bytes(p,104),offset,&value);return value;
}
static uint64_t SRNOS_INSRouterLinkGet64(const uint8_t *p,size_t offset) {
    uint64_t value=0;(void)SRNOS_Endian_LoadLE64(SRNOS_Memory_Bytes(p,104),offset,&value);return value;
}
static void SRNOS_INSRouterLinkPutFloats(uint8_t *p,size_t offset,const float *values,unsigned count) {
    for(unsigned i=0;i<count;++i) {
        uint32_t bits;memcpy(&bits,values+i,4);SRNOS_INSRouterLinkPut32(p,offset+4*i,bits);
    }
}
static void SRNOS_INSRouterLinkGetFloats(const uint8_t *p,size_t offset,float *values,unsigned count) {
    for(unsigned i=0;i<count;++i) {
        uint32_t bits=SRNOS_INSRouterLinkGet32(p,offset+4*i);memcpy(values+i,&bits,4);
    }
}
static bool SRNOS_INSRouterLinkFinite(const float *values,unsigned count) {
    for(unsigned i=0;i<count;++i)if(!isfinite(values[i]))return false;return true;
}
static bool SRNOS_INSRouterLinkFieldsValid(const SRNOS_INSAttitude *a,SRNOS_INSPhase phase) {
    const uint32_t known_flags=SRNOS_INS_VALID|SRNOS_INS_PREDICTED|SRNOS_INS_SINGLE|
        SRNOS_INS_TIME_SKEW|SRNOS_INS_THERMAL_PENDING|SRNOS_INS_WARMUP_TIMEOUT|
        SRNOS_INS_HEATER_PROTECTION|SRNOS_INS_HEATER_FAULT|SRNOS_INS_UNCALIBRATED|
        SRNOS_INS_RELATIVE_HEADING;
    if(!a || (unsigned)phase>SRNOS_INS_FATAL || (a->flags&~known_flags) ||
       a->source_mask>3 || a->new_sample_mask>3 ||
       !SRNOS_INSRouterLinkFinite(a->weights,2) || !SRNOS_INSRouterLinkFinite(a->quaternion_wxyz,4) ||
       !SRNOS_INSRouterLinkFinite(a->euler_rad,3) || !SRNOS_INSRouterLinkFinite(a->accel_m_s2,3) ||
       !SRNOS_INSRouterLinkFinite(a->gyro_rad_s,3))return false;
    if(a->weights[0]<0 || a->weights[0]>1 || a->weights[1]<0 || a->weights[1]>1)return false;
    if(a->flags&SRNOS_INS_VALID) {
        float norm=0;for(unsigned i=0;i<4;++i)norm+=a->quaternion_wxyz[i]*a->quaternion_wxyz[i];
        if(!a->source_mask || !a->attitude_us || a->published_us<a->attitude_us ||
           !isfinite(norm) || norm<0.5f || norm>1.5f)return false;
    }
    return true;
}
bool SRNOS_INSRouterLinkEncode(const SRNOS_INSAttitude *a,SRNOS_INSPhase phase,uint8_t out[104]) {
    if(!out || !SRNOS_INSRouterLinkFieldsValid(a,phase))return false;
    SRNOS_INSRouterLinkPut32(out,0,a->sequence);SRNOS_INSRouterLinkPut32(out,4,a->epoch);
    SRNOS_INSRouterLinkPut16(out,8,(uint16_t)a->flags);out[10]=(uint8_t)(a->source_mask|(a->new_sample_mask<<2));out[11]=(uint8_t)phase;
    SRNOS_INSRouterLinkPut64(out,12,a->attitude_us);SRNOS_INSRouterLinkPut64(out,20,a->published_us);
    for(unsigned i=0;i<2;++i) {
        SRNOS_INSRouterLinkPut32(out,28+4*i,a->input_sequence[i]);SRNOS_INSRouterLinkPut32(out,36+4*i,a->input_age_us[i]);
    }
    SRNOS_INSRouterLinkPutFloats(out,44,a->weights,2);SRNOS_INSRouterLinkPutFloats(out,52,a->quaternion_wxyz,4);
    SRNOS_INSRouterLinkPutFloats(out,68,a->euler_rad,3);SRNOS_INSRouterLinkPutFloats(out,80,a->accel_m_s2,3);
    SRNOS_INSRouterLinkPutFloats(out,92,a->gyro_rad_s,3);return true;
}
bool SRNOS_INSRouterLinkDecode(const uint8_t in[104],SRNOS_INSAttitude *a,SRNOS_INSPhase *phase) {
    if(!in || !a || !phase || (in[10]&0xf0) || in[11]>SRNOS_INS_FATAL)return false;
    SRNOS_INSAttitude decoded={0};
    decoded.sequence=SRNOS_INSRouterLinkGet32(in,0);decoded.epoch=SRNOS_INSRouterLinkGet32(in,4);decoded.flags=SRNOS_INSRouterLinkGet16(in,8);
    decoded.source_mask=in[10]&3u;decoded.new_sample_mask=(in[10]>>2)&3u;
    decoded.attitude_us=SRNOS_INSRouterLinkGet64(in,12);decoded.published_us=SRNOS_INSRouterLinkGet64(in,20);
    for(unsigned i=0;i<2;++i) {
        decoded.input_sequence[i]=SRNOS_INSRouterLinkGet32(in,28+4*i);decoded.input_age_us[i]=SRNOS_INSRouterLinkGet32(in,36+4*i);
    }
    SRNOS_INSRouterLinkGetFloats(in,44,decoded.weights,2);SRNOS_INSRouterLinkGetFloats(in,52,decoded.quaternion_wxyz,4);
    SRNOS_INSRouterLinkGetFloats(in,68,decoded.euler_rad,3);SRNOS_INSRouterLinkGetFloats(in,80,decoded.accel_m_s2,3);
    SRNOS_INSRouterLinkGetFloats(in,92,decoded.gyro_rad_s,3);
    if(!SRNOS_INSRouterLinkFieldsValid(&decoded,(SRNOS_INSPhase)in[11]))return false;
    *a=decoded;*phase=(SRNOS_INSPhase)in[11];return true;
}
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
bool SRNOS_INSConfigureRemote(const SRNOS_INSRemoteConfig *request) {
    if(!request || SRNOS_INSRouterLinkPrepared || SRNOS_SystemConfigurationFrozen() ||
       SRNOS_CANRouterLinkDeclaredConfig()->role!=SRNOS_CAN_ROUTER_LINK_MASTER ||
       request->period_ms<1 || request->period_ms>10 || request->max_age_ms<request->period_ms || request->max_age_ms>50)return false;
    if(SRNOS_INSRemoteState.configured)
        return request->period_ms==SRNOS_INSRemoteRequest.period_ms && request->max_age_ms==SRNOS_INSRemoteRequest.max_age_ms;
    SRNOS_INSRemoteRequest=*request;SRNOS_INSRemoteState.configured=true;
    SRNOS_INSRemoteState.period_ms=request->period_ms;SRNOS_INSRemoteState.max_age_ms=request->max_age_ms;
    SRNOS_INSRemoteState.age_us=UINT32_MAX;SRNOS_INSRemoteAttitude.quaternion_wxyz[0]=1;
    return true;
}
static void SRNOS_INSRouterLinkReset(uint32_t generation) {
    uint32_t key=SRNOS_INSRouterLinkEnter();
    SRNOS_INSRemoteAttitude.flags&=~SRNOS_INS_VALID;
    SRNOS_INSRemoteState.valid=false;SRNOS_INSRemoteState.clock_synchronized=false;
    SRNOS_INSRemoteState.phase=SRNOS_INS_OFFLINE;SRNOS_INSRemoteState.generation=generation;
    SRNOS_INSRemoteState.session=0;SRNOS_INSRemoteState.received_us=0;SRNOS_INSRemoteState.age_us=UINT32_MAX;
    ++SRNOS_INSRemoteState.reset_count;SRNOS_INSRouterLinkLeave(key);
}
/* Compare modulo 2^32 us, within the transport's bounded short lifetime. The
 * original full Router timestamps are separately retained for provenance. */
static bool SRNOS_INSRouterLinkMapTime(uint64_t source,const SRNOS_CANRouterLinkStreamContext *context,
                               uint64_t *local,bool *clamped) {
    if(!source || !context->clock_synchronized || !context->received_us || context->uncertainty_us>=INT32_MAX)return false;
    uint32_t translated=(uint32_t)source-(uint32_t)context->remote_clock_offset_us;
    int32_t age=(int32_t)((uint32_t)context->received_us-translated);
    if(age<0) {
        const uint32_t future=(uint32_t)(-(int64_t)age);
        /* A noisy sync estimate must not authorize an arbitrarily distant
         * future timestamp: cap the tolerance by the consumer's age budget. */
        if(future>context->uncertainty_us ||
           future>(uint32_t)SRNOS_INSRemoteRequest.max_age_ms*1000u)return false;
        *local=context->received_us;*clamped=true;return true;
    }
    if((uint64_t)(uint32_t)age>=context->received_us)return false;
    *local=context->received_us-(uint32_t)age;return true;
}
static uint32_t SRNOS_INSRouterLinkAge(uint64_t now,uint64_t timestamp) {
    if(!timestamp || timestamp>now || now-timestamp>UINT32_MAX)return UINT32_MAX;
    return (uint32_t)(now-timestamp);
}
static void SRNOS_INSRouterLinkReceive(const uint8_t payload[104],const SRNOS_CANRouterLinkStreamContext *context) {
    SRNOS_INSAttitude decoded;SRNOS_INSPhase phase;
    if(!context || !context->session || !SRNOS_INSRemoteState.configured)return;
    if(!SRNOS_INSRouterLinkDecode(payload,&decoded,&phase)) {
        uint32_t key=SRNOS_INSRouterLinkEnter();++SRNOS_INSRemoteState.rejected_samples;SRNOS_INSRouterLinkLeave(key);return;
    }
    const uint32_t crc=SRNOS_CRC32(payload,104);const uint32_t source_epoch=decoded.epoch;
    const uint64_t source_attitude=decoded.attitude_us,source_published=decoded.published_us;
    uint64_t local_attitude=0,local_published=0;bool clamped=false;
    bool mapped=SRNOS_INSRouterLinkMapTime(source_attitude,context,&local_attitude,&clamped) &&
                SRNOS_INSRouterLinkMapTime(source_published,context,&local_published,&clamped) && local_published>=local_attitude;
    const uint64_t now=SRNOS_TimeGetUptimeUs();
    uint32_t key=SRNOS_INSRouterLinkEnter();
    SRNOS_INSRemoteStatus *st=&SRNOS_INSRemoteState;
    if((st->generation && st->generation!=context->generation) || context->received_us>now ||
       (st->session==context->session && st->source_epoch==source_epoch && source_published<st->source_published_us)) {
        ++st->rejected_samples;SRNOS_INSRouterLinkLeave(key);return;
    }
    if(st->session!=context->session || st->source_epoch!=source_epoch) {
        if(++st->epoch==0)++st->epoch;
    }
    decoded.epoch=st->epoch;decoded.attitude_us=mapped?local_attitude:0;decoded.published_us=mapped?local_published:0;
    st->age_us=mapped?SRNOS_INSRouterLinkAge(now,local_attitude):UINT32_MAX;
    if(!mapped || st->age_us>(uint32_t)SRNOS_INSRemoteRequest.max_age_ms*1000u ||
       source_published<source_attitude || source_published-source_attitude>(uint32_t)SRNOS_INSRemoteRequest.max_age_ms*1000u)
        decoded.flags&=~SRNOS_INS_VALID;
    st->clock_synchronized=context->clock_synchronized;
    st->valid=(decoded.flags&SRNOS_INS_VALID)!=0;st->phase=phase;
    st->source_epoch=source_epoch;st->sequence=decoded.sequence;st->generation=context->generation;
    st->session=context->session;st->source_attitude_us=source_attitude;st->source_published_us=source_published;
    st->received_us=context->received_us;st->uncertainty_us=context->uncertainty_us;st->packet_crc=crc;
    ++st->received_samples;if(clamped)++st->time_clamps;
    SRNOS_INSRemoteAttitude=decoded;SRNOS_INSRouterLinkLeave(key);
}
bool SRNOS_INSGetAttitudeFrom(SRNOS_INSSource source,SRNOS_INSAttitude *out) {
    if(source==SRNOS_INS_SOURCE_LOCAL)return SRNOS_INSGetAttitude(out);
    if(!out || source!=SRNOS_INS_SOURCE_ROUTER)return false;
    uint32_t key=SRNOS_INSRouterLinkEnter();uint64_t now=SRNOS_TimeGetUptimeUs();*out=SRNOS_INSRemoteAttitude;
    if(!SRNOS_INSRemoteState.configured || !SRNOS_INSRemoteState.session ||
       SRNOS_INSRouterLinkAge(now,out->attitude_us)>(uint32_t)SRNOS_INSRemoteRequest.max_age_ms*1000u)
        out->flags&=~SRNOS_INS_VALID;
    SRNOS_INSRouterLinkLeave(key);return true;
}
bool SRNOS_INSGetRemoteStatus(SRNOS_INSRemoteStatus *out) {
    if(!out)return false;
    uint32_t key=SRNOS_INSRouterLinkEnter();uint64_t now=SRNOS_TimeGetUptimeUs();*out=SRNOS_INSRemoteState;
    out->age_us=out->session?SRNOS_INSRouterLinkAge(now,SRNOS_INSRemoteAttitude.attitude_us):UINT32_MAX;
    if(!out->configured || !out->session || out->age_us>(uint32_t)out->max_age_ms*1000u) {
        out->valid=false;
        if(out->phase==SRNOS_INS_RUNNING || out->phase==SRNOS_INS_DEGRADED)out->phase=SRNOS_INS_OFFLINE;
    }
    SRNOS_INSRouterLinkLeave(key);return true;
}
#else
static bool SRNOS_INSRouterLinkCapture(uint8_t out[104]) {
    SRNOS_INSAttitude local;SRNOS_INSPhase phase;
    return SRNOS_INSCopyLocalAttitude(&local,&phase) && SRNOS_INSRouterLinkEncode(&local,phase,out);
}
bool SRNOS_INSConfigureRemote(const SRNOS_INSRemoteConfig *request) {
    (void)request;return false;
}
bool SRNOS_INSGetAttitudeFrom(SRNOS_INSSource source,SRNOS_INSAttitude *out) {
    return source==SRNOS_INS_SOURCE_LOCAL && SRNOS_INSGetAttitude(out);
}
bool SRNOS_INSGetRemoteStatus(SRNOS_INSRemoteStatus *out) {
    (void)out;return false;
}
#endif
bool SRNOS_INSRouterLinkPrepare(const SRNOS_INSConfig *config) {
    if(!config || SRNOS_INSRouterLinkPrepared)return false;
    if(SRNOS_CANRouterLinkDeclaredConfig()->role!=SRNOS_CAN_ROUTER_LINK_DISABLED) {
        const SRNOS_CANRouterLinkStreamBinding binding={
            .kind=SRNOS_CAN_ROUTER_LINK_STREAM_ATTITUDE,
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
            .requested_period_ms=SRNOS_INSRemoteRequest.period_ms,
            .receive=SRNOS_INSRouterLinkReceive,.reset=SRNOS_INSRouterLinkReset
#else
            .available=config->enabled,.capture=SRNOS_INSRouterLinkCapture
#endif
        };
        if(!SRNOS_CANRouterLinkBindStream(&binding))return false;
    }
    SRNOS_INSRouterLinkPrepared=true;return true;
}
