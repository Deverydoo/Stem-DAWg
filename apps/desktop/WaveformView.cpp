// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Chaos Rift Entertainment, LLC and the Stem DAWg contributors

#include "WaveformView.h"

#include "HelpText.h"

#include <daw/project/MusicalTime.h>

#include <QKeyEvent>
#include <QMouseEvent>
#include <QHelpEvent>
#include <QPainter>
#include <QPixmap>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace {
const QColor kBackground(0x17, 0x18, 0x1b);
const QColor kLaneA(0x1c, 0x1e, 0x22);
const QColor kLaneB(0x1f, 0x21, 0x25);
const QColor kRuler(0x26, 0x28, 0x2d);
const QColor kText(0xc8, 0xc8, 0xc8);
const QColor kPlayhead(0xff, 0x5a, 0x1f);
const QColor kMarker(0xf2, 0xd0, 0x3b, 150);
const QColor kGrid(0x33, 0x35, 0x3b);
const QColor kBarText(0xe6, 0xe6, 0xe6);
const QColor kBeatText(0x8a, 0x8c, 0x92);
const QColor kBarLine(0xff, 0xff, 0xff, 22);
const QColor kBeatLine(0xff, 0xff, 0xff, 9);
const QColor kDefaultTrack(0xd9, 0x8a, 0x4a);
const QColor kSelectionFill(0x9f, 0xc4, 0xff, 38);
const QColor kSelectionEdge(0x9f, 0xc4, 0xff, 170);
const QColor kClipSelected(0xff, 0xff, 0xff, 200);
const QColor kRazor(0xff, 0xd0, 0x40);

QString formatTime(double seconds, double step)
{
    const int minutes = static_cast<int>(seconds / 60.0);
    const double rest = seconds - minutes * 60.0;
    if (step < 1.0)
        return QStringLiteral("%1:%2").arg(minutes).arg(rest, 4, 'f', 1, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(minutes).arg(static_cast<int>(rest), 2, 10, QLatin1Char('0'));
}
} // namespace

WaveformView::WaveformView(QWidget* parent) : QWidget(parent)
{
    setMinimumHeight(200);
    setMouseTracking(false);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::StrongFocus);
}

bool WaveformView::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip) {
        auto* help = static_cast<QHelpEvent*>(event);
        if (help->pos().y() < kRulerHeight) {
            QToolTip::showText(help->globalPos(),
                               helpTip(tr("Timeline"), tr("Bars and beats above, time in minutes:seconds below. The bars follow the song's\n"
                                                          "tracked beats (Analysis > Track the Beats), else a steady tempo from 0:00.\n"
                                                          "Click or drag here to move the playhead.\n"
                                                          "Drag across the tracks to select a stretch of time (Shift+click extends it,\n"
                                                          "Esc clears it): Learn Noise and Detect then measure only the selection.\n"
                                                          "With tracked beats the selection snaps to beats, or to bars when zoomed out;\n"
                                                          "hold Alt while dragging to select freely (View > Snap to Beats turns it off).\n"
                                                          "Ctrl+wheel zooms, Shift+wheel scrolls sideways, wheel scrolls tracks.")),
                               this);
        } else {
            QToolTip::hideText();
            event->ignore();
        }
        return true;
    }
    return QWidget::event(event);
}

void WaveformView::setTimeline(double projectRate, const daw::TempoMap& tempo)
{
    projectRate_ = projectRate > 0.0 ? projectRate : 48000.0;
    tempo_ = tempo;
    update();
}

double WaveformView::pixelsPerBeat() const noexcept
{
    const double beatSeconds = 60.0 / (tempo_.bpm > 0.0 ? tempo_.bpm : 120.0);
    return beatSeconds * projectRate_ / framesPerPixel_;
}

int WaveformView::barLabelStep() const noexcept
{
    const double barPixels = pixelsPerBeat() * std::max(1, tempo_.numerator);
    int step = 1;
    while (step < 1024 && step * barPixels < 44.0)
        step *= 2;
    return step;
}

