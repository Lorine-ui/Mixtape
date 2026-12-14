// Обработка звука: эквалайзер на пять полос, мягкий ограничитель и замер громкости песни.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mx {

constexpr int kEqBands = 5;
using EqGains = std::array<float, kEqBands>;  // усиление полос в дБ: 60, 230, 910, 3600, 14000 Гц

// Готовые режимы: 0 — выключен, 1 — бас, 2 — вокал, 3 — рок
inline EqGains eqPreset(int i) {
    switch (i) {
        case 1: return {7.f, 4.f, 0.f, 0.f, 0.f};
        case 2: return {-3.f, -1.f, 3.f, 4.f, 1.f};
        case 3: return {5.f, 2.f, -2.f, 3.f, 4.f};
        default: return {};
    }
}

// Фильтры по формулам RBJ: крайние полосы — «полки», средние — «колокола».
class Equalizer {
public:
    void set(const EqGains& db, uint32_t sr) {
        static const double kFreq[kEqBands] = {90, 230, 910, 3600, 10000};
        flat_ = true;
        double boost = 0;
        for (int i = 0; i < kEqBands; ++i) {
            const double g = std::clamp(static_cast<double>(db[static_cast<std::size_t>(i)]), -12.0, 12.0);
            if (std::fabs(g) > 0.05) flat_ = false;
            boost = std::max(boost, g);
            const double A = std::pow(10.0, g / 40.0), w = 6.283185307179586 * std::min(kFreq[i], sr * 0.45) / sr;
            const double cs = std::cos(w), al = std::sin(w) / 2.0 * (i == 0 || i == kEqBands - 1 ? std::sqrt(2.0) : 1.1);
            double b0, b1, b2, a0, a1, a2;
            if (i == 0 || i == kEqBands - 1) {
                const double s = i == 0 ? 1.0 : -1.0, k = 2.0 * std::sqrt(A) * al;
                b0 = A * ((A + 1) - s * (A - 1) * cs + k);
                b1 = s * 2 * A * ((A - 1) - s * (A + 1) * cs);
                b2 = A * ((A + 1) - s * (A - 1) * cs - k);
                a0 = (A + 1) + s * (A - 1) * cs + k;
                a1 = s * -2 * ((A - 1) + s * (A + 1) * cs);
                a2 = (A + 1) + s * (A - 1) * cs - k;
            } else {
                b0 = 1 + al * A; b1 = -2 * cs; b2 = 1 - al * A;
                a0 = 1 + al / A; a1 = -2 * cs; a2 = 1 - al / A;
            }
            Band& f = band_[static_cast<std::size_t>(i)];
            f.b0 = b0 / a0; f.b1 = b1 / a0; f.b2 = b2 / a0; f.a1 = a1 / a0; f.a2 = a2 / a0;
        }
        pre_ = static_cast<float>(std::pow(10.0, -boost * 0.5 / 20.0));  // чтобы поднятые полосы не хрипели
    }
    bool flat() const { return flat_; }
    void process(float* st, uint64_t frames) {
        for (uint64_t i = 0; i < frames * 2; ++i) {
            const int ch = static_cast<int>(i & 1);
            double x = st[i] * pre_;
            for (Band& f : band_) {
                const double y = f.b0 * x + f.z1[ch];
                f.z1[ch] = f.b1 * x - f.a1 * y + f.z2[ch];
                f.z2[ch] = f.b2 * x - f.a2 * y;
                x = y;
            }
            st[i] = static_cast<float>(x);
        }
    }

private:
    struct Band { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1[2] = {0, 0}, z2[2] = {0, 0}; };
    std::array<Band, kEqBands> band_{};
    float pre_ = 1.f;
    bool flat_ = true;
};

// До 0.9 звук не меняется, выше — плавно прижимается к 1: без треска при усилении.
inline float softLimit(float v) {
    const float a = std::fabs(v);
    if (a <= 0.9f) return v;
    const float y = 0.9f + 0.1f * std::tanh((a - 0.9f) / 0.1f);
    return v < 0 ? -y : y;
}

// Во сколько раз изменить громкость песни, чтобы все звучали примерно одинаково.
// Тишина в расчёт не берётся; пик после усиления не выходит за пределы.
class Loudness {
public:
    void add(const float* v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            const double x = v[i];
            peak_ = std::max(peak_, std::fabs(x));
            sum_ += x * x;
            if (++count_ == kBlock) flush();
        }
    }
    float gain() {
        flush();
        if (blocks_ == 0) return 1.f;
        const double rms = std::sqrt(power_ / blocks_);
        double g = std::clamp(std::pow(10.0, -14.0 / 20.0) / rms, 0.25, 2.5);  // цель −14 дБ
        if (peak_ > 0 && g > 1.0) g = std::max(1.0, std::min(g, 1.12 / peak_));
        return static_cast<float>(g);
    }

private:
    static constexpr int kBlock = 19200;  // 0.2 с стерео 48 кГц
    void flush() {
        if (count_ > 0) {
            const double p = sum_ / count_;
            if (p > 0.0001) { power_ += p; ++blocks_; }  // тише −40 дБ — пауза
        }
        sum_ = 0;
        count_ = 0;
    }
    double sum_ = 0, power_ = 0, peak_ = 0;
    int count_ = 0, blocks_ = 0;
};

}  // namespace mx
