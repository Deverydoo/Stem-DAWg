// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

#pragma once

#include <daw/project/ProjectModel.h>

namespace daw::test {

/// A project exercising every field of schema v1.
inline ProjectModel makeRichProject()
{
    ProjectModel model = makeEmptyProject("Rust Belt Liturgy");
    model.appVersion = "0.1.0";
    model.sampleRate = 44100.0;
    model.tempo = {133.5, 7, 8};
    model.tempo.beats = {0.25, 0.75, 1.1875, 1.625, 2.0625};
    model.tempo.downbeats = {1, 4};
    model.tempo.beatsSource = "Drums";
    model.masterGainDb = -1.5;
    model.master = {true, -0.5, 150.0, -10.0};
    model.master.eq = true;
    model.master.eqGainDb = {1.5, -2.0, 0.0, 2.5, -1.0};
    model.master.multiband = true;
    model.master.multibandThresholdDb = {-18.0, -21.0, -24.0};
    model.master.multibandRatio = {1.5, 2.0, 3.0};
    model.master.clipper = true;
    model.master.clipBelowCeilingDb = 1.5;
    model.master.tonalTarget = {"Techno refs", {"a.wav", "b.flac"}, std::vector<double>(28, -14.0), std::vector<double>(28, 2.0)};
    model.playhead = 123456789;

    MediaRef drums;
    drums.id = MediaId::generate();
    drums.name = "suno_drums";
    drums.path = "Media/Original/suno_drums.wav";
    drums.storage = MediaStorage::Copied;
    drums.sampleRate = 44100.0;
    drums.numChannels = 2;
    drums.numFrames = 9'000'000'000LL; // > 32-bit
    drums.sourceKey = 0xFEDCBA9876543210ull;

    MediaRef guitar = drums;
    guitar.id = MediaId::generate();
    guitar.name = "guitar ✓";
    guitar.path = "D:/Stems/Ünïcødé/guitar.flac";
    guitar.storage = MediaStorage::Referenced;
    guitar.sampleRate = 48000.0;
    guitar.numChannels = 1;
    guitar.numFrames = 480000;
    model.media = {drums, guitar};

    Track t1;
    t1.id = TrackId::generate();
    t1.name = "Drums (original)";
    t1.gainDb = -3.0;
    t1.pan = -0.35;
    t1.muted = true;
    t1.cleanup.dcRemoval = true;
    t1.cleanup.highPass = {true, 85.5, 48};
    t1.cleanup.expander = {true, -47.0, 3.0, 30.0, 220.0};
    t1.cleanup.hum = {true, 60.0, 3};
    t1.cleanup.transient = {true, 4.5, -3.0};
    t1.cleanup.resonance = {true, 4.0, 7.5};
    t1.cleanup.stereo = {true, true, 90.0, 80.0, true};
    t1.cleanup.deEsser = {true, 7000.0, 4.0, 9.0};
    t1.cleanup.denoise.enabled = true;
    t1.cleanup.denoise.reductionDb = 15.0;
    t1.cleanup.denoise.sensitivityDb = 2.5;
    t1.cleanup.denoise.profile = {44100.0, 16, 1.5, true, {-60.25f, -61.5f, -62.75f, -63.0f, -64.5f, -65.25f, -66.0f, -67.5f, -70.0f}};
    t1.clips.push_back(Clip{ClipId::generate(), "drums A", drums.id, 0, 0, 441000, 0.0});
    t1.clips.push_back(Clip{ClipId::generate(), "drums B", drums.id, 882000, 44100, 220500, -6.0, 220, 441});

    Track t2;
    t2.id = TrackId::generate();
    t2.name = "Guitar";
    t2.pan = 1.0;
    t2.soloed = true;
    t2.clips.push_back(Clip{ClipId::generate(), "gtr", guitar.id, 1000, 0, 441000, 1.25});
    model.tracks = {t1, t2};

    model.analyses.push_back(AnalysisRecord{AnalysisId::generate(), drums.id, "daw.transients", 1,
                                            "Analysis/" + drums.id.str() + "/daw.transients-v1.json", "2026-11-21T10:00:00.000Z"});
    return model;
}

} // namespace daw::test
