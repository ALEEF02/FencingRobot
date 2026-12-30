#include "ui/MainWindow.hpp"
#include "ui/Dialogs.hpp"

#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDialog>
#include <QPlainTextEdit>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QToolTip>
#include <QTouchEvent>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QStyle>
#include <QStyleHints>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <utility>

namespace fencing::ui {
namespace {

constexpr auto kTimelineMimeType = "application/x-fencing-timeline-step";
constexpr double kTimelineSnapSeconds = 0.05;
constexpr double kTimelinePixelsPerSecond = 250.0;
constexpr double kDefaultPositioningDurationSeconds = 2.0;
constexpr double kMinimumPositioningDurationSeconds = 0.5;

class PaletteButton final : public QPushButton {
public:
    using PayloadProvider = std::function<QString()>;

    using TouchHandler = std::function<void(const QString&, QPoint, bool)>;

    PaletteButton(QString text, PayloadProvider payload, TouchHandler touch)
        : QPushButton(std::move(text)), payload_(std::move(payload)), touch_(std::move(touch)) {
        setAttribute(Qt::WA_AcceptTouchEvents);
        setCursor(Qt::OpenHandCursor);
        setMinimumHeight(44);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

protected:
    // On Wayland a native mouse drag initiated by a synthesized touch event
    // can lose the release. Keep touch placement entirely inside the composer.
    bool event(QEvent* event) override {
        const auto type = event->type();
        if (type == QEvent::TouchCancel || type == QEvent::WindowDeactivate) {
            if (placing_) touch_({}, {}, false);
            placing_ = false;
            setDown(false);
        }
        if (type != QEvent::TouchBegin && type != QEvent::TouchUpdate && type != QEvent::TouchEnd)
            return QPushButton::event(event);
        auto* touch = static_cast<QTouchEvent*>(event);
        touch->accept();
        if (touch->points().size() != 1) {
            if (placing_) touch_({}, {}, false);
            placing_ = false;
            setDown(false);
            return true;
        }
        const QPoint global = touch->points().front().globalPosition().toPoint();
        if (type == QEvent::TouchBegin) {
            touch_origin_ = global;
            setDown(true);
            return true;
        }
        if (!isDown() && !placing_) return true;
        const bool finished = type == QEvent::TouchEnd;
        if (placing_ || (global - touch_origin_).manhattanLength() >= QApplication::startDragDistance()) {
            placing_ = !finished;
            setDown(false);
            touch_(payload_(), global, finished);
        } else if (finished) {
            setDown(false);
            if (rect().contains(mapFromGlobal(global))) click();
        }
        return true;
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) drag_origin_ = event->position().toPoint();
        QPushButton::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (!(event->buttons() & Qt::LeftButton) ||
            (event->position().toPoint() - drag_origin_).manhattanLength() <
                QApplication::startDragDistance()) {
            QPushButton::mouseMoveEvent(event);
            return;
        }

        auto* mime = new QMimeData;
        mime->setData(kTimelineMimeType, payload_().toUtf8());
        auto* drag = new QDrag(this);
        drag->setMimeData(mime);
        setCursor(Qt::ClosedHandCursor);
        setDown(false);
        drag->exec(Qt::CopyAction);
        drag->deleteLater();
        setCursor(Qt::OpenHandCursor);
    }

private:
    PayloadProvider payload_;
    TouchHandler touch_;
    QPoint touch_origin_;
    bool placing_{};
    QPoint drag_origin_;
};

QLabel* sectionLabel(const QString& text) {
    auto* label = new QLabel(text);
    label->setProperty("role", "sectionLabel");
    return label;
}

QPushButton* actionButton(const QString& text, const char* role = "secondary") {
    auto* button = new QPushButton(text);
    button->setProperty("role", role);
    button->setMinimumHeight(42);
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

QString drillStateLabel(domain::DrillState state) {
    return QString::fromLatin1(domain::toString(state)).toUpper();
}

QString movementLabel(const std::string& movement_id) {
    QString label = QString::fromStdString(movement_id);
    label.replace('_', ' ');
    if (!label.isEmpty()) label[0] = label[0].toUpper();
    return label;
}

QString failureSummary(const QString& error) {
    static const QRegularExpression step("(Motion|Positioning) step [0-9]+");
    auto prefix = step.match(error).captured();
    if (prefix.isEmpty()) prefix = error.startsWith("Reset") ? "Reset" : "Drill";
    if (error.contains("exceeds the drive limit") || error.contains("drive limit exceeded"))
        return prefix + " failed · Lower the base speed";
    if (error.contains("rounds to zero")) return prefix + " failed · Base speed is too low";
    if (error.contains("did not reach its saved target")) return prefix + " failed · Arm missed its target";
    if (error.contains("calibrat", Qt::CaseInsensitive)) return "Check calibration and handedness";
    if (error.contains("-hand alias") || error.contains("No such file"))
        return prefix + " failed · Check the saved movement";
    if (error.contains("bridge", Qt::CaseInsensitive)) return prefix + " failed · Check the bridge";
    return prefix + " failed";
}

bool sameTimeline(const domain::Drill& left, const domain::Drill& right) {
    // Dragging back to a grid line can introduce floating-point roundoff.
    const auto same_time = [](const auto& a, const auto& b) {
        return std::abs(a.start_time_seconds - b.start_time_seconds) < 1e-9 &&
               std::abs(a.duration_seconds - b.duration_seconds) < 1e-9;
    };
    return std::ranges::equal(left.motion_steps, right.motion_steps, [&](const auto& a, const auto& b) {
        return a.movement_id == b.movement_id && same_time(a, b);
    }) && std::ranges::equal(left.positioning_steps, right.positioning_steps, [&](const auto& a, const auto& b) {
        return a.speed_mps == b.speed_mps && same_time(a, b);
    });
}

} // namespace

class DrillTimelineWidget final : public QWidget {
public:
    using MovementLookup = std::function<const domain::MovementDefinition*(const std::string&)>;
    using DropHandler =
        std::function<bool(bool, const QString&, double, double, double)>;
    using RemoveHandler = std::function<void(bool, std::size_t)>;
    using EditHandler =
        std::function<bool(bool, std::size_t, double, double)>;

    DrillTimelineWidget(ports::driving::ForManagingDrills& drills, MovementLookup movement_lookup,
                        QWidget* parent = nullptr)
        : QWidget(parent), drills_(drills), movement_lookup_(std::move(movement_lookup)) {
        setAcceptDrops(true);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setAccessibleName("Drill timeline");
        setMinimumHeight(138);

        step_menu_.setObjectName("stepMenu");
        edit_action_ = step_menu_.addAction("Edit duration…", this, [this] {
            if (selected_ && !selected_->positioning) editDuration(*selected_);
        });
        step_menu_.addAction("Remove step", this, [this] {
            if (selected_ && remove_handler_) remove_handler_(selected_->positioning, selected_->index);
        });
        hold_timer_.setSingleShot(true);
        connect(&hold_timer_, &QTimer::timeout, this, [this] {
            if (!drag_) return;
            // The release ending the hold must not activate a menu item.
            step_menu_.installEventFilter(this);
            showStepMenu(drag_->selection, mapToGlobal(drag_->press_position.toPoint()));
        });
    }

    void touchPlacement(const QString& payload, QPoint global, bool finished) {
        place(payload, mapFromGlobal(global), finished);
    }

    void setDraft(domain::Drill* draft) {
        placement_.reset();
        draft_ = draft;
        step_menu_.hide();
        selected_.reset();
        cancelDrag();
        updateExtent();
    }

    void setZoomPercent(int percent) {
        pixels_per_second_ = kTimelinePixelsPerSecond * percent / 100.0;
        updateExtent();
    }

    double pixelsPerSecond() const { return pixels_per_second_; }

    void setDropHandler(DropHandler handler) { drop_handler_ = std::move(handler); }
    void setRemoveHandler(RemoveHandler handler) { remove_handler_ = std::move(handler); }
    void setEditHandler(EditHandler handler) { edit_handler_ = std::move(handler); }

    QSize sizeHint() const override {
        return {minimumWidth(), 240};
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == &step_menu_) {
            if (event->type() == QEvent::MouseButtonRelease) return true;
            if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::Hide)
                step_menu_.removeEventFilter(this);
        }
        return QWidget::eventFilter(watched, event);
    }

    bool event(QEvent* event) override {
        if (event->type() == QEvent::TouchCancel || event->type() == QEvent::UngrabMouse ||
            event->type() == QEvent::WindowDeactivate || event->type() == QEvent::Hide) {
            cancelDrag();
        }
        if (event->type() == QEvent::ToolTip && !drag_) {
            auto* help = static_cast<QHelpEvent*>(event);
            if (auto hit = hitAt(help->pos())) {
                const auto [start, duration] = timingFor(*hit);
                QString title;
                if (hit->positioning) {
                    const double speed = draft_->positioning_steps[hit->index].speed_mps;
                    title = QString("%1 · %2 m/s").arg(speed >= 0 ? "Forward" : "Backward")
                                                 .arg(std::abs(speed));
                } else {
                    title = movementLabel(draft_->motion_steps[hit->index].movement_id);
                }
                QToolTip::showText(help->globalPos(),
                    QString("%1\nStart %2 s · Duration %3 s").arg(title).arg(start).arg(duration),
                    this, blockRect(hit->positioning, start, duration).toAlignedRect());
                return true;
            }
        }
        return QWidget::event(event);
    }

