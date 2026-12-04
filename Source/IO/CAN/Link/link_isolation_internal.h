/* Private implementation included inside Link::Detail after its shared state.
 * Device validity and physical bus maintenance are separate from link/session
 * readiness. No callback here changes an unrelated input stream or adapter. */
static bool device_open(uint8_t entity) {
    return device_session && device_session == engine.Session() && entity && entity <= MaxRecords &&
           devices[entity - 1u].declared && !devices[entity - 1u].blocked;
}
static void initialize_devices() {
    if (device_session != engine.Session()) {
        /* Device epochs belong to one Link session. A rebooted peer may start
         * again at generation 1; lifetime diagnostic counters remain local. */
        for (auto &d : devices) {
            const uint32_t resets = d.status.reset_count, rejected = d.status.rejected_samples,
                           failures = d.status.event_failures;
            d = {};
            d.status.reset_count = resets;
            d.status.rejected_samples = rejected;
            d.status.event_failures = failures;
        }
        for (auto &consumer : consumers)
            consumer.device_pending = 0;
        device_notice_cursor = 0;
        device_session = engine.Session();
    }
    for (size_t i = 0; i < engine.RecordCount(); ++i) {
        const auto &r = engine.Records()[i];
        if (!can_record(r) || !r.entity || r.entity > MaxRecords)
            continue;
        auto &d = devices[r.entity - 1u];
        if (!d.declared) {
            d.declared = true;
            d.status.generation = 1;
            d.status.channel = r.channel;
            d.status.entity = r.entity;
            d.status.group_slot = SRNOS_CAN_ROUTE_RAW_SLOT;
            d.status.state = SRNOS_CAN_LINK_DEVICE_READY;
        }
        if (r.kind == RecordKind::Business && r.route.direction == SRNOS_CAN_ROUTE_TX) {
            d.status.command_id = r.route.id;
            d.status.group_slot = r.route.group_slot;
        }
    }
}
template <unsigned N> static void discard_entity(Ring<Sample, N> &queue, uint8_t entity) {
    const unsigned n = queue.count;
    for (unsigned i = 0; i < n; ++i) {
        const auto sample = queue.front();
        queue.pop();
        if (engine.Records()[sample.record].entity != entity)
            (void)queue.push(sample);
        else
            ++status.sample_dropped;
    }
}
static void clear_device(uint8_t entity) {
    Guard g;
    discard_entity(samples, entity);
    discard_entity(events, entity);
    if (event_active && engine.Records()[active_event.record].entity == entity)
        event_active = false;
    for (size_t i = 0; i < engine.RecordCount(); ++i)
        if (engine.Records()[i].entity == entity) {
            sink_seen[i] = false;
        }
    if (source_adapter[entity - 1u] != 0xffu)
        SRNOS_CANRouterCoreResetRemoteAdapter(uint8_t(0x80u + devices[entity - 1u].status.channel),
                                              source_adapter[entity - 1u]);
}
static bool device_consumers_done(uint8_t entity) {
    const uint64_t bit = UINT64_C(1) << (entity - 1u);
    for (unsigned i = 0; i < consumer_count; ++i)
        if (consumers[i].device_pending & bit)
            return false;
    return true;
}
static void isolate_device(uint8_t entity, SRNOS_CANLinkDeviceReason reason, uint32_t now) {
    if (!entity || entity > MaxRecords)
        return;
    auto &d = devices[entity - 1u];
    if (!d.declared)
        return;
    if (d.blocked)
        return;
    d.blocked = true;
    d.ack_ready = false;
    d.notify_at = now;
    d.status.reason = reason;
    d.status.state = SRNOS_CAN_LINK_DEVICE_RESET_REQUIRED;
    ++d.status.reset_count;
    if (reason == SRNOS_CAN_LINK_DEVICE_REASON_EVENT)
        ++d.status.event_failures;
    clear_device(entity);
    d.request = true; /* Router owns the new device generation. */
}
static bool device_message(const Received &rx, uint32_t now) {
    Header h{};
    if (!DecodeHeader(rx.frame, h))
        return false;
    if (h.type != Type::DeviceState && h.type != Type::DeviceAck && h.type != Type::DeviceReset)
        return false;
    if (!ready || h.session != engine.Session()) {
        ++status.session_rejects;
        return true;
    }
    const auto &f = rx.frame;
    if (f.length < 20 || !tail_zero(f, 20) || !f.data[12] || f.data[12] > MaxRecords || f.data[15]) {
        ++status.invalid_packets;
        return true;
    }
    const uint8_t entity = f.data[12];
    auto &d = devices[entity - 1u];
    const uint32_t generation = get32(f.data + 16);
    if (!d.declared || !generation) {
        ++status.invalid_packets;
        return true;
    }
    if (h.type != Type::DeviceState || f.data[13] > 1 || f.data[14] > SRNOS_CAN_LINK_DEVICE_REASON_EVENT) {
        ++status.invalid_packets;
        return true;
    }
    if (generation < d.status.generation)
        return true;
    if (generation == d.status.generation && f.data[13] == 0 && !d.blocked && !d.request)
        return true;
    if (generation != d.status.generation) {
        d.blocked = true;
        d.request = false;
        d.ack_ready = false;
        d.status.generation = generation;
        d.status.reason = static_cast<SRNOS_CANLinkDeviceReason>(f.data[14]);
        d.status.state = SRNOS_CAN_LINK_DEVICE_RESET_REQUIRED;
        ++d.status.reset_count;
        clear_device(entity);
        const uint64_t bit = UINT64_C(1) << (entity - 1u);
        for (unsigned i = 0; i < consumer_count; ++i)
            consumers[i].device_pending |= bit;
    }
    if (f.data[13] == 0) {
        d.request = false;
        if (device_consumers_done(entity)) {
            d.ack_ready = true;
            d.status.state = SRNOS_CAN_LINK_DEVICE_WAITING;
        }
    } else if (!d.request && device_consumers_done(entity)) {
        if (d.blocked)
            clear_device(entity); /* Final cache clear immediately before admission. */
        d.blocked = false;
        d.status.state = SRNOS_CAN_LINK_DEVICE_READY;
        d.ack_ready = true;
    }
    d.notify_at = now;
    return true;
}
static bool transmit_device(uint32_t now) {
    if (!ready)
        return false;
    for (unsigned n = 0; n < MaxRecords; ++n) {
        const unsigned index = (device_notice_cursor + n) % MaxRecords;
        auto &d = devices[index];
        if (!d.declared || !elapsed(now, d.notify_at))
            continue;
        uint8_t body[8]{};
        body[0] = d.status.entity;
        body[2] = uint8_t(d.status.reason);
        put32(body + 4, d.status.generation);
        Type type;
        if (d.request)
            type = Type::DeviceReset;
        else {
            if (d.blocked && device_consumers_done(d.status.entity)) {
                d.ack_ready = true;
                d.status.state = SRNOS_CAN_LINK_DEVICE_WAITING;
            }
            if (!d.ack_ready)
                continue;
            type = Type::DeviceAck;
            body[1] = d.blocked ? 0 : 1;
        }
        Frame frame{};
        EncodeFrame(type, 0, engine.Session(), body, sizeof(body), frame);
        if (!push(frame))
            return false;
        d.notify_at = now + 20u;
        device_notice_cursor = (index + 1u) % MaxRecords;
        if (!d.blocked)
            d.ack_ready = false;
        return true;
    }
    return false;
}