void WaveformView::setLanes(std::vector<WaveformLane> lanes)
{
    lanes_ = std::move(lanes);
    // Keep the selected clips that still exist (an undo may bring others back).
    std::vector<QString> kept;
    for (const QString& id : selectedClips_)
        for (const WaveformLane& lane : lanes_)
            if (std::any_of(lane.clips.begin(), lane.clips.end(), [&](const WaveformClip& c) { return c.id == id; }))
                kept.push_back(id);
    if (kept.size() != selectedClips_.size()) {
        selectedClips_ = std::move(kept);
        Q_EMIT clipSelectionChanged(static_cast<int>(selectedClips_.size()));
    }
    if (!fittedOnce_ && contentEnd() > 0) {
        zoomToFit();
        fittedOnce_ = true;
    }
    if (lanes_.empty()) {
        fittedOnce_ = false;
        clearSelection(); // the project closed
    }
    updateVerticalLayout();
    update();
}

void WaveformView::setLaneAudibility(const std::vector<bool>& audible)
{
    bool changed = false;
    for (std::size_t i = 0; i < std::min(audible.size(), lanes_.size()); ++i)
        if (lanes_[i].audible != audible[i]) {
            lanes_[i].audible = audible[i];
            changed = true;
        }
    if (changed)
        update();
}

void WaveformView::setSplitChannels(bool split)
{
    if (split == splitChannels_)
        return;
    splitChannels_ = split;
    update();
}

void WaveformView::setPlayhead(std::int64_t projectFrame)
{
    if (projectFrame == playhead_)
        return;
    playhead_ = projectFrame;
    // Page-follow while the playhead runs off either edge.
    const double x = xForFrame(static_cast<double>(projectFrame));
    if (x < 0.0 || x > waveformWidth())
        viewStart_ = std::max(0.0, static_cast<double>(projectFrame) - 0.1 * waveformWidth() * framesPerPixel_);
    update();
}

void WaveformView::setMarkers(std::vector<std::pair<int, std::int64_t>> markers)
{
    markers_ = std::move(markers);
    update();
}

void WaveformView::zoomToFit()
{
    const std::int64_t end = contentEnd();
    framesPerPixel_ = end > 0 ? std::max(1.0, static_cast<double>(end) * 1.02 / waveformWidth()) : 512.0;
    viewStart_ = 0.0;
    update();
}

int WaveformView::laneHeight() const noexcept
{
    const int count = std::max<int>(1, static_cast<int>(lanes_.size()));
    return std::clamp(lanesViewportHeight() / count, kMinLaneHeight, kMaxLaneHeight);
}

int WaveformView::maxScrollY() const noexcept
{
    return std::max(0, static_cast<int>(lanes_.size()) * laneHeight() - lanesViewportHeight());
}

void WaveformView::setScrollY(int y)
{
    y = std::clamp(y, 0, maxScrollY());
    if (y == scrollY_)
        return;
    scrollY_ = y;
    updateVerticalLayout();
    update();
}

void WaveformView::scrollByWheel(int angleDelta)
{
    setScrollY(scrollY_ - angleDelta * laneHeight() / 240); // half a lane per notch
}

void WaveformView::updateVerticalLayout()
{
    scrollY_ = std::clamp(scrollY_, 0, maxScrollY());
    const int lane = laneHeight();
    const int maxScroll = maxScrollY();
    if (maxScroll != lastMaxScroll_) {
        lastMaxScroll_ = maxScroll;
        Q_EMIT verticalRangeChanged(maxScroll, lanesViewportHeight());
    }
    if (lane != lastLaneHeight_ || scrollY_ != lastScrollY_) {
        lastLaneHeight_ = lane;
        lastScrollY_ = scrollY_;
        Q_EMIT laneLayoutChanged(lane, scrollY_);
    }
}

void WaveformView::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateVerticalLayout();
}

std::int64_t WaveformView::contentEnd() const noexcept
{
    std::int64_t end = 0;
    for (const auto& lane : lanes_)
        for (const auto& clip : lane.clips)
            end = std::max(end, clip.timelineStart + clip.length);
    return end;
}

double WaveformView::xForFrame(double frame) const noexcept
{
    return (frame - viewStart_) / framesPerPixel_;
}

std::int64_t WaveformView::frameForX(double x) const noexcept
{
    return std::max<std::int64_t>(0, static_cast<std::int64_t>(std::llround(viewStart_ + x * framesPerPixel_)));
}