    void paintEvent(QPaintEvent* event) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), QColor("#11141A"));

        const QRect ruler(labelWidth(), 0, width() - labelWidth(), rulerHeight());
        const QRect motion_lane(labelWidth(), rulerHeight(), width() - labelWidth(), laneHeight());
        const QRect positioning_lane(labelWidth(), rulerHeight() + laneHeight(),
                                     width() - labelWidth(), laneHeight());

        painter.fillRect(ruler, QColor("#161A21"));
        painter.fillRect(motion_lane, QColor("#141820"));
        painter.fillRect(positioning_lane, QColor("#101820"));
        painter.fillRect(QRect(0, 0, labelWidth(), height()), QColor("#191D25"));

        QPen divider(QColor("#343A46"));
        divider.setWidth(1);
        painter.setPen(divider);
        painter.drawLine(labelWidth(), 0, labelWidth(), height());
        painter.drawLine(0, rulerHeight(), width(), rulerHeight());
        painter.drawLine(0, rulerHeight() + laneHeight(), width(), rulerHeight() + laneHeight());

        QFont tick_font("JetBrains Mono");
        tick_font.setPixelSize(11);
        painter.setFont(tick_font);

        // Include the preceding second in case its label extends into the viewport.
        const double tick_width = pixelsPerSecond() / 10.0;
        const int first = std::max(0, qFloor((event->rect().left() - labelWidth()) / tick_width) - 10);
        const int last = qCeil((event->rect().right() - labelWidth()) / tick_width);
        for (int tick = first; tick <= last; ++tick) {
            const int x = labelWidth() + qRound(tick * tick_width);
            const bool major = tick % 10 == 0;
            painter.setPen(QColor(major ? "#454C5B" : "#292F39"));
            painter.drawLine(x, major ? 8 : rulerHeight() - 7, x, height());
            if (major) {
                painter.setPen(QColor("#AEB6C5"));
                painter.drawText(QRect(x + 7, 0, 80, rulerHeight()), Qt::AlignLeft | Qt::AlignVCenter,
                                 QString::number(tick / 10) + "s");
            }
        }

        QFont lane_font("IBM Plex Sans");
        lane_font.setPixelSize(12);
        lane_font.setBold(true);
        painter.setFont(lane_font);
        painter.setPen(QColor("#F1F3F7"));
        painter.drawText(QRect(10, rulerHeight(), labelWidth() - 14, laneHeight()),
                         Qt::AlignVCenter | Qt::AlignLeft, "MOTION");
        painter.drawText(QRect(10, rulerHeight() + laneHeight(), labelWidth() - 14, laneHeight()),
                         Qt::AlignVCenter | Qt::AlignLeft, "POSITIONING");

        if (!draft_) return;

        const QRect visible = visibleRegion().boundingRect();
        if (draft_->motion_steps.empty()) {
            drawEmptyHint(painter, motion_lane.intersected(visible), "Drag a motion here · Drag the ends to resize");
        }
        if (draft_->positioning_steps.empty()) {
            drawEmptyHint(painter, positioning_lane.intersected(visible), "Drag a base step here · Hold a step for options");
        }

        for (std::size_t index = 0; index < draft_->motion_steps.size(); ++index) {
            const auto& step = draft_->motion_steps[index];
            const double duration = previewDuration(false, index, step.duration_seconds);
            const double start = previewStart(false, index, step.start_time_seconds);
            const QRectF block = blockRect(false, start, duration);
            if (!block.intersects(visible)) continue;
            const bool selected = selected_ && !selected_->positioning &&
                                  selected_->index == index;
            drawBlock(painter, block, visible, movementLabel(step.movement_id),
                      QString("%1 s").arg(duration, 0, 'g', 6), false, selected);
        }

        for (std::size_t index = 0; index < draft_->positioning_steps.size(); ++index) {
            const auto& step = draft_->positioning_steps[index];
            const double start = previewStart(true, index, step.start_time_seconds);
            const double duration = previewDuration(true, index, step.duration_seconds);
            const QRectF block = blockRect(true, start, duration);
            if (!block.intersects(visible)) continue;
            const bool selected = selected_ && selected_->positioning &&
                                  selected_->index == index;
            const QString direction = step.speed_mps >= 0.0 ? "Forward" : "Backward";
            const double distance =
                std::round((std::abs(step.speed_mps * duration) + 1e-9) * 10.0) /
                10.0;
            drawBlock(painter, block, visible, direction,
                      QString("%1 m/s · %2 m")
                          .arg(std::abs(step.speed_mps), 0, 'f', 2)
                          .arg(distance, 0, 'f', 1),
                      true, selected);
        }
        if (placement_) {
            const auto& p = *placement_;
            const auto lane = (p.positioning ? positioning_lane : motion_lane).intersected(visible);
            const auto block = blockRect(p.positioning, p.start, p.duration);
            const QColor accent(p.valid ? "#60dfac" : "#ff808a");
            painter.fillRect(lane, QColor(accent.red(), accent.green(), accent.blue(), 24));
            painter.setPen(QPen(accent, 2));
            painter.setBrush(QColor(accent.red(), accent.green(), accent.blue(), 100));
            painter.drawRoundedRect(block, 5, 5);
            const QString text = QString("%1 · %2 s").arg(p.valid ? "Place" : "Unavailable").arg(p.start, 0, 'f', 2);
            const int x = std::clamp(qRound(block.left()), lane.left(), std::max(lane.left(), lane.right() - 158));
            QRect tag(x, 0, 158, rulerHeight());
            painter.fillRect(tag, accent);
            painter.setPen(QColor("#101217"));
            painter.drawText(tag, Qt::AlignCenter, text);
        }
    }

    void dragEnterEvent(QDragEnterEvent* event) override {
        if (event->mimeData()->hasFormat(kTimelineMimeType)) {
            event->acceptProposedAction();
        }
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        if (event->mimeData()->hasFormat(kTimelineMimeType)) {
            place(QString::fromUtf8(event->mimeData()->data(kTimelineMimeType)), event->position(), false);
            event->acceptProposedAction();
        }
    }

    void dragLeaveEvent(QDragLeaveEvent*) override {
        placement_.reset();
        update();
    }

    void dropEvent(QDropEvent* event) override {
        if (place(QString::fromUtf8(event->mimeData()->data(kTimelineMimeType)), event->position(), true))
            event->acceptProposedAction();
    }

    struct Placement {
        bool positioning{};
        double start{};
        double duration{};
        bool valid{};
    };
    std::optional<Placement> placement_;

    bool place(const QString& payload, QPointF point, bool finished) {
        placement_.reset();
        update();
        if (!draft_ || !drop_handler_ || !visibleRegion().contains(point.toPoint())) return false;
        const auto parts = payload.split('|');
        if (parts.size() != 2) return false;
        const double start = snapTime(std::max(0.0, (point.x() - labelWidth()) / pixelsPerSecond()));
        Placement p{.start = start};
        double speed = 0;
        if (parts[0] == "motion") {
            const auto* movement = movement_lookup_(parts[1].toStdString());
            if (!movement) return false;
            p.duration = movement->duration_seconds;
            p.valid = drills_.validateStep(*draft_, domain::MotionStep{movement->id, start, p.duration}).empty();
        } else if (parts[0] == "positioning") {
            speed = parts[1].toDouble();
            p.positioning = true;
            p.duration = kDefaultPositioningDurationSeconds;
            p.valid = drills_.validateStep(*draft_, domain::PositioningStep{start, speed, p.duration}).empty();
        } else return false;
        if (!finished) placement_ = p;
        return finished && p.valid && drop_handler_(p.positioning, parts[1], speed, p.duration, start);
    }

    void mousePressEvent(QMouseEvent* event) override {
        cancelDrag();
        selected_ = hitAt(event->position());
        if (selected_) {
            setFocus();
            if (event->button() == Qt::LeftButton) {
                const auto [start, duration] = timingFor(*selected_);
                drag_ = DragState{
                    .mode = dragModeFor(*selected_, event->position()),
                    .selection = *selected_,
                    .press_position = event->position(),
                    .original_start = start,
                    .original_duration = duration,
                    .preview_start = start,
                    .preview_duration = duration,
                };
                // Qt also delivers single-finger touchscreen input as left-button events.
                hold_timer_.start(QApplication::styleHints()->mousePressAndHoldInterval());
                setCursor(drag_->mode == DragMode::Move
                              ? Qt::ClosedHandCursor
                              : Qt::SizeHorCursor);
                event->accept();
            }
        }
        update();
        if (!event->isAccepted()) QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (!drag_ || !(event->buttons() & Qt::LeftButton)) {
            if (drag_) cancelDrag();
            updateCursor(event->position());
            QWidget::mouseMoveEvent(event);
            return;
        }

        const QPointF movement = event->position() - drag_->press_position;
        if (hold_timer_.isActive()) {
            // Allow finger jitter, but never swallow a drag to the next snap point.
            const double half_snap = kTimelineSnapSeconds * pixelsPerSecond() / 2;
            if (movement.manhattanLength() < QApplication::startDragDistance() &&
                std::abs(movement.x()) < half_snap) {
                event->accept();
                return;
            }
            hold_timer_.stop();
        }
        const double delta = movement.x() / pixelsPerSecond();
        if (drag_->mode == DragMode::Move) {
            drag_->preview_start = snapTime(
                std::max(0.0, drag_->original_start + delta));
        } else {
            const auto [minimum, maximum] = resizeRange(drag_->selection, drag_->mode);
            const bool left = drag_->mode == DragMode::ResizeStart;
            const double start = drag_->original_start;
            const double end = start + drag_->original_duration;
            const double desired = left ? end - snapTime(start + delta) : snapTime(end + delta) - start;
            if (minimum <= maximum) {
                const double duration = std::clamp(desired, minimum, maximum);
                drag_->preview_start = left ? std::max(0.0, end - duration) : start;
                drag_->preview_duration = duration;
                QToolTip::showText(event->globalPosition().toPoint(),
                    QString("%1 s%2").arg(duration, 0, 'g', 6)
                        .arg(resizeLimitLabel(drag_->selection, desired, minimum, maximum)), this);
            }
        }
        const auto checkPreview = [&](auto step) {
            step.start_time_seconds = drag_->preview_start;
            step.duration_seconds = drag_->preview_duration;
            return drills_.validateStep(*draft_, step, drag_->selection.index);
        };
        const auto issue = drag_->selection.positioning
            ? checkPreview(draft_->positioning_steps[drag_->selection.index])
            : checkPreview(draft_->motion_steps[drag_->selection.index]);
        drag_->invalid = !issue.empty();
        if (drag_->invalid)
            QToolTip::showText(event->globalPosition().toPoint(), QString::fromStdString(issue), this);
        else if (drag_->mode == DragMode::Move)
            QToolTip::hideText();
        update();
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton || !drag_) {
            QWidget::mouseReleaseEvent(event);
            return;
        }

        const DragState completed = *drag_;
        const bool double_tap = completed.edit_on_release && hold_timer_.isActive();
        cancelDrag();
        if (double_tap) {
            editDuration(completed.selection);
            event->accept();
            return;
        }
        const bool changed =
            std::abs(completed.preview_start - completed.original_start) > 0.001 ||
            std::abs(completed.preview_duration - completed.original_duration) > 0.001;
        if (changed && edit_handler_) {
            edit_handler_(completed.selection.positioning,
                          completed.selection.index,
                          completed.preview_start,
                          completed.preview_duration);
        }
        update();
        event->accept();
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override {
        // A second touch may still become a drag or hold. Only edit after a short tap.
        if (event->source() != Qt::MouseEventNotSynthesized ||
            event->pointingDevice()->type() == QInputDevice::DeviceType::TouchScreen) {
            mousePressEvent(event);
            if (drag_) drag_->edit_on_release = !drag_->selection.positioning;
            return;
        }
        if (auto hit = hitAt(event->position()); hit && !hit->positioning && event->button() == Qt::LeftButton) {
            cancelDrag();
            editDuration(*hit);
            event->accept();
        }
    }

    void leaveEvent(QEvent* event) override {
        if (!drag_) unsetCursor();
        QWidget::leaveEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override {
        if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) &&
            selected_ && remove_handler_) {
            remove_handler_(selected_->positioning, selected_->index);
            selected_.reset();
            event->accept();
            return;
        }
        QWidget::keyPressEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent* event) override {
        if (auto hit = hitAt(event->pos())) {
            showStepMenu(*hit, event->globalPos());
            event->accept();
        }
    }

