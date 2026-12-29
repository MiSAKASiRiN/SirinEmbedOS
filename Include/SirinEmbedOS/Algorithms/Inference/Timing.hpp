#pragma once
#include <cstdint>

namespace SRNOS::Inference {

// All timestamps use the same monotonic microsecond clock.
struct TimingSample {
    uint32_t sequence, period_us, queue_delay_us, execution_us, result_delay_us, latency_us;
};

struct Statistics {
    TimingSample last;
    uint32_t submitted, completed, errors, deadline_misses, overruns, stale_results, cancelled;
    uint32_t peak_queue_us, peak_execution_us, peak_result_us, peak_latency_us;
};

// Single outstanding request. The producer owns statistics and the worker owns
// start/end between request publication and result publication.
class Timing {
public:
    void bind(Statistics &stats, uint32_t budget_us)
    {
        stats = {};
        stats_ = &stats;
        budget_us_ = budget_us;
        open_ = previous_ = false;
    }

    // Producer only. Copy before publishing to readers in other tasks.
    bool snapshot(Statistics &out) const
    {
        if (!stats_) {
            out = {};
            return false;
        }
        out = *stats_;
        return true;
    }

    void submit(uint32_t sequence, uint64_t now)
    {
        if (!stats_) return;
        if (open_) {
            ++stats_->overruns;
            return;
        }
        period_ = previous_ ? elapsed(now, submitted_) : 0;
        previous_ = open_ = true;
        submitted_ = now;
        sequence_ = sequence;
        ++stats_->submitted;
    }

    void begin(uint64_t now) { started_ = now; }
    void finish(uint64_t now) { finished_ = now; }

    void consume(uint64_t now, bool success, bool stale)
    {
        if (!open_) return;
        open_ = false;
        auto &s = *stats_;
        const TimingSample t{sequence_, period_, elapsed(started_, submitted_),
                             elapsed(finished_, started_), elapsed(now, finished_), elapsed(now, submitted_)};
        s.last = t;
        ++s.completed;
        if (!success) ++s.errors;
        if (stale) ++s.stale_results;
        if (budget_us_ && t.latency_us > budget_us_) ++s.deadline_misses;
        peak(s.peak_queue_us, t.queue_delay_us);
        peak(s.peak_execution_us, t.execution_us);
        peak(s.peak_result_us, t.result_delay_us);
        peak(s.peak_latency_us, t.latency_us);
    }

    void overrun() { if (stats_) ++stats_->overruns; }

    // Cancellation does not grant permission to reuse an in-flight buffer.
    void cancel(bool expired = false, bool failed = false)
    {
        if (open_) {
            ++stats_->cancelled;
            if (expired) {
                ++stats_->deadline_misses;
                ++stats_->stale_results;
            }
            if (failed) ++stats_->errors;
        }
        open_ = previous_ = false;
    }

private:
    static uint32_t elapsed(uint64_t end, uint64_t start)
    {
        return end - start > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(end - start);
    }
    static void peak(uint32_t &value, uint32_t sample)
    {
        if (sample > value) value = sample;
    }
    Statistics *stats_{};
    uint64_t submitted_{}, started_{}, finished_{};
    uint32_t budget_us_{}, period_{}, sequence_{};
    bool open_{}, previous_{};
};
}
