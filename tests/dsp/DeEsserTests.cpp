// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

// The de-esser inside the clean-up chain: it leaves a voice without
// sibilants alone however bright it is, turns an "s" down by its excess over
// the voice's usual brightness (at most the set reduction) and only in the
// band above the split, is already down when the "s" starts, and stays
// real-time safe.

#include <daw/dsp/CleanupChain.h>

#include "AllocationGuard.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <numbers>
#include <random>
#include <vector>

using namespace daw;
using Catch::Approx;

namespace {

constexpr double kRate = 48000.0;
constexpr std::size_t kSecond = 48000;

struct Stereo {
    std::vector<float> left, right;
    explicit Stereo(std::size_t frames = 0) : left(frames, 0.0f), right(frames, 0.0f) {}
    std::size_t size() const { return left.size(); }
};

std::size_t ms(double milliseconds)
{
    return static_cast<std::size_t>(milliseconds * 0.001 * kRate);
}

/// A sung vowel (harmonics of 220 Hz up to 4 kHz) with steady breathy air
/// above 6 kHz at `airDb` under it, and "s" bursts of loud air (`sDb`) of
/// 150 ms at each of `bursts` (in frames).
Stereo voice(std::size_t frames, double airDb, double sDb, const std::vector<std::size_t>& bursts)
{
    Stereo s(frames);
    std::mt19937 rng(3);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    // Air: white noise through two first differences (+12 dB/octave): mostly high band.
    double p1 = 0.0, p2 = 0.0;
    const float air = static_cast<float>(0.1 * std::pow(10.0, airDb / 20.0));
    const float hiss = static_cast<float>(0.1 * std::pow(10.0, sDb / 20.0));
    for (std::size_t i = 0; i < frames; ++i) {
        double vowel = 0.0;
        for (int k = 1; 220.0 * k < 4000.0; ++k)
            vowel += 0.1 / k * std::sin(2.0 * std::numbers::pi * 220.0 * k * static_cast<double>(i) / kRate);
        bool inBurst = false;
        for (std::size_t b : bursts)
            inBurst = inBurst || (i >= b && i < b + ms(150));
        const double n = noise(rng);
        const double d1 = n - p1;
        p1 = n;
        const double d2 = d1 - p2;
        p2 = d1;
        const double a = d2 * 0.25 * (inBurst ? hiss : air);
        s.left[i] = static_cast<float>(vowel + a);
        s.right[i] = static_cast<float>(vowel + a);
    }
    return s;
}

Stereo run(const Stereo& in, const CleanupParams& params, int* latencyOut = nullptr)
{
    CleanupChain chain;
    chain.prepare(kRate);
    chain.setParams(params);
    Stereo out = in;
    for (std::size_t at = 0; at < out.size(); at += 512) {
        const int n = static_cast<int>(std::min<std::size_t>(512, out.size() - at));
        chain.process(out.left.data() + at, out.right.data() + at, n);
    }
    if (latencyOut != nullptr)
        *latencyOut = chain.latency();
    return out;
}

CleanupParams deEssing(float reductionDb = 6.0f)
{
    CleanupParams p;
    p.deEss = true;
    p.deEssHz = 5500.0f;
    p.deEssThresholdDb = 6.0f;
    p.deEssReductionDb = reductionDb;
    return p;
}

/// Energy below / above 5.5 kHz of x[from, to): 4th-order Butterworth
/// low- and high-passes, run from 50 ms before `from`.
std::pair<double, double> bands(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    std::array<Biquad, 2> lp, hp;
    const double q[2] = {0.54119610, 1.30656296};
    for (int k = 0; k < 2; ++k) {
        lp[static_cast<std::size_t>(k)].setCoefficients(BiquadCoefficients::lowPass(5500.0, q[k], kRate));
        hp[static_cast<std::size_t>(k)].setCoefficients(BiquadCoefficients::highPass(5500.0, q[k], kRate));
    }
    double low = 0.0, high = 0.0;
    for (std::size_t i = from - ms(50); i < to; ++i) {
        const double y = lp[1].process(lp[0].process(x[i]));
        const double z = hp[1].process(hp[0].process(x[i]));
        if (i >= from) {
            low += y * y;
            high += z * z;
        }
    }
    return {low, high};
}

double db(double ratio)
{
    return 10.0 * std::log10(ratio);
}

} // namespace

