#pragma once

#include <cstdint>

namespace lingmu::common {

// 板内通信统一使用域 0；发送端和接收端使用相同的话题名与消息类型。
inline constexpr std::uint32_t kDdsDomainId = 0;
inline constexpr char kDetectionTopicName[] = "lingmu_detection_result";
inline constexpr char kFrameTopicName[] = "lingmu_frame_descriptor";

}  // namespace lingmu::common
