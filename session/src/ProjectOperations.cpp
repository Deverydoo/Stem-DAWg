// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

#include <daw/session/ProjectOperations.h>

#include <daw/core/Files.h>
#include <daw/media/AudioFileDecoder.h>
#include <daw/media/Midi.h>
#include <daw/media/PeakCache.h>
#include <daw/project/ProjectStore.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace fs = std::filesystem;

namespace daw {

Result<MediaRef> importAudioFile(const fs::path& projectRoot, const fs::path& source, MediaStorage storage,
                                 double midiSampleRate)
{
    Result<AudioFileInfo> info = makeError(ErrorCode::Unknown, "not probed");
    if (isMidiFile(source)) {
        auto midi = probeMidiFile(source);
        if (!midi)
            return midi.error();
        AudioFileInfo rendered;
        rendered.sampleRate = midiSampleRate > 0.0 ? midiSampleRate : 48000.0;
        rendered.numChannels = 2;
        rendered.numFrames = midiRenderFrames(*midi, rendered.sampleRate);
        rendered.formatName = "MIDI";
        info = rendered;
    } else {
        info = probeAudioFile(source);
    }
    if (!info)
        return info.error();

    auto stored = ProjectStore::stageMediaFile(projectRoot, source, storage);
    if (!stored)
        return stored.error();

    MediaRef ref;
    ref.id = MediaId::generate();
    ref.name = pathToUtf8(source.stem());
    ref.path = *stored;
    ref.storage = storage;
    ref.sampleRate = info->sampleRate;
    ref.numChannels = info->numChannels;
    ref.numFrames = info->numFrames;

    auto key = computeSourceKey(ProjectStore::resolveMediaPath(projectRoot, ref));
    if (!key)
        return key.error();
    ref.sourceKey = *key;
    return ref;
}

std::int64_t mediaLengthInProjectFrames(const ProjectModel& model, const MediaRef& media)
{
    if (media.sampleRate == model.sampleRate)
        return media.numFrames;
    return static_cast<std::int64_t>(std::llround(static_cast<double>(media.numFrames) * model.sampleRate / media.sampleRate));
}

TrackId addMediaAsNewTrack(ProjectModel& model, const MediaRef& media, std::int64_t timelineStart)
{
    if (model.media.empty() && model.tracks.empty() && media.sampleRate > 0.0)
        model.sampleRate = media.sampleRate;
    if (model.findMedia(media.id) == nullptr)
        model.media.push_back(media);

    Clip clip;
    clip.id = ClipId::generate();
    clip.name = media.name;
    clip.media = media.id;
    clip.timelineStart = timelineStart;
    clip.sourceStart = 0;
    clip.length = mediaLengthInProjectFrames(model, media);

    Track track;
    track.id = TrackId::generate();
    track.name = media.name;
    track.clips.push_back(std::move(clip));
    model.tracks.push_back(std::move(track));
    return model.tracks.back().id;
}

bool setTrackSolo(ProjectModel& model, const TrackId& id, bool soloed, bool exclusive)
{
    Track* target = model.findTrack(id);
    if (target == nullptr)
        return false;
    bool changed = target->soloed != soloed;
    target->soloed = soloed;
    if (soloed && exclusive)
        for (Track& track : model.tracks)
            if (&track != target && track.soloed) {
                track.soloed = false;
                changed = true;
            }
    return changed;
}

std::vector<std::string> shortTrackNames(const std::vector<std::string>& names)
{
    if (names.size() < 2)
        return names;
    const auto isSeparator = [](char c) { return c == '(' || c == ')' || c == '[' || c == ']' || c == '_' || c == '-'; };
    const auto isTrim = [&](char c) { return c == ' ' || isSeparator(c); };

    std::size_t prefix = names.front().size();
    std::size_t suffix = names.front().size();
    for (const std::string& name : names) {
        const std::string& first = names.front();
        std::size_t p = 0;
        while (p < prefix && p < name.size() && name[p] == first[p])
            ++p;
        prefix = p;
        std::size_t s = 0;
        while (s < suffix && s < name.size() && name[name.size() - 1 - s] == first[first.size() - 1 - s])
            ++s;
        suffix = s;
    }
    // Only cut at a separator, so a shared word start ("Synth Keys",
    // "Synth Pad") is never split.
    while (prefix > 0 && !isSeparator(names.front()[prefix - 1]))
        --prefix;
    while (suffix > 0 && !isSeparator(names.front()[names.front().size() - suffix]))
        --suffix;

    std::vector<std::string> result;
    result.reserve(names.size());
    for (const std::string& name : names) {
        if (prefix + suffix >= name.size())
            return names;
        std::size_t begin = prefix, end = name.size() - suffix;
        while (begin < end && isTrim(name[begin]))
            ++begin;
        while (end > begin && isTrim(name[end - 1]))
            --end;
        if (begin == end)
            return names;
        result.push_back(name.substr(begin, end - begin));
    }
    return result;
}

std::string sharedStemName(const std::vector<std::string>& names)
{
    const std::vector<std::string> shortNames = shortTrackNames(names);
    if (names.size() < 2 || shortNames == names)
        return {};
    // The short name sits right after the shared start.
    const std::string& first = names.front();
    std::size_t end = first.find(shortNames.front());
    if (end == std::string::npos)
        return {};
    const auto isTrim = [](char c) { return c == ' ' || c == '(' || c == ')' || c == '[' || c == ']' || c == '_' || c == '-'; };
    while (end > 0 && isTrim(first[end - 1]))
        --end;
    return first.substr(0, end);
}

bool renameTrack(ProjectModel& model, const TrackId& id, const std::string& name)
{
    Track* track = model.findTrack(id);
    constexpr const char* kSpace = " \t\r\n";
    const auto first = name.find_first_not_of(kSpace);
    if (track == nullptr || first == std::string::npos)
        return false;
    const std::string trimmed = name.substr(first, name.find_last_not_of(kSpace) - first + 1);
    if (trimmed == track->name)
        return false;
    for (Clip& clip : track->clips)
        if (clip.name == track->name)
            clip.name = trimmed;
    track->name = trimmed;
    return true;
}

bool removeTrack(ProjectModel& model, const TrackId& id)
{
    const auto it = std::find_if(model.tracks.begin(), model.tracks.end(), [&](const Track& t) { return t.id == id; });
    if (it == model.tracks.end())
        return false;
    model.tracks.erase(it);
    pruneUnusedMedia(model);
    return true;
}

bool moveTrack(ProjectModel& model, const TrackId& id, std::size_t toIndex)
{
    const auto it = std::find_if(model.tracks.begin(), model.tracks.end(), [&](const Track& t) { return t.id == id; });
    if (it == model.tracks.end())
        return false;
    const auto from = static_cast<std::size_t>(it - model.tracks.begin());
    const std::size_t to = std::min(toIndex, model.tracks.size() - 1);
    if (from == to)
        return false;
    Track track = std::move(*it);
    model.tracks.erase(it);
    model.tracks.insert(model.tracks.begin() + static_cast<std::ptrdiff_t>(to), std::move(track));
    return true;
}

namespace {

/// Shortens fades that no longer fit a clip, the new one (`keep`) first.
void fitFades(Clip& clip, bool keepFadeIn)
{
    if (clip.fadeIn + clip.fadeOut <= clip.length)
        return;
    if (keepFadeIn) {
        clip.fadeIn = std::min(clip.fadeIn, clip.length);
        clip.fadeOut = clip.length - clip.fadeIn;
    } else {
        clip.fadeOut = std::min(clip.fadeOut, clip.length);
        clip.fadeIn = clip.length - clip.fadeOut;
    }
}

} // namespace

std::size_t cutRange(ProjectModel& model, const std::vector<TrackId>& tracks, std::int64_t start, std::int64_t end,
                     std::int64_t fadeFrames)
{
    if (end <= start)
        return 0;
    fadeFrames = std::max<std::int64_t>(0, fadeFrames);
    std::size_t cut = 0;
    for (const TrackId& id : tracks) {
        Track* track = model.findTrack(id);
        if (track == nullptr)
            continue;
        std::vector<Clip> clips;
        for (const Clip& clip : track->clips) {
            const std::int64_t clipEnd = clip.timelineStart + clip.length;
            if (clip.length <= 0 || end <= clip.timelineStart || start >= clipEnd) {
                clips.push_back(clip);
                continue;
            }
            ++cut;
            const bool before = start > clip.timelineStart;
            if (before) {
                Clip left = clip;
                left.length = start - clip.timelineStart;
                left.fadeOut = std::min(fadeFrames, left.length);
                fitFades(left, false);
                clips.push_back(left);
            }
            if (end < clipEnd) {
                Clip right = clip;
                if (before)
                    right.id = ClipId::generate();
                right.timelineStart = end;
                right.sourceStart = clip.sourceStart + (end - clip.timelineStart);
                right.length = clipEnd - end;
                right.fadeIn = std::min(fadeFrames, right.length);
                fitFades(right, true);
                clips.push_back(right);
            }
        }
        track->clips = std::move(clips);
    }
    return cut;
}

std::size_t splitClips(ProjectModel& model, const std::vector<TrackId>& tracks, std::int64_t frame)
{
    std::size_t split = 0;
    for (const TrackId& id : tracks) {
        Track* track = model.findTrack(id);
        if (track == nullptr)
            continue;
        std::vector<Clip> clips;
        for (const Clip& clip : track->clips) {
            if (frame <= clip.timelineStart || frame >= clip.timelineStart + clip.length) {
                clips.push_back(clip);
                continue;
            }
            ++split;
            Clip left = clip, right = clip;
            left.length = frame - clip.timelineStart;
            left.fadeOut = 0;
            fitFades(left, true);
            right.id = ClipId::generate();
            right.timelineStart = frame;
            right.sourceStart = clip.sourceStart + left.length;
            right.length = clip.length - left.length;
            right.fadeIn = 0;
            fitFades(right, false);
            clips.push_back(left);
            clips.push_back(right);
        }
        track->clips = std::move(clips);
    }
    return split;
}

std::size_t deleteClips(ProjectModel& model, const std::vector<ClipId>& ids, std::int64_t fadeFrames)
{
    fadeFrames = std::max<std::int64_t>(0, fadeFrames);
    std::size_t deleted = 0;
    for (Track& track : model.tracks) {
        std::vector<Clip> gone;
        std::erase_if(track.clips, [&](const Clip& clip) {
            if (std::find(ids.begin(), ids.end(), clip.id) == ids.end())
                return false;
            gone.push_back(clip);
            return true;
        });
        deleted += gone.size();
        for (Clip& clip : track.clips)
            for (const Clip& g : gone) {
                if (clip.timelineStart + clip.length == g.timelineStart) {
                    clip.fadeOut = std::max(clip.fadeOut, std::min(fadeFrames, clip.length));
                    fitFades(clip, false);
                }
                if (clip.timelineStart == g.timelineStart + g.length) {
                    clip.fadeIn = std::max(clip.fadeIn, std::min(fadeFrames, clip.length));
                    fitFades(clip, true);
                }
            }
    }
    return deleted;
}

std::size_t setClipGain(ProjectModel& model, const std::vector<ClipId>& ids, double gainDb)
{
    gainDb = std::clamp(gainDb, -60.0, 12.0);
    std::size_t changed = 0;
    for (Track& track : model.tracks)
        for (Clip& clip : track.clips)
            if (clip.gainDb != gainDb && std::find(ids.begin(), ids.end(), clip.id) != ids.end()) {
                clip.gainDb = gainDb;
                ++changed;
            }
    return changed;
}

std::vector<std::int64_t> clipEdges(const ProjectModel& model)
{
    std::vector<std::int64_t> edges;
    for (const Track& track : model.tracks)
        for (const Clip& clip : track.clips) {
            edges.push_back(clip.timelineStart);
            edges.push_back(clip.timelineStart + clip.length);
        }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    return edges;
}

std::size_t keepOnlyRange(ProjectModel& model, const std::vector<TrackId>& tracks, std::int64_t start, std::int64_t end,
                          std::int64_t fadeFrames)
{
    if (end <= start)
        return 0;
    std::size_t cut = cutRange(model, tracks, std::numeric_limits<std::int64_t>::min() / 4, start, fadeFrames);
    cut += cutRange(model, tracks, end, std::numeric_limits<std::int64_t>::max() / 4, fadeFrames);
    return cut;
}

void pruneUnusedMedia(ProjectModel& model)
{
    // Media a clip plays is used, and so is the source of used processed media.
    std::set<std::string> used;
    for (const Track& t : model.tracks)
        for (const Clip& c : t.clips)
            for (const MediaRef* m = model.findMedia(c.media); m != nullptr && used.insert(m->id.str()).second;)
                m = m->derivation ? model.findMedia(m->derivation->source) : nullptr;
    std::erase_if(model.media, [&](const MediaRef& m) { return !used.contains(m.id.str()); });
    std::erase_if(model.analyses, [&](const AnalysisRecord& a) { return model.findMedia(a.media) == nullptr; });
}

} // namespace daw
