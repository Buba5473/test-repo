// ============================================================================
// mp3packercpp — диагностика верификации
// Форматтеры написаны вручную: noexcept не допускает std::format.
// License: MIT
// ============================================================================
#include "core/verify_report.hpp"

namespace mp3packer::core {
namespace {

thread_local VerifyMismatch g_mismatch{};

struct Appender {
    char* p;
    char* end;
    void sv(std::string_view s) noexcept {
        for (char c : s) { if (p == end) return; *p++ = c; }
    }
    void u(std::uint64_t v) noexcept {
        char t[24]; int n = 0;
        do { t[n++] = static_cast<char>('0' + (v % 10u)); v /= 10u; } while (v != 0);
        while (n > 0) { if (p == end) return; *p++ = t[--n]; }
    }
    void i(std::int64_t v) noexcept {
        if (v < 0) { sv("-"); u(static_cast<std::uint64_t>(-(v + 1)) + 1u); }
        else { u(static_cast<std::uint64_t>(v)); }
    }
};

[[nodiscard]] std::string_view basename(std::string_view p) noexcept {
    const auto s = p.find_last_of("/\\");
    return s == std::string_view::npos ? p : p.substr(s + 1);
}

void fill_common(const char* file, int line, VerifyIndex fr, VerifyIndex gr,
                 VerifyIndex ch, VerifyIndex el) noexcept {
    g_mismatch.file = file != nullptr ? std::string_view{file} : std::string_view{};
    g_mismatch.line = line;
    g_mismatch.frame = fr;
    g_mismatch.granule = gr;
    g_mismatch.channel = ch;
    g_mismatch.element = el;
    g_mismatch.failed = true;
}

}  // namespace

void reset_verify_mismatch() noexcept { g_mismatch = VerifyMismatch{}; }
const VerifyMismatch& last_verify_mismatch() noexcept { return g_mismatch; }

void verify_fail(const char* file, int line, const char* ea, const char* eb,
                 std::uint64_t va, std::uint64_t vb, bool scalar,
                 VerifyIndex fr, VerifyIndex gr, VerifyIndex ch, VerifyIndex el) noexcept {
    if (g_mismatch.failed) return;
    fill_common(file, line, fr, gr, ch, el);
    g_mismatch.expr_a = ea != nullptr ? std::string_view{ea} : std::string_view{};
    g_mismatch.expr_b = eb != nullptr ? std::string_view{eb} : std::string_view{};
    g_mismatch.value_a = va;
    g_mismatch.value_b = vb;
    g_mismatch.scalar = scalar;
}

void verify_fail_expr(const char* file, int line, const char* expr,
                      VerifyIndex fr, VerifyIndex gr, VerifyIndex ch, VerifyIndex el) noexcept {
    if (g_mismatch.failed) return;
    fill_common(file, line, fr, gr, ch, el);
    g_mismatch.expr_a = expr != nullptr ? std::string_view{expr} : std::string_view{};
    g_mismatch.expr_b = std::string_view{};
    g_mismatch.scalar = false;
}

std::size_t format_verify_mismatch(char* buf, std::size_t cap) noexcept {
    if (buf == nullptr || cap == 0) return 0;
    Appender a{buf, buf + cap - 1};
    const VerifyMismatch& m = g_mismatch;
    if (!m.failed) {
        a.sv("verify: no mismatch recorded");
        *a.p = '\0';
        return static_cast<std::size_t>(a.p - buf);
    }
    a.sv("verify "); a.sv(basename(m.file)); a.sv(":");
    a.u(static_cast<std::uint64_t>(m.line)); a.sv(": ");
    a.sv(m.expr_a);
    if (!m.expr_b.empty()) { a.sv(" != "); a.sv(m.expr_b); }
    if (m.frame   != kNoVerifyIndex) { a.sv(" frame="); a.u(m.frame); }
    if (m.granule != kNoVerifyIndex) { a.sv(" gr=");    a.u(m.granule); }
    if (m.channel != kNoVerifyIndex) { a.sv(" ch=");    a.u(m.channel); }
    if (m.element != kNoVerifyIndex) { a.sv(" idx=");   a.u(m.element); }
    if (m.scalar) {
        a.sv(" : "); a.i(static_cast<std::int64_t>(m.value_a));
        a.sv(" vs "); a.i(static_cast<std::int64_t>(m.value_b));
    }
    *a.p = '\0';
    return static_cast<std::size_t>(a.p - buf);
}

std::string consume_verify_detail(std::string msg) {
    if (g_mismatch.failed) {
        char buf[640];
        const std::size_t n = format_verify_mismatch(buf, sizeof buf);
        msg += " | ";
        msg.append(buf, n);
        reset_verify_mismatch();
    }
    return msg;
}

PcmDiff pcm_diff(const short* a, std::size_t na, const short* b, std::size_t nb) noexcept {
    PcmDiff d; d.n_a = na; d.n_b = nb;
    // Guard against null pointers from empty vectors (data() can be null).
    if (a == nullptr || b == nullptr || na == 0 || nb == 0) return d;
    const std::size_t n = na < nb ? na : nb;
    for (std::size_t i = 0; i < n; ++i) {
        if (a[i] != b[i]) { d.first = i; d.va = a[i]; d.vb = b[i]; break; }
    }
    return d;
}

std::size_t format_pcm_diff(const PcmDiff& d, unsigned channels,
                            unsigned samples_per_frame,
                            char* buf, std::size_t cap) noexcept {
    if (buf == nullptr || cap == 0) return 0;
    Appender a{buf, buf + cap - 1};
    // Guard against zero or absurd channels (would cause division by zero below).
    const unsigned ch = (channels != 0 && channels <= 8) ? channels : 2u;
    a.sv("PCM mismatch: samples "); a.u(d.n_a);
    a.sv(" vs "); a.u(d.n_b);
    a.sv(" (delta ");
    a.i(static_cast<std::int64_t>(d.n_b) - static_cast<std::int64_t>(d.n_a));
    a.sv(")");
    if (d.first != static_cast<std::size_t>(-1)) {
        const std::size_t fs = static_cast<std::size_t>(samples_per_frame != 0 ? samples_per_frame : 1152u) * ch;
        a.sv("; first diff @ sample "); a.u(d.first);
        a.sv(" (frame "); a.u(d.first / fs);
        a.sv(", ch "); a.u(d.first % ch);
        a.sv("): "); a.i(d.va); a.sv(" vs "); a.i(d.vb);
    } else {
        a.sv("; common prefix identical, length differs only");
    }
    *a.p = '\0';
    return static_cast<std::size_t>(a.p - buf);
}

}  // namespace mp3packer::core