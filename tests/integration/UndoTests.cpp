// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

// Undo/redo of project edits, and the track operations that use it.

#include <daw/session/ProjectOperations.h>
#include <daw/session/UndoStack.h>

#include <catch2/catch_test_macros.hpp>

using namespace daw;

namespace {

ProjectModel twoTracks()
{
    ProjectModel model = makeEmptyProject("undo");
    for (const char* name : {"Bass", "Drums"}) {
        MediaRef media{MediaId::generate(), name, std::string(name) + ".wav", MediaStorage::Copied, 48000.0, 2, 48000, 1};
        const TrackId id = addMediaAsNewTrack(model, media, 0);
        renameTrack(model, id, name);
    }
    return model;
}

/// Applies an edit the way the app does: record the old state, then change.
template <typename Edit>
void edit(UndoStack& undo, ProjectModel& model, const std::string& label, Edit change, const UndoMerge& merge = {},
          double now = 0.0)
{
    const ProjectModel before = model;
    change(model);
    if (!(model == before))
        undo.record(before, label, merge, now);
}

} // namespace

TEST_CASE("Undo and redo walk back and forth through edits", "[session][undo]")
{
    ProjectModel model = twoTracks();
    const ProjectModel original = model;
    UndoStack undo;
    CHECK_FALSE(undo.canUndo());
    CHECK_FALSE(undo.undo(model).has_value());

    edit(undo, model, "Mute", [](ProjectModel& m) { m.tracks[0].muted = true; });
    edit(undo, model, "Master", [](ProjectModel& m) { m.masterGainDb = -6.0; });
    const ProjectModel edited = model;
    CHECK(undo.undoCount() == 2);
    CHECK(undo.undoLabel() == "Master");

    model = *undo.undo(model);
    CHECK(model.masterGainDb == 0.0);
    CHECK(model.tracks[0].muted);
    CHECK(undo.redoLabel() == "Master");
    model = *undo.undo(model);
    CHECK(model == original);
    CHECK_FALSE(undo.canUndo());

    model = *undo.redo(model);
    model = *undo.redo(model);
    CHECK(model == edited);
    CHECK_FALSE(undo.canRedo());

    // A new edit after an undo drops the redo history.
    model = *undo.undo(model);
    edit(undo, model, "Pan", [](ProjectModel& m) { m.tracks[1].pan = 0.5; });
    CHECK_FALSE(undo.canRedo());
    CHECK(undo.undoLabel() == "Pan");
}

TEST_CASE("A continuous gesture merges into one step; pauses and other edits split it", "[session][undo]")
{
    ProjectModel model = twoTracks();
    UndoStack undo;
    const UndoMerge fader{"gain:" + model.tracks[0].id.str(), 1.0};
    for (int i = 1; i <= 20; ++i) // a 1 s drag, one event every 50 ms
        edit(undo, model, "Fader", [i](ProjectModel& m) { m.tracks[0].gainDb = -0.5 * i; }, fader, 0.05 * i);
    CHECK(undo.undoCount() == 1);
    CHECK(model.tracks[0].gainDb == -10.0);

    // Grabbing the fader again after a pause is a new step.
    edit(undo, model, "Fader", [](ProjectModel& m) { m.tracks[0].gainDb = -12.0; }, fader, 3.0);
    CHECK(undo.undoCount() == 2);
    // So is the same fader right after another edit.
    edit(undo, model, "Mute", [](ProjectModel& m) { m.tracks[1].muted = true; }, {}, 3.1);
    edit(undo, model, "Fader", [](ProjectModel& m) { m.tracks[0].gainDb = -13.0; }, fader, 3.2);
    CHECK(undo.undoCount() == 4);
    // And after seal() (the mouse was released).
    undo.seal();
    edit(undo, model, "Fader", [](ProjectModel& m) { m.tracks[0].gainDb = -14.0; }, fader, 3.3);
    CHECK(undo.undoCount() == 5);

    model = *undo.undo(model);
    model = *undo.undo(model);
    model = *undo.undo(model);
    model = *undo.undo(model);
    CHECK(model.tracks[0].gainDb == -10.0); // the whole first drag is one step
    model = *undo.undo(model);
    CHECK(model.tracks[0].gainDb == 0.0);

    // A batch import merges for as long as it takes.
    UndoStack imports;
    const UndoMerge batch{"import:1", UndoMerge::kForever};
    for (int i = 0; i < 5; ++i)
        edit(imports, model, "Import", [i](ProjectModel& m) { m.tempo.bpm = 100.0 + i; }, batch, 60.0 * i);
    CHECK(imports.undoCount() == 1);
}

