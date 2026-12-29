/* MPL 2.0 - style/values/specified/position
 *
 * Позиции и смещения CSS Values & Units
 * (перевод servo/components/style/values/specified/position.rs).
 */
#pragma once

#include "style/values/specified/length.hpp"

namespace style::values::specified {

struct Position2D {
  LengthPercentage horizontal{LengthPercentage::percent(50.0f)};
  LengthPercentage vertical{LengthPercentage::percent(50.0f)};
};

}  // namespace style::values::specified
