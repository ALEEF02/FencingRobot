#pragma once

#include "core/ports/driving/ForConfiguringRobot.hpp"
#include "core/ports/driving/ForDrillOperation.hpp"
#include "core/ports/driving/ForManagingDrills.hpp"
#include "core/ports/driving/ForMonitoringRobot.hpp"
#include <QMainWindow>
#include <QString>
#include <cstddef>
#include <vector>

class QComboBox;
class QLabel;
class QPushButton;
class QStackedWidget;

namespace fencing::ui {

class DrillTimelineWidget;

// Qt is only in this DRIVING ADAPTER. No Qt types cross into src/core.
class MainWindow final : public QMainWindow {
public:
    MainWindow(ports::driving::ForManagingDrills& drills,
               ports::driving::ForDrillOperation& control,
               ports::driving::ForConfiguringRobot& configuring,
               ports::driving::ForMonitoringRobot& monitoring,
               QString backend_label,
               QWidget* parent = nullptr);
    void setRemoteStatus(const QString& message);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    bool addMotionStep(const QString& movement_id, double start_time_seconds);
    bool addPositioningStep(double speed_mps, double duration_seconds,
                            double start_time_seconds);
    bool editTimelineStep(bool positioning, std::size_t index,
                          double start_time_seconds, double duration_seconds);
    void removeTimelineStep(bool positioning, std::size_t index);
    void switchDrill(int index);
    void restoreDraft();
    bool saveDrill();
    void deleteDrill();
    void updateDraftState();
    void refreshEditor();
    void refreshStatus();
    void showNotice(bool failure, const QString& summary, const QString& report);
    void openNotice();
    void hideNotice();
    void runCommand(bool reset);
    void refreshSavedDrills();
    void selectPage(int index);
    void showFailure(const QString& action);
    const domain::MovementDefinition* movementFor(const std::string& movement_id) const;
    double nextMotionStart() const;
    double nextPositioningStart() const;

    ports::driving::ForManagingDrills& drills_;
    ports::driving::ForDrillOperation& control_;
    ports::driving::ForConfiguringRobot& configuring_;
    ports::driving::ForMonitoringRobot& monitoring_;
    std::vector<domain::MovementDefinition> movements_;
    std::vector<QPushButton*> navigation_buttons_;
    QStackedWidget* pages_{};
    QComboBox* saved_drills_{};
    std::vector<domain::Drill> library_;
    QComboBox* handedness_{};
    QWidget* composer_header_{};
    QWidget* backend_{};
    QLabel* draft_title_{};
    QWidget* banner_{};
    QPushButton* banner_button_{};
    bool failure_notice_{};
    QString notice_details_;
    QString last_timing_report_;
    std::size_t seen_failure_{};
    std::size_t seen_run_{};
    DrillTimelineWidget* timeline_{};
    QLabel* timeline_summary_{};
    QLabel* state_badge_{};
    QLabel* status_{};
    QString remote_status_;
    QPushButton* start_button_{};
    QPushButton* pause_button_{};
    QPushButton* resume_button_{};
    QPushButton* cancel_button_{};
    QPushButton* save_button_{};
    QPushButton* undo_button_{};
    QPushButton* delete_button_{};
    bool draft_modified_{};
    bool timing_muted_{};
    bool close_pending_{};
    std::size_t reported_run_{};
    domain::Drill draft_;
    domain::Drill saved_draft_;
};

} // namespace fencing::ui