private:
    struct Selection {
        bool positioning{};
        std::size_t index{};
    };

    void cancelDrag() {
        hold_timer_.stop();
        if (!drag_) return;
        drag_.reset();
        unsetCursor();
        QToolTip::hideText();
        update();
    }

    void showStepMenu(Selection hit, const QPoint& global_pos) {
        cancelDrag();
        selected_ = hit;
        edit_action_->setVisible(!hit.positioning);
        step_menu_.popup(global_pos);
        update();
    }

    enum class DragMode { Move, ResizeStart, ResizeEnd };

    struct DragState {
        DragMode mode{DragMode::Move};
        Selection selection;
        QPointF press_position;
        double original_start{};
        double original_duration{};
        double preview_start{};
        double preview_duration{};
        bool invalid{};
        bool edit_on_release{};
    };

    static constexpr int labelWidth() { return 108; }
    static constexpr int rulerHeight() { return 30; }
    int laneHeight() const { return (height() - rulerHeight()) / 2; }
    static constexpr double resizeHandleWidth() { return 12.0; }

    void updateExtent() {
        setMinimumWidth(labelWidth() + qCeil(horizonSeconds() * pixelsPerSecond()));
        updateGeometry();
        update();
    }

    static double snapTime(double seconds) {
        return std::round(seconds / kTimelineSnapSeconds) * kTimelineSnapSeconds;
    }

    double horizonSeconds() const {
        double horizonOriginal = 2.0;
        double horizon = horizonOriginal;
        if (!draft_) return horizon;
        for (const auto& step : draft_->motion_steps) {
            horizon = std::max(horizon,
                               step.start_time_seconds + step.duration_seconds + 2.0);
        }
        for (const auto& step : draft_->positioning_steps) {
            horizon = std::max(horizon,
                               step.start_time_seconds + step.duration_seconds + 2.0);
        }
        return std::ceil(horizon / horizonOriginal) * horizonOriginal;
    }

    QRectF blockRect(bool positioning, double start, double duration) const {
        const double x = labelWidth() + start * pixelsPerSecond() + 2.0;
        const double block_height = std::min(84.0, laneHeight() * 0.8);
        const double y = rulerHeight() + (positioning ? laneHeight() : 0)
                         + (laneHeight() - block_height) / 2;
        return {x, y, std::max(1.0, duration * pixelsPerSecond() - 4.0), block_height};
    }

    std::pair<double, double> timingFor(const Selection& selection) const {
        if (selection.positioning) {
            const auto& step = draft_->positioning_steps[selection.index];
            return {step.start_time_seconds, step.duration_seconds};
        }
        const auto& step = draft_->motion_steps[selection.index];
        return {step.start_time_seconds, step.duration_seconds};
    }

    std::pair<double, double> resizeRange(const Selection& selection, DragMode mode) const {
        const auto [start, duration] = timingFor(selection);
        const bool left = mode == DragMode::ResizeStart;
        const double end = start + duration;
        double minimum = kMinimumPositioningDurationSeconds;
        double maximum = left ? end : std::numeric_limits<double>::infinity();
        if (!selection.positioning) {
            const auto* policy = movement_lookup_(draft_->motion_steps[selection.index].movement_id);
            if (!policy) return {1.0, 0.0};
            minimum = policy->minimum_duration_seconds;
            maximum = std::min(maximum, policy->maximum_duration_seconds);
        }
        const auto count = selection.positioning ? draft_->positioning_steps.size() : draft_->motion_steps.size();
        for (std::size_t i = 0; i < count; ++i) {
            if (i == selection.index) continue;
            const auto [other_start, other_duration] = timingFor({selection.positioning, i});
            if (left && other_start < start)
                maximum = std::min(maximum, end - (other_start + other_duration));
            if (!left && other_start > start)
                maximum = std::min(maximum, other_start - start);
        }
        return {minimum, maximum};
    }

    void editDuration(const Selection& selection) {
        const auto [start, duration] = timingFor(selection);
        const auto [minimum, maximum] = resizeRange(selection, DragMode::ResizeEnd);
        if (minimum > maximum) {
            QMessageBox::information(this, "Edit duration", "Move the step to make room for its minimum duration.");
            return;
        }
        const auto value = editNumber(this, "Edit duration", "s", std::clamp(duration, minimum, maximum),
                                      minimum, maximum, 3);
        if (value && edit_handler_) edit_handler_(selection.positioning, selection.index, start, *value);
    }

    QString resizeLimitLabel(const Selection& selection, double desired, double minimum, double maximum) const {
        if (desired < minimum) return " (minimum duration)";
        if (desired <= maximum) return {};
        if (!selection.positioning) {
            const auto* policy = movement_lookup_(draft_->motion_steps[selection.index].movement_id);
            if (policy && std::abs(policy->maximum_duration_seconds - maximum) < 1e-9)
                return " (maximum duration)";
        }
        return " (timeline boundary)";
    }

    DragMode dragModeFor(const Selection& selection, const QPointF& point) const {
        const auto [start, duration] = timingFor(selection);
        const QRectF block = blockRect(selection.positioning, start, duration);
        const double handle_width =
            std::min(resizeHandleWidth(), block.width() / 3.0);
        const double left_distance = std::abs(point.x() - block.left());
        const double right_distance = std::abs(point.x() - block.right());
        if (left_distance <= handle_width && left_distance <= right_distance) {
            return DragMode::ResizeStart;
        }
        if (right_distance <= handle_width) return DragMode::ResizeEnd;
        return DragMode::Move;
    }

    double previewStart(bool positioning, std::size_t index, double fallback) const {
        return drag_ && drag_->selection.positioning == positioning &&
                       drag_->selection.index == index
                   ? drag_->preview_start
                   : fallback;
    }

    double previewDuration(bool positioning, std::size_t index, double fallback) const {
        return drag_ && drag_->selection.positioning == positioning && drag_->selection.index == index
                   ? drag_->preview_duration
                   : fallback;
    }

    void updateCursor(const QPointF& point) {
        const auto hit = hitAt(point);
        if (!hit) {
            unsetCursor();
            return;
        }
        setCursor(dragModeFor(*hit, point) == DragMode::Move
                      ? Qt::OpenHandCursor
                      : Qt::SizeHorCursor);
    }

    std::optional<Selection> hitAt(const QPointF& point) const {
        if (!draft_) return std::nullopt;
        for (std::size_t index = 0; index < draft_->motion_steps.size(); ++index) {
            const auto& step = draft_->motion_steps[index];
            if (blockRect(false, step.start_time_seconds,
                          step.duration_seconds).contains(point)) {
                return Selection{false, index};
            }
        }
        for (std::size_t index = 0; index < draft_->positioning_steps.size(); ++index) {
            const auto& step = draft_->positioning_steps[index];
            if (blockRect(true, step.start_time_seconds,
                          step.duration_seconds).contains(point)) {
                return Selection{true, index};
            }
        }
        return std::nullopt;
    }

    void drawEmptyHint(QPainter& painter, const QRect& lane, const QString& text) const {
        QFont font("IBM Plex Sans");
        font.setPixelSize(13);
        painter.setFont(font);
        painter.setPen(QColor("#6F7888"));
        painter.drawText(lane.adjusted(24, 0, -24, 0), Qt::AlignLeft | Qt::AlignVCenter, text);
    }

    void drawBlock(QPainter& painter, const QRectF& rect, const QRectF& visible, const QString& title,
                   const QString& detail, bool positioning, bool selected) const {
        const QColor fill(positioning ? "#173447" : "#343027");
        const QColor border(positioning ? "#4BA3D9" : "#D8B45B");
        painter.setBrush(fill);
        QPen pen(selected ? QColor("#F7F8FA") : border);
        if (selected && drag_ && drag_->invalid) pen.setColor(QColor("#F29A9B"));
        pen.setWidth(selected ? 2 : 1);
        painter.setPen(pen);
        painter.drawRoundedRect(rect, 8, 8);

        if (rect.width() >= 48) {
            QPen handle_pen(border);
            handle_pen.setWidth(2);
            painter.setPen(handle_pen);
            const double top = rect.top() + rect.height() * 0.25;
            const double bottom = rect.bottom() - rect.height() * 0.25;
            painter.drawLine(QPointF(rect.left() + 5.0, top),
                             QPointF(rect.left() + 5.0, bottom));
            painter.drawLine(QPointF(rect.right() - 5.0, top),
                             QPointF(rect.right() - 5.0, bottom));
        }

        // Keep labels in view even when a zoomed step spans several screens.
        const QRectF shown = rect.intersected(visible);
        const bool narrow = shown.width() < 48;
        QFont title_font("IBM Plex Sans");
        title_font.setPixelSize(narrow ? 11 : 14);
        title_font.setBold(true);
        painter.setFont(title_font);
        painter.setPen(QColor("#F4F6F9"));
        const QRectF content = narrow ? shown : shown.adjusted(10, 0, -10, 0);
        const int available = qFloor(content.width());
        if (available <= 0) return;
        QString label = title;
        if (painter.fontMetrics().horizontalAdvance(label) > available) {
            label.clear();
            for (const auto& word : title.split(' ', Qt::SkipEmptyParts))
                label += word.front().toUpper();
        }
        if (narrow) {
            painter.drawText(content, Qt::AlignCenter, label);
            return;
        }
        const double middle = content.center().y();
        painter.drawText(QRectF(content.left(), middle - 19, available, 20), Qt::AlignCenter,
                         painter.fontMetrics().elidedText(label, Qt::ElideRight, available));

        QFont detail_font("JetBrains Mono");
        detail_font.setPixelSize(11);
        painter.setFont(detail_font);
        painter.setPen(QColor(positioning ? "#A9D5EE" : "#E5D19B"));
        const QString sublabel = positioning && painter.fontMetrics().horizontalAdvance(detail) > available
                                   ? detail.section(" · ", 0, 0) : detail;
        painter.drawText(QRectF(content.left(), middle + 1, available, 18), Qt::AlignCenter,
                         painter.fontMetrics().elidedText(sublabel, Qt::ElideRight, available));
    }

    ports::driving::ForManagingDrills& drills_;
    double pixels_per_second_{kTimelinePixelsPerSecond};
    domain::Drill* draft_{};
    MovementLookup movement_lookup_;
    DropHandler drop_handler_;
    RemoveHandler remove_handler_;
    EditHandler edit_handler_;
    std::optional<Selection> selected_;
    std::optional<DragState> drag_;
    QTimer hold_timer_;
    QMenu step_menu_{this};
    QAction* edit_action_{};
};