void WaveformView::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.fillRect(rect(), kBackground);

    const int lane = laneHeight();
    painter.save();
    painter.setClipRect(QRect(0, kRulerHeight, width(), lanesViewportHeight()));
    for (int i = 0; i < static_cast<int>(lanes_.size()); ++i) {
        const QRect laneRect(0, kRulerHeight + i * lane - scrollY_, waveformWidth(), lane);
        if (laneRect.bottom() < kRulerHeight || laneRect.top() > height())
            continue;
        painter.fillRect(laneRect, i % 2 == 0 ? kLaneA : kLaneB);
        const WaveformLane& laneData = lanes_[static_cast<std::size_t>(i)];
        for (const auto& clip : laneData.clips)
            drawClip(painter, laneData, clip, laneRect);
        painter.setPen(kGrid);
        painter.drawLine(laneRect.bottomLeft(), laneRect.bottomRight());
    }

    const int lanesBottom = std::min(height(), kRulerHeight + static_cast<int>(lanes_.size()) * lane - scrollY_);
    drawBarLines(painter, lanesBottom);
    drawSelection(painter, lanesBottom);
    drawRazorHover(painter, lanesBottom);
    // Analysis markers (drum-hit candidates): short ticks along the bottom of
    // their own lane, so a project of many stems is not covered in lines.
    painter.setPen(QPen(kMarker, 1));
    constexpr int kTick = 6;
    for (const auto& [laneIndex, frame] : markers_) {
        const double x = xForFrame(static_cast<double>(frame));
        if (laneIndex < 0 || laneIndex >= static_cast<int>(lanes_.size()) || x < 0.0 || x > waveformWidth())
            continue;
        const int bottom = kRulerHeight + (laneIndex + 1) * lane - scrollY_ - 1;
        painter.drawLine(QPointF(x, bottom - kTick), QPointF(x, bottom));
    }
    painter.restore();

    if (lanes_.empty()) {
        // Empty arrangement: show the logo and how to start.
        static const QPixmap logo(QStringLiteral(":/branding/stem-dawg-logo-about.png"));
        const QRect area = rect().adjusted(0, kRulerHeight, 0, 0);
        int textTop = area.center().y();
        if (!logo.isNull()) {
            const QPixmap scaled = logo.scaled(std::min(420, area.width() - 40), std::min(280, area.height() - 80),
                                               Qt::KeepAspectRatio, Qt::SmoothTransformation);
            const QPoint topLeft(area.center().x() - scaled.width() / 2, area.center().y() - scaled.height() / 2 - 20);
            painter.setOpacity(0.85);
            painter.drawPixmap(topLeft, scaled);
            painter.setOpacity(1.0);
            textTop = topLeft.y() + scaled.height() + 12;
        }
        painter.setPen(kText);
        painter.drawText(QRect(area.left(), textTop, area.width(), 30), Qt::AlignHCenter | Qt::AlignTop,
                         tr("Import WAV / FLAC / MP3 stems (Ctrl+I) or drop files here"));
    }

    drawRuler(painter);
    if (hasSelection()) {
        const double x0 = std::max(0.0, xForFrame(static_cast<double>(selectionStart_)));
        const double x1 = std::min<double>(width(), xForFrame(static_cast<double>(selectionEnd_)));
        if (x1 > x0)
            painter.fillRect(QRectF(x0, kRulerHeight - 6, x1 - x0, 5), kSelectionEdge);
    }

    const double playheadX = xForFrame(static_cast<double>(playhead_));
    if (playheadX >= 0.0 && playheadX <= width()) {
        painter.setPen(QPen(kPlayhead, 2));
        painter.drawLine(QPointF(playheadX, 0), QPointF(playheadX, height()));
    }
}

