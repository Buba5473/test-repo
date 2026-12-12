// Flake++ — test_cuesheet.cpp
// Round-trip and mutation-preservation tests for CueSheet.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/metadata.hpp"

#include <cstring>
#include <vector>
#include "test_util.hpp"

namespace {

// Minimal but well-formed CUESHEET body: media catalog, lead-in,
// flags, reserved area (tracks omitted for brevity).
std::vector<flakepp::u8> make_body() {
    std::vector<flakepp::u8> body(128 + 8 + 1 + 258 + 1, 0);
    std::memcpy(body.data(), "CAT-001", 7);
    body[128 + 7] = 0x10;  // lead_in_samples byte 7 (BE)
    body[128 + 6] = 0x00;
    body[136] = 0x80u;     // is_cd = true
    body.back() = 0;       // track count
    return body;
}

void test_cuesheet_roundtrip_unchanged() {
    const auto body = make_body();
    const auto cs = flakepp::metadata::CueSheet::parse(body);
    CHECK(cs.media_catalog == "CAT-001");
    CHECK(cs.is_cd);
    CHECK(cs.lead_in_samples == 0x100000000000000ull);

    const auto back = cs.serialize();
    CHECK(back.size() == body.size());
    CHECK(std::memcmp(back.data(), body.data(), body.size()) == 0);
}

void test_cuesheet_mutation_preserved() {
    auto body = make_body();
    auto cs = flakepp::metadata::CueSheet::parse(body);
    // Mutate structured fields; serialize() must reflect them.
    cs.media_catalog = "NEWCAT";
    cs.is_cd = false;
    cs.lead_in_samples = 0x0000000000000123ull;

    const auto back = cs.serialize();
    CHECK(back.size() == body.size());
    // Media catalog reflects the mutation (remaining bytes zeroed).
    CHECK(std::memcmp(back.data(), "NEWCAT", 6) == 0);
    CHECK(back[6] == 0);
    // Lead-in samples round-trip.
    flakepp::u64 lead = 0;
    for (int i = 0; i < 8; ++i) {
        lead = (lead << 8) | back[128 + static_cast<std::size_t>(i)];
    }
    CHECK(lead == 0x0123);
    // is_cd cleared.
    CHECK((back[136] & 0x80u) == 0);
}

void test_cuesheet_unparseable_returns_raw() {
    const std::vector<flakepp::u8> tiny = {0xAA, 0xBB, 0xCC};
    flakepp::metadata::CueSheet cs;
    cs.raw = tiny;
    const auto back = cs.serialize();
    CHECK(back == tiny);
}

} // namespace

int main() {
    std::printf("test_cuesheet: running ...\n");
    test_cuesheet_roundtrip_unchanged();
    test_cuesheet_mutation_preserved();
    test_cuesheet_unparseable_returns_raw();
    if (test_util::failures() == 0) {
        std::printf("test_cuesheet: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_cuesheet: %d failure(s)\n",
                 test_util::failures());
    return 1;
}