#pragma once

#include "control_math.h"
#include "manual_control_command.h"

#include <cstdint>

namespace lingmu {

class ControlContext;

class ControlStrategy {
public:
    virtual ~ControlStrategy() = default;
    virtual Velocity execute(const ControlContext& context, std::int64_t now_us) = 0;
};

}  // namespace lingmu
