#include "Runtime.hpp"
#include <SirinEmbedOS/Algorithms/Inference/Model.hpp>
#include <atomic>
#include <stai.h>

namespace SRNOS::Inference {
namespace {
std::atomic_flag changing = ATOMIC_FLAG_INIT;
unsigned users;
}

int32_t acquire_runtime()
{
    if (changing.test_and_set(std::memory_order_acquire)) return busy;
    const auto status = users ? STAI_SUCCESS : stai_runtime_init();
    if (status == STAI_SUCCESS) ++users;
    changing.clear(std::memory_order_release);
    return static_cast<int32_t>(status);
}

int32_t release_runtime()
{
    if (changing.test_and_set(std::memory_order_acquire)) return busy;
    int32_t status = not_ready;
    if (users) {
        status = users == 1 ? static_cast<int32_t>(stai_runtime_deinit()) : success;
        if (status == success) --users;
    }
    changing.clear(std::memory_order_release);
    return status;
}
}
