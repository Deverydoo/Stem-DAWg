// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

// Stem triage on a synthetic "Suno-like" stem set whose problems are known:
// a bass with a noise bed, a percussion stem that doubles the bass's low end,
// a synth, a residue stem that only repeats the synth very quietly, and an
// empty stem. The mix of them clips.

#include <daw/session/BleedTools.h>
#include <daw/session/ProjectOperations.h>
#include <daw/session/StemReport.h>

#include "TestSignals.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>

using namespace daw;
using namespace daw::test;
using Catch::Approx;

namespace {

constexpr double kRate = 48000.0;
constexpr double kSeconds = 12.0;

struct Fixture {
    ProjectModel model = makeEmptyProject("stems");
    MediaPool pool;

    std::size_t add(const std::string& name, const AudioAssetPtr& asset)
    {
        MediaRef ref{MediaId::generate(), name, name + ".wav", MediaStorage::Copied, asset->sampleRate, asset->numChannels(),
                     asset->numFrames(), 1};
        model.media.push_back(ref);
        addMediaAsNewTrack(model, ref, 0);
        model.tracks.back().name = name;
        LoadedMedia loaded;
        loaded.id = ref.id;
        loaded.original = asset;
        pool.put(loaded);
        return model.tracks.size() - 1;
    }
};

/// 50 Hz sine switched on for half of every second (a bass line), plus an
/// optional uniform noise bed.
std::shared_ptr<AudioAsset> gatedBass(float amplitude, float noise)
{
    const auto frames = static_cast<std::int64_t>(kSeconds * kRate);
    auto asset = AudioAsset::create(2, frames, kRate);
    const auto noiseBed = makeNoise(frames, kRate, 2, noise, 7);
    for (std::int64_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / kRate;
        const bool on = std::fmod(t, 1.0) < 0.5;
        const float tone = on ? amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * 50.0 * t)) : 0.0f;
        for (int c = 0; c < 2; ++c)
            asset->channels[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] =
                tone + noiseBed->channels[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
    }
    return asset;
}

/// A mono synth chord (440 + 660 + 1320 Hz).
std::shared_ptr<AudioAsset> synth(float amplitude)
{
    const auto frames = static_cast<std::int64_t>(kSeconds * kRate);
    auto asset = AudioAsset::create(1, frames, kRate);
    for (std::int64_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / kRate;
        asset->channels[0][static_cast<std::size_t>(i)] =
            amplitude * static_cast<float>((std::sin(2 * std::numbers::pi * 440 * t) + 0.6 * std::sin(2 * std::numbers::pi * 660 * t)
                                            + 0.3 * std::sin(2 * std::numbers::pi * 1320 * t)) / 1.9);
    }
    return asset;
}

const StemAdvice* findAdvice(const StemReport& report, const std::string& code, std::optional<std::size_t> track = {})
{
    for (const StemAdvice& a : report.advice)
        if (a.code == code && (!track || a.track == track))
            return &a;
    return nullptr;
}

} // namespace

TEST_CASE("Stem report measures each stem and finds the known problems", "[session][stems]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    const std::size_t bass = f.add("Bass", gatedBass(0.5f, 0.005f));   // bed: 0.005/sqrt(3) RMS = -50.8 dBFS
    const std::size_t perc = f.add("Percussion", gatedBass(0.3f, 0.0f)); // same low end, no bed
    const std::size_t lead = f.add("Synth", synth(0.7f));
    auto residueAsset = synth(0.02f);                                    // the synth again, 31 dB down
    const std::size_t residue = f.add("Other", residueAsset);
    const std::size_t empty = f.add("Empty", makeSilence(static_cast<std::int64_t>(kSeconds * kRate), kRate));

    double lastProgress = 0.0;
    StemReportOptions options;
    options.progress = [&](double p) { lastProgress = p; };
    const auto result = analyzeStems(f.model, f.pool, options);
    REQUIRE(result.ok());
    const StemReport& report = *result;
    CHECK(lastProgress == 1.0);
    REQUIRE(report.tracks.size() == 5);
    REQUIRE(report.pairs.size() == 10);

    // Levels.
    double shares = 0.0;
    for (const auto& t : report.tracks)
        shares += t.levelShare;
    CHECK(shares == Approx(1.0).margin(1e-9));
    CHECK(report.tracks[empty].silent);
    CHECK(report.tracks[empty].levelShare == 0.0);
    CHECK(report.tracks[lead].levelShare > report.tracks[residue].levelShare * 100.0);

    // Noise bed and activity of the bass.
    const auto& b = report.tracks[bass];
    REQUIRE(b.noiseFloorDbfs.has_value());
    CHECK(*b.noiseFloorDbfs == Approx(-50.8).margin(1.5));
    CHECK(b.activeFraction == Approx(0.5).margin(0.06));
    CHECK(b.lowEndShare > 0.9);
    CHECK(b.bandShare[static_cast<std::size_t>(StemBand::Sub)] > 0.9);
    // Percussion rests in exact digital silence, so it has no bed to report.
    CHECK_FALSE(report.tracks[perc].noiseFloorDbfs.has_value());
    CHECK(report.tracks[perc].silentFraction == Approx(0.5).margin(0.06));

    // Stereo.
    CHECK(report.tracks[lead].stereoCorrelation.value() == Approx(1.0).margin(1e-6));
    CHECK(report.tracks[lead].sideRatio == Approx(0.0).margin(1e-9));

    // Pairs.
    const auto* lowPair = report.pair(bass, perc);
    REQUIRE(lowPair != nullptr);
    CHECK(lowPair->correlation[static_cast<std::size_t>(PairBand::Low)] > 0.9);
    const auto* residuePair = report.pair(residue, lead);
    REQUIRE(residuePair != nullptr);
    CHECK(residuePair->correlation[static_cast<std::size_t>(PairBand::Full)] > 0.99);
    CHECK(std::abs(report.pair(bass, lead)->correlation[static_cast<std::size_t>(PairBand::Full)]) < 0.05);

    // Mix: 0.5 + 0.3 + 0.7 on top of each other clips.
    CHECK(report.mixOvers > 0);
    CHECK(report.mix.truePeakDbtp > 0.0);
    CHECK(report.mix.integratedLufs > -30.0);

    // Advice.
    REQUIRE_FALSE(report.advice.empty());
    CHECK(report.advice.front().code == "mix-clipping");
    CHECK(report.advice.front().severity == AdviceSeverity::Warning);
    CHECK(findAdvice(report, "mix-loudness") != nullptr);
    CHECK(findAdvice(report, "silent", empty) != nullptr);
    CHECK(findAdvice(report, "noise-bed", bass) != nullptr);
    CHECK(findAdvice(report, "noise-bed", perc) == nullptr);
    const auto* shared = findAdvice(report, "shared-low-end");
    REQUIRE(shared != nullptr);
    CHECK(shared->track == perc);       // the stem to high-pass
    CHECK(shared->otherTrack == bass);  // the owner of the low end
    // The residue repeats the synth 31 dB down: junk, to mute (and no residue note on top).
    const auto* leftovers = findAdvice(report, "junk", residue);
    REQUIRE(leftovers != nullptr);
    CHECK(leftovers->otherTrack == lead);
    CHECK(leftovers->mute);
    CHECK(findAdvice(report, "residue", residue) == nullptr);
    CHECK(findAdvice(report, "mono", lead) != nullptr);
    for (std::size_t i = 1; i < report.advice.size(); ++i)
        CHECK(report.advice[i - 1].severity <= report.advice[i].severity);

    const auto json = toJson(report);
    CHECK(json["format"] == "stem-dawg-stem-report");
    CHECK(json["tracks"].size() == 5);
    CHECK(json["advice"].size() == report.advice.size());
    CHECK(json["tracks"][empty]["noiseFloorDbfs"].is_null());
}

TEST_CASE("Stem report advice carries clean-up fixes; applied, the problems leave the report", "[session][stems][cleanup]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    const std::size_t bass = f.add("Bass", gatedBass(0.5f, 0.005f));
    const std::size_t perc = f.add("Percussion", gatedBass(0.3f, 0.0f));
    f.add("Synth", synth(0.7f));

    auto result = analyzeStems(f.model, f.pool);
    REQUIRE(result.ok());
    const StemReport before = *result;

    const auto* bed = findAdvice(before, "noise-bed", bass);
    REQUIRE(bed != nullptr);
    REQUIRE(bed->fixes.size() == 1);
    const CleanupFix& expand = bed->fixes[0];
    CHECK(expand.track == bass);
    REQUIRE(expand.expander.has_value());
    CHECK(expand.expander->enabled);
    CHECK(expand.expander->thresholdDb == std::round(*before.tracks[bass].noiseFloorDbfs + 10.0));
    CHECK(expand.expander->ratio == Approx(3.4)); // 24 dB range over the 10 dB margin
    CHECK_FALSE(expand.highPass.has_value());

    const auto* shared = findAdvice(before, "shared-low-end");
    REQUIRE(shared != nullptr);
    REQUIRE(shared->fixes.size() == 1);
    CHECK(shared->fixes[0].track == perc);
    REQUIRE(shared->fixes[0].highPass.has_value());
    CHECK(shared->fixes[0].highPass->frequencyHz == kLowEndHz);

    CHECK(findAdvice(before, "mix-clipping")->fixes.empty());
    const auto json = toJson(before);
    bool listed = false;
    for (const auto& a : json["advice"])
        if (a["code"] == "noise-bed")
            listed = a["fixes"][0]["expander"]["thresholdDb"] == expand.expander->thresholdDb && !a["fixes"][0].contains("highPass");
    CHECK(listed);

    // Applying every fix changes the two tracks (a bypassed chain is switched back on).
    f.model.tracks[bass].cleanup.bypassed = true;
    const auto fixes = allCleanupFixes(before);
    CHECK(applyCleanupFixes(f.model, before, fixes) == 2);
    CHECK(f.model.tracks[bass].cleanup.active());
    CHECK(f.model.tracks[bass].cleanup.expander.thresholdDb == expand.expander->thresholdDb);
    CHECK(f.model.tracks[perc].cleanup.highPass.enabled);
    CHECK(f.model.tracks[2].cleanup == TrackCleanup{});
    CHECK(applyCleanupFixes(f.model, before, fixes) == 0); // already applied
    CHECK(describeCleanup(f.model.tracks[perc].cleanup) == "HP 120 Hz 24 dB/oct");

    // Measured again (after the chains), the bed is gone and the low end is no longer doubled.
    result = analyzeStems(f.model, f.pool);
    REQUIRE(result.ok());
    const StemReport& after = *result;
    CHECK(after.tracks[bass].cleanup == f.model.tracks[bass].cleanup);
    CHECK(findAdvice(after, "noise-bed", bass) == nullptr);
    CHECK(findAdvice(after, "shared-low-end") == nullptr);
    CHECK(after.tracks[perc].levelShare < before.tracks[perc].levelShare / 50.0); // 50 Hz under a 120 Hz high-pass
    if (after.tracks[bass].noiseFloorDbfs)
        CHECK(*after.tracks[bass].noiseFloorDbfs < *before.tracks[bass].noiseFloorDbfs - 18.0);
    CHECK(after.tracks[bass].loudness.integratedLufs == Approx(before.tracks[bass].loudness.integratedLufs).margin(0.5));
    CHECK(after.tracks[bass].activeFraction == Approx(before.tracks[bass].activeFraction).margin(0.03)); // cleaning does not make it "play more"
}

TEST_CASE("Stem report covers muted stems; the mix follows mute, fader and master", "[session][stems]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    const std::size_t a = f.add("A", synth(0.3f));
    f.add("B", gatedBass(0.3f, 0.0f));
    const auto full = analyzeStems(f.model, f.pool);
    REQUIRE(full.ok());
    CHECK(findAdvice(*full, "mix-clipping") == nullptr);

    f.model.tracks[a].muted = true;
    const auto muted = analyzeStems(f.model, f.pool);
    REQUIRE(muted.ok());
    CHECK(muted->tracks[a].muted);
    CHECK(muted->tracks[a].loudness.integratedLufs == Approx(full->tracks[a].loudness.integratedLufs).margin(1e-9));
    CHECK(muted->mix.integratedLufs < full->mix.integratedLufs - 0.5);

    f.model.tracks[a].muted = false;
    f.model.tracks[a].gainDb = -6.0;
    const auto faded = analyzeStems(f.model, f.pool);
    REQUIRE(faded.ok());
    CHECK(faded->tracks[a].loudness.integratedLufs == Approx(full->tracks[a].loudness.integratedLufs - 6.0).margin(0.05));

    f.model.tracks[a].gainDb = 0.0;
    f.model.masterGainDb = -10.0;
    const auto quieter = analyzeStems(f.model, f.pool);
    REQUIRE(quieter.ok());
    CHECK(quieter->mix.integratedLufs == Approx(full->mix.integratedLufs - 10.0).margin(0.05));
    CHECK(quieter->tracks[a].loudness.integratedLufs == Approx(full->tracks[a].loudness.integratedLufs).margin(1e-9));
}

TEST_CASE("Stem report refuses empty projects and honours cancellation", "[session][stems]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    CHECK_FALSE(analyzeStems(f.model, f.pool).ok());

    f.add("A", synth(0.3f));
    CancellationSource cancel;
    cancel.cancel();
    const auto result = analyzeStems(f.model, f.pool, {}, cancel.token());
    REQUIRE_FALSE(result.ok());
    CHECK(result.error().code == ErrorCode::Cancelled);
}

TEST_CASE("Stem report finds junk stems by their song value and mutes them", "[session][stems][junk]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    const std::size_t lead = f.add("Synth", synth(0.5f));
    const std::size_t bass = f.add("Bass", gatedBass(0.5f, 0.0f));
    // Woodwinds: the synth leaking in, 34 dB down, for the first 3 s only.
    auto leak = synth(0.01f);
    std::fill(leak->channels[0].begin() + static_cast<std::ptrdiff_t>(3.0 * kRate), leak->channels[0].end(), 0.0f);
    const std::size_t woodwinds = f.add("Woodwinds", leak);
    // Strings: a part of its own, quiet but alone in its range (2.5 kHz, half the time).
    const auto frames = static_cast<std::int64_t>(kSeconds * kRate);
    auto own = AudioAsset::create(1, frames, kRate);
    for (std::int64_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / kRate;
        own->channels[0][static_cast<std::size_t>(i)] =
            std::fmod(t, 2.0) < 1.0 ? 0.05f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 2500.0 * t)) : 0.0f;
    }
    const std::size_t strings = f.add("Strings", own);

    const auto result = analyzeStems(f.model, f.pool);
    REQUIRE(result.ok());
    const StemReport& report = *result;
    const auto& w = report.tracks[woodwinds];
    REQUIRE(w.songValueDb.has_value());
    CHECK(*w.songValueDb < 0.2); // 20 log10(1.02) = 0.17 dB in the synth's bands
    CHECK(w.playingFraction == Approx(0.25).margin(0.03));
    REQUIRE(w.resembles.has_value());
    CHECK(*w.resembles == lead);
    CHECK(w.resemblance > 0.99);
    CHECK(w.resemblanceOverlap == Approx(1.0));
    CHECK(*report.tracks[lead].songValueDb > 1.0);
    CHECK(*report.tracks[bass].songValueDb > 1.0);
    CHECK(*report.tracks[strings].songValueDb > kJunkValueDb);
    CHECK(report.tracks[strings].playingFraction == Approx(0.5).margin(0.05)); // 85 ms frames straddle the edges

    const auto* junk = findAdvice(report, "junk", woodwinds);
    REQUIRE(junk != nullptr);
    CHECK(junk->severity == AdviceSeverity::Suggestion);
    CHECK(junk->mute);
    CHECK(junk->otherTrack == lead);
    CHECK(findAdvice(report, "junk", strings) == nullptr);
    CHECK(findAdvice(report, "junk", lead) == nullptr);
    // Junk gets no other advice (no bleed note with the synth it leaks from).
    for (const StemAdvice& a : report.advice)
        if (a.code != "junk")
            CHECK((a.track != woodwinds && a.otherTrack != woodwinds));
    CHECK(junkTracks(report) == std::vector<std::size_t>{woodwinds});
    const auto json = toJson(report);
    CHECK(json["tracks"][woodwinds]["songValueDb"].get<double>() == Approx(*w.songValueDb));
    CHECK(json["tracks"][woodwinds]["resembles"] == lead);
    bool listed = false;
    for (const auto& a : json["advice"])
        listed = listed || (a["code"] == "junk" && a.value("mute", false));
    CHECK(listed);

    // Muting: once, then nothing left to do; measured again it is reported as muted, without a mute action.
    CHECK(muteTracks(f.model, report, junkTracks(report)) == 1);
    CHECK(f.model.tracks[woodwinds].muted);
    CHECK(muteTracks(f.model, report, junkTracks(report)) == 0);
    const auto again = analyzeStems(f.model, f.pool);
    REQUIRE(again.ok());
    const auto* muted = findAdvice(*again, "junk", woodwinds);
    REQUIRE(muted != nullptr);
    CHECK(muted->severity == AdviceSeverity::Info);
    CHECK_FALSE(muted->mute);
    CHECK(junkTracks(*again).empty());
    CHECK(junkStems(*again) == std::vector<std::size_t>{woodwinds}); // still junk, muted or not
    CHECK(*again->tracks[woodwinds].songValueDb == Approx(*w.songValueDb).margin(1e-6)); // mute does not change the value
}

TEST_CASE("Clean Up Kept Stems mutes the junk and fixes only the stems still playing", "[session][stems][junk]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    const std::size_t kept = f.add("Bass", gatedBass(0.5f, 0.0f));
    const std::size_t userMuted = f.add("Guitar", gatedBass(0.5f, 0.0f));
    const std::size_t junk = f.add("Woodwinds", gatedBass(0.01f, 0.0f));
    f.model.tracks[userMuted].muted = true;
    StemReport report;
    for (const Track& t : f.model.tracks) {
        TrackStemReport r;
        r.track = t.id;
        r.name = t.name;
        report.tracks.push_back(r);
    }
    ExpanderSettings expander;
    expander.enabled = true;
    expander.thresholdDb = -40.0;
    StemAdvice bed;
    bed.code = "noise-bed";
    bed.track = kept;
    bed.fixes = {{.track = kept, .expander = expander}, {.track = userMuted, .expander = expander}};
    StemAdvice leak;
    leak.code = "junk";
    leak.track = junk;
    leak.mute = true;
    report.advice = {bed, leak};

    const auto done = cleanUpKeptStems(f.model, report);
    CHECK(done.muted == 1);
    CHECK(done.fixed == 1);
    CHECK(f.model.tracks[junk].muted);
    CHECK(f.model.tracks[kept].cleanup.expander.enabled);
    CHECK_FALSE(f.model.tracks[userMuted].cleanup.expander.enabled); // muted by the user: left alone
    // Bleed suppression: every stem is a reference, only the kept one a target.
    CHECK(bleedTracks(f.model).size() == 3);
    CHECK(unmutedBleedTracks(f.model) == std::vector<TrackId>{f.model.tracks[kept].id});
    const auto again = cleanUpKeptStems(f.model, report);
    CHECK(again.muted == 0);
    CHECK(again.fixed == 0);

    // Removing the junk: the track and its media leave the model; once gone, nothing more to remove.
    CHECK(junkStems(report) == std::vector<std::size_t>{junk});
    const MediaId junkMedia = f.model.tracks[junk].clips.front().media;
    const TrackId keptId = f.model.tracks[kept].id;
    CHECK(removeTracks(f.model, report, junkStems(report)) == 1);
    REQUIRE(f.model.tracks.size() == 2);
    CHECK(f.model.findTrack(keptId) != nullptr);
    CHECK(f.model.findMedia(junkMedia) == nullptr);
    CHECK(removeTracks(f.model, report, junkStems(report)) == 0);
}

/// A sung vowel (harmonics of 220 Hz up to 4 kHz) with breathy air 30 dB
/// under it, and every second a 150 ms "s": loud air above ~6 kHz.
std::shared_ptr<AudioAsset> sibilantVoice(bool sibilants)
{
    const auto frames = static_cast<std::int64_t>(kSeconds * kRate);
    auto asset = AudioAsset::create(2, frames, kRate);
    std::mt19937 rng(11);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    double p1 = 0.0, p2 = 0.0;
    for (std::int64_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / kRate;
        double vowel = 0.0;
        for (int k = 1; 220.0 * k < 4000.0; ++k)
            vowel += 0.1 / k * std::sin(2.0 * std::numbers::pi * 220.0 * k * t);
        const double n = noise(rng);
        const double d1 = n - p1;
        p1 = n;
        const double air = d1 - p2; // two first differences: mostly high band
        p2 = d1;
        const bool s = sibilants && std::fmod(t, 1.0) >= 0.5 && std::fmod(t, 1.0) < 0.65;
        const double sample = vowel + air * 0.025 * (s ? 1.0 : 0.03);
        for (int c = 0; c < 2; ++c)
            asset->channels[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] = static_cast<float>(sample);
    }
    return asset;
}

TEST_CASE("Advice rules: a voice with sharp s sounds gets the de-esser", "[session][stems][deesser]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    const std::size_t lead = f.add("Lead Vocals", sibilantVoice(true));
    const std::size_t smooth = f.add("Backing Vocals", sibilantVoice(false));
    const std::size_t guitar = f.add("Guitar", sibilantVoice(true)); // same sound, not a voice
    auto report = analyzeStems(f.model, f.pool);
    REQUIRE(report.ok());
    CHECK(report->tracks[lead].sibilanceDb >= 12.0);
    CHECK(report->tracks[smooth].sibilanceDb < 6.0);
    const auto sibilance = [&](const StemReport& r, std::size_t track) {
        return std::find_if(r.advice.begin(), r.advice.end(),
                            [&](const StemAdvice& a) { return a.code == "sibilance" && a.track == track; });
    };
    const auto it = sibilance(*report, lead);
    REQUIRE(it != report->advice.end());
    REQUIRE(it->fixes.size() == 1);
    REQUIRE(it->fixes[0].deEsser);
    CHECK(it->fixes[0].deEsser->enabled);
    CHECK(sibilance(*report, smooth) == report->advice.end());
    CHECK(sibilance(*report, guitar) == report->advice.end());

    // Applied, the s sounds come down and the advice goes away.
    CHECK(applyCleanupFixes(f.model, *report, it->fixes) == 1);
    CHECK(f.model.tracks[lead].cleanup.deEsser.enabled);
    auto again = analyzeStems(f.model, f.pool);
    REQUIRE(again.ok());
    CHECK(again->tracks[lead].sibilanceDb < report->tracks[lead].sibilanceDb - 4.0);
    CHECK(sibilance(*again, lead) == again->advice.end());
}

TEST_CASE("Clean Up Kept Stems leaves the low end to bleed suppression when it follows", "[session][stems][cleanup]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    const std::size_t bass = f.add("Bass", gatedBass(0.5f, 0.0f));
    const std::size_t synthTrack = f.add("Synth", gatedBass(0.3f, 0.0f));
    const std::size_t guitar = f.add("Guitar", synth(0.1f));
    StemReport report;
    for (const Track& t : f.model.tracks) {
        TrackStemReport r;
        r.track = t.id;
        r.name = t.name;
        report.tracks.push_back(r);
    }
    HighPassSettings hp;
    hp.enabled = true;
    hp.frequencyHz = 120.0;
    ExpanderSettings expander;
    expander.enabled = true;
    expander.thresholdDb = -40.0;
    StemAdvice shared{.severity = AdviceSeverity::Suggestion, .code = "shared-low-end", .track = synthTrack};
    shared.fixes = {{.track = synthTrack, .highPass = hp}};
    StemAdvice bursts{.severity = AdviceSeverity::Suggestion, .code = "low-end-bursts", .track = guitar};
    bursts.fixes = {{.track = guitar, .highPass = hp}};
    StemAdvice bed{.severity = AdviceSeverity::Suggestion, .code = "noise-bed", .track = bass};
    bed.fixes = {{.track = bass, .expander = expander}};
    report.advice = {shared, bursts, bed};

    ProjectModel withBleed = f.model;
    CHECK(cleanUpKeptStems(withBleed, report, true).fixed == 1);
    CHECK(withBleed.tracks[bass].cleanup.expander.enabled);
    CHECK_FALSE(withBleed.tracks[synthTrack].cleanup.highPass.enabled);
    CHECK_FALSE(withBleed.tracks[guitar].cleanup.highPass.enabled);
    // Without bleed suppression the high-passes are the only fix for the low end.
    CHECK(cleanUpKeptStems(f.model, report).fixed == 3);
    CHECK(f.model.tracks[synthTrack].cleanup.highPass.enabled);
    CHECK(f.model.tracks[guitar].cleanup.highPass.enabled);
}

TEST_CASE("Advice rules: a stem that is part of another stem's part", "[session][stems][junk]")
{
    StemReport report;
    report.mix.integratedLufs = -14.0;
    report.mix.truePeakDbtp = -3.0;
    auto stem = [](const char* name, double value, std::optional<std::size_t> like, double resemblance, double overlap) {
        TrackStemReport t;
        t.name = name;
        t.loudness.integratedLufs = -20.0;
        t.levelShare = 0.2;
        t.songValueDb = value;
        t.playingFraction = 0.6;
        t.resembles = like;
        t.resemblance = resemblance;
        t.resemblanceOverlap = overlap;
        return t;
    };
    report.tracks = {stem("Synth", 1.6, 1, 0.77, 0.76), stem("Keyboard", 0.9, 0, 0.77, 1.0),
                     stem("Lead Vocals", 3.0, 3, 0.86, 0.5), stem("Backing Vocals", 1.5, 2, 0.86, 1.0),
                     stem("Brass", 0.6, 0, 0.70, 1.0)};
    for (std::size_t a = 0; a < report.tracks.size(); ++a)
        for (std::size_t b = a + 1; b < report.tracks.size(); ++b)
            report.pairs.push_back({a, b, {}});
    report.advice = adviseStems(report);
    const auto* part = findAdvice(report, "part-of", 1);
    REQUIRE(part != nullptr);
    CHECK(part->otherTrack == 0u);
    CHECK(part->severity == AdviceSeverity::Info);
    CHECK_FALSE(part->mute);
    CHECK(findAdvice(report, "part-of", 0) == nullptr); // plays on its own too
    CHECK(findAdvice(report, "part-of", 3) == nullptr); // adds 1.5 dB: more than a split part
    CHECK(findAdvice(report, "part-of", 4) == nullptr); // not alike enough
    CHECK(findAdvice(report, "junk") == nullptr);
    CHECK(junkTracks(report).empty());

    report.tracks[1].songValueDb = 0.3;
    report.advice = adviseStems(report);
    CHECK(findAdvice(report, "part-of", 1) == nullptr);
    REQUIRE(findAdvice(report, "junk", 1) != nullptr);
    CHECK(findAdvice(report, "junk", 1)->otherTrack == std::nullopt); // 0.77 is too unlike to name a leak
}

TEST_CASE("Advice rules: a small low-end stem and Suno's Other stem", "[session][stems]")
{
    StemReport report;
    report.mix.integratedLufs = -14.0;
    report.mix.truePeakDbtp = -1.5;
    auto stem = [](const char* name, double lufs, double share, double lowEnd, double centroid) {
        TrackStemReport t;
        t.name = name;
        t.loudness.integratedLufs = lufs;
        t.levelShare = share;
        t.lowEndShare = lowEnd;
        t.centroidHz = centroid;
        return t;
    };
    report.tracks = {stem("Drums", -18.0, 0.60, 0.70, 900.0), stem("Percussion", -30.0, 0.02, 0.75, 1000.0),
                     stem("Other", -27.0, 0.03, 0.05, 2100.0), stem("Brother Synth", -20.0, 0.35, 0.10, 800.0)};
    for (std::size_t a = 0; a < report.tracks.size(); ++a)
        for (std::size_t b = a + 1; b < report.tracks.size(); ++b)
            report.pairs.push_back({a, b, {}});

    const auto advice = adviseStems(report);
    report.advice = advice;
    CHECK(findAdvice(report, "mix-clipping") == nullptr);
    CHECK(findAdvice(report, "mix-ceiling") == nullptr);
    const auto* extra = findAdvice(report, "extra-low-end", 1);
    REQUIRE(extra != nullptr);
    CHECK(extra->otherTrack == 0u);
    CHECK(findAdvice(report, "extra-low-end", 0) == nullptr);
    CHECK(findAdvice(report, "other-stem", 2) != nullptr);
    CHECK(findAdvice(report, "other-stem", 3) == nullptr); // "Brother" is not "Other"

    report.mix.truePeakDbtp = -0.4;
    report.advice = adviseStems(report);
    REQUIRE(findAdvice(report, "mix-ceiling") != nullptr);
    CHECK(findAdvice(report, "mix-ceiling")->severity == AdviceSeverity::Suggestion);
}

TEST_CASE("Advice rules: no expander on a stem's own quiet playing; leaked bass bursts get a high-pass",
          "[session][stems][cleanup]")
{
    StemReport report;
    report.mix.integratedLufs = -14.0;
    report.mix.truePeakDbtp = -3.0;
    auto stem = [](const char* name, double share, double lowEnd, double bursts) {
        TrackStemReport t;
        t.name = name;
        t.loudness.integratedLufs = -20.0;
        t.levelShare = share;
        t.lowEndShare = lowEnd;
        t.lowBurstFraction = bursts;
        t.activeFraction = 0.7;
        return t;
    };
    report.tracks = {stem("Bass", 0.3, 0.8, 0.8), stem("Guitar", 0.2, 0.02, 0.01), stem("Vocals", 0.2, 0.003, 0.001),
                     stem("Synth", 0.2, 0.2, 0.1)};
    report.tracks[3].noiseFloorDbfs = -44.0;
    report.tracks[3].bedEdgeFraction = 0.55; // half its music sits around the threshold
    for (std::size_t a = 0; a < report.tracks.size(); ++a)
        for (std::size_t b = a + 1; b < report.tracks.size(); ++b)
            report.pairs.push_back({a, b, {}});
    report.advice = adviseStems(report);

    CHECK(findAdvice(report, "noise-bed", 3) == nullptr);
    const auto* bursts = findAdvice(report, "low-end-bursts", 1);
    REQUIRE(bursts != nullptr);
    CHECK(bursts->otherTrack == 0u);
    REQUIRE(bursts->fixes.size() == 1);
    CHECK(bursts->fixes[0].highPass->enabled);
    CHECK(bursts->fixes[0].highPass->frequencyHz == 100.0);
    const HighPassSettings cut = bursts->fixes[0].highPass.value();
    CHECK(findAdvice(report, "low-end-bursts", 2) == nullptr); // vocals: no bursts
    CHECK(findAdvice(report, "low-end-bursts", 3) == nullptr); // a low-end part itself
    CHECK(findAdvice(report, "low-end-bursts", 0) == nullptr);

    // A bed well under the music: the expander is suggested.
    report.tracks[3].bedEdgeFraction = 0.1;
    report.advice = adviseStems(report);
    CHECK(findAdvice(report, "noise-bed", 3) != nullptr);
    // Once high-passed, the bursts are gone from the advice.
    report.tracks[1].cleanup.highPass = cut;
    report.advice = adviseStems(report);
    CHECK(findAdvice(report, "low-end-bursts", 1) == nullptr);
}

TEST_CASE("Stem report measures low-end bursts and where the music sits against the expander line", "[session][stems]")
{
    Fixture f;
    f.add("Bass", gatedBass(0.4f, 0.0f));
    // A synth chord with a 50 Hz burst for 200 ms of every 2 s (leaked bass).
    auto guitar = synth(0.1f);
    for (std::int64_t i = 0; i < guitar->numFrames(); ++i) {
        const double t = static_cast<double>(i) / kRate;
        if (std::fmod(t, 2.0) < 0.2)
            guitar->channels[0][static_cast<std::size_t>(i)] += 0.2f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 50.0 * t));
    }
    const std::size_t g = f.add("Guitar", guitar);
    const std::size_t s = f.add("Synth", synth(0.1f));
    const auto report = analyzeStems(f.model, f.pool);
    REQUIRE(report.ok());
    CHECK(report->tracks[g].lowBurstFraction == Approx(0.1).margin(0.03));
    CHECK(report->tracks[s].lowBurstFraction == 0.0);
    CHECK(report->tracks[g].lowEndShare < 0.9);
}

namespace {

/// Noise hits every 250 ms that rise linearly over `riseMs` and decay with a
/// 60 ms time constant, over a bed 60 dB down.
std::shared_ptr<AudioAsset> hits(double riseMs, unsigned seed)
{
    const auto frames = static_cast<std::int64_t>(kSeconds * kRate);
    auto asset = AudioAsset::create(2, frames, kRate);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
    const double rise = riseMs * 0.001 * kRate;
    const auto spacing = static_cast<std::int64_t>(0.25 * kRate);
    for (std::int64_t i = 0; i < frames; ++i) {
        const auto t = static_cast<double>(i % spacing);
        const double envelope = 0.5 * (t < rise ? t / rise : std::exp(-(t - rise) / (0.06 * kRate)));
        for (auto& channel : asset->channels)
            channel[static_cast<std::size_t>(i)] = static_cast<float>(envelope + 0.0005) * noise(rng);
    }
    return asset;
}

} // namespace

TEST_CASE("Stem report measures attack times and suggests the transient shaper for soft drums", "[session][stems][transient]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    const std::size_t drums = f.add("Drums", hits(5.0, 1));
    const std::size_t hats = f.add("Hi Hats", hits(0.0, 2));
    const std::size_t vocal = f.add("Lead Vocals", hits(5.0, 3));

    const auto result = analyzeStems(f.model, f.pool);
    REQUIRE(result.ok());
    const StemReport& before = *result;
    // A 5 ms linear rise measures about 4 ms from 10 % to 90 %; an instant one under 1 ms.
    REQUIRE(before.tracks[drums].attackMs.has_value());
    CHECK(*before.tracks[drums].attackMs > 3.0);
    CHECK(*before.tracks[drums].attackMs < 5.0);
    REQUIRE(before.tracks[hats].attackMs.has_value());
    CHECK(*before.tracks[hats].attackMs < 1.0);
    CHECK(before.tracks[drums].hitsPerMinute == Approx(240.0).margin(12.0));

    // Only the soft drum stem gets the advice: the hats are sharp already, and
    // a vocal's slow consonants are not drums.
    const StemAdvice* soft = findAdvice(before, "soft-attacks", drums);
    REQUIRE(soft != nullptr);
    REQUIRE(soft->fixes.size() == 1);
    REQUIRE(soft->fixes[0].transient.has_value());
    CHECK(soft->fixes[0].transient->enabled);
    CHECK(soft->fixes[0].transient->attackDb > 0.0);
    CHECK(findAdvice(before, "soft-attacks", hats) == nullptr);
    CHECK(findAdvice(before, "soft-attacks", vocal) == nullptr);
    CHECK(describeCleanup(soft->fixes[0].applyTo({})).find("transients") != std::string::npos);

    // Applied, the hits rise faster and the advice is gone. Their level never
    // passes the top they head for; single samples of a noise hit may poke
    // out by about a dB (0.1 dB on a real drum stem).
    CHECK(applyCleanupFixes(f.model, before, soft->fixes) == 1);
    const auto after = analyzeStems(f.model, f.pool);
    REQUIRE(after.ok());
    REQUIRE(after->tracks[drums].attackMs.has_value());
    CHECK(*after->tracks[drums].attackMs < 0.75 * *before.tracks[drums].attackMs);
    CHECK(after->tracks[drums].loudness.samplePeakDbfs < before.tracks[drums].loudness.samplePeakDbfs + 1.5);
    CHECK(findAdvice(*after, "soft-attacks", drums) == nullptr);
}

