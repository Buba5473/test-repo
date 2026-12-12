// Flake++ — levinson_durbin.cpp
// Рекурсия Левинсона-Дурбина для решения уравнений Юла-Уокера.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/lpc.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace flakepp::lpc {

// Решает уравнения Юла-Уокера для заданного порядка.
//
// Вход:  autoc[0..order] — автокорреляционная последовательность.
// Выход: coeffs[0..order-1] — LPC-коэффициенты в форме предсказания:
//            residual[n] = samples[n] - sum_{j=0}^{order-1} coeffs[j] * samples[n-j-1]
//        Возвращаемое значение — остаточная ошибка предсказания E[order].
//
// Внутренняя рекурсия использует стандартную форму:
//     a[0] = 1
//     E[0] = R[0]
//     для m = 1..order:
//         k_m = -(R[m] + sum_{j=1}^{m-1} a[j] * R[m-j]) / E[m-1]
//         a_new[m] = k_m
//         a_new[j] = a[j] + k_m * a[m-j],  j = 1..m-1
//         E[m] = E[m-1] * (1 - k_m^2)
//
// После завершения a[] удовлетворяет:
//     sum_{j=0}^{order} a[j] * x[n-j] = e[n]
// откуда предсказание: x[n] ≈ -sum_{j=1}^{order} a[j] * x[n-j].
// Поэтому итоговые coeffs[j-1] = -a[j].
double levinson_durbin(std::span<const double> autoc,
                       std::span<double> coeffs,
                       int order) {
    if (order <= 0 ||
        autoc.size() < static_cast<std::size_t>(order) + 1 ||
        coeffs.size() < static_cast<std::size_t>(order)) {
        return 0.0;
    }

    std::vector<double> a(static_cast<std::size_t>(order) + 1, 0.0);
    std::vector<double> a_prev(static_cast<std::size_t>(order) + 1, 0.0);

    a[0] = 1.0;
    double E = autoc[0];

    if (!(E > 0.0)) {
        std::fill(coeffs.begin(),
                  coeffs.begin() + static_cast<std::ptrdiff_t>(order),
                  0.0);
        return 0.0;
    }

    for (int m = 1; m <= order; ++m) {
        double acc = autoc[static_cast<std::size_t>(m)];
        for (int j = 1; j < m; ++j) {
            acc += a[static_cast<std::size_t>(j)] *
                   autoc[static_cast<std::size_t>(m - j)];
        }

        const double k = -acc / E;

        // Сохраняем предыдущий вектор a[1..m-1].
        for (int j = 1; j < m; ++j) {
            a_prev[static_cast<std::size_t>(j)] = a[static_cast<std::size_t>(j)];
        }

        a[static_cast<std::size_t>(m)] = k;
        for (int j = 1; j < m; ++j) {
            a[static_cast<std::size_t>(j)] =
                a_prev[static_cast<std::size_t>(j)] +
                k * a_prev[static_cast<std::size_t>(m - j)];
        }

        E *= (1.0 - k * k);

        if (!(E > 0.0) || !std::isfinite(E)) {
            // Численная неустойчивость — обнуляем оставшиеся коэффициенты
            // и прекращаем рекурсию. Возвращаем то, что успели получить.
            E = 0.0;
            for (int j = m + 1; j <= order; ++j) {
                a[static_cast<std::size_t>(j)] = 0.0;
            }
            break;
        }
    }

    // Преобразование к форме предсказания.
    for (int j = 0; j < order; ++j) {
        coeffs[static_cast<std::size_t>(j)] = -a[static_cast<std::size_t>(j + 1)];
    }

    return E;
}

} // namespace flakepp::lpc