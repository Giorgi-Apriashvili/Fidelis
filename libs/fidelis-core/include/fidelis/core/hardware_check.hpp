#pragma once

namespace fidelis::core {

// Compiled strictly without AVX2/FMA instructions so older CPUs never crash with
// STATUS_ILLEGAL_INSTRUCTION before reporting a clear diagnostic.
[[nodiscard]] bool cpu_supports_avx2_fma() noexcept;
[[nodiscard]] const char* unsupported_cpu_message() noexcept;
void verify_cpu_or_exit() noexcept;

}  // namespace fidelis::core