void WaveformView::drawRuler(QPainter& painter)
{
    const QRect ruler(0, 0, width(), kRulerHeight);
    painter.fillRect(ruler, kRuler);
    painter.setPen(kGrid);
    painter.drawLine(0, kBarRowHeight, width(), kBarRowHeight);
    painter.drawLine(0, kRulerHeight - 1, width(), kRulerHeight - 1);

    // Bars and beats, labelled every `step` bars at this zoom.
    const double from = viewStart_ / projectRate_;
    const double to = (viewStart_ + width() * framesPerPixel_) / projectRate_;
    const int step = barLabelStep();
    const double beatPixels = pixelsPerBeat();
    const bool tracked = daw::followsTrackedBeats(tempo_);
    for (const daw::BeatMark& mark : daw::beatMarks(tempo_, std::max(0.0, from), to)) {
        const double x = xForFrame(mark.seconds * projectRate_);
        if (mark.beat == 1 && (mark.bar - 1) % step == 0) {
            painter.setPen(tracked ? kBarText : kBeatText);
            painter.drawLine(QPointF(x, 3), QPointF(x, kBarRowHeight));
            painter.drawText(QPointF(x + 3, kBarRowHeight - 6), QString::number(mark.bar));
        } else if (step == 1 && beatPixels >= 10.0) {
            painter.setPen(kBeatText);
            painter.drawLine(QPointF(x, kBarRowHeight - 5), QPointF(x, kBarRowHeight));
            if (beatPixels >= 40.0)
                painter.drawText(QPointF(x + 3, kBarRowHeight - 6), QStringLiteral("%1.%2").arg(mark.bar).arg(mark.beat));
        }
    }

    // Time.
    static constexpr double steps[] = {0.1, 0.25, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600};
    const double secondsPerPixel = framesPerPixel_ / projectRate_;
    double timeStep = steps[std::size(steps) - 1];
    for (double s : steps)
        if (s / secondsPerPixel >= 90.0) {
            timeStep = s;
            break;
        }

    const double firstSecond = std::floor(from / timeStep) * timeStep;
    painter.setPen(kText);
    for (double t = firstSecond;; t += timeStep) {
        const double x = xForFrame(t * projectRate_);
        if (x > width())
            break;
        if (x < 0.0)
            continue;
        painter.drawLine(QPointF(x, kRulerHeight - 7), QPointF(x, kRulerHeight));
        painter.drawText(QPointF(x + 3, kRulerHeight - 6), formatTime(t, timeStep));
    }
}

void WaveformView::drawBarLines(QPainter& painter, int lanesBottom)
{
    // Only along tracked beats: a steady grid on a song that drifts would
    // mislead.
    if (!daw::followsTrackedBeats(tempo_) || lanesBottom <= kRulerHeight)
        return;
    const double from = viewStart_ / projectRate_;
    const double to = (viewStart_ + width() * framesPerPixel_) / projectRate_;
    const int step = barLabelStep();
    const bool beats = step == 1 && pixelsPerBeat() >= 24.0;
    for (const daw::BeatMark& mark : daw::beatMarks(tempo_, std::max(0.0, from), to)) {
        const bool bar = mark.beat == 1 && (mark.bar - 1) % step == 0;
        if (!bar && !beats)
            continue;
        const double x = xForFrame(mark.seconds * projectRate_);
        painter.setPen(bar ? kBarLine : kBeatLine);
        painter.drawLine(QPointF(x, kRulerHeight), QPointF(x, lanesBottom));
    }
}

