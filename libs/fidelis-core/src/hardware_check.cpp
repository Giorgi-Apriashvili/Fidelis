#include "fidelis/core/hardware_check.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif

namespace fidelis::core {

namespace {

constexpr const char* kUnsupportedCpuMsg =
    "Fidelis requires a 64-bit x86 CPU with AVX2 and FMA support "
    "(Intel Haswell 2013+ / AMD Excavator 2015+, with AVX enabled in OS/VM).";

#if defined(_WIN32)
constexpr const wchar_t* kUnsupportedCpuMsgW =
    L"Fidelis requires a 64-bit x86 CPU with AVX2 and FMA support\n"
    L"(Intel Haswell 2013+ / AMD Excavator 2015+, with AVX enabled in OS/VM).";
#endif

}  // namespace

const char* unsupported_cpu_message() noexcept { return kUnsupportedCpuMsg; }

bool cpu_supports_avx2_fma() noexcept {
#if defined(_M_X64) || defined(__x86_64__)
#if defined(_MSC_VER)
  int regs[4] = {0, 0, 0, 0};
  __cpuid(regs, 0);
  if (regs[0] < 7) return false;

  __cpuid(regs, 1);
  const bool osxsave = (regs[2] & (1 << 27)) != 0;
  const bool avx = (regs[2] & (1 << 28)) != 0;
  const bool fma = (regs[2] & (1 << 12)) != 0;
  if (!osxsave || !avx || !fma) return false;

  const unsigned long long xcr0 = _xgetbv(0);
  if ((xcr0 & 0x6ULL) != 0x6ULL) return false;

  __cpuidex(regs, 7, 0);
  return (regs[1] & (1 << 5)) != 0;
#else
  unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
  if (!__get_cpuid(0, &eax, &ebx, &ecx, &edx) || eax < 7) return false;
  if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx)) return false;
  const bool osxsave = (ecx & (1u << 27)) != 0;
  const bool avx = (ecx & (1u << 28)) != 0;
  const bool fma = (ecx & (1u << 12)) != 0;
  if (!osxsave || !avx || !fma) return false;
  unsigned int xlo = 0, xhi = 0;
  __asm__ __volatile__("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0));
  if ((xlo & 0x6u) != 0x6u) return false;
  __cpuid_count(7, 0, eax, ebx, ecx, edx);
  return (ebx & (1u << 5)) != 0;
#endif
#else
  return true;
#endif
}

void verify_cpu_or_exit() noexcept {
  if (cpu_supports_avx2_fma()) return;
#if defined(_WIN32)
  const HANDLE herr = GetStdHandle(STD_ERROR_HANDLE);
  const bool has_stderr = (herr != nullptr && herr != INVALID_HANDLE_VALUE &&
                           GetFileType(herr) != FILE_TYPE_UNKNOWN);
  if (has_stderr) {
    constexpr const char prefix[] = "[ERROR] ";
    constexpr const char nl[] = "\r\n";
    DWORD written = 0;
    WriteFile(herr, prefix, static_cast<DWORD>(sizeof(prefix) - 1), &written, nullptr);
    WriteFile(herr, kUnsupportedCpuMsg, static_cast<DWORD>(std::strlen(kUnsupportedCpuMsg)), &written, nullptr);
    WriteFile(herr, nl, static_cast<DWORD>(sizeof(nl) - 1), &written, nullptr);
  }
  if (!has_stderr && GetConsoleWindow() == nullptr) {
    MessageBoxW(nullptr, kUnsupportedCpuMsgW, L"Fidelis - Unsupported CPU", MB_ICONERROR | MB_OK);
  }
  ExitProcess(3);
#else
  std::_Exit(3);
#endif
}

}  // namespace fidelis::core

#if defined(_WIN32)
#if defined(__clang__)
#define FIDELIS_CPU_GUARD_USED __attribute__((used))
#else
#define FIDELIS_CPU_GUARD_USED
#endif
#pragma section(".CRT$XIU", long, read)
extern "C" {
static int __cdecl fidelis_premain_cpu_guard() noexcept {
  fidelis::core::verify_cpu_or_exit();
  return 0;
}
__declspec(allocate(".CRT$XIU")) FIDELIS_CPU_GUARD_USED
int (__cdecl * const fidelis_premain_cpu_guard_ptr)() = fidelis_premain_cpu_guard;
}
#endif