TEST_CASE("Undo keeps the playhead and the analyses of media that is still there", "[session][undo]")
{
    ProjectModel model = twoTracks();
    UndoStack undo;
    const MediaId bassMedia = model.tracks[0].clips[0].media;
    const TrackId bass = model.tracks[0].id;

    edit(undo, model, "Delete Track", [&](ProjectModel& m) { removeTrack(m, bass); });
    // Meanwhile: the playhead moves and the drums get analysed.
    model.playhead = 4800;
    model.analyses.push_back({AnalysisId::generate(), model.tracks[0].clips[0].media, "daw.transients", 1, "a.json", "now"});

    model = *undo.undo(model);
    REQUIRE(model.tracks.size() == 2);
    CHECK(model.tracks[0].id == bass);
    CHECK(model.findMedia(bassMedia) != nullptr);
    CHECK(model.playhead == 4800);
    REQUIRE(model.analyses.size() == 1); // the drums' analysis survives the undo

    model = *undo.redo(model);
    CHECK(model.tracks.size() == 1);
    CHECK(model.analyses.size() == 1);
}

TEST_CASE("The undo history is limited", "[session][undo]")
{
    ProjectModel model = twoTracks();
    UndoStack undo(5);
    for (int i = 1; i <= 8; ++i)
        edit(undo, model, "Master", [i](ProjectModel& m) { m.masterGainDb = -i; });
    CHECK(undo.undoCount() == 5);
    while (undo.canUndo())
        model = *undo.undo(model);
    CHECK(model.masterGainDb == -3.0); // the three oldest steps were dropped
    undo.clear();
    CHECK_FALSE(undo.canRedo());
}

TEST_CASE("Cutting a range out of tracks keeps the rest in place", "[session][tracks][cut]")
{
    ProjectModel model = twoTracks(); // one 48000-frame clip per track
    const TrackId bass = model.tracks[0].id;
    const Clip whole = model.tracks[0].clips[0];
    constexpr std::int64_t fade = 240;

    // A cut in the middle: two clips on the same media, the second where it was, fading at the cut.
    CHECK(cutRange(model, {bass}, 10000, 20000, fade) == 1);
    REQUIRE(model.tracks[0].clips.size() == 2);
    const Clip& left = model.tracks[0].clips[0];
    const Clip& right = model.tracks[0].clips[1];
    CHECK(left.id == whole.id);
    CHECK(left.timelineStart == 0);
    CHECK(left.length == 10000);
    CHECK(left.fadeIn == 0);
    CHECK(left.fadeOut == fade);
    CHECK(right.id != whole.id);
    CHECK(right.media == whole.media);
    CHECK(right.timelineStart == 20000);
    CHECK(right.sourceStart == 20000);
    CHECK(right.length == 28000);
    CHECK(right.fadeIn == fade);
    CHECK(right.fadeOut == 0);
    CHECK(model.tracks[1].clips.size() == 1); // other tracks untouched
    CHECK(model.tracks[1].clips[0].length == 48000);

    // Nothing plays there any more; a cut over the edges trims; a cut over a whole clip removes it.
    CHECK(cutRange(model, {bass}, 12000, 18000, fade) == 0);
    CHECK(cutRange(model, {bass}, 5000, 25000, fade) == 2);
    REQUIRE(model.tracks[0].clips.size() == 2);
    CHECK(model.tracks[0].clips[0].length == 5000);
    CHECK(model.tracks[0].clips[1].timelineStart == 25000);
    CHECK(model.tracks[0].clips[1].sourceStart == 25000);
    CHECK(model.tracks[0].clips[1].length == 23000);
    CHECK(cutRange(model, {bass}, 24000, 49000, fade) == 1);
    REQUIRE(model.tracks[0].clips.size() == 1);
    CHECK(cutRange(model, {bass}, 30000, 20000, fade) == 0); // empty range

    // A piece shorter than the fade gets all of it as fade; its other fade shrinks to fit.
    CHECK(cutRange(model, {bass}, 100, 4000, fade) == 1);
    REQUIRE(model.tracks[0].clips.size() == 2);
    CHECK(model.tracks[0].clips[0].length == 100);
    CHECK(model.tracks[0].clips[0].fadeOut == 100);
    CHECK(model.tracks[0].clips[0].fadeIn == 0);
    CHECK(model.tracks[0].clips[1].length == 1000);
    CHECK(model.tracks[0].clips[1].fadeIn == fade);
    CHECK(model.tracks[0].clips[1].fadeOut == fade); // the earlier cut's fade stays
    model.tracks[0].clips[1].fadeOut = 900;
    CHECK(cutRange(model, {bass}, 4000, 4500, fade) == 1); // the new fade-in wins; the old fade-out shrinks
    CHECK(model.tracks[0].clips[1].length == 500);
    CHECK(model.tracks[0].clips[1].fadeIn == fade);
    CHECK(model.tracks[0].clips[1].fadeOut == 500 - fade);

    // Keep only: everything before and after goes, on every track asked for.
    ProjectModel kept = twoTracks();
    CHECK(keepOnlyRange(kept, {kept.tracks[0].id, kept.tracks[1].id}, 1000, 3000, fade) == 4);
    for (const Track& t : kept.tracks) {
        REQUIRE(t.clips.size() == 1);
        CHECK(t.clips[0].timelineStart == 1000);
        CHECK(t.clips[0].sourceStart == 1000);
        CHECK(t.clips[0].length == 2000);
        CHECK(t.clips[0].fadeIn == fade);
        CHECK(t.clips[0].fadeOut == fade);
    }
    CHECK(keepOnlyRange(kept, {kept.tracks[0].id}, 1000, 3000, fade) == 0);
}

