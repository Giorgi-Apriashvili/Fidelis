#pragma once

#include <cmath>
#include <exception>
#include <format>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fidelis::test {

struct TestCase {
  std::string name;
  void (*fn)();
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};

inline void require_impl(bool ok, const char* expr, const char* file, int line) {
  if (!ok) {
    throw std::runtime_error(std::format("REQUIRE failed: {} ({}:{})", expr, file, line));
  }
}

inline void require_near_impl(double a, double b, double eps, const char* expr_a,
                              const char* expr_b, const char* file, int line) {
  if (std::isnan(a) || std::isnan(b) || std::fabs(a - b) > eps) {
    throw std::runtime_error(std::format(
        "REQUIRE_NEAR failed: {} ({:.6f}) vs {} ({:.6f}), diff={:.6f} > {:.6f} ({}:{})",
        expr_a, a, expr_b, b, std::fabs(a - b), eps, file, line));
  }
}

inline int run_all() {
  int passed = 0;
  int failed = 0;
  for (const auto& tc : registry()) {
    try {
      tc.fn();
      ++passed;
      std::cout << "[PASS] " << tc.name << "\n";
    } catch (const std::exception& e) {
      ++failed;
      std::cerr << "[FAIL] " << tc.name << ": " << e.what() << "\n";
    }
  }
  std::cout << "Summary: " << passed << " passed, " << failed << " failed\n";
  return failed == 0 ? 0 : 1;
}

}  // namespace fidelis::test

#define FIDELIS_TEST(name)                                                  \
  static void test_fn_##name();                                             \
  static ::fidelis::test::Registrar reg_##name(#name, &test_fn_##name);     \
  static void test_fn_##name()

#define REQUIRE(expr) ::fidelis::test::require_impl(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
#define REQUIRE_NEAR(a, b, eps)                                             \
  ::fidelis::test::require_near_impl(static_cast<double>(a), static_cast<double>(b), \
                                     static_cast<double>(eps), #a, #b, __FILE__, __LINE__)

int main() { return ::fidelis::test::run_all(); }
