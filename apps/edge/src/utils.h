#pragma once

#include <cstddef>
#include <mutex>

namespace lingmu {

/**
 * @brief 矩形 / 方框
 * @note 左上角(0, 0), X坐标向右递增, Y坐标向下递增
 */
class Rect{
public:
    int left_upper_x;
    int left_upper_y;
    int right_lower_x;
    int right_lower_y;
    int width() const { return right_lower_x - left_upper_x + 1; }
    int height() const { return right_lower_y - left_upper_y + 1; }
};

}