MainWindow::MainWindow(ports::driving::ForManagingDrills& drills,
                       ports::driving::ForDrillOperation& control,
                       ports::driving::ForConfiguringRobot& configuring,
                       ports::driving::ForMonitoringRobot& monitoring,
                       QString backend_label, QWidget* parent)
    : QMainWindow(parent), drills_(drills), control_(control),
      configuring_(configuring), monitoring_(monitoring),
      movements_(drills.listMovements()) {
    setWindowTitle(QString("Fencing Robot — %1 backend").arg(backend_label));
    resize(1024, 600);

    setStyleSheet(R"(
        QMainWindow, QWidget { background: #101217; color: #E8EBF0;
            font-family: "IBM Plex Sans", "Noto Sans"; font-size: 14px; }
        QFrame#sidebar { background: #171A20; border-right: 1px solid #303540; }
        QLabel#brandMark { background: #F0C85A; color: #171A20; border-radius: 8px;
            font-size: 13px; font-weight: 800; padding: 8px; }
        QPushButton#navButton { background: transparent; color: #8F98A8; border: 0;
            border-left: 3px solid transparent; border-radius: 0; padding: 16px 12px;
            text-align: left; font-size: 12px; font-weight: 700; }
        QPushButton#navButton:hover { color: #F4F6F8; background: #1E222A; }
        QPushButton#navButton[active="true"] { color: #F4D374; background: #24231F;
            border-left-color: #F0C85A; }
        QFrame[role="panel"] { background: #171B22; border: 1px solid #303642;
            border-radius: 10px; }
        QLabel[role="sectionLabel"] { color: #A6B0C1; background: transparent; font-family: "JetBrains Mono";
            font-size: 11px; font-weight: 700; letter-spacing: 1px; }
        QLabel#pageTitle { color: #F6F7F9; font-size: 25px; font-weight: 750; }
        QLabel#subtle { color: #8E97A6; }
        QLabel#stateBadge { background: #262C35; color: #CFD5DE; border: 1px solid #3A424F;
            border-radius: 7px; padding: 7px 12px; font-family: "JetBrains Mono";
            font-size: 11px; font-weight: 700; }
        QPushButton { background: #232832; color: #E5E9EF; border: 1px solid #3A424F;
            border-radius: 7px; padding: 9px 14px; font-weight: 650; }
        QPushButton:hover { background: #2A303B; border-color: #596475; }
        QPushButton:pressed { background: #1D2129; }
        QPushButton:focus { border: 2px solid #F0C85A; }
        QPushButton[role="primary"] { background: #F0C85A; color: #171A20;
            border-color: #F0C85A; }
        QPushButton[role="primary"]:hover { background: #F6D778; }
        QPushButton[role="danger"], QPushButton[role="cancel"] {
            background: #3A2024; color: #F2B5BC; border-color: #704149; }
        QPushButton[role="danger"] { font-size: 12px; padding-left: 8px; padding-right: 8px; }
        QPushButton[role="motionCard"] {
            background: #26241F; color: #F3E7C4; border-color: #5F5335;
            text-align: left; padding: 3px 8px; font-size: 13px; }
        QPushButton[role="motionCard"]:hover { border-color: #D8B45B; background: #302C22; }
        QPushButton[role="positionCard"] { background: #162B39; color: #C9E8F8;
            border-color: #315C74; text-align: left; }
        QPushButton[role="positionCard"]:hover { border-color: #4BA3D9; }
        QPushButton[role]:disabled { color: #858C99; background: #1C2028; border-color: #303540; }
        QMenu#stepMenu::item { padding: 13px 20px; }
        QMenu#stepMenu::item:selected { background: #343A46; color: #F4D374; }
        QLineEdit, QComboBox { background: #11151B; color: #EDF0F4;
            border: 1px solid #3A414E; border-radius: 7px; padding: 9px 11px;
            min-height: 20px; selection-background-color: #6B592D; }
        QLineEdit:focus, QComboBox:focus { border: 2px solid #F0C85A; }
        QComboBox QAbstractItemView { background: #1B1F27; color: #E8EBF0;
            selection-background-color: #343A46; border: 1px solid #444C59; }
        QScrollArea { border: 0; background: transparent; }
        QSlider::groove:horizontal { height: 6px; border-radius: 3px; background: #3A424F; }
        QSlider::sub-page:horizontal { background: #D8B45B; border-radius: 3px; }
        QSlider::handle:horizontal { background: #F0C85A; width: 20px;
            border-radius: 10px; margin: -7px 0; }
        QSlider::handle:horizontal:focus { background: #F6D778; border: 1px solid white; }
        QScrollBar:horizontal { background: #14181E; height: 12px; }
        QScrollBar::handle:horizontal { background: #46505E; border-radius: 5px; min-width: 42px; }
        QScrollBar:vertical { background: #14181E; width: 12px; }
        QScrollBar::handle:vertical { background: #46505E; border-radius: 5px; min-height: 42px; }
        QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
    )");

    auto* root = new QWidget(this);
    auto* root_layout = new QHBoxLayout(root);
    root_layout->setContentsMargins(0, 0, 0, 0);
    root_layout->setSpacing(0);
    setCentralWidget(root);

    auto* sidebar = new QFrame;
    sidebar->setObjectName("sidebar");
    sidebar->setFixedWidth(176);
    auto* sidebar_layout = new QVBoxLayout(sidebar);
    sidebar_layout->setContentsMargins(14, 18, 14, 18);
    sidebar_layout->setSpacing(8);

    auto* brand_mark = new QLabel("FENCING ROBOT");
    brand_mark->setObjectName("brandMark");
    brand_mark->setAlignment(Qt::AlignCenter);
    brand_mark->setFixedHeight(52);
    sidebar_layout->addWidget(brand_mark);
    sidebar_layout->addSpacing(18);

    const QStringList nav_labels{"DRILLS", "REPOSITION", "MONITOR", "CONFIGURE"};
    for (int index = 0; index < nav_labels.size(); ++index) {
        auto* button = new QPushButton(nav_labels[index]);
        button->setObjectName("navButton");
        button->setProperty("active", index == 0);
        button->setMinimumHeight(62);
        button->setCursor(Qt::PointingHandCursor);
        button->setAccessibleName(nav_labels[index]);
        connect(button, &QPushButton::clicked, this,
                [this, index] { selectPage(index); });
        navigation_buttons_.push_back(button);
        sidebar_layout->addWidget(button);
    }
    sidebar_layout->addStretch();
    state_badge_ = new QLabel("IDLE");
    state_badge_->setObjectName("stateBadge");
    state_badge_->setAlignment(Qt::AlignCenter);
    sidebar_layout->addWidget(state_badge_);
    auto* emergency = actionButton("EMERGENCY STOP", "danger");
    emergency->setMinimumHeight(52);
    sidebar_layout->addWidget(emergency);
    root_layout->addWidget(sidebar);

    pages_ = new QStackedWidget;
    auto* content = new QVBoxLayout;
    content->setSpacing(0);
    composer_header_ = new QWidget;
    auto* title_row = new QHBoxLayout(composer_header_);
    title_row->setContentsMargins(14, 5, 14, 0);
    draft_title_ = new QLabel;
    draft_title_->setObjectName("pageTitle");
    draft_title_->setAccessibleName("Drill name");
    draft_title_->setTextFormat(Qt::PlainText);
    draft_title_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    title_row->addWidget(draft_title_, 1);
    backend_ = new QWidget;
    auto* backend_row = new QHBoxLayout(backend_);
    backend_row->setContentsMargins(0, 0, 0, 0);
    backend_row->addWidget(sectionLabel("BACKEND"));
    auto* backend_badge = new QLabel(backend_label.toUpper());
    backend_badge->setObjectName("stateBadge");
    backend_row->addWidget(backend_badge);
    title_row->addWidget(backend_);

    banner_ = new QWidget;
    auto* notice = new QHBoxLayout(banner_);
    notice->setContentsMargins(0, 0, 0, 0);
    banner_button_ = actionButton({});
    banner_button_->setObjectName("drillNotice");
    banner_button_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* dismiss = actionButton("×");
    dismiss->setAccessibleName("Dismiss notification");
    notice->addWidget(banner_button_, 1);
    notice->addWidget(dismiss);
    connect(dismiss, &QPushButton::clicked, this, &MainWindow::hideNotice);
    connect(banner_button_, &QPushButton::clicked, this, &MainWindow::openNotice);
    banner_->hide();
    title_row->addWidget(banner_, 3);
    content->addWidget(composer_header_);
    content->addWidget(pages_, 1);
    root_layout->addLayout(content, 1);

    // Drill editor page -----------------------------------------------------
    auto* drill_page = new QWidget;
    auto* drill_layout = new QVBoxLayout(drill_page);
    drill_layout->setContentsMargins(14, 6, 14, 6);
    drill_layout->setSpacing(5);

    auto* document_bar = new QHBoxLayout;
    auto* rename_button = actionButton("Rename");
    saved_drills_ = new QComboBox;
    saved_drills_->setMinimumWidth(150);
    saved_drills_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    saved_drills_->setAccessibleName("Saved drills");
    saved_drills_->setPlaceholderText("Select a drill");
    auto* new_button = actionButton("New");
    save_button_ = actionButton("Save drill", "primary");
    undo_button_ = actionButton("Undo changes");
    undo_button_->setToolTip("Discard all changes since the last save");
    delete_button_ = actionButton("Delete drill", "danger");
    document_bar->addWidget(saved_drills_, 1);
    document_bar->addWidget(new_button);
    document_bar->addWidget(rename_button);
    document_bar->addWidget(save_button_);
    document_bar->addWidget(undo_button_);
    document_bar->addWidget(delete_button_);
    drill_layout->addLayout(document_bar);

    auto* palette = new QFrame;
    palette->setProperty("role", "panel");
    palette->setMaximumHeight(250);
    auto* palette_layout = new QHBoxLayout(palette);
    palette_layout->setContentsMargins(10, 8, 10, 8);
    palette_layout->setSpacing(14);

    const auto place = [this](const QString& payload, QPoint global, bool finished) {
        timeline_->touchPlacement(payload, global, finished);
    };
    auto* motion_library = new QVBoxLayout;
    motion_library->setSpacing(6);
    motion_library->addWidget(sectionLabel("TAP TO APPEND · DRAG TO PLACE    |    MIN / DEFAULT / MAX (s)"));
    auto* motion_cards = new QWidget;
    auto* motion_grid = new QGridLayout(motion_cards);
    motion_grid->setContentsMargins(0, 0, 0, 0);
    motion_grid->setSpacing(5);
    int movement_index = 0;
    for (const auto& movement : movements_) {
        const QString id = QString::fromStdString(movement.id);
        const QString name = QString::fromStdString(movement.display_name);
        const QString range = QString("Min %1  ·  Default %2  ·  Max %3 s")
                                  .arg(movement.minimum_duration_seconds)
                                  .arg(movement.duration_seconds)
                                  .arg(movement.maximum_duration_seconds);
        const QString values = QString("%1 / %2 / %3")
                                   .arg(movement.minimum_duration_seconds)
                                   .arg(movement.duration_seconds)
                                   .arg(movement.maximum_duration_seconds);
        auto* card = new PaletteButton(name + "\n" + values, [id] { return "motion|" + id; }, place);
        card->setProperty("role", "motionCard");
        card->setToolTip(name + "\n" + range + "\nClick to append or drag onto the timeline");
        card->setAccessibleName(name);
        card->setAccessibleDescription(range);
        connect(card, &QPushButton::clicked, this,
                [this, id] { addMotionStep(id, nextMotionStart()); });
        motion_grid->addWidget(card, movement_index / 3, movement_index % 3);
        ++movement_index;
    }
    auto* motion_scroll = new QScrollArea;
    motion_scroll->setObjectName("motionLibrary");
    motion_scroll->setWidgetResizable(true);
    motion_scroll->setWidget(motion_cards);
    motion_scroll->setMinimumHeight(2 * 44 + motion_grid->spacing());
    motion_scroll->verticalScrollBar()->setStyleSheet("QScrollBar:vertical { width: 24px; }");
    motion_library->addWidget(motion_scroll, 1);
    palette_layout->addLayout(motion_library, 2);

    auto* positioning_library = new QVBoxLayout;
    positioning_library->setSpacing(6);
    positioning_library->addWidget(sectionLabel("POSITIONING · TAP OR DRAG"));
    const auto add_position_card = [this, positioning_library, place](const QString& name,
                                                               double direction) {
        auto* frame = new QFrame;
        frame->setProperty("role", "panel");
        auto* layout = new QGridLayout(frame);
        layout->setContentsMargins(7, 6, 7, 6);
        auto* speed = new NumberButton(name + " speed", "m/s", 0.15, 0.01, 2.00, 2);
        auto* drag_button = new PaletteButton(
            name, [speed, direction] {
                return QString("positioning|%1")
                    .arg(direction * speed->value(), 0, 'f', 3);
            }, place);
        drag_button->setProperty("role", "positionCard");
        drag_button->setToolTip(
            "Drag to schedule, then drag either end of the timeline block to set distance");
        drag_button->setAccessibleDescription(drag_button->toolTip());
        connect(drag_button, &QPushButton::clicked, this,
                [this, speed, direction] {
                    addPositioningStep(direction * speed->value(),
                                       kDefaultPositioningDurationSeconds,
                                       nextPositioningStart());
                });
        layout->addWidget(drag_button, 0, 0);
        layout->addWidget(speed, 0, 1);
        positioning_library->addWidget(frame, 1);
    };
    add_position_card("Forward", 1.0);
    add_position_card("Backward", -1.0);
    palette_layout->addLayout(positioning_library, 1);
    drill_layout->addWidget(palette, 4);

    auto* timeline_header = new QHBoxLayout;
    auto* timeline_label = sectionLabel("TIMELINE");
    timeline_label->setToolTip("Drag to move a step or drag either end to resize. Double-click a motion to edit duration.\n"
                               "Press and hold or right-click a step for more options.");
    timeline_header->addWidget(timeline_label);
    timeline_summary_ = new QLabel;
    timeline_summary_->setObjectName("subtle");
    timeline_summary_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    timeline_header->addWidget(timeline_summary_, 1);
    auto* zoom = new QSlider(Qt::Horizontal);
    zoom->setAccessibleName("Timeline zoom");
    zoom->setRange(40, 300);
    zoom->setSingleStep(5);
    zoom->setPageStep(20);
    zoom->setValue(100);
    zoom->setMinimumHeight(32);
    zoom->setMinimumWidth(160);
    auto* zoom_value = new QLabel("100%");
    zoom_value->setMinimumWidth(zoom_value->fontMetrics().horizontalAdvance("300%"));
    timeline_header->addWidget(sectionLabel("ZOOM"));
    timeline_header->addWidget(zoom);
    timeline_header->addWidget(zoom_value);
    drill_layout->addLayout(timeline_header);

    timeline_ = new DrillTimelineWidget(drills_,
        [this](const std::string& movement_id) { return movementFor(movement_id); });
    timeline_->setDropHandler(
        [this](bool positioning, const QString& id, double speed, double duration,
               double start) {
            return positioning ? addPositioningStep(speed, duration, start)
                               : addMotionStep(id, start);
        });
    timeline_->setRemoveHandler(
        [this](bool positioning, std::size_t index) {
            removeTimelineStep(positioning, index);
        });
    timeline_->setEditHandler(
        [this](bool positioning, std::size_t index, double start, double duration) {
            return editTimelineStep(positioning, index, start, duration);
        });
    auto* timeline_scroll = new QScrollArea;
    timeline_scroll->setWidget(timeline_);
    timeline_scroll->setWidgetResizable(true);
    timeline_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    timeline_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* scroll_bar = timeline_scroll->horizontalScrollBar();
    // Recenter text on the visible portion of long steps after scrolling.
    connect(scroll_bar, &QScrollBar::valueChanged, timeline_, qOverload<>(&QWidget::update));
    timeline_scroll->setMinimumHeight(timeline_->minimumHeight() + scroll_bar->sizeHint().height());
    drill_layout->addWidget(timeline_scroll, 5);
    connect(zoom, &QSlider::valueChanged, this, [this, zoom_value, scroll_bar](int percent) {
        // Keep the same time aligned with the lane labels when already scrolled.
        const double offset_seconds = scroll_bar->value() / timeline_->pixelsPerSecond();
        timeline_->setZoomPercent(percent);
        scroll_bar->setValue(qRound(offset_seconds * timeline_->pixelsPerSecond()));
        zoom_value->setText(QString("%1%").arg(percent));
    });

    auto* run_bar = new QHBoxLayout;
    start_button_ = actionButton("Start selected drill", "primary");
    pause_button_ = actionButton("Pause");
    resume_button_ = actionButton("Resume");
    cancel_button_ = actionButton("Cancel", "cancel");
    auto* reset_button = actionButton("Reset robot");
    run_bar->addWidget(start_button_);
    run_bar->addWidget(pause_button_);
    run_bar->addWidget(resume_button_);
    run_bar->addWidget(cancel_button_);
    run_bar->addWidget(reset_button);
    run_bar->addStretch();
    drill_layout->addLayout(run_bar);
    pages_->addWidget(drill_page);

    // Manual repositioning page -------------------------------------------
    auto* reposition_page = new QWidget;
    auto* reposition_layout = new QVBoxLayout(reposition_page);
    reposition_layout->setContentsMargins(28, 24, 28, 24);
    auto* reposition_title = new QLabel("Manual repositioning");
    reposition_title->setObjectName("pageTitle");
    reposition_layout->addWidget(reposition_title);
    auto* reposition_help = new QLabel(
        "Adjust distance between drills. Positive values move forward, negative values move backward.");
    reposition_help->setObjectName("subtle");
    reposition_help->setWordWrap(true);
    reposition_layout->addWidget(reposition_help);
    auto* reposition_panel = new QFrame;
    reposition_panel->setProperty("role", "panel");
    auto* reposition_form = new QFormLayout(reposition_panel);
    auto* distance = new NumberButton("Axial distance", "m", 0.0, -1.0, 1.0, 2);
    auto* move_axial = actionButton("Move axial", "primary");
    auto* rotation = new NumberButton("Rotation", "°", 0.0, -360.0, 360.0, 1);
    auto* rotate = actionButton("Rotate base");
    reposition_form->addRow("Axial distance", distance);
    reposition_form->addRow(QString{}, move_axial);
    reposition_form->addRow("Rotation", rotation);
    reposition_form->addRow(QString{}, rotate);
    reposition_layout->addWidget(reposition_panel);
    reposition_layout->addStretch();
    pages_->addWidget(reposition_page);

    // Monitoring page ------------------------------------------------------
    auto* monitoring_page = new QWidget;
    auto* monitoring_layout = new QVBoxLayout(monitoring_page);
    monitoring_layout->setContentsMargins(28, 24, 28, 24);
    auto* monitoring_title = new QLabel("Robot monitor");
    monitoring_title->setObjectName("pageTitle");
    monitoring_layout->addWidget(monitoring_title);
    auto* status_panel = new QFrame;
    status_panel->setProperty("role", "panel");
    auto* status_layout = new QVBoxLayout(status_panel);
    status_ = new QLabel;
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status_layout->addWidget(status_);
    auto* status_button = actionButton("Refresh status");
    status_layout->addWidget(status_button, 0, Qt::AlignLeft);
    auto* status_scroll = new QScrollArea;
    status_scroll->setWidgetResizable(true);
    status_scroll->setWidget(status_panel);
    monitoring_layout->addWidget(status_scroll);
    pages_->addWidget(monitoring_page);

    // Configuration page ---------------------------------------------------
    auto* configuration_page = new QWidget;
    auto* configuration_layout = new QVBoxLayout(configuration_page);
    configuration_layout->setContentsMargins(28, 24, 28, 24);
    auto* configuration_title = new QLabel("Robot configuration");
    configuration_title->setObjectName("pageTitle");
    configuration_layout->addWidget(configuration_title);
    auto* configuration_panel = new QFrame;
    configuration_panel->setProperty("role", "panel");
    auto* configuration_form = new QFormLayout(configuration_panel);
    handedness_ = new QComboBox;
    handedness_->addItems({"Select handedness", "Left", "Right"});
    auto* apply_handedness = actionButton("Apply handedness", "primary");
    auto* calibrate = actionButton("Simulate calibration");
    configuration_form->addRow("Robot handedness", handedness_);
    configuration_form->addRow(QString{}, apply_handedness);
    configuration_form->addRow("Motor ranges", calibrate);
    configuration_layout->addWidget(configuration_panel);
    auto* configuration_note = new QLabel(
        "Physical handedness validation and stored per-motor calibration are not implemented.");
    configuration_note->setObjectName("subtle");
    configuration_note->setWordWrap(true);
    configuration_layout->addWidget(configuration_note);
    configuration_layout->addStretch();
    pages_->addWidget(configuration_page);

    connect(rename_button, &QPushButton::clicked, this, [this] {
        if (auto name = editName(this, QString::fromStdString(draft_.name))) {
            draft_.name = name->toStdString();
            updateDraftState();
        }
    });
    connect(saved_drills_, &QComboBox::currentIndexChanged, this, &MainWindow::switchDrill);
    connect(new_button, &QPushButton::clicked, this, [this] { switchDrill(-1); });
    connect(save_button_, &QPushButton::clicked, this, &MainWindow::saveDrill);
    connect(undo_button_, &QPushButton::clicked, this, &MainWindow::restoreDraft);
    connect(delete_button_, &QPushButton::clicked, this, &MainWindow::deleteDrill);
    connect(start_button_, &QPushButton::clicked, this, [this] {
        if (draft_modified_ && !saveDrill()) return;
        runCommand(false);
    });
    connect(pause_button_, &QPushButton::clicked, this, [this] {
        if (!control_.pauseDrill()) showFailure("Pause drill");
        refreshStatus();
    });
    connect(resume_button_, &QPushButton::clicked, this, [this] {
        if (!control_.resumeDrill()) showFailure("Resume drill");
        refreshStatus();
    });
    connect(reset_button, &QPushButton::clicked, this, [this] {
        runCommand(true);
    });
    connect(cancel_button_, &QPushButton::clicked, this, [this] {
        if (!control_.cancelDrill()) showFailure("Cancel drill");
        refreshStatus();
    });
    connect(emergency, &QPushButton::clicked, this, [this] {
        const auto response = QMessageBox::warning(
            this, "Emergency stop",
            "Latch the software emergency-stop state? This demonstration is not a safety-rated stop.",
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (response == QMessageBox::Yes) control_.requestEmergencyStop();
        refreshStatus();
    });
    connect(move_axial, &QPushButton::clicked, this, [this, distance] {
        if (!control_.requestManualAxialMovement(distance->value())) {
            showFailure("Move axial");
        }
        refreshStatus();
    });
    connect(rotate, &QPushButton::clicked, this, [this, rotation] {
        if (!control_.requestManualRotation(rotation->value())) showFailure("Rotate base");
        refreshStatus();
    });
    connect(apply_handedness, &QPushButton::clicked, this, [this] {
        auto hand = domain::Handedness::Unknown;
        if (handedness_->currentIndex() == 1) hand = domain::Handedness::Left;
        if (handedness_->currentIndex() == 2) hand = domain::Handedness::Right;
        if (!configuring_.configureHandedness(hand)) showFailure("Configure handedness");
        refreshStatus();
    });
    connect(calibrate, &QPushButton::clicked, this, [this] {
        if (!configuring_.calibrateRobot()) showFailure("Calibrate");
        refreshStatus();
    });
    connect(status_button, &QPushButton::clicked, this, [this] { refreshStatus(); });

    refreshSavedDrills();
    switchDrill(library_.empty() ? -1 : 0);
    refreshStatus();

    auto* status_refresh = new QTimer(this);
    connect(status_refresh, &QTimer::timeout, this, [this] { refreshStatus(); });
    status_refresh->start(250);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    event->ignore();
    if (close_pending_) return;

    // The modal event loop continues to process remote requests.
    close_pending_ = true;
    control_.setShutdownPending(true);
    if (confirmShutdown(this)) {
        event->accept();
    } else {
        control_.setShutdownPending(false);
        close_pending_ = false;
    }
}

const domain::MovementDefinition* MainWindow::movementFor(const std::string& id) const {
    const auto it = std::ranges::find(movements_, id, &domain::MovementDefinition::id);
    return it == movements_.end() ? nullptr : &*it;
}

bool MainWindow::addMotionStep(const QString& movement_id, double start_time_seconds) {
    const auto* movement = movementFor(movement_id.toStdString());
    if (!movement) return false;
    const domain::MotionStep step{movement->id, start_time_seconds, movement->duration_seconds};
    if (auto issue = drills_.validateStep(draft_, step); !issue.empty()) {
        QMessageBox::warning(this, "Cannot schedule motion", QString::fromStdString(issue));
        return false;
    }
    draft_.motion_steps.push_back(step);
    std::ranges::sort(draft_.motion_steps, {}, &domain::MotionStep::start_time_seconds);
    refreshEditor();
    return true;
}

bool MainWindow::addPositioningStep(double speed_mps, double duration_seconds, double start_time_seconds) {
    const domain::PositioningStep step{start_time_seconds, speed_mps, duration_seconds};
    if (auto issue = drills_.validateStep(draft_, step); !issue.empty()) {
        QMessageBox::warning(this, "Cannot schedule positioning", QString::fromStdString(issue));
        return false;
    }
    draft_.positioning_steps.push_back(step);
    std::ranges::sort(draft_.positioning_steps, {}, &domain::PositioningStep::start_time_seconds);
    refreshEditor();
    return true;
}

bool MainWindow::editTimelineStep(bool positioning, std::size_t index, double start, double duration) {
    const auto edit = [&](auto& steps) {
        if (index >= steps.size()) return false;
        auto candidate = steps[index];
        candidate.start_time_seconds = start;
        candidate.duration_seconds = duration;
        if (auto issue = drills_.validateStep(draft_, candidate, index); !issue.empty()) {
            QMessageBox::warning(this, "Cannot edit step", QString::fromStdString(issue));
            return false;
        }
        steps[index] = candidate;
        std::ranges::sort(steps, {}, &decltype(candidate)::start_time_seconds);
        return true;
    };
    if (!(positioning ? edit(draft_.positioning_steps) : edit(draft_.motion_steps))) return false;
    refreshEditor();
    return true;
}

void MainWindow::removeTimelineStep(bool positioning, std::size_t index) {
    if (positioning) {
        if (index < draft_.positioning_steps.size()) {
            draft_.positioning_steps.erase(draft_.positioning_steps.begin() + index);
        }
    } else if (index < draft_.motion_steps.size()) {
        draft_.motion_steps.erase(draft_.motion_steps.begin() + index);
    }
    refreshEditor();
}

double MainWindow::nextMotionStart() const {
    double next = 0.0;
    for (const auto& step : draft_.motion_steps) {
        next = std::max(next, step.start_time_seconds + step.duration_seconds);
    }
    // Append directly at the previous end, including durations between grid marks.
    return next;
}

double MainWindow::nextPositioningStart() const {
    double next = 0.0;
    for (const auto& step : draft_.positioning_steps) {
        next = std::max(next, step.start_time_seconds + step.duration_seconds);
    }
    return std::ceil(next / kTimelineSnapSeconds) * kTimelineSnapSeconds;
}

void MainWindow::switchDrill(int index) {
    // Saving a renamed drill can reorder the list. Keep the requested drill by value.
    auto next = index < 0 ? domain::Drill{.name = "Unnamed drill"} : library_.at(index);
    if (draft_modified_) {
        const QSignalBlocker blocker(saved_drills_);
        saved_drills_->setCurrentIndex(saved_drills_->findData(QString::fromStdString(saved_draft_.id)));
        const auto choice = QMessageBox::question(this, "Unsaved changes",
            "Save changes to the current drill before switching?",
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
        if (choice == QMessageBox::Save) {
            if (!saveDrill()) return;
        } else if (choice != QMessageBox::Discard) {
            return;
        }
    }
    saved_draft_ = std::move(next);
    restoreDraft();
}

void MainWindow::restoreDraft() {
    const QSignalBlocker block_selection(saved_drills_);
    draft_ = saved_draft_;
    saved_drills_->setCurrentIndex(saved_drills_->findData(QString::fromStdString(draft_.id)));
    refreshEditor();
}

void MainWindow::updateDraftState() {
    draft_modified_ = draft_.name != saved_draft_.name || !sameTimeline(draft_, saved_draft_);
    draft_title_->setText((draft_modified_ ? "* " : "") + QString::fromStdString(draft_.name));
    draft_title_->setToolTip(draft_title_->text());
    save_button_->setEnabled(draft_modified_);
    undo_button_->setEnabled(draft_modified_);
    delete_button_->setEnabled(!saved_draft_.id.empty());
    control_.selectDrill(saved_draft_.id, draft_modified_);
    start_button_->setText(draft_modified_ ? "Save and start selected drill" : "Start selected drill");
}

bool MainWindow::saveDrill() {
    const QString name = QString::fromStdString(draft_.name).trimmed();
    auto candidate = draft_;
    candidate.name = name.toStdString();
    if (candidate.id.empty()) {
        QString slug = name.toLower();
        slug.replace(QRegularExpression("[^a-z0-9]+"), "_");
        slug = slug.trimmed();
        if (slug.isEmpty()) slug = "drill";
        candidate.id = QString("%1_%2")
                        .arg(slug)
                        .arg(QDateTime::currentMSecsSinceEpoch())
                        .toStdString();
    }

    if (!drills_.saveDrill(candidate)) {
        showFailure("Save drill");
        return false;
    }
    saved_draft_ = std::move(candidate);
    refreshSavedDrills();
    restoreDraft();
    return true;
}

void MainWindow::deleteDrill() {
    if (saved_draft_.id.empty()) return;
    QMessageBox confirm(QMessageBox::Warning, "Delete drill",
        QString("Permanently delete “%1”?").arg(QString::fromStdString(saved_draft_.name)),
        QMessageBox::Cancel, this);
    confirm.setTextFormat(Qt::PlainText);
    if (draft_modified_) confirm.setInformativeText("Unsaved changes will also be lost.");
    auto* remove = confirm.addButton("Delete drill", QMessageBox::DestructiveRole);
    confirm.setDefaultButton(QMessageBox::Cancel);
    confirm.exec();
    if (confirm.clickedButton() != remove) return;
    if (!drills_.deleteDrill(saved_draft_.id)) {
        showFailure("Delete drill");
        return;
    }
    // Do not silently make a different drill the target of a remote Start.
    saved_draft_ = {.name = "Unnamed drill"};
    refreshSavedDrills();
    restoreDraft();
}

void MainWindow::refreshEditor() {
    updateDraftState();
    timeline_->setDraft(&draft_);
    double duration = 0.0;
    for (const auto& step : draft_.motion_steps) {
        duration = std::max(duration,
                            step.start_time_seconds + step.duration_seconds);
    }
    for (const auto& step : draft_.positioning_steps) {
        duration = std::max(duration,
                            step.start_time_seconds + step.duration_seconds);
    }
    QString issue;
    for (std::size_t i = 0; i < draft_.motion_steps.size(); ++i) {
        const auto error = drills_.validateStep(draft_, draft_.motion_steps[i], i);
        if (!error.empty()) {
            issue = QString("Review motion %1 — %2").arg(i + 1).arg(QString::fromStdString(error));
            break;
        }
    }
    const QString summary = QString("%1 motions · %2 base steps · %3 s   |   Leave gaps for pauses")
                                .arg(draft_.motion_steps.size())
                                .arg(draft_.positioning_steps.size())
                                .arg(duration, 0, 'g', 6);
    timeline_summary_->setText(issue.isEmpty() ? summary : issue);
    timeline_summary_->setToolTip(issue.isEmpty() ? summary : issue + "\n" + summary);
}

void MainWindow::refreshSavedDrills() {
    const QSignalBlocker blocker(saved_drills_);
    library_ = drills_.listDrills();
    saved_drills_->clear();
    for (const auto& drill : library_) {
        saved_drills_->addItem(QString::fromStdString(drill.name),
                               QString::fromStdString(drill.id));
    }
}

void MainWindow::setRemoteStatus(const QString& message) {
    remote_status_ = message;
    refreshStatus();
}

void MainWindow::refreshStatus() {
    const auto status = monitoring_.checkRobotStatus();
    const QString hand = status.configuration.handedness == domain::Handedness::Left
                             ? "Left"
                         : status.configuration.handedness == domain::Handedness::Right
                             ? "Right"
                             : "Unknown";
    state_badge_->setText(drillStateLabel(status.drill_state));
    const bool running = status.drill_state == domain::DrillState::Running;
    pause_button_->setEnabled(running);
    cancel_button_->setEnabled(running);
    resume_button_->setEnabled(status.drill_state == domain::DrillState::Paused);
    status_->setText(
        QString("DRILL STATE\n%1\n\nROBOT CONFIGURATION\nHandedness: %2\n"
                "Calibration: %3\n\nPOWER\n%4% available (simulated)\n\n"
                "HARDWARE HEALTH\n%5 (simulated)\n\nMANUAL MOVEMENT\n%6\n\nREMOTE API\n%7\n\nLAST MESSAGE\n%8")
            .arg(domain::toString(status.drill_state))
            .arg(hand)
            .arg(status.configuration.calibrated ? "Complete (simulated)" : "Required")
            .arg(status.power.charge_percent, 0, 'f', 1)
            .arg(status.health.healthy ? "Healthy" : "Fault")
            .arg(domain::toString(status.manual_state))
            .arg(remote_status_)
            .arg(QString::fromStdString(status.last_error.empty() ? "None" : status.last_error)));
    if (status.run_number != seen_run_ || status.drill_state == domain::DrillState::Starting) {
        hideNotice();
        seen_run_ = status.run_number;
    }
    if (!status.timing_warnings.empty() && reported_run_ != status.run_number) {
        QStringList rows;
        for (const auto& warning : status.timing_warnings) {
            QString row = QString("%1 %2 %3 — dispatched at %4 s (planned %5 s), requested duration %6 s, app observed %7 s")
                .arg(QString::fromStdString(warning.lane)).arg(warning.step_number)
                .arg(movementLabel(warning.movement_id)).arg(warning.observed_start, 0, 'f', 3)
                .arg(warning.scheduled_start, 0, 'f', 3).arg(warning.requested_duration, 0, 'f', 3)
                .arg(warning.observed_duration, 0, 'f', 3);
            if (warning.backend_duration)
                row += QString(" · backend measured %1 s").arg(*warning.backend_duration, 0, 'f', 3);
            if (warning.held_next_step) row += " · next step waited";
            rows << row;
        }
        reported_run_ = status.run_number;
        last_timing_report_ = rows.join('\n');
        if (!timing_muted_)
            showNotice(false, QString("Timing warning · %1 %2 affected").arg(rows.size())
                                  .arg(rows.size() == 1 ? "step" : "steps"),
                       last_timing_report_);
    }
    if (!last_timing_report_.isEmpty())
        status_->setText(status_->text() + "\n\nLAST TIMING WARNING\n" + last_timing_report_);
    if (const auto& failure = status.last_drill_failure) {
        const auto diagnostic = QString::fromStdString(failure->diagnostic);
        status_->setText(status_->text() + "\n\nLAST DRILL FAILURE\n" + diagnostic);
        if (seen_failure_ != failure->sequence && failure->run_number == status.run_number)
            showNotice(true, failureSummary(diagnostic), diagnostic);
        seen_failure_ = failure->sequence;
    }
}

void MainWindow::runCommand(bool reset) {
    const auto previous = seen_failure_;
    const bool accepted = reset ? control_.resetDrill() : control_.startCurrentDrill();
    refreshStatus();
    // A refused command (for instance, no selection) is not a playback failure.
    if (!accepted && previous == seen_failure_)
        showNotice(true, reset ? "Cannot reset" : "Cannot start drill",
                   QString::fromStdString(monitoring_.checkRobotStatus().last_error));
}

void MainWindow::showNotice(bool failure, const QString& summary, const QString& report) {
    failure_notice_ = failure;
    notice_details_ = report;
    banner_button_->setText(summary + "   ·   Tap for details");
    banner_button_->setStyleSheet(failure
        ? "QPushButton { background: #862935; color: white; border-color: #e87380; }"
        : "QPushButton { background: #f0c85a; color: #171a20; border-color: #ffe699; }");
    backend_->hide();
    banner_->show();
    composer_header_->show();
}

void MainWindow::hideNotice() {
    banner_->hide();
    backend_->show();
    composer_header_->setVisible(pages_->currentIndex() == 0);
}

void MainWindow::openNotice() {
    QDialog dialog(this);
    dialog.setWindowTitle(failure_notice_ ? "Drill error" : "Timing warning");
    dialog.resize(670, 360);
    auto* layout = new QVBoxLayout(&dialog);
    auto* heading = new QLabel(failure_notice_ ? "Drill error" : "Drill completed with timing differences");
    heading->setObjectName("pageTitle");
    layout->addWidget(heading);
    auto* report = new QPlainTextEdit(notice_details_);
    report->setReadOnly(true);
    layout->addWidget(report);
    auto* actions = new QHBoxLayout;
    if (!failure_notice_) {
        auto* mute = actionButton("Mute for this session");
        connect(mute, &QPushButton::clicked, &dialog, [this, &dialog] {
            timing_muted_ = true;
            if (!failure_notice_) hideNotice();
            dialog.accept();
        });
        actions->addWidget(mute);
    }
    auto* ok = actionButton("OK", "primary");
    ok->setDefault(true);
    connect(ok, &QPushButton::clicked, &dialog, &QDialog::accept);
    actions->addWidget(ok);
    layout->addLayout(actions);
    dialog.exec();
}

void MainWindow::selectPage(int index) {
    if (index < 0 || index >= pages_->count()) return;
    pages_->setCurrentIndex(index);
    draft_title_->setVisible(index == 0);
    composer_header_->setVisible(index == 0 || !banner_->isHidden());
    for (int button_index = 0;
         button_index < static_cast<int>(navigation_buttons_.size()); ++button_index) {
        auto* button = navigation_buttons_[button_index];
        button->setProperty("active", button_index == index);
        button->style()->unpolish(button);
        button->style()->polish(button);
    }
}

void MainWindow::showFailure(const QString& action) {
    const auto state = monitoring_.checkRobotStatus();
    QMessageBox::warning(
        this, action,
        QString::fromStdString(state.last_error.empty() ? "Operation was not accepted"
                                                        : state.last_error));
}

} // namespace fencing::ui