namespace {

/// Gaussian noise (independent channels) with a steady sine standing `toneDb`
/// above it in one bin of 2048-point square-root-Hann frames, plus an
/// optional low sine (a bass note that dominates the stem's level).
std::shared_ptr<AudioAsset> noiseWithTone(double rms, double toneHz, double toneDb, unsigned seed, double lowAmplitude = 0.0)
{
    const auto frames = static_cast<std::int64_t>(kSeconds * kRate);
    auto asset = AudioAsset::create(2, frames, kRate);
    std::mt19937 rng(seed);
    std::normal_distribution<float> noise(0.0f, static_cast<float>(rms));
    const double n = 2048.0;
    const double tone = toneDb > -90.0 ? rms * std::sqrt(std::pow(10.0, toneDb / 10.0) * std::numbers::pi * std::numbers::pi / (2.0 * n)) : 0.0;
    for (std::int64_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / kRate;
        const double common = tone * std::sin(2.0 * std::numbers::pi * toneHz * t) + lowAmplitude * std::sin(2.0 * std::numbers::pi * 100.0 * t);
        for (auto& channel : asset->channels)
            channel[static_cast<std::size_t>(i)] = static_cast<float>(common) + noise(rng);
    }
    return asset;
}

} // namespace

TEST_CASE("Stem report finds resonances and generator tones and suggests harshness and shimmer control",
          "[session][stems][resonance]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    const std::size_t pad = f.add("Pad", noiseWithTone(0.05, 3700.0, 14.0, 1));
    const std::size_t hats = f.add("Hats", noiseWithTone(0.05, 16000.0, 14.0, 2));
    const std::size_t plain = f.add("Noise", noiseWithTone(0.05, 3700.0, -99.0, 3));
    // The same kind of peak in a stem that is almost all bass: it adds about
    // 1 % of the mix's energy around 3.7 kHz, where the others mask it.
    const std::size_t bass = f.add("Bass", noiseWithTone(0.005, 3700.0, 14.0, 4, 0.3));

    const auto result = analyzeStems(f.model, f.pool);
    REQUIRE(result.ok());
    const StemReport& before = *result;
    const ResonanceFinding& found = before.tracks[pad].harshness;
    CHECK(found.hz == Approx(3700.0).margin(30.0));
    CHECK(found.excessDb > 10.0);
    CHECK(found.ringingFraction > 0.8);
    CHECK(found.cutDb > 4.0);
    CHECK(before.tracks[hats].shimmer.hz == Approx(16000.0).margin(30.0));
    CHECK(before.tracks[plain].harshness.cutDb < 0.5);
    CHECK(before.tracks[plain].shimmer.cutDb < 0.5);

    const StemAdvice* harsh = findAdvice(before, "harsh-resonance", pad);
    REQUIRE(harsh != nullptr);
    CHECK(harsh->message.find("3.7 kHz") != std::string::npos);
    REQUIRE(harsh->fixes.size() == 1);
    REQUIRE(harsh->fixes[0].resonance.has_value());
    CHECK(harsh->fixes[0].resonance->harshDb == kResonanceProbeDb);
    CHECK(harsh->fixes[0].resonance->shimmerDb == 0.0);
    const StemAdvice* shimmer = findAdvice(before, "shimmer-tones", hats);
    REQUIRE(shimmer != nullptr);
    CHECK(shimmer->message.find("16.0 kHz") != std::string::npos);
    CHECK(findAdvice(before, "harsh-resonance", hats) == nullptr);
    CHECK(findAdvice(before, "harsh-resonance", plain) == nullptr);
    CHECK(findAdvice(before, "shimmer-tones", plain) == nullptr);
    CHECK(before.tracks[bass].harshness.cutDb > 4.0); // measured...
    CHECK(findAdvice(before, "harsh-resonance", bass) == nullptr); // ...but masked in the mix

    // Both fixes on one track merge instead of replacing each other.
    CleanupFix shimmerOnPad = shimmer->fixes[0];
    shimmerOnPad.track = pad;
    const TrackCleanup both = shimmerOnPad.applyTo(harsh->fixes[0].applyTo({}));
    CHECK(both.resonance.enabled);
    CHECK(both.resonance.harshDb == kResonanceProbeDb);
    CHECK(both.resonance.shimmerDb == kResonanceProbeDb);
    CHECK(describeCleanup(both) == "harshness 6 dB, shimmer 6 dB");

    const auto json = toJson(before);
    CHECK(json["tracks"][pad]["harshness"]["hz"].get<double>() == Approx(3700.0).margin(30.0));
    CHECK(json["tracks"][plain]["harshness"].is_object());
    bool listed = false;
    for (const auto& item : json["advice"])
        if (item["code"] == "harsh-resonance")
            listed = item["fixes"][0]["resonance"]["harshDb"] == kResonanceProbeDb;
    CHECK(listed);

    // Applied, the peaks come down by the depth and the advice is gone.
    CHECK(applyCleanupFixes(f.model, before, {harsh->fixes[0], shimmer->fixes[0]}) == 2);
    const auto after = analyzeStems(f.model, f.pool);
    REQUIRE(after.ok());
    CHECK(after->tracks[pad].harshness.excessDb < found.excessDb - 4.0);
    CHECK(after->tracks[hats].shimmer.excessDb < before.tracks[hats].shimmer.excessDb - 4.0);
    CHECK(findAdvice(*after, "harsh-resonance", pad) == nullptr);
    CHECK(findAdvice(*after, "shimmer-tones", hats) == nullptr);
}

