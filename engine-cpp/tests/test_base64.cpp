#include <random>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "device/base64.hpp"

using namespace chordgen::device;

TEST_CASE("base64: RFC 4648 vectors", "[base64]") {
  const std::pair<const char*, const char*> v[] = {{"", ""},
                                                   {"f", "Zg=="},
                                                   {"fo", "Zm8="},
                                                   {"foo", "Zm9v"},
                                                   {"foob", "Zm9vYg=="},
                                                   {"fooba", "Zm9vYmE="},
                                                   {"foobar", "Zm9vYmFy"}};
  for (const auto& [plain, enc] : v) {
    CHECK(base64_encode(plain) == enc);
    CHECK(base64_decode(enc).value() == plain);
  }
}

TEST_CASE("base64: round-trips any bytes; rejects malformed input", "[base64]") {
  std::mt19937 rng(3);
  for (int n = 0; n < 300; ++n) {
    std::string s(static_cast<std::size_t>(n), '\0');
    for (auto& c : s) c = static_cast<char>(rng() & 0xFF);
    const auto e = base64_encode(s);
    CHECK(e.find_first_not_of(std::string(kB64) + "=") == std::string::npos);
    CHECK(base64_decode(e).value() == s);
  }
  CHECK_FALSE(base64_decode("Zm9").has_value());
  CHECK_FALSE(base64_decode("Zm9v!A==").has_value());
  CHECK_FALSE(base64_decode("Zg==Zg==").has_value());
  CHECK_FALSE(base64_decode("Z===").has_value());
}
