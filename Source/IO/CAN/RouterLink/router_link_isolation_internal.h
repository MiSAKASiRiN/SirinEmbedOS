/* Private implementation included inside RouterLink::Detail after its shared state.
 * Device validity and physical bus maintenance are separate from link/session
 * readiness. No callback here changes an unrelated input stream or adapter. */
static bool device_open(uint8_t entity) {
    return device_session && device_session==engine.Session() && entity && entity<=MaxRecords &&
        devices[entity-1u].declared && !devices[entity-1u].blocked;
}
static void initialize_devices() {
    if(device_session!=engine.Session()) {
        /* Device epochs belong to one RouterLink session. A rebooted peer may start
         * again at generation 1; lifetime diagnostic counters remain local. */
        for(auto &d:devices) {
            const uint32_t resets=d.status.reset_count,rejected=d.status.rejected_samples,failures=d.status.event_failures;
            d={};d.status.reset_count=resets;d.status.rejected_samples=rejected;d.status.event_failures=failures;
        }
        for(auto &consumer:consumers)consumer.device_pending=0;
        device_notice_cursor=0;device_session=engine.Session();
        /* Physical cancellation/probe state and the frozen adapter map survive
         * reconnect. Any still-blocked bus is reapplied below before admission. */
    }
    for(size_t i=0;i<engine.RecordCount();++i) {
        const auto &r=engine.Records()[i];if(!can_record(r) || !r.entity || r.entity>MaxRecords)continue;
        auto &d=devices[r.entity-1u];
        if(!d.declared) {
            d.declared=true;d.status.generation=1;d.status.channel=r.channel;d.status.entity=r.entity;
            d.status.group_slot=SRNOS_CAN_ROUTE_RAW_SLOT;d.status.state=SRNOS_CAN_ROUTER_LINK_DEVICE_READY;
        }
        if(r.kind==RecordKind::Business && r.route.direction==SRNOS_CAN_ROUTE_TX) {
            d.status.command_id=r.route.id;d.status.group_slot=r.route.group_slot;
        }
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && downstream[r.channel-1u].blocked && !d.blocked)
            isolate_device(r.entity,SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_BUS,SRNOS_TimeMs());
    }
}
template<unsigned N> static void discard_entity(Ring<Sample,N> &queue,uint8_t entity) {
    const unsigned n=queue.count;
    for(unsigned i=0;i<n;++i) {
        const auto sample=queue.front();queue.pop();
        if(engine.Records()[sample.record].entity!=entity)(void)queue.push(sample);
        else ++status.sample_dropped;
    }
}
static void clear_device(uint8_t entity) {
    Guard g;
    discard_entity(samples,entity);
    if constexpr (BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER) {
        discard_entity(events,entity);
        if(event_active && engine.Records()[active_event.record].entity==entity)event_active=false;
    }
    for(size_t i=0;i<engine.RecordCount();++i)if(engine.Records()[i].entity==entity) {
        sink_seen[i]=false;
        if constexpr (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER) {
            command_seen[i]=false;std::memset(command_payload[i],0,8);
        }
        const auto &r=engine.Records()[i];
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && r.kind==RecordKind::Business && r.route.direction==SRNOS_CAN_ROUTE_TX)
            SRNOS_CANRouterCoreClearForwardedRoute(r.channel,&r.route);
    }
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER && source_adapter[entity-1u]!=0xffu)
        SRNOS_CANRouterCoreResetRemoteAdapter(uint8_t(0x80u+devices[entity-1u].status.channel),source_adapter[entity-1u]);
}
static bool compose_group(uint8_t channel,uint32_t id,uint8_t flags,SRNOS_CANFrame &frame) {
    SRNOS_CANFrame grouped{};grouped.id=id;grouped.flags=flags;grouped.dlc=8;bool found=false;
    for(size_t i=0;i<engine.RecordCount();++i) {
        const auto &r=engine.Records()[i];
        if(r.kind!=RecordKind::Business || r.channel!=channel || r.route.direction!=SRNOS_CAN_ROUTE_TX ||
           r.route.group_slot>=4 || r.route.id!=id || r.route.flags!=flags)continue;
        found=true;
        const uint32_t lease=r.route.period_ms*5u>100u?r.route.period_ms*5u:100u;
        if(device_open(r.entity) && command_seen[i] && age_ms(SRNOS_TimeMs(),command_at[i])<lease)
            std::memcpy(grouped.data+2u*r.route.group_slot,command_payload[i]+2u*r.route.group_slot,2);
    }
    if(found)frame=grouped;
    return found;
}
static bool device_consumers_done(uint8_t entity) {
    const uint64_t bit=UINT64_C(1)<<(entity-1u);
    for(unsigned i=0;i<consumer_count;++i)if(consumers[i].device_pending&bit)return false;
    return true;
}
static bool emit_device_stop(uint8_t entity) {
    auto &d=devices[entity-1u];
    if(downstream[d.status.channel-1u].blocked)return false;
    for(size_t i=0;i<engine.RecordCount();++i) {
        const auto &r=engine.Records()[i];if(r.kind!=RecordKind::Stop || r.entity!=entity)continue;
        SRNOS_CANFrame frame=r.stop;
        /* A DJI STOP declaration covers the wire group. A device reset only
         * clears its own slot and preserves fresh commands for peer slots. */
        (void)compose_group(r.channel,r.stop.id,r.stop.flags,frame);
        if(SRNOS_CANRouterCorePostForwarded(r.channel,&frame,SampleTtlMs)!=0)return false;
        ++status.stop_frames;
    }
    return true;
}
static void isolate_device(uint8_t entity,SRNOS_CANRouterLinkDeviceReason reason,uint32_t now) {
    if(!entity || entity>MaxRecords)return;
    auto &d=devices[entity-1u];if(!d.declared)return;
    if(d.blocked) {
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER)d.notice=true;
        return;
    }
    d.blocked=true;d.peer_ack=false;d.ack_ready=false;d.notify_at=now;
    d.status.reason=reason;d.status.state=SRNOS_CAN_ROUTER_LINK_DEVICE_RESET_REQUIRED;++d.status.reset_count;
    if(reason==SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_EVENT)++d.status.event_failures;
    clear_device(entity);
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER) {
        d.request=true; /* Router owns the new device generation. */
    } else {
        if(d.status.generation!=UINT32_MAX)++d.status.generation;
        d.notice=true;d.stop_pending=true;
    }
}
static void isolate_bus(uint8_t bus,uint32_t now) {
    if(bus<1 || bus>4)return;
    auto &b=downstream[bus-1u];if(b.blocked)return;
    b.blocked=true;b.probing=false;b.next_stop=0;b.token=0;b.retry_at=now+50u;
    for(auto &d:devices)if(device_session && d.declared && d.status.channel==bus)
        isolate_device(d.status.entity,SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_BUS,now);
    SRNOS_CANRouterCoreClearQueued(bus);
    if(bus<=3)SRNOS_FDCANAbortPending(bus);
}
static void maintain_downstream(uint32_t now) {
    if(BuildRole!=SRNOS_CAN_ROUTER_LINK_ROUTER)return;
    Guard guard;
    for(uint8_t bus=1;bus<=4;++bus) {
        if(!(downstream_mask&(1u<<(bus-1u))))continue;
        auto &b=downstream[bus-1u];
        if(bus>3)continue; /* CAN4 has no equivalent confirmed FIFO cancellation. */
        const bool native_ready=SRNOS_FDCANIsReady(bus),pending=SRNOS_FDCANHasPending(bus);
        const uint32_t completed=downstream_completed[bus-1u];
        if(!b.blocked) {
            if(!native_ready) {isolate_bus(bus,now);continue;}
            if(!pending || completed!=b.completed) {b.pending_since=now;b.pending_seen=pending;}
            else if(!b.pending_seen){b.pending_since=now;b.pending_seen=true;}
            else if(age_ms(now,b.pending_since)>=SampleTtlMs){isolate_bus(bus,now);continue;}
            b.completed=completed;continue;
        }
        if(b.probing) {
            if(SRNOS_FDCANProbeCompleted(bus,b.token)) {
                b.probing=false;b.token=0;++b.next_stop;
            } else if(!native_ready || age_ms(now,b.probe_started)>=SampleTtlMs) {
                SRNOS_FDCANAbortPending(bus);b.probing=false;b.token=0;b.next_stop=0;b.retry_at=now+50u;
            } else continue;
        }
        if(SRNOS_FDCANHasPending(bus)) {
            if(elapsed(now,b.retry_at)){SRNOS_FDCANAbortPending(bus);b.retry_at=now+20u;}
            continue;
        }
        if(!native_ready || !elapsed(now,b.retry_at))continue;
        bool submitted=false;
        while(b.next_stop<engine.RecordCount()) {
            const auto &r=engine.Records()[b.next_stop];
            if(r.kind!=RecordKind::Stop || r.channel!=bus){++b.next_stop;continue;}
            bool duplicate=false;
            for(size_t j=0;j<b.next_stop;++j) {
                const auto &prior=engine.Records()[j];
                if(prior.kind==RecordKind::Stop && prior.channel==bus && same_frame(prior.stop,r.stop))duplicate=true;
            }
            if(duplicate){++b.next_stop;continue;}
            if(SRNOS_FDCANTryTxProbe(bus,&r.stop,&b.token)) {
                b.probing=true;b.probe_started=now;submitted=true;++status.stop_frames;
            }
            break;
        }
        if(submitted || b.next_stop<engine.RecordCount())continue;
        b.blocked=false;b.pending_seen=false;b.completed=downstream_completed[bus-1u];
        for(auto &d:devices)if(d.declared && d.status.channel==bus)d.stop_pending=false;
    }
    if(!device_session || device_session!=engine.Session())return;
    for(auto &d:devices) {
        if(!d.declared || !d.blocked)continue;
        if(d.stop_pending && emit_device_stop(d.status.entity))d.stop_pending=false;
        if(d.peer_ack && !d.stop_pending && d.status.channel<=3 &&
           !downstream[d.status.channel-1u].blocked && d.status.generation!=UINT32_MAX) {
            d.blocked=false;d.status.state=SRNOS_CAN_ROUTER_LINK_DEVICE_READY;d.notice=true;d.notify_at=now;
        }
    }
}
static bool device_message(const Received &rx,uint32_t now) {
    Header h{};if(!DecodeHeader(rx.frame,h))return false;
    if(h.type!=Type::DeviceState && h.type!=Type::DeviceAck && h.type!=Type::DeviceReset)return false;
    if(!ready || h.session!=engine.Session()){++status.session_rejects;return true;}
    const auto &f=rx.frame;
    if(f.length<20 || !tail_zero(f,20) || !f.data[12] || f.data[12]>MaxRecords || f.data[15]) {
        ++status.invalid_packets;return true;
    }
    const uint8_t entity=f.data[12];auto &d=devices[entity-1u];const uint32_t generation=get32(f.data+16);
    if(!d.declared || !generation){++status.invalid_packets;return true;}
    if(h.type==Type::DeviceReset && BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER) {
        if(generation==d.status.generation && !d.blocked)
            isolate_device(entity,SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_EVENT,now);
        d.notice=true;d.notify_at=now;return true;
    }
    if(h.type==Type::DeviceAck && BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER) {
        if(generation==d.status.generation && f.data[13]<=1) {
            if(f.data[13]==0)d.peer_ack=true;
            else if(!d.blocked)d.notice=false;
        }
        return true;
    }
    if(h.type!=Type::DeviceState || BuildRole!=SRNOS_CAN_ROUTER_LINK_MASTER || f.data[13]>1 ||
       f.data[14]>SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_EVENT){++status.invalid_packets;return true;}
    if(generation<d.status.generation)return true;
    if(generation==d.status.generation && f.data[13]==0 && !d.blocked && !d.request)return true;
    if(generation!=d.status.generation) {
        d.blocked=true;d.request=false;d.ack_ready=false;d.status.generation=generation;
        d.status.reason=static_cast<SRNOS_CANRouterLinkDeviceReason>(f.data[14]);
        d.status.state=SRNOS_CAN_ROUTER_LINK_DEVICE_RESET_REQUIRED;++d.status.reset_count;
        clear_device(entity);
        const uint64_t bit=UINT64_C(1)<<(entity-1u);
        for(unsigned i=0;i<consumer_count;++i)consumers[i].device_pending|=bit;
    }
    if(f.data[13]==0) {
        d.request=false;
        if(device_consumers_done(entity)){d.ack_ready=true;d.status.state=SRNOS_CAN_ROUTER_LINK_DEVICE_WAITING;}
    } else if(!d.request && device_consumers_done(entity)) {
        if(d.blocked)clear_device(entity); /* Final cache clear immediately before admission. */
        d.blocked=false;d.status.state=SRNOS_CAN_ROUTER_LINK_DEVICE_READY;d.ack_ready=true;
    }
    d.notify_at=now;return true;
}
static bool transmit_device(uint32_t now) {
    if(!ready)return false;
    for(unsigned n=0;n<MaxRecords;++n) {
        const unsigned index=(device_notice_cursor+n)%MaxRecords;auto &d=devices[index];
        if(!d.declared || !elapsed(now,d.notify_at))continue;
        uint8_t body[8]{};body[0]=d.status.entity;body[2]=uint8_t(d.status.reason);put32(body+4,d.status.generation);
        Type type;
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER) {
            if(!d.notice)continue;type=Type::DeviceState;body[1]=d.blocked?0:1;
        } else {
            if(d.request)type=Type::DeviceReset;
            else {
                if(d.blocked && device_consumers_done(d.status.entity)) {
                    d.ack_ready=true;d.status.state=SRNOS_CAN_ROUTER_LINK_DEVICE_WAITING;
                }
                if(!d.ack_ready)continue;type=Type::DeviceAck;body[1]=d.blocked?0:1;
            }
        }
        Frame frame{};EncodeFrame(BuildRole,type,0,engine.Session(),body,sizeof(body),frame);
        if(!push(frame))return false;
        d.notify_at=now+20u;device_notice_cursor=(index+1u)%MaxRecords;
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER && !d.blocked)d.ack_ready=false;
        return true;
    }
    return false;
}