void WaveformView::drawClip(QPainter& painter, const WaveformLane& lane, const WaveformClip& clip, const QRect& laneRect)
{
    const double x0 = std::max<double>(xForFrame(static_cast<double>(clip.timelineStart)), laneRect.left());
    const double x1 = std::min<double>(xForFrame(static_cast<double>(clip.timelineStart + clip.length)), laneRect.right());
    if (x1 <= x0)
        return;

    const QColor base = lane.color.isValid() ? lane.color : kDefaultTrack;
    QColor fill = base.darker(lane.audible ? 230 : 420);
    QColor wave = lane.audible ? base.lighter(125) : base.darker(200);
    QColor label = lane.audible ? QColor(0xf0, 0xf0, 0xf0) : QColor(0x80, 0x80, 0x80);

    const bool selected = isSelected(clip.id);
    if (selected)
        fill = fill.lighter(150);
    // Clips that touch (a razor cut) keep a hairline between them.
    const bool startsInView = xForFrame(static_cast<double>(clip.timelineStart)) >= laneRect.left();
    const bool endsInView = xForFrame(static_cast<double>(clip.timelineStart + clip.length)) <= laneRect.right();
    const QRectF clipRect(x0 + (startsInView ? 1.0 : 0.0), laneRect.top() + 2, x1 - x0 - (startsInView ? 1.0 : 0.0) - (endsInView ? 1.0 : 0.0),
                          laneRect.height() - 5);
    if (clipRect.width() <= 0.0)
        return;
    painter.setPen(selected ? QPen(kClipSelected, 2) : QPen(Qt::NoPen));
    painter.setBrush(fill);
    painter.drawRoundedRect(clipRect, 4, 4);
    painter.setPen(label);
    painter.drawText(clipRect.adjusted(6, 2, -4, 0), Qt::AlignLeft | Qt::AlignTop,
                     std::abs(clip.gainDb) < 0.05 ? clip.name : tr("%1   %2 dB").arg(clip.name).arg(clip.gainDb, 0, 'f', 1));
    // Fades: a line from the clip's bottom corner up to full level.
    painter.setPen(QPen(QColor(0xff, 0xff, 0xff, 120), 1));
    if (clip.fadeIn > 0) {
        const double fx = xForFrame(static_cast<double>(clip.timelineStart + clip.fadeIn));
        painter.drawLine(QPointF(xForFrame(static_cast<double>(clip.timelineStart)), clipRect.bottom()), QPointF(fx, clipRect.top() + 16.0));
    }
    if (clip.fadeOut > 0) {
        const double fx = xForFrame(static_cast<double>(clip.timelineStart + clip.length - clip.fadeOut));
        painter.drawLine(QPointF(fx, clipRect.top() + 16.0), QPointF(xForFrame(static_cast<double>(clip.timelineStart + clip.length)), clipRect.bottom()));
    }

    if (!clip.peaks || clip.peaks->empty() || clip.mediaRate <= 0.0) {
        painter.drawText(clipRect, Qt::AlignCenter, tr("loading..."));
        return;
    }

    const double mediaPerProject = clip.mediaRate / projectRate_;
    const auto clipGain = static_cast<float>(std::pow(10.0, clip.gainDb / 20.0));
    const daw::PeakLevel& level = clip.peaks->levelForResolution(framesPerPixel_ * mediaPerProject);
    const int channels = clip.peaks->numChannels();
    const int bands = splitChannels_ ? channels : 1;
    const double top = clipRect.top() + 16.0;
    const double bandHeight = (clipRect.bottom() - 2.0 - top) / bands;

    std::vector<QLineF> lines;
    lines.reserve(static_cast<std::size_t>((x1 - x0) * bands) + 1);
    for (int px = static_cast<int>(x0); px < static_cast<int>(x1); ++px) {
        const double f0 = viewStart_ + px * framesPerPixel_ - clip.timelineStart + clip.sourceStart;
        const double f1 = f0 + framesPerPixel_;
        const auto m0 = static_cast<std::int64_t>(f0 * mediaPerProject);
        const auto m1 = std::max(m0 + 1, static_cast<std::int64_t>(f1 * mediaPerProject));
        float combinedMin = 0.0f, combinedMax = 0.0f;
        for (int c = 0; c < channels; ++c) {
            daw::PeakBucket peak = clip.peaks->query(c, m0, m1, level);
            peak.min *= clipGain;
            peak.max *= clipGain;
            if (!splitChannels_) {
                combinedMin = std::min(combinedMin, peak.min);
                combinedMax = std::max(combinedMax, peak.max);
                continue;
            }
            const double centre = top + bandHeight * (c + 0.5);
            const double half = bandHeight * 0.48;
            lines.emplace_back(px + 0.5, centre - std::clamp(peak.max, -1.0f, 1.0f) * half, px + 0.5,
                               centre - std::clamp(peak.min, -1.0f, 1.0f) * half + 0.5);
        }
        if (!splitChannels_) {
            const double centre = top + bandHeight * 0.5;
            const double half = bandHeight * 0.48;
            lines.emplace_back(px + 0.5, centre - std::clamp(combinedMax, -1.0f, 1.0f) * half, px + 0.5,
                               centre - std::clamp(combinedMin, -1.0f, 1.0f) * half + 0.5);
        }
    }
    painter.setPen(QPen(wave, 1));
    painter.drawLines(lines.data(), static_cast<int>(lines.size()));
}

