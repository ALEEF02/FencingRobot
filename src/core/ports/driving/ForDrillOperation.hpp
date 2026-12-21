#pragma once
#include "core/domain/Types.hpp"

namespace fencing::ports::driving {
class ForDrillOperation {
public:
    virtual ~ForDrillOperation() = default;
    virtual domain::DrillState drillState() const = 0;
    virtual void setShutdownPending(bool pending) = 0;
    virtual bool startDrill(const std::string& drill_id) = 0;
    virtual void selectDrill(const std::string& drill_id, bool unsaved) = 0;
    virtual bool cancelDrill() = 0;
    virtual bool pauseDrill() = 0;
    virtual bool resumeDrill() = 0;
    virtual bool startCurrentDrill() = 0;
    virtual bool resetDrill() = 0;
    virtual bool requestManualAxialMovement(double distance_m) = 0;
    virtual bool requestManualRotation(double degrees) = 0;
    virtual void requestEmergencyStop() = 0;
};
} // namespace fencing::ports::driving
