// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

#include <daw/dsp/DeEsser.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace daw {

namespace {

double timeCoeff(double milliseconds, double sampleRate) noexcept
{
    const double frames = milliseconds * 0.001 * sampleRate;
    return frames <= 0.0 ? 0.0 : std::exp(-1.0 / frames);
}

// Butterworth 4th order: two sections with these Q values.
constexpr double kQ[2] = {0.54119610, 1.30656296};

} // namespace

void DeEsser::prepare(double sampleRate, int lookahead) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    holdFrames_ = std::max(0, lookahead);
    detectorCoeff_ = timeCoeff(kDetectorMs, sampleRate_);
    averageCoeff_ = std::exp(-static_cast<double>(kDecimation) / (kAverageSeconds * sampleRate_));
    attackCoeff_ = timeCoeff(kAttackMs, sampleRate_);
    releaseCoeff_ = timeCoeff(kReleaseMs, sampleRate_);
    setFilters();
    reset();
}

void DeEsser::setParams(const DeEsserParams& params) noexcept
{
    const bool split = params.frequencyHz != params_.frequencyHz;
    params_ = params;
    if (split)
        setFilters();
}

void DeEsser::setFilters() noexcept
{
    const double hz = std::clamp(static_cast<double>(params_.frequencyHz), 500.0, 0.45 * sampleRate_);
    for (int k = 0; k < 2; ++k) {
        const BiquadCoefficients low = BiquadCoefficients::lowPass(hz, kQ[k], sampleRate_);
        const BiquadCoefficients high = BiquadCoefficients::highPass(hz, kQ[k], sampleRate_);
        for (int ch = 0; ch < 2; ++ch) {
            detectLow_[static_cast<std::size_t>(ch)][static_cast<std::size_t>(k)].setCoefficients(low);
            detectHigh_[static_cast<std::size_t>(ch)][static_cast<std::size_t>(k)].setCoefficients(high);
        }
    }
    shelfHz_ = hz;
    shelfDb_ = 1.0; // forces new shelf coefficients at the next apply()
}

void DeEsser::reset() noexcept
{
    for (auto* bank : {&detectLow_, &detectHigh_})
        for (auto& channel : *bank)
            for (Biquad& section : channel)
                section.reset();
    for (Biquad& section : shelf_)
        section.reset();
    shelfDb_ = 1.0;
    lowPower_ = highPower_ = 0.0;
    average_ = 0.0;
    averaged_ = false;
    targetDb_ = gainDb_ = 0.0;
    hold_ = 0;
    countdown_ = 0;
}

float DeEsser::detect(float left, float right, bool on) noexcept
{
    if (on) {
        double low = 0.0, high = 0.0;
        const float in[2] = {left, right};
        for (int ch = 0; ch < 2; ++ch) {
            double y = in[ch];
            for (Biquad& section : detectLow_[static_cast<std::size_t>(ch)])
                y = section.process(y);
            double z = in[ch];
            for (Biquad& section : detectHigh_[static_cast<std::size_t>(ch)])
                z = section.process(z);
            low += y * y;
            high += z * z;
        }
        lowPower_ = low + detectorCoeff_ * (lowPower_ - low);
        highPower_ = high + detectorCoeff_ * (highPower_ - high);
        if (--countdown_ <= 0) {
            countdown_ = kDecimation;
            targetDb_ = 0.0;
            const double total = 0.5 * (lowPower_ + highPower_);
            if (total > std::pow(10.0, kFloorDb / 10.0)) {
                const double ratio = std::clamp(10.0 * std::log10((highPower_ + 1e-30) / (lowPower_ + 1e-30)), -kRatioLimitDb, kRatioLimitDb);
                if (!averaged_) {
                    average_ = ratio;
                    averaged_ = true;
                } else {
                    average_ = ratio + averageCoeff_ * (average_ - ratio);
                }
                const double excess = ratio - average_ - params_.thresholdDb;
                if (excess > 0.0)
                    targetDb_ = -std::min(excess, std::max(0.0, static_cast<double>(params_.reductionDb)));
            }
        }
    } else {
        targetDb_ = 0.0;
    }

    if (targetDb_ < gainDb_) {
        gainDb_ = targetDb_ + (gainDb_ - targetDb_) * attackCoeff_;
        hold_ = holdFrames_;
    } else if (gainDb_ < 0.0) {
        if (hold_ > 0) {
            --hold_;
        } else {
            gainDb_ = targetDb_ + (gainDb_ - targetDb_) * releaseCoeff_;
            if (gainDb_ > -1e-3)
                gainDb_ = 0.0;
        }
    }
    return static_cast<float>(gainDb_);
}

void DeEsser::apply(float& left, float& right) noexcept
{
    if (gainDb_ == 0.0) {
        // The shelf at 0 dB is the identity and its state decays to zero:
        // start the next cut from rest.
        if (shelfDb_ != 0.0) {
            for (Biquad& section : shelf_)
                section.reset();
            shelfDb_ = 0.0;
        }
        return;
    }
    if (std::abs(gainDb_ - shelfDb_) > kShelfStepDb) {
        shelfDb_ = gainDb_;
        const BiquadCoefficients c = BiquadCoefficients::highShelf(shelfHz_, std::numbers::sqrt2 / 2.0, shelfDb_, sampleRate_);
        for (Biquad& section : shelf_)
            section.setCoefficients(c);
    }
    left = static_cast<float>(shelf_[0].process(left));
    right = static_cast<float>(shelf_[1].process(right));
}

} // namespace daw
