#pragma once

namespace lingmu::common {

// 从模型输入坐标还原到原画面时，先减去补边，再除以缩放比例。
struct LetterboxTransform {
    float scale = 1.0F;
    int left = 0;
    int top = 0;
};

}  // namespace lingmu::common