void WaveformView::seekToX(double x)
{
    const std::int64_t frame = frameForX(x);
    playhead_ = frame;
    update();
    Q_EMIT seekRequested(frame);
}

void WaveformView::drawSelection(QPainter& painter, int lanesBottom)
{
    if (!hasSelection())
        return;
    const double x0 = xForFrame(static_cast<double>(selectionStart_));
    const double x1 = xForFrame(static_cast<double>(selectionEnd_));
    if (x1 < 0.0 || x0 > width())
        return;
    double top = kRulerHeight, bottom = lanes_.empty() ? height() : lanesBottom;
    if (!lanes_.empty() && selectionFirstLane_ >= 0) {
        top = std::max<double>(kRulerHeight, kRulerHeight + selectionFirstLane_ * laneHeight() - scrollY_);
        bottom = std::min<double>(bottom, kRulerHeight + (selectionLastLane_ + 1) * laneHeight() - scrollY_);
    }
    if (bottom <= top)
        return;
    painter.fillRect(QRectF(x0, top, x1 - x0, bottom - top), kSelectionFill);
    painter.setPen(QPen(kSelectionEdge, 1));
    painter.drawLine(QPointF(x0, top), QPointF(x0, bottom));
    painter.drawLine(QPointF(x1, top), QPointF(x1, bottom));
}

const WaveformClip* WaveformView::clipAt(int lane, std::int64_t frame) const noexcept
{
    if (lane < 0 || lane >= static_cast<int>(lanes_.size()))
        return nullptr;
    for (const WaveformClip& clip : lanes_[static_cast<std::size_t>(lane)].clips)
        if (frame >= clip.timelineStart && frame < clip.timelineStart + clip.length)
            return &clip;
    return nullptr;
}

bool WaveformView::isSelected(const QString& clipId) const noexcept
{
    return !clipId.isEmpty() && std::find(selectedClips_.begin(), selectedClips_.end(), clipId) != selectedClips_.end();
}

void WaveformView::setClipSelection(std::vector<QString> ids)
{
    if (ids == selectedClips_)
        return;
    selectedClips_ = std::move(ids);
    update();
    Q_EMIT clipSelectionChanged(static_cast<int>(selectedClips_.size()));
}

void WaveformView::clearClipSelection()
{
    setClipSelection({});
}

void WaveformView::selectClips(std::vector<QString> ids)
{
    clearSelection();
    setClipSelection(std::move(ids));
}

void WaveformView::setTool(Tool tool)
{
    tool_ = tool;
    setMouseTracking(tool == Tool::Razor);
    setCursor(tool == Tool::Razor ? Qt::CrossCursor : tool == Tool::TrackForward ? Qt::SizeHorCursor : Qt::ArrowCursor);
    hoverX_ = -1.0;
    update();
}

void WaveformView::drawRazorHover(QPainter& painter, int lanesBottom)
{
    if (tool_ != Tool::Razor || hoverX_ < 0.0 || hoverY_ < kRulerHeight || lanes_.empty())
        return;
    const double x = xForFrame(static_cast<double>(snapped(frameForX(hoverX_), Qt::NoModifier)));
    double top = kRulerHeight, bottom = lanesBottom;
    if (!hoverAll_) {
        const int lane = laneAt(hoverY_);
        top = kRulerHeight + lane * laneHeight() - scrollY_;
        bottom = top + laneHeight();
    }
    painter.setPen(QPen(kRazor, 1, Qt::DashLine));
    painter.drawLine(QPointF(x, top), QPointF(x, bottom));
}

void WaveformView::leaveEvent(QEvent* event)
{
    hoverX_ = -1.0;
    update();
    QWidget::leaveEvent(event);
}

void WaveformView::keyReleaseEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Shift && tool_ == Tool::Razor) {
        hoverAll_ = false;
        update();
    }
    QWidget::keyReleaseEvent(event);
}

int WaveformView::laneAt(double y) const noexcept
{
    if (lanes_.empty() || laneHeight() <= 0)
        return -1;
    const int lane = static_cast<int>(std::floor((y - kRulerHeight + scrollY_) / laneHeight()));
    return std::clamp(lane, 0, static_cast<int>(lanes_.size()) - 1);
}

