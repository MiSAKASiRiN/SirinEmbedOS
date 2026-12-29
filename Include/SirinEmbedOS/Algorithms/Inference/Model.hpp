#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace SRNOS::Inference {
// Adapter failures are negative. Vendor return codes are passed through.
inline constexpr int32_t success = 0, not_ready = -1, invalid_buffer = -2, busy = -3;

struct ModelInfo {
    const char *name;
    uint64_t signature;
    size_t input_bytes, output_bytes, weight_bytes, context_bytes, activation_bytes;
};

template<size_t Inputs, size_t Outputs>
struct Model {
    using Input = std::array<float, Inputs>;
    using Output = std::array<float, Outputs>;
    ModelInfo info;
    int32_t (*init)();
    int32_t (*run)(const Input &, Output &);
    int32_t (*deinit)();
};
}
