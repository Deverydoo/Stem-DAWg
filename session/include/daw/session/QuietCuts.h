// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

#pragma once

// Cut at Quiet Parts: finds where a stem plays only its noise bed (or
// nothing) and razors its clips around those stretches, so they can be
// reviewed and deleted with one key. Nothing is deleted here.
//
// The track is rendered as it sounds (renderTrackAlone: clean-up and
// processed copies included) and measured in 50 ms RMS frames, the stem
// report's frames. The bed is the quietest tenth of the frames that are not
// digital silence, when the music rises at least 20 dB above it and the bed
// is under -40 dBFS (the report's noise floor); "playing" is more than 10 dB
// above the bed (the report's active line), or above -60 dBFS for a stem
// without a bed. A run of quiet frames at least `minQuietSeconds` long is a
// quiet stretch; it starts `keepAfterSeconds` after the sound stops (decays
// and reverb tails stay) and ends `keepBeforeSeconds` before it starts again.

#include <daw/core/CancellationToken.h>
#include <daw/core/Result.h>
#include <daw/project/ProjectModel.h>
#include <daw/session/MediaPool.h>
#include <daw/session/NoiseTools.h>

#include <optional>
#include <vector>

namespace daw {

struct AudioAsset;

struct QuietOptions {
    double minQuietSeconds = 1.0;
    double keepAfterSeconds = 0.25;
    double keepBeforeSeconds = 0.05;
};

struct QuietAnalysis {
    std::optional<double> floorDbfs; // the bed; empty when the stem has none
    double thresholdDbfs = -60.0;    // at or below is quiet
    std::vector<FrameRange> quiet;   // in the audio's frames, sorted
};

/// The quiet stretches of `audio` (frame 0 = timeline 0), within `within`
/// when given (the level line is still measured over all of it).
QuietAnalysis findQuietRanges(const AudioAsset& audio, const QuietOptions& options = {},
                              std::optional<FrameRange> within = std::nullopt);

/// Renders the track alone and finds its quiet stretches in project frames.
Result<QuietAnalysis> findTrackQuietRanges(const ProjectModel& model, const MediaPool& pool, const TrackId& track,
                                           const QuietOptions& options = {}, std::optional<FrameRange> within = std::nullopt,
                                           const CancellationToken& cancel = {});

/// Razors the track's clips at both ends of every range and returns the
/// clips now lying inside a range (the quiet pieces, ready to delete).
std::vector<ClipId> cutQuietRanges(ProjectModel& model, const TrackId& track, const std::vector<FrameRange>& ranges);

} // namespace daw
