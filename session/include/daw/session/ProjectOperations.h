// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

#pragma once

// Model-level operations shared by the app and headless tests. They mutate
// the model directly; the app makes them undoable with daw::UndoStack.

#include <daw/core/Result.h>
#include <daw/project/ProjectModel.h>

#include <filesystem>
#include <string>
#include <vector>

namespace daw {

/// Probes `source`, stages it into the project (copy or reference) and returns
/// a MediaRef describing it. Does not modify the model.
/// Stages an audio or MIDI file in the project. MIDI files are recorded as
/// stereo media at `midiSampleRate` (the rate they will be rendered at:
/// normally the project's sample rate).
Result<MediaRef> importAudioFile(const std::filesystem::path& projectRoot, const std::filesystem::path& source,
                                 MediaStorage storage = MediaStorage::Copied, double midiSampleRate = 48000.0);

/// Adds `media` to the model and creates a new track holding one clip that
/// covers the whole file at `timelineStart`. If the project has no media yet,
/// its sample rate is set to the media's native rate. Returns the new track id.
TrackId addMediaAsNewTrack(ProjectModel& model, const MediaRef& media, std::int64_t timelineStart = 0);

/// Length of `media` expressed in project frames.
std::int64_t mediaLengthInProjectFrames(const ProjectModel& model, const MediaRef& media);

/// Solo or un-solo a track. `exclusive` solo (the default click) un-solos
/// every other track first; additive solo (Ctrl+click) keeps them.
/// Returns false when nothing changed or the track does not exist.
bool setTrackSolo(ProjectModel& model, const TrackId& track, bool soloed, bool exclusive);

/// Fade length at the edges of a cut (5 ms, as the engine's declick).
inline constexpr double kCutFadeSeconds = 0.005;

/// Cuts timeline frames [start, end) out of the tracks' clips; everything
/// else stays where it is. A clip the range splits becomes two clips (the
/// second with a new id) playing the same media; a clip inside the range goes.
/// The audio fades out into the cut and back in after it over `fadeFrames`
/// (less in a piece too short for it); a clip's own fades elsewhere stay.
/// Non-destructive: the media is untouched. Returns the number of clips cut.
std::size_t cutRange(ProjectModel& model, const std::vector<TrackId>& tracks, std::int64_t start, std::int64_t end,
                     std::int64_t fadeFrames);

/// Keeps only timeline frames [start, end) of the tracks' clips: cuts
/// everything before and after, with fades at the two edges.
std::size_t keepOnlyRange(ProjectModel& model, const std::vector<TrackId>& tracks, std::int64_t start, std::int64_t end,
                          std::int64_t fadeFrames);

/// Splits the tracks' clips at timeline frame `frame` (the razor): a clip
/// playing across it becomes two clips on the same media, the second with a
/// new id, together playing exactly what it played (no fades are added, so the
/// split is inaudible). Returns the number of clips split.
std::size_t splitClips(ProjectModel& model, const std::vector<TrackId>& tracks, std::int64_t frame);

/// Deletes clips, leaving the gap (no ripple: every other clip stays where it
/// is). A remaining clip that played right up to a deleted one fades out into
/// the gap (and one right after it fades in) over `fadeFrames`, so the edge
/// does not click. Returns the number of clips deleted.
std::size_t deleteClips(ProjectModel& model, const std::vector<ClipId>& clips, std::int64_t fadeFrames);

/// Sets the volume of clips (dB, clamped to -60..+12). Returns the number
/// of clips that changed.
std::size_t setClipGain(ProjectModel& model, const std::vector<ClipId>& clips, double gainDb);

/// Every clip edge on the tracks (starts and ends, sorted, no duplicates):
/// where the cuts are, to jump between them.
std::vector<std::int64_t> clipEdges(const ProjectModel& model);

/// Short track names for a batch of files imported together: removes the
/// text every name shares at the start and end, when it ends at a separator
/// ("Song_ (Bass)", "Song_ (Drum Kit)" -> "Bass", "Drum Kit"). Names that
/// share nothing, or would become empty, are returned unchanged.
std::vector<std::string> shortTrackNames(const std::vector<std::string>& names);

/// The song name a batch of stems shares: the text shortTrackNames removes
/// from the start, trimmed ("Song_ (Bass)", "Song_ (Drums)" -> "Song").
/// Empty for a single file or names that share nothing.
std::string sharedStemName(const std::vector<std::string>& names);

/// Renames a track (surrounding white space removed). Clips named after the
/// track follow the new name. Returns false when the name is empty, unchanged
/// or the track does not exist.
bool renameTrack(ProjectModel& model, const TrackId& track, const std::string& name);

/// Removes a track. Media no other clip uses leaves the model with its
/// analysis records; the files stay on disk, so an undo can bring them back.
/// Returns false when the track does not exist.
bool removeTrack(ProjectModel& model, const TrackId& track);

/// Moves a track to position `toIndex` (0-based, clamped to the last), the
/// others keeping their order. Returns false when the track is unknown or
/// already there.
bool moveTrack(ProjectModel& model, const TrackId& track, std::size_t toIndex);

/// Drops media no clip plays (keeping the sources of processed media that
/// clips do play) and their analysis records. Files stay on disk.
void pruneUnusedMedia(ProjectModel& model);

} // namespace daw