namespace {

/// Steady partials with random phases between lowHz and highHz; the right
/// channel carries them turned by `degrees`. With `noise`, the channels are
/// independent Gaussian noise instead.
std::shared_ptr<AudioAsset> stereoPartials(double lowHz, double highHz, double degrees, double amplitude, unsigned seed,
                                           bool noise = false)
{
    const auto frames = static_cast<std::int64_t>(kSeconds * kRate);
    auto asset = AudioAsset::create(2, frames, kRate);
    std::mt19937 rng(seed);
    if (noise) {
        std::normal_distribution<float> n(0.0f, static_cast<float>(amplitude));
        for (auto& channel : asset->channels)
            for (float& v : channel)
                v = n(rng);
        return asset;
    }
    std::uniform_real_distribution<double> phase(0.0, 2.0 * std::numbers::pi);
    const int count = highHz > 2.0 * lowHz ? 48 : 1;
    for (int p = 0; p < count; ++p) {
        const double hz = count == 1 ? lowHz : lowHz * std::pow(highHz / lowHz, (p + 0.5) / count);
        const double a = amplitude / std::sqrt(static_cast<double>(count));
        std::complex<double> left = std::polar(a, phase(rng));
        std::complex<double> right = left * std::polar(1.0, -degrees * std::numbers::pi / 180.0);
        const std::complex<double> step = std::polar(1.0, 2.0 * std::numbers::pi * hz / kRate);
        for (std::int64_t i = 0; i < frames; ++i) {
            asset->channels[0][static_cast<std::size_t>(i)] += static_cast<float>(left.real());
            asset->channels[1][static_cast<std::size_t>(i)] += static_cast<float>(right.real());
            left *= step;
            right *= step;
        }
    }
    return asset;
}

} // namespace

TEST_CASE("Stem report checks the low end and the mono sum and suggests stereo repair", "[session][stems][stereo]")
{
    Fixture f;
    f.model.sampleRate = kRate;
    const std::size_t bass = f.add("Bass", stereoPartials(50.0, 50.0, 120.0, 0.3, 1)); // wide, partly out of phase
    const std::size_t kick = f.add("Kick", stereoPartials(60.0, 60.0, 0.0, 0.3, 2));   // mono
    const std::size_t pad = f.add("Pad", stereoPartials(150.0, 15000.0, 90.0, 0.2, 3)); // coherent, out of step
    const std::size_t keys = f.add("Keys", stereoPartials(0.0, 0.0, 0.0, 0.03, 4, true)); // unrelated channels

    const auto result = analyzeStems(f.model, f.pool);
    REQUIRE(result.ok());
    const StemReport& before = *result;
    REQUIRE(before.tracks[bass].lowSideDb.has_value());
    CHECK(*before.tracks[bass].lowSideDb > 3.0); // 120 degrees apart: side 4.8 dB above mid
    CHECK(before.tracks[bass].lowSideShare > 0.8);
    REQUIRE(before.tracks[kick].lowSideDb.has_value());
    CHECK(*before.tracks[kick].lowSideDb < -60.0);
    // In quadrature, a mono sum loses 3 dB; phase alignment leaves 45 degrees (-0.7 dB).
    const MonoBand& padMid = before.tracks[pad].mono[1];
    CHECK(padMid.lossDb == Approx(-3.0).margin(0.3));
    CHECK(padMid.alignedLossDb > -1.2);
    const MonoBand& keysMid = before.tracks[keys].mono[1];
    CHECK(keysMid.lossDb == Approx(-3.0).margin(0.3));
    CHECK(keysMid.alignedLossDb - keysMid.lossDb < 0.3);

    const StemAdvice* wide = findAdvice(before, "wide-low-end", bass);
    REQUIRE(wide != nullptr);
    CHECK(wide->message.find("louder than the mid") != std::string::npos);
    REQUIRE(wide->fixes.size() == 1);
    REQUIRE(wide->fixes[0].stereo.has_value());
    CHECK(wide->fixes[0].stereo->monoBass);
    CHECK_FALSE(wide->fixes[0].stereo->phaseAlign);
    CHECK(findAdvice(before, "wide-low-end", kick) == nullptr);
    const StemAdvice* mono = findAdvice(before, "mono-loss", pad);
    REQUIRE(mono != nullptr);
    REQUIRE(mono->fixes.size() == 1);
    CHECK(mono->fixes[0].stereo->phaseAlign);
    CHECK(findAdvice(before, "mono-loss", keys) == nullptr); // nothing alignment could win back

    // Both fixes on one track merge.
    CleanupFix alignBass = mono->fixes[0];
    alignBass.track = bass;
    const TrackCleanup both = alignBass.applyTo(wide->fixes[0].applyTo({}));
    CHECK(both.stereo.monoBass);
    CHECK(both.stereo.phaseAlign);
    CHECK(describeCleanup(both) == "mono <120 Hz, phase align");

    const auto json = toJson(before);
    CHECK(json["tracks"][pad]["monoLoss"].size() == kMonoBandCount);
    CHECK(json["tracks"][bass]["lowSideDb"].is_number());
    bool listed = false;
    for (const auto& item : json["advice"])
        if (item["code"] == "mono-loss")
            listed = item["fixes"][0]["stereo"]["phaseAlign"] == true;
    CHECK(listed);

    // Applied: the bass's low end is mono, the pad survives a mono sum, and the advice is gone.
    CHECK(applyCleanupFixes(f.model, before, {wide->fixes[0], mono->fixes[0]}) == 2);
    const auto after = analyzeStems(f.model, f.pool);
    REQUIRE(after.ok());
    REQUIRE(after->tracks[bass].lowSideDb.has_value());
    CHECK(*after->tracks[bass].lowSideDb < -20.0);
    CHECK(after->tracks[pad].mono[1].lossDb > -1.2);
    CHECK(findAdvice(*after, "wide-low-end", bass) == nullptr);
    CHECK(findAdvice(*after, "mono-loss", pad) == nullptr);
}