TEST_CASE("The de-esser leaves a bright voice without sibilants alone", "[dsp][deesser]")
{
    // Air only 6 dB under the vowel: a very bright voice, but steady.
    const Stereo in = voice(4 * kSecond, -6.0, -6.0, {});
    int latency = 0;
    const Stereo off = run(in, CleanupParams{.dcRemoval = false}, &latency);
    const Stereo on = run(in, deEssing());
    double diff = 0.0, ref = 0.0;
    for (std::size_t i = kSecond; i < in.size(); ++i) {
        diff += std::pow(on.left[i] - off.left[i], 2.0);
        ref += std::pow(off.left[i], 2.0);
    }
    CHECK(db(diff / ref) < -60.0);
}

TEST_CASE("The de-esser turns an s down by its excess, at most the set reduction, only in the high band", "[dsp][deesser]")
{
    const std::size_t burst = 3 * kSecond;
    const Stereo in = voice(4 * kSecond, -30.0, 0.0, {burst});
    int latency = 0;
    const Stereo dry = run(in, CleanupParams{}, &latency);
    const auto L = static_cast<std::size_t>(latency);
    const auto measure = [&](const Stereo& s, std::size_t from, std::size_t to) { return bands(s.left, from + L, to + L); };

    for (float reduction : {6.0f, 12.0f}) {
        const Stereo wet = run(in, deEssing(reduction));
        // Inside the burst (after its first 10 ms): the high band down by the cap.
        const auto [dLow, dHigh] = measure(dry, burst + ms(10), burst + ms(140));
        const auto [wLow, wHigh] = measure(wet, burst + ms(10), burst + ms(140));
        CHECK(db(wHigh / dHigh) == Approx(-reduction).margin(1.5));
        CHECK(db(wLow / dLow) > -1.5); // the vowel under it keeps its level
        // Before the burst nothing changes.
        const auto [bLow, bHigh] = measure(dry, burst - ms(300), burst - ms(50));
        const auto [cLow, cHigh] = measure(wet, burst - ms(300), burst - ms(50));
        CHECK(db((cLow + cHigh) / (bLow + bHigh)) == Approx(0.0).margin(0.05));
        // Its very start is already down (the lookahead).
        const auto [sLow, sHigh] = measure(dry, burst, burst + ms(2));
        const auto [tLow, tHigh] = measure(wet, burst, burst + ms(2));
        CHECK(db(tHigh / sHigh) < -0.5 * reduction);
        // Half a second after it the voice is back as it was.
        const auto [aLow, aHigh] = measure(dry, burst + ms(400), burst + ms(800));
        const auto [eLow, eHigh] = measure(wet, burst + ms(400), burst + ms(800));
        CHECK(db((eLow + eHigh) / (aLow + aHigh)) == Approx(0.0).margin(0.05));
    }
}

TEST_CASE("The de-esser lets a sibilant through that stays under its threshold", "[dsp][deesser]")
{
    // The s rises only ~4 dB above the air the voice always carries.
    const std::size_t burst = 3 * kSecond;
    const Stereo in = voice(4 * kSecond, -10.0, -6.0, {burst});
    int latency = 0;
    const Stereo dry = run(in, CleanupParams{}, &latency);
    const Stereo wet = run(in, deEssing());
    const auto L = static_cast<std::size_t>(latency);
    const auto [dLow, dHigh] = bands(dry.left, burst + ms(10) + L, burst + ms(140) + L);
    const auto [wLow, wHigh] = bands(wet.left, burst + ms(10) + L, burst + ms(140) + L);
    CHECK(db(wHigh / dHigh) > -1.5); // only the noise's own peaks over 2 ms touch the threshold
}

TEST_CASE("The de-esser is real-time safe and switches off without a jump", "[dsp][deesser]")
{
    const Stereo in = voice(2 * kSecond, -30.0, 0.0, {kSecond});
    CleanupChain chain;
    chain.prepare(kRate);
    chain.setParams(deEssing());
    Stereo out = in;
    {
        test::AllocationGuard guard;
        for (std::size_t at = 0; at + 512 <= out.size(); at += 512) {
            if (at == kSecond + ms(50)) {
                CleanupParams p = deEssing();
                p.deEss = false; // in the middle of the s
                chain.setParams(p);
            }
            chain.process(out.left.data() + at, out.right.data() + at, 512);
        }
    }
    float jump = 0.0f;
    for (std::size_t i = 1; i < out.size(); ++i)
        jump = std::max(jump, std::abs(out.left[i] - out.left[i - 1]) - std::abs(in.left[i] - in.left[i - 1]));
    CHECK(jump < 0.2f);
    CHECK(chain.deEssGainDb() == 0.0f); // fully open again
}
