// Flake++ — test_reanim_v5.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/i18n.hpp"
#include "test_util.hpp"
#include <cstdio>
#include <random>
#include <vector>
using namespace flakepp;
namespace {
void test_serial() {
    auto fnv=[](const std::vector<u64>& vs){u32 s=2166136261u;
        for(u64 v:vs) for(int i=0;i<8;++i){s^=static_cast<u8>((v>>(i*8))&0xFFu);s*=16777619u;}
        return s;};
    CHECK(ogg::deterministic_serial(44100,2,16,4096)==fnv({44100,2,16,4096}));
    CHECK(ogg::deterministic_serial(0,0,0,12345)==fnv({12345}));
}
void test_tz() {
    const i32 odd[]  = {1, 3, 5};
    const i32 eights[] = {8, 16, 24};
    const i32 fours[]  = {4, 8};
    CHECK(shared_trailing_zero_bits(std::span<const i32>{}) == 0);
    CHECK(shared_trailing_zero_bits(odd) == 0);
    CHECK(shared_trailing_zero_bits(eights) == 3);
    CHECK(shared_trailing_zero_bits(fours) == 2);
}
void test_raw() {
    encode::AudioBuffer a; a.channels=1;a.bits_per_sample=16;a.sample_rate=44100;
    a.total_frames=2048;a.samples.resize(2048);
    std::mt19937 rng(7);
    for(auto& s:a.samples) s=static_cast<i32>(rng()%20000)-10000;
    encode::EncoderConfig c; c.block_size=1024;
    const auto f=encode::encode_buffer(a,c);
    const auto ds=decode::decode_stream(f);
    const auto raw = ds.raw_bytes();
    Md5 m; m.update(raw.data(), raw.size());
    CHECK(m.finalize() == compute_audio_md5_digest(a.samples,16));
}
} // namespace
int main(){
    std::printf("test_reanim_v5: running ...\n");
    test_serial(); test_tz(); test_raw();
    if(test_util::failures()==0){std::printf("test_reanim_v5: OK\n");return 0;}
    std::fprintf(stderr,"test_reanim_v5: %d failure(s)\n",test_util::failures());
    return 1;
}
