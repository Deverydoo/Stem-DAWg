// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

#include <daw/session/QuietCuts.h>

#include <daw/core/AudioAsset.h>
#include <daw/session/ProjectOperations.h>
#include <daw/session/Renderer.h>

#include <algorithm>
#include <cmath>

namespace daw {

namespace {

constexpr double kFrameSeconds = 0.05;        // the stem report's RMS frames
constexpr double kBedPercentile = 0.10;
constexpr double kLoudPercentile = 0.95;
constexpr double kBedMaxDbfs = -40.0;         // a louder "bed" is music that never rests
constexpr double kBedMinSpreadDb = 20.0;      // music must rise this far above the bed
constexpr double kPlayingAboveBedDb = 10.0;   // the report's active line
constexpr double kPlayingWithoutBedDbfs = -60.0;
constexpr double kDigitalSilence = -999.0;

double percentile(std::vector<double> values, double p)
{
    const auto k = static_cast<std::size_t>(std::clamp(p, 0.0, 1.0) * static_cast<double>(values.size() - 1));
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(k), values.end());
    return values[k];
}

} // namespace

QuietAnalysis findQuietRanges(const AudioAsset& audio, const QuietOptions& options, std::optional<FrameRange> within)
{
    QuietAnalysis out;
    const std::int64_t total = audio.numFrames();
    const auto frame = std::max<std::int64_t>(1, std::llround(audio.sampleRate * kFrameSeconds));
    if (total <= 0 || audio.numChannels() <= 0)
        return out;

    // 50 ms RMS levels (mean power of the channels).
    const std::int64_t count = (total + frame - 1) / frame;
    std::vector<double> levels(static_cast<std::size_t>(count));
    std::vector<double> sounding;
    for (std::int64_t f = 0; f < count; ++f) {
        const std::int64_t begin = f * frame, end = std::min(total, begin + frame);
        double power = 0.0;
        for (int c = 0; c < audio.numChannels(); ++c) {
            const float* x = audio.channelData(c);
            for (std::int64_t i = begin; i < end; ++i)
                power += static_cast<double>(x[i]) * x[i];
        }
        power /= static_cast<double>((end - begin) * audio.numChannels());
        const double db = power > 0.0 ? 10.0 * std::log10(power) : kDigitalSilence;
        levels[static_cast<std::size_t>(f)] = db;
        if (db > kDigitalSilence)
            sounding.push_back(db);
    }
    if (!sounding.empty()) {
        const double bed = percentile(sounding, kBedPercentile);
        const double loud = percentile(sounding, kLoudPercentile);
        if (bed < kBedMaxDbfs && loud - bed >= kBedMinSpreadDb)
            out.floorDbfs = bed;
    }
    out.thresholdDbfs = out.floorDbfs ? std::max(*out.floorDbfs + kPlayingAboveBedDb, -70.0) : kPlayingWithoutBedDbfs;

    // Runs of quiet frames, trimmed to keep tails and onsets.
    const FrameRange limit = within ? FrameRange{std::max<std::int64_t>(0, within->start), std::min(total, within->end)}
                                    : FrameRange{0, total};
    const auto minQuiet = static_cast<std::int64_t>(std::llround(options.minQuietSeconds * audio.sampleRate));
    const auto keepAfter = static_cast<std::int64_t>(std::llround(options.keepAfterSeconds * audio.sampleRate));
    const auto keepBefore = static_cast<std::int64_t>(std::llround(options.keepBeforeSeconds * audio.sampleRate));
    std::int64_t f = 0;
    while (f < count) {
        if (levels[static_cast<std::size_t>(f)] > out.thresholdDbfs) {
            ++f;
            continue;
        }
        std::int64_t g = f;
        while (g < count && levels[static_cast<std::size_t>(g)] <= out.thresholdDbfs)
            ++g;
        // Frames [f, g) are quiet. The song's edges need no margin.
        std::int64_t start = f * frame + (f > 0 ? keepAfter : 0);
        std::int64_t end = std::min(total, g * frame) - (g < count ? keepBefore : 0);
        start = std::max(start, limit.start);
        end = std::min(end, limit.end);
        if (end - start >= minQuiet)
            out.quiet.push_back({start, end});
        f = g;
    }
    return out;
}

Result<QuietAnalysis> findTrackQuietRanges(const ProjectModel& model, const MediaPool& pool, const TrackId& track,
                                           const QuietOptions& options, std::optional<FrameRange> within,
                                           const CancellationToken& cancel)
{
    auto rendered = renderTrackAlone(model, pool, track, cancel);
    if (!rendered)
        return rendered.error();
    return findQuietRanges(*rendered->audio, options, within);
}

std::vector<ClipId> cutQuietRanges(ProjectModel& model, const TrackId& track, const std::vector<FrameRange>& ranges)
{
    for (const FrameRange& r : ranges) {
        splitClips(model, {track}, r.start);
        splitClips(model, {track}, r.end);
    }
    std::vector<ClipId> inside;
    const Track* t = model.findTrack(track);
    if (t == nullptr)
        return inside;
    for (const Clip& clip : t->clips)
        for (const FrameRange& r : ranges)
            if (clip.length > 0 && clip.timelineStart >= r.start && clip.timelineStart + clip.length <= r.end) {
                inside.push_back(clip.id);
                break;
            }
    return inside;
}

} // namespace daw
