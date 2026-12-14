// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

#pragma once

// Export presets per destination (milestone 5).
//
// One mix, mastered for where it is going: each destination sets the
// loudness target, the true-peak ceiling, the sample format and the sample
// rate. An export for a destination runs Match Loudness for its target on a
// copy of the project (the project itself is not changed), at the rate the
// file will have, then renders the master with the result. The tracks, the
// master EQ and the multiband settings stay as mixed.
//
// - Distribution: the file for a distributor (DistroKid, CD Baby,
//   TuneCore...), who delivers it to Spotify, Apple Music, YouTube, Tidal
//   and Amazon. CD quality, 16-bit at 44.1 kHz (dithered), is the one format
//   every distributor accepts (CD Baby takes nothing else). The services
//   turn louder songs down to -14 LUFS (Apple Music -16), so one master at
//   -14 LUFS under -1 dBTP plays at full level everywhere and leaves their
//   codecs headroom.
// - Bandcamp: no loudness normalisation, and buyers compare with other
//   releases; -10 LUFS. Bandcamp also sells and streams lossy copies, so
//   -1 dBTP. 24-bit at the project rate (it serves the lossless download as
//   uploaded).
// - Club: -8 LUFS, the level of club and techno masters; DJ players handle
//   16/24-bit WAV at 44.1 or 48 kHz, so higher project rates come down to
//   48 kHz (44.1 kHz for multiples of 44.1).
// - CD: Red Book is 16-bit at 44.1 kHz (dithered); -10 LUFS, and -0.3 dBTP
//   since no lossy codec follows on the disc.

#include <daw/core/CancellationToken.h>
#include <daw/core/Result.h>
#include <daw/media/WavWriter.h>
#include <daw/project/ProjectModel.h>
#include <daw/session/MasteringTools.h>
#include <daw/session/MediaPool.h>
#include <daw/session/Renderer.h>

#include <filesystem>
#include <span>

namespace daw {

struct Destination {
    const char* key;          // short name: file-name suffix, logs
    const char* name;         // shown in the app
    const char* use;          // what the file is for, shown in the app
    double lufs;              // loudness target
    double ceilingDbtp;       // true-peak ceiling
    WavSampleFormat format;
    double sampleRate;        // fixed rate, or 0 for the project rate
    double maxSampleRate;     // 0: no limit
};

inline constexpr Destination kDestinations[] = {
    {"Distribution", "Distribution (DistroKid, CD Baby, TuneCore...)",
     "Upload this to your distributor; it sends it on to Spotify, Apple Music, YouTube, Tidal and Amazon. "
     "CD quality (16-bit 44.1 kHz) is the one format every distributor accepts. "
     "The services turn louder songs down to -14 LUFS, so a louder master would gain nothing there.",
     -14.0, -1.0, WavSampleFormat::Pcm16, 44100.0, 0.0},
    {"Bandcamp", "Bandcamp and download stores",
     "For stores that sell the file itself, such as Bandcamp. They do not turn songs down, so this master is louder, "
     "and it keeps the project's full quality (24-bit at the project rate).",
     -10.0, -1.0, WavSampleFormat::Pcm24, 0.0, 0.0},
    {"Club", "Club play and DJs",
     "For DJs and club systems (USB sticks, Rekordbox, Serato): as loud as club tracks are, "
     "24-bit at 44.1 or 48 kHz, which every DJ player reads.",
     -8.0, -1.0, WavSampleFormat::Pcm24, 0.0, 48000.0},
    {"CD", "Audio CD (burning or pressing a disc)",
     "For burning or pressing an audio CD: 16-bit 44.1 kHz, the disc's own format. "
     "No lossy encoder follows, so peaks may reach -0.3 dBTP.",
     -10.0, -0.3, WavSampleFormat::Pcm16, 44100.0, 0.0},
};

inline std::span<const Destination> destinations() noexcept
{
    return kDestinations;
}

/// The sample rate a destination's file gets for a project at `projectRate`.
double destinationSampleRate(const Destination& destination, double projectRate) noexcept;

/// "Song.wav" -> "Song (CD).wav": the file for one destination of several.
std::filesystem::path destinationPath(const std::filesystem::path& path, const Destination& destination);

/// The project as it is mastered for a destination: the master fader and the
/// master bus a match led to (the limiter on, the destination's target and
/// ceiling, the clipper if needed).
ProjectModel masteredFor(const ProjectModel& model, const Destination& destination, const LoudnessMatch& match);

struct DestinationExportReport {
    LoudnessMatch match;  // the match for the destination's target
    ExportReport file;    // what was written (render.loudness measures the file's mix)
};

/// Matches the destination's loudness and exports the result to
/// `request.path` (its format is the destination's; `request.dither`,
/// metadata and software are kept). The project is not changed.
Result<DestinationExportReport> exportForDestination(const ProjectModel& model, const MediaPool& pool,
                                                     const Destination& destination, const ExportRequest& request,
                                                     const RenderOptions& options = {}, const CancellationToken& cancel = {});

} // namespace daw