TEST_CASE("The razor splits clips in place; deleting a piece leaves the gap", "[session][tracks][cut]")
{
    ProjectModel model = twoTracks(); // one 48000-frame clip per track
    const TrackId bass = model.tracks[0].id, drums = model.tracks[1].id;
    const Clip whole = model.tracks[0].clips[0];
    constexpr std::int64_t fade = 240;

    // Split twice: three pieces playing exactly what the clip played, no fades.
    CHECK(splitClips(model, {bass}, 10000) == 1);
    CHECK(splitClips(model, {bass}, 30000) == 1);
    CHECK(splitClips(model, {bass}, 30000) == 0); // already a cut there
    CHECK(splitClips(model, {bass}, 0) == 0);     // the clip's edges are not inside it
    CHECK(splitClips(model, {bass}, 48000) == 0);
    REQUIRE(model.tracks[0].clips.size() == 3);
    const auto& c = model.tracks[0].clips;
    CHECK(c[0].id == whole.id);
    CHECK(c[1].id != c[2].id);
    std::int64_t at = 0;
    for (const Clip& piece : c) {
        CHECK(piece.media == whole.media);
        CHECK(piece.timelineStart == at);
        CHECK(piece.sourceStart == at);
        CHECK(piece.fadeIn == 0);
        CHECK(piece.fadeOut == 0);
        at += piece.length;
    }
    CHECK(at == 48000);
    CHECK(model.tracks[1].clips.size() == 1);

    // Delete the middle piece: the others stay put and fade at the gap.
    const ClipId middle = c[1].id;
    CHECK(deleteClips(model, {middle}, fade) == 1);
    REQUIRE(model.tracks[0].clips.size() == 2);
    CHECK(model.tracks[0].clips[0].timelineStart == 0);
    CHECK(model.tracks[0].clips[0].length == 10000);
    CHECK(model.tracks[0].clips[0].fadeOut == fade);
    CHECK(model.tracks[0].clips[0].fadeIn == 0);
    CHECK(model.tracks[0].clips[1].timelineStart == 30000);
    CHECK(model.tracks[0].clips[1].sourceStart == 30000);
    CHECK(model.tracks[0].clips[1].fadeIn == fade);
    CHECK(model.tracks[0].clips[1].fadeOut == 0);
    CHECK(deleteClips(model, {middle}, fade) == 0);

    // Every track at once, and pieces on two tracks deleted together.
    CHECK(splitClips(model, {bass, drums}, 20000) == 1); // only drums plays at 20000
    CHECK(splitClips(model, {bass, drums}, 40000) == 2);
    REQUIRE(model.tracks[1].clips.size() == 3);
    CHECK(deleteClips(model, {model.tracks[0].clips.back().id, model.tracks[1].clips.back().id}, fade) == 2);
    CHECK(model.tracks[0].clips.back().timelineStart + model.tracks[0].clips.back().length == 40000);
    CHECK(model.tracks[0].clips.back().fadeOut == fade);
    CHECK(model.tracks[1].clips.size() == 2);
    CHECK(model.tracks[1].clips[0].length == 20000); // not next to the deleted piece: no fade
    CHECK(model.tracks[1].clips[0].fadeOut == 0);
    CHECK(model.tracks[1].clips[1].fadeOut == fade);
}

TEST_CASE("Renaming and removing tracks", "[session][tracks]")
{
    ProjectModel model = twoTracks();
    const TrackId bass = model.tracks[0].id;

    CHECK(renameTrack(model, bass, "  Sub Bass \t"));
    CHECK(model.tracks[0].name == "Sub Bass");
    CHECK(model.tracks[0].clips[0].name == "Sub Bass"); // clips named after the track follow
    model.tracks[0].clips[0].name = "take 2";
    CHECK(renameTrack(model, bass, "Bass"));
    CHECK(model.tracks[0].clips[0].name == "take 2"); // other clip names are left alone
    CHECK_FALSE(renameTrack(model, bass, "Bass"));
    CHECK_FALSE(renameTrack(model, bass, "   "));
    CHECK_FALSE(renameTrack(model, TrackId("missing"), "x"));

    // Media shared by two tracks stays until its last clip goes.
    ProjectModel shared = model;
    shared.tracks[1].clips[0].media = shared.tracks[0].clips[0].media;
    std::erase_if(shared.media, [&](const MediaRef& m) { return m.id != shared.tracks[0].clips[0].media; });
    shared.analyses.push_back({AnalysisId::generate(), shared.media[0].id, "daw.transients", 1, "a.json", "now"});
    CHECK(removeTrack(shared, shared.tracks[0].id));
    CHECK(shared.media.size() == 1);
    CHECK(shared.analyses.size() == 1);
    CHECK(removeTrack(shared, shared.tracks[0].id));
    CHECK(shared.tracks.empty());
    CHECK(shared.media.empty());
    CHECK(shared.analyses.empty());
    CHECK_FALSE(removeTrack(shared, bass));
}
