#pragma once

#include "control_strategy.h"

namespace lingmu {

class ManualControlStrategy final : public ControlStrategy {
public:
    Velocity execute(const ControlContext& context, std::int64_t now_us) override;
};

}  // namespace lingmu
