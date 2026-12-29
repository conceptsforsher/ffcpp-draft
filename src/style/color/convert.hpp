/* MPL 2.0 - style/color
 *
 * Преобразование цветовых пространств и парсер CSS Color Level 4
 * (перевод servo/components/style/color/convert.rs и mix.rs).
 */
#pragma once

#include <optional>
#include <string_view>

#include "style/color/types.hpp"

namespace style::color {

// Поиск среди всех 148 именованных цветов CSS Color 4 (+ transparent).
std::optional<RGBAColor> lookup_named_color(std::string_view name);

// Разбор полного CSS-цвета (#rgb, #rgba, #rrggbb, #rrggbbaa, named, rgb(),
// rgba(), hsl(), hsla(), hwb(), oklab(), oklch(), lab(), color-mix()).
std::optional<RGBAColor> parse_css_color(std::string_view input);

// Преобразования пространств CSS Color 4.
HSLColor rgb_to_hsl(float r, float g, float b, float a = 1.0f) noexcept;
RGBAColor hsl_to_rgb(float h, float s, float l, float a = 1.0f) noexcept;
RGBAColor hwb_to_rgb(float h, float w, float b, float a = 1.0f) noexcept;

float srgb_to_linear(float c) noexcept;
float linear_to_srgb(float c) noexcept;

OklabColor rgb_to_oklab(const RGBAColor& c) noexcept;
RGBAColor oklab_to_rgb(const OklabColor& c) noexcept;

OklchColor oklab_to_oklch(const OklabColor& c) noexcept;
OklabColor oklch_to_oklab(const OklchColor& c) noexcept;

LabColor rgb_to_lab(const RGBAColor& c) noexcept;
RGBAColor lab_to_rgb(const LabColor& c) noexcept;

// Интерполяция и color-mix() (CSS Color 5) в заданном цветовом пространстве.
RGBAColor mix_colors(const RGBAColor& c1, float weight1,
                     const RGBAColor& c2, float weight2,
                     ColorSpace space = ColorSpace::Oklab) noexcept;

}  // namespace style::color