void WaveformView::setSelectionLanes(int a, int b)
{
    const int first = a < 0 || b < 0 ? -1 : std::min(a, b), last = a < 0 || b < 0 ? -1 : std::max(a, b);
    if (first == selectionFirstLane_ && last == selectionLastLane_)
        return;
    selectionFirstLane_ = first;
    selectionLastLane_ = last;
    update();
    if (hasSelection())
        Q_EMIT selectionChanged(selectionStart_, selectionEnd_);
}

void WaveformView::setSelection(std::int64_t a, std::int64_t b)
{
    const std::int64_t start = std::min(a, b), end = std::max(a, b);
    if (start == selectionStart_ && end == selectionEnd_)
        return;
    selectionStart_ = start;
    selectionEnd_ = end;
    update();
    Q_EMIT selectionChanged(selectionStart_, selectionEnd_);
}

void WaveformView::setSnapToBeats(bool snap)
{
    snap_ = snap;
}

std::int64_t WaveformView::snapped(std::int64_t frame, Qt::KeyboardModifiers modifiers) const
{
    if (!snap_ || (modifiers & Qt::AltModifier) || !daw::followsTrackedBeats(tempo_))
        return frame;
    // Beats when they are far enough apart on screen, else every bar, every
    // other bar, every fourth...
    int bars = 0;
    if (pixelsPerBeat() < kSnapPixels) {
        const double barPixels = pixelsPerBeat() * std::max(1, tempo_.numerator);
        bars = 1;
        while (bars < 1024 && bars * barPixels < kSnapPixels)
            bars *= 2;
    }
    const double seconds = daw::snapToGrid(tempo_, static_cast<double>(frame) / projectRate_, bars);
    return std::max<std::int64_t>(0, std::llround(seconds * projectRate_));
}

void WaveformView::clearSelection()
{
    if (!hasSelection())
        return;
    selectionFirstLane_ = selectionLastLane_ = -1;
    setSelection(0, 0);
}

void WaveformView::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    const QPointF pos = event->position();
    pressX_ = pos.x();
    if (pos.y() < kRulerHeight) {
        drag_ = Drag::Scrub;
        seekToX(pos.x());
        return;
    }
    const int lane = laneHeight() > 0 ? static_cast<int>((pos.y() - kRulerHeight + scrollY_) / laneHeight()) : -1;
    if (lane >= 0 && lane < static_cast<int>(lanes_.size()))
        Q_EMIT laneClicked(lane);
    const std::int64_t frame = frameForX(pos.x());
    if (tool_ == Tool::Razor) {
        // The razor cuts where it is clicked (snapped like a selection end).
        const int at = laneAt(pos.y());
        const bool all = (event->modifiers() & Qt::ShiftModifier) != 0;
        if (all || clipAt(at, frame) != nullptr)
            Q_EMIT razorRequested(at, snapped(frame, event->modifiers()), all);
        drag_ = Drag::None;
        return;
    }
    if (tool_ == Tool::TrackForward) {
        // This clip and every clip after it, on its track (Shift: every track).
        const int at = laneAt(pos.y());
        const bool all = (event->modifiers() & Qt::ShiftModifier) != 0;
        std::vector<QString> ids = (event->modifiers() & Qt::ControlModifier) ? selectedClips_ : std::vector<QString>{};
        for (int l = 0; l < static_cast<int>(lanes_.size()); ++l) {
            if (!all && l != at)
                continue;
            for (const WaveformClip& clip : lanes_[static_cast<std::size_t>(l)].clips)
                if (clip.timelineStart + clip.length > frame && !isSelected(clip.id) && !clip.id.isEmpty())
                    ids.push_back(clip.id);
        }
        clearSelection();
        setClipSelection(std::move(ids));
        drag_ = Drag::None;
        return;
    }
    pressLane_ = laneAt(pos.y());
    pressFrame_ = frame;
    pressModifiers_ = event->modifiers();
    if (event->modifiers() & Qt::ShiftModifier) {
        // Extend: keep the selection end farther from the click (or the playhead).
        snapAnchor_ = !hasSelection();
        if (hasSelection())
            dragAnchor_ = frame - selectionStart_ < selectionEnd_ - frame ? selectionEnd_ : selectionStart_;
        else
            dragAnchor_ = playhead_;
        drag_ = Drag::Select;
        const auto mods = event->modifiers();
        // The lanes grow to take in the clicked one.
        const int clicked = laneAt(pos.y());
        anchorLane_ = selectionFirstLane_ < 0 ? clicked
                      : clicked >= selectionFirstLane_ ? selectionFirstLane_
                                                       : selectionLastLane_;
        setSelectionLanes(anchorLane_, clicked);
        setSelection(snapAnchor_ ? snapped(dragAnchor_, mods) : dragAnchor_, snapped(frame, mods));
        return;
    }
    // A click seeks (on release); a drag past a few pixels selects.
    anchorLane_ = laneAt(pos.y());
    dragAnchor_ = frame;
    snapAnchor_ = true;
    drag_ = Drag::Pending;
}

