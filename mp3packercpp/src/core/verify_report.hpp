// ============================================================================
// mp3packercpp — диагностика верификации (MP3PACKER_VERIFY_PATCH_V1)
// thread_local POD-отчёт о ПЕРВОМ расхождении. Без аллокаций на пути проверки.
// License: MIT
// ============================================================================
#ifndef MP3PACKER_CORE_VERIFY_REPORT_HPP
#define MP3PACKER_CORE_VERIFY_REPORT_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace mp3packer::core {

using VerifyIndex = std::size_t;
inline constexpr VerifyIndex kNoVerifyIndex = static_cast<VerifyIndex>(-1);

struct VerifyMismatch {
    std::string_view file{};
    std::string_view expr_a{};
    std::string_view expr_b{};
    std::uint64_t value_a{0};
    std::uint64_t value_b{0};
    VerifyIndex frame{kNoVerifyIndex};
    VerifyIndex granule{kNoVerifyIndex};
    VerifyIndex channel{kNoVerifyIndex};
    VerifyIndex element{kNoVerifyIndex};
    int  line{0};
    bool scalar{false};
    bool failed{false};
};

static_assert(std::is_trivially_copyable_v<VerifyMismatch>);

void reset_verify_mismatch() noexcept;
[[nodiscard]] const VerifyMismatch& last_verify_mismatch() noexcept;

void verify_fail(const char* file, int line, const char* ea, const char* eb,
                 std::uint64_t va, std::uint64_t vb, bool scalar,
                 VerifyIndex frame, VerifyIndex granule,
                 VerifyIndex channel, VerifyIndex element) noexcept;

/// v2: запись без значений — только текст условия и позиция.
void verify_fail_expr(const char* file, int line, const char* expr,
                      VerifyIndex frame, VerifyIndex granule,
                      VerifyIndex channel, VerifyIndex element) noexcept;

[[nodiscard]] std::size_t format_verify_mismatch(char* buf, std::size_t cap) noexcept;
[[nodiscard]] std::string consume_verify_detail(std::string msg);

// - PCM -
struct PcmDiff {
    std::size_t n_a{0}, n_b{0};
    std::size_t first{static_cast<std::size_t>(-1)};
    int va{0}, vb{0};
};

[[nodiscard]] PcmDiff pcm_diff(const short* a, std::size_t na,
                               const short* b, std::size_t nb) noexcept;
[[nodiscard]] std::size_t format_pcm_diff(const PcmDiff& d, unsigned channels,
                                          char* buf, std::size_t cap) noexcept;

/// v2: интроспекция формы PCM-буфера. Покрывает DecodedPcm{.samples},
/// DecodedPcm{.pcm} и «голый» контейнер сэмплов. Не инстанцируется, если
/// PCM-хук не вставлен, — нулевая стоимость.
template <class T>
[[nodiscard]] auto pcm_samples_of(const T& v) noexcept -> std::span<const short> {
    if constexpr (requires { v.samples.data(); v.samples.size(); }) {
        return {v.samples.data(), v.samples.size()};
    } else if constexpr (requires { v.pcm.data(); v.pcm.size(); }) {
        return {v.pcm.data(), v.pcm.size()};
    } else {
        return {v.data(), v.size()};
    }
}

template <class T>
[[nodiscard]] unsigned pcm_channels_of(const T& v) noexcept {
    if constexpr (requires { { v.channels } -> std::convertible_to<unsigned>; }) {
        return static_cast<unsigned>(v.channels);
    } else {
        return 2u;
    }
}

namespace detail {

template <class T>
[[nodiscard]] constexpr std::uint64_t verify_value(const T& v) noexcept {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_enum_v<U>) return static_cast<std::uint64_t>(std::to_underlying(v));
    else if constexpr (std::is_arithmetic_v<U>) return static_cast<std::uint64_t>(v);
    else return 0;
}

template <class T>
inline constexpr bool verify_is_scalar_v =
    std::is_arithmetic_v<std::remove_cvref_t<T>> ||
    std::is_enum_v<std::remove_cvref_t<T>>;


/// v2.1: агрегатное сравнение QuantPair раскладываем на .x/.y.
/// Count1Quad исключаем по наличию .v/.w — его поля проверяются отдельно.
template <class A, class B>
[[nodiscard]] bool verify_check_ne(const A& a, const B& b,
                                   const char* file, int line,
                                   const char* ea, const char* eb,
                                   VerifyIndex fr, VerifyIndex gr,
                                   VerifyIndex ch, VerifyIndex el) noexcept {
    if constexpr ((requires { a.x; a.y; b.x; b.y; }) &&
                  !(requires { a.v; a.w; })) {
        if (a.x != b.x) {
            verify_fail(file, line, "big_values.x", "big_values.x",
                        verify_value(a.x), verify_value(b.x), true,
                        fr, gr, ch, el);
            return true;
        }
        if (a.y != b.y) {
            verify_fail(file, line, "big_values.y", "big_values.y",
                        verify_value(a.y), verify_value(b.y), true,
                        fr, gr, ch, el);
            return true;
        }
        return false;
    } else {
        if (a != b) {
            verify_fail(file, line, ea, eb,
                        verify_value(a), verify_value(b),
                        verify_is_scalar_v<A> && verify_is_scalar_v<B>,
                        fr, gr, ch, el);
            return true;
        }
        return false;
    }
}

}  // namespace detail
}  // namespace mp3packer::core

// `auto` по ЗНАЧЕНИЮ: битовые поля нельзя привязать к ссылке.
#define MP3PACKER_VERIFY_NE_CTX(A, B, FR, GR, CH, EL)                          \
    do {                                                                      \
        auto mp3v_lhs_ = (A);                                                 \
        auto mp3v_rhs_ = (B);                                                 \
        if (::mp3packer::core::detail::verify_check_ne(                       \
                mp3v_lhs_, mp3v_rhs_, __FILE__, __LINE__, #A, #B,             \
                static_cast<::mp3packer::core::VerifyIndex>(FR),              \
                static_cast<::mp3packer::core::VerifyIndex>(GR),              \
                static_cast<::mp3packer::core::VerifyIndex>(CH),              \
                static_cast<::mp3packer::core::VerifyIndex>(EL))) {           \
            return ::std::unexpected(                                         \
                ::mp3packer::core::OptimizeError::VerificationFailed);        \
        }                                                                     \
    } while (0)

/// v2: произвольное условие — сообщаем текст выражения и позицию.
#define MP3PACKER_VERIFY_COND_CTX(COND, FR, GR, CH, EL)                        \
    do {                                                                      \
        if (COND) {                                                           \
            ::mp3packer::core::verify_fail_expr(                              \
                __FILE__, __LINE__, #COND,                                    \
                static_cast<::mp3packer::core::VerifyIndex>(FR),              \
                static_cast<::mp3packer::core::VerifyIndex>(GR),              \
                static_cast<::mp3packer::core::VerifyIndex>(CH),              \
                static_cast<::mp3packer::core::VerifyIndex>(EL));             \
            return ::std::unexpected(                                         \
                ::mp3packer::core::OptimizeError::VerificationFailed);        \
        }                                                                     \
    } while (0)

#endif  // MP3PACKER_CORE_VERIFY_REPORT_HPP
