// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

// Cut at Quiet Parts (session/QuietCuts) and the clip operations of the
// slicing workflow: clip volume and the cut positions to jump between.

#include <daw/session/ProjectOperations.h>
#include <daw/session/QuietCuts.h>

#include "TestSignals.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>

using namespace daw;
using namespace daw::test;

namespace {

constexpr double kRate = 48000.0;
constexpr std::int64_t kFrame = 2400; // 50 ms

std::int64_t at(double seconds)
{
    return static_cast<std::int64_t>(std::llround(seconds * kRate));
}

/// `seconds` of audio: a noise bed (when `bed` > 0) with a 440 Hz tone
/// (amplitude 0.3) over the given stretches.
AudioAssetPtr stem(double seconds, float bed, const std::vector<std::pair<double, double>>& tones)
{
    const std::int64_t frames = at(seconds);
    auto audio = bed > 0.0f ? makeNoise(frames, kRate, 2, bed, 5) : AudioAsset::create(2, frames, kRate);
    for (const auto& [from, to] : tones)
        for (std::int64_t i = at(from); i < at(to); ++i)
            for (auto& channel : audio->channels)
                channel[static_cast<std::size_t>(i)] += 0.3f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 440.0 * i / kRate));
    return audio;
}

ProjectModel oneClip(std::int64_t frames)
{
    ProjectModel model = makeEmptyProject("quiet");
    model.sampleRate = kRate;
    MediaRef media{MediaId::generate(), "Vocals", "Vocals.wav", MediaStorage::Copied, kRate, 2, frames, 1};
    addMediaAsNewTrack(model, media, 0);
    return model;
}

} // namespace

TEST_CASE("Cut at Quiet Parts finds where a stem plays only its bed", "[session][quiet]")
{
    // Tones at 0-2 s, 5-6 s and 9.5-10 s over a bed about 55 dB down.
    const auto audio = stem(10.0, 0.003f, {{0.0, 2.0}, {5.0, 6.0}, {9.5, 10.0}});
    const QuietAnalysis found = findQuietRanges(*audio);
    REQUIRE(found.floorDbfs.has_value());
    CHECK(*found.floorDbfs < -50.0);
    CHECK(found.thresholdDbfs == *found.floorDbfs + 10.0);
    // Each stretch starts 250 ms after the sound stops (tails stay) and ends 50 ms before it starts again.
    REQUIRE(found.quiet.size() == 2);
    CHECK(found.quiet[0] == FrameRange{at(2.0) + at(0.25), at(5.0) - kFrame});
    CHECK(found.quiet[1] == FrameRange{at(6.0) + at(0.25), at(9.5) - kFrame});

    // Within a time selection only; the level line is still the whole stem's.
    const QuietAnalysis within = findQuietRanges(*audio, {}, FrameRange{0, at(4.0)});
    REQUIRE(within.quiet.size() == 1);
    CHECK(within.quiet[0] == FrameRange{at(2.25), at(4.0)});
    CHECK(within.thresholdDbfs == found.thresholdDbfs);

    // Gaps shorter than a second stay.
    const auto busy = stem(6.0, 0.003f, {{0.0, 1.0}, {1.5, 2.5}, {3.0, 4.0}, {4.5, 6.0}});
    CHECK(findQuietRanges(*busy).quiet.empty());
    QuietOptions shorter;
    shorter.minQuietSeconds = 0.1;
    CHECK(findQuietRanges(*busy, shorter).quiet.size() == 3);
}

TEST_CASE("Cut at Quiet Parts on a stem without a bed cuts its silences, and the song's edges", "[session][quiet]")
{
    // Silence, tone, silence, tone: no bed (it never rests above digital silence).
    const auto audio = stem(9.5, 0.0f, {{1.5, 3.0}, {6.0, 8.0}});
    const QuietAnalysis found = findQuietRanges(*audio);
    CHECK_FALSE(found.floorDbfs.has_value());
    CHECK(found.thresholdDbfs == -60.0);
    REQUIRE(found.quiet.size() == 3);
    CHECK(found.quiet[0] == FrameRange{0, at(1.5) - kFrame}); // from the start: no tail to keep
    CHECK(found.quiet[1] == FrameRange{at(3.25), at(6.0) - kFrame});
    CHECK(found.quiet[2] == FrameRange{at(8.25), at(9.5)}); // to the end: no onset to keep
}

TEST_CASE("Quiet stretches are cut out as clips of their own, ready to delete", "[session][quiet]")
{
    ProjectModel model = oneClip(at(10.0));
    const TrackId track = model.tracks[0].id;
    const std::vector<FrameRange> ranges{{at(2.25), at(4.95)}, {at(6.25), at(9.45)}};
    const auto quiet = cutQuietRanges(model, track, ranges);
    REQUIRE(quiet.size() == 2);
    const auto& clips = model.tracks[0].clips;
    REQUIRE(clips.size() == 5);
    for (const ClipId& id : quiet) {
        const auto it = std::find_if(clips.begin(), clips.end(), [&](const Clip& c) { return c.id == id; });
        REQUIRE(it != clips.end());
        CHECK(std::any_of(ranges.begin(), ranges.end(),
                          [&](const FrameRange& r) { return it->timelineStart == r.start && it->timelineStart + it->length == r.end; }));
    }
    // Deleting them leaves the music where it was.
    CHECK(deleteClips(model, quiet, 240) == 2);
    REQUIRE(model.tracks[0].clips.size() == 3);
    CHECK(model.tracks[0].clips[1].timelineStart == at(4.95));
    CHECK(model.tracks[0].clips[1].sourceStart == at(4.95));
    CHECK(model.tracks[0].clips[1].fadeIn == 240);
    CHECK(model.tracks[0].clips[1].fadeOut == 240);
}

TEST_CASE("Clip volume and the cut positions to jump between", "[session][quiet]")
{
    ProjectModel model = oneClip(48000);
    const TrackId track = model.tracks[0].id;
    splitClips(model, {track}, 10000);
    splitClips(model, {track}, 30000);
    CHECK(clipEdges(model) == std::vector<std::int64_t>{0, 10000, 30000, 48000});

    const ClipId middle = model.tracks[0].clips[1].id;
    CHECK(setClipGain(model, {middle}, -6.0) == 1);
    CHECK(model.tracks[0].clips[1].gainDb == -6.0);
    CHECK(model.tracks[0].clips[0].gainDb == 0.0);
    CHECK(setClipGain(model, {middle}, -6.0) == 0);
    CHECK(setClipGain(model, {middle}, 40.0) == 1); // clamped
    CHECK(model.tracks[0].clips[1].gainDb == 12.0);

    deleteClips(model, {middle}, 0);
    CHECK(clipEdges(model) == std::vector<std::int64_t>{0, 10000, 30000, 48000}); // both sides of the gap
}