void WaveformView::mouseMoveEvent(QMouseEvent* event)
{
    if (tool_ == Tool::Razor) {
        hoverX_ = event->position().x();
        hoverY_ = event->position().y();
        hoverAll_ = (event->modifiers() & Qt::ShiftModifier) != 0;
        update();
    }
    if (!(event->buttons() & Qt::LeftButton))
        return;
    const double x = event->position().x();
    switch (drag_) {
    case Drag::Scrub:
        seekToX(x);
        break;
    case Drag::Pending:
        if (std::abs(x - pressX_) < 4.0)
            break;
        drag_ = Drag::Select;
        clearClipSelection(); // a drag selects time, not clips
        [[fallthrough]];
    case Drag::Select: {
        const auto mods = event->modifiers();
        setSelectionLanes(anchorLane_, laneAt(event->position().y()));
        setSelection(snapAnchor_ ? snapped(dragAnchor_, mods) : dragAnchor_, snapped(frameForX(x), mods));
        break;
    }
    case Drag::None:
        break;
    }
}

void WaveformView::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    if (drag_ == Drag::Pending) {
        clearSelection();
        // A click on a clip selects it (Ctrl: adds or takes away); elsewhere it
        // deselects the clips and seeks.
        if (const WaveformClip* clip = clipAt(pressLane_, pressFrame_); clip != nullptr && !clip->id.isEmpty()) {
            std::vector<QString> ids;
            if (pressModifiers_ & Qt::ControlModifier) {
                ids = selectedClips_;
                if (const auto it = std::find(ids.begin(), ids.end(), clip->id); it != ids.end())
                    ids.erase(it);
                else
                    ids.push_back(clip->id);
            } else {
                ids = {clip->id};
            }
            setClipSelection(std::move(ids));
        } else {
            clearClipSelection();
            seekToX(pressX_);
        }
    } else if (drag_ == Drag::Select && hasSelection()) {
        playhead_ = selectionStart_; // play from the start of the selection
        update();
        Q_EMIT seekRequested(selectionStart_);
    }
    drag_ = Drag::None;
}

void WaveformView::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && (hasSelection() || !selectedClips_.empty())) {
        clearSelection();
        clearClipSelection();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Shift && tool_ == Tool::Razor) {
        hoverAll_ = true;
        update();
    }
    QWidget::keyPressEvent(event);
}

void WaveformView::wheelEvent(QWheelEvent* event)
{
    const double notches = event->angleDelta().y() / 120.0;
    if (event->modifiers() & Qt::ControlModifier) {
        // Zoom around the cursor.
        const double anchorX = event->position().x();
        const double anchorFrame = viewStart_ + anchorX * framesPerPixel_;
        framesPerPixel_ = std::clamp(framesPerPixel_ * std::pow(1.25, -notches), 1.0, 1.0e6);
        viewStart_ = std::max(0.0, anchorFrame - anchorX * framesPerPixel_);
    } else if (event->angleDelta().x() != 0 || (event->modifiers() & Qt::ShiftModifier) || maxScrollY() == 0) {
        // Horizontal: trackpad sideways, Shift+wheel, or wheel when all lanes fit.
        const double delta = event->angleDelta().x() != 0 ? event->angleDelta().x() / 120.0 : notches;
        viewStart_ = std::max(0.0, viewStart_ - delta * 0.1 * waveformWidth() * framesPerPixel_);
    } else {
        scrollByWheel(event->angleDelta().y());
    }
    update();
    event->accept();
}
