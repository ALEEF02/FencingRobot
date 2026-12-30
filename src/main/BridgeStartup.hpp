#pragma once

#include "adapters/motion/LeRobotMotionAdapter.hpp"

namespace fencing {
bool awaitBridge(adapters::LeRobotMotionAdapter& bridge, bool hardware_requested);
}
