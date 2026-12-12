// Flake++ — test_ape_tag.cpp
// Round-trip and edge-case tests for the APEv2 tag parser/serializer.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/ape_tag.hpp"
#include "test_util.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {

void test_empty_roundtrip() {
    flakepp::intermediate::ape_tag::Tag t;
    t.set_text("Artist", "Test");
    auto bytes = flakepp::intermediate::ape_tag::serialize(t);
    CHECK(!bytes.empty());

    // Append to a fake audio body.
    std::vector<flakepp::u8> file;
    for (int i = 0; i < 100; ++i) file.push_back(static_cast<flakepp::u8>(i));
    file.insert(file.end(), bytes.begin(), bytes.end());

    const auto parsed = flakepp::intermediate::ape_tag::parse(
        std::span<const flakepp::u8>(file.data(), file.size()));
    CHECK(parsed.has_value());
    if (parsed) {
        CHECK(parsed->items.size() == 1);
        auto v = parsed->get_text("Artist");
        CHECK(v.has_value());
        if (v) CHECK(*v == "Test");
    }
}

void test_multiple_items() {
    flakepp::intermediate::ape_tag::Tag t;
    t.set_text("Artist", "A");
    t.set_text("Title",  "B");
    t.set_text("Album",  "C");
    auto bytes = flakepp::intermediate::ape_tag::serialize(t);
    std::vector<flakepp::u8> file = {0x01, 0x02, 0x03};
    file.insert(file.end(), bytes.begin(), bytes.end());
    const auto parsed = flakepp::intermediate::ape_tag::parse(
        std::span<const flakepp::u8>(file.data(), file.size()));
    CHECK(parsed.has_value());
    if (!parsed) return;
    CHECK(parsed->items.size() == 3);
    CHECK(parsed->get_text("Artist").value_or("") == "A");
    CHECK(parsed->get_text("Title").value_or("")  == "B");
    CHECK(parsed->get_text("Album").value_or("")  == "C");
}

void test_no_tag() {
    std::vector<flakepp::u8> file = {0x00, 0x01, 0x02, 0x03};
    for (int i = 0; i < 100; ++i) file.push_back(0);
    CHECK(!flakepp::intermediate::ape_tag::parse(
        std::span<const flakepp::u8>(file.data(), file.size())).has_value());
}

void test_strip() {
    flakepp::intermediate::ape_tag::Tag t;
    t.set_text("Artist", "A");
    auto bytes = flakepp::intermediate::ape_tag::serialize(t);
    std::vector<flakepp::u8> file;
    for (int i = 0; i < 50; ++i) file.push_back(static_cast<flakepp::u8>(i));
    const std::size_t body_size = file.size();
    file.insert(file.end(), bytes.begin(), bytes.end());
    const auto stripped = flakepp::intermediate::ape_tag::strip(
        std::span<const flakepp::u8>(file.data(), file.size()));
    CHECK(stripped.size() == body_size);
    for (std::size_t i = 0; i < body_size; ++i) {
        CHECK(stripped[i] == static_cast<flakepp::u8>(i));
    }
}

void test_update_existing_key() {
    flakepp::intermediate::ape_tag::Tag t;
    t.set_text("Artist", "Old");
    t.set_text("Artist", "New");
    CHECK(t.items.size() == 1);
    CHECK(t.get_text("Artist").value_or("") == "New");
}

void test_unicode_value() {
    flakepp::intermediate::ape_tag::Tag t;
    t.set_text("Artist", "\xd0\x90\xd0\xbb\xd0\xb3\xd0\xbe\xd1\x80\xd0\xb8\xd1\x82\xd0\xbc");
    auto bytes = flakepp::intermediate::ape_tag::serialize(t);
    std::vector<flakepp::u8> file = {0};
    file.insert(file.end(), bytes.begin(), bytes.end());
    const auto parsed = flakepp::intermediate::ape_tag::parse(
        std::span<const flakepp::u8>(file.data(), file.size()));
    CHECK(parsed.has_value());
    if (parsed) {
        CHECK(parsed->get_text("Artist").value_or("") ==
              "\xd0\x90\xd0\xbb\xd0\xb3\xd0\xbe\xd1\x80\xd0\xb8\xd1\x82\xd0\xbc");
    }
}

} // namespace

int main() {
    std::printf("test_ape_tag: running ...\n");
    test_empty_roundtrip();
    test_multiple_items();
    test_no_tag();
    test_strip();
    test_update_existing_key();
    test_unicode_value();
    if (test_util::failures() == 0) {
        std::printf("test_ape_tag: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_ape_tag: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
