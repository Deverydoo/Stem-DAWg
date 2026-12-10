// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

#pragma once

// De-esser: turns the band above `frequencyHz` down while an "s", "sh" or
// "t" pushes it up, and leaves the rest of the voice alone.
//
// It measures sibilance against the voice's own brightness rather than a
// fixed level: AI vocals are often bright throughout (in one Suno vocal stem
// 30 % of the sound lies above 5.5 kHz in a typical 5 ms), and a fixed
// threshold would dull the whole voice. The detector follows
//
//   r  = high-band power / low-band power, in dB (both over kDetectorMs);
//   r̄  = r averaged over kAverageSeconds while the voice sounds;
//
// and an "s" is r rising above r̄. Above r̄ + thresholdDb the high band is
// turned down by the excess, at most reductionDb: the sibilant is held at
// the threshold (a limiter on the band's share, not a ratio).
//
// The detector splits the sound with 4th-order Butterworth low- and
// high-passes, so a vowel's upper harmonics under the split do not count as
// sibilance. The cut is a high shelf (RBJ, Q 1/sqrt 2) at the split
// frequency whose gain follows the detector: half the cut at the split, the
// whole cut from about an octave above, no dip or ripple, and exactly the
// identity at 0 dB (the shelf is skipped then).
// The detector runs on the newest sample and the gain applies to a sample
// `lookahead` frames older (the clean-up chain's lookahead delay), so the
// band is already down when the sibilant starts; the gain closes within
// kAttackMs, holds for the lookahead, and opens over kReleaseMs.
//
// Real-time safe: prepare() is the only call that may allocate (none does today).

#include <daw/dsp/Biquad.h>

#include <array>

namespace daw {

struct DeEsserParams {
    float frequencyHz = 5500.0f; // split: the band above is turned down
    float thresholdDb = 6.0f;    // how far above the voice's usual brightness an "s" may rise
    float reductionDb = 6.0f;    // the most the band is turned down

    friend bool operator==(const DeEsserParams&, const DeEsserParams&) = default;
};

class DeEsser {
public:
    static constexpr double kDetectorMs = 2.0;
    static constexpr double kAverageSeconds = 2.0;
    static constexpr double kAttackMs = 1.0;
    static constexpr double kReleaseMs = 40.0;
    static constexpr double kFloorDb = -60.0;    // per-channel mean power below this: too quiet to judge
    static constexpr double kRatioLimitDb = 40.0; // r is clamped to +-this (silence in one band)
    static constexpr int kDecimation = 16;        // the detector decides every this many samples
    static constexpr double kShelfStepDb = 0.05;  // the shelf follows the gain in steps this fine

    void prepare(double sampleRate, int lookahead) noexcept;
    void setParams(const DeEsserParams& params) noexcept;
    const DeEsserParams& params() const noexcept { return params_; }
    void reset() noexcept;

    /// Takes the newest sample and updates the cut (returned, in dB, <= 0)
    /// for the sample `lookahead` frames older. Switched off, the cut glides
    /// back to 0 dB.
    float detect(float left, float right, bool on) noexcept;
    /// Applies the current cut to the delayed sample.
    void apply(float& left, float& right) noexcept;
    /// The current reduction in dB (<= 0).
    float currentGainDb() const noexcept { return static_cast<float>(gainDb_); }
    /// True while the gain is below 1 or the detector is running.
    bool busy() const noexcept { return gainDb_ < 0.0; }

private:
    void setFilters() noexcept;

    double sampleRate_ = 48000.0;
    int hold_ = 0;
    int holdFrames_ = 0;
    DeEsserParams params_;

    std::array<std::array<Biquad, 2>, 2> detectLow_{};  // per channel, two sections
    std::array<std::array<Biquad, 2>, 2> detectHigh_{}; // per channel, two sections
    std::array<Biquad, 2> shelf_{};                     // per channel
    double shelfHz_ = 5500.0;
    double shelfDb_ = 0.0; // the gain shelf_ was last set to

    double detectorCoeff_ = 0.0;
    double averageCoeff_ = 0.0; // per decision
    double attackCoeff_ = 0.0;
    double releaseCoeff_ = 0.0;
    double lowPower_ = 0.0;
    double highPower_ = 0.0;
    double average_ = 0.0;
    bool averaged_ = false;
    double targetDb_ = 0.0;
    double gainDb_ = 0.0;
    int countdown_ = 0;
};

} // namespace daw
