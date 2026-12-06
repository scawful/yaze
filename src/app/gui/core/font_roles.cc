#include "app/gui/core/font_roles.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "imgui/imgui_internal.h"

namespace yaze {
namespace gui {

namespace {

constexpr float kDefaultFallbackBaseSize = 16.0f;
constexpr float kScaleEpsilon = 1e-4f;

float ResolveEffectiveFontScale() {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr) {
    return 1.0f;
  }
  const ImGuiStyle& style = ImGui::GetStyle();
  float scale = 1.0f;
  if (style.FontScaleMain > 0.01f && std::isfinite(style.FontScaleMain)) {
    scale *= style.FontScaleMain;
  }
  if (style.FontScaleDpi > 0.01f && std::isfinite(style.FontScaleDpi)) {
    scale *= style.FontScaleDpi;
  }
  if (ctx->CurrentWindow != nullptr &&
      ctx->CurrentWindow->FontWindowScale > 0.01f &&
      std::isfinite(ctx->CurrentWindow->FontWindowScale)) {
    scale *= ctx->CurrentWindow->FontWindowScale;
  }
#ifndef IMGUI_DISABLE_OBSOLETE_FUNCTIONS
  if (ImGui::GetIO().FontGlobalScale > 0.01f &&
      std::isfinite(ImGui::GetIO().FontGlobalScale)) {
    scale *= ImGui::GetIO().FontGlobalScale;
  }
#endif
  return std::max(0.01f, scale);
}

float ResolveBodyBaseSize(float base_size_override) {
  if (base_size_override > 0.0f && std::isfinite(base_size_override)) {
    return base_size_override;
  }
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr) {
    return kDefaultFallbackBaseSize;
  }
  // Prefer the frame's root FontStack entry so nested TextRoleScopes resolve
  // relative to the body size rather than compounding an outer heading scale.
  if (ctx->FontStack.Size > 0 &&
      ctx->FontStack[0].FontSizeBeforeScaling > 0.0f) {
    return ctx->FontStack[0].FontSizeBeforeScaling;
  }
  const ImGuiStyle& style = ImGui::GetStyle();
  if (style.FontSizeBase > 0.0f) {
    return style.FontSizeBase;
  }
  if (ImFont* default_font = ImGui::GetDefaultFont();
      default_font != nullptr && default_font->LegacySize > 0.0f) {
    return default_font->LegacySize;
  }
  return kDefaultFallbackBaseSize;
}

}  // namespace

ImFont* FindLoadedFont(const char* file_name) {
  if (file_name == nullptr || ImGui::GetCurrentContext() == nullptr) {
    return nullptr;
  }
  ImFontAtlas* atlas = ImGui::GetIO().Fonts;
  if (atlas == nullptr) {
    return nullptr;
  }
  for (ImFont* font : atlas->Fonts) {
    if (font != nullptr && std::strcmp(font->GetDebugName(), file_name) == 0) {
      return font;
    }
  }
  return nullptr;
}

ImFont* GetMonoFont() {
  if (ImFont* font = FindLoadedFont(kMonoFontFile)) {
    return font;
  }
  return FindLoadedFont(kFallbackMonoFontFile);
}

float GetTextRoleScale(TextRole role) {
  switch (role) {
    case TextRole::kCaption:
      return 0.85f;
    case TextRole::kLabel:
      return 0.9375f;
    case TextRole::kBody:
      return 1.0f;
    case TextRole::kSubheading:
      return 1.15f;
    case TextRole::kHeading:
      return 1.35f;
    case TextRole::kTitle:
      return 2.0f;
    case TextRole::kMono:
      return 1.0f;
  }
  return 1.0f;
}

ImFont* GetFontForRole(TextRole role) {
  if (role == TextRole::kMono) {
    return GetMonoFont();
  }
  return nullptr;
}

float GetTextRoleFontSizeBase(TextRole role, float base_size_override) {
  const float body_base = ResolveBodyBaseSize(base_size_override);
  float size_base = body_base * GetTextRoleScale(role);
  if (role == TextRole::kCaption || role == TextRole::kLabel) {
    const float effective_scale = ResolveEffectiveFontScale();
    const float min_base = kMinCaptionEffectiveSizePx / effective_scale;
    size_base = std::max(size_base, min_base);
  }
  return size_base;
}

float GetTextRoleEffectivePixelSize(TextRole role, float base_size_override) {
  return GetTextRoleFontSizeBase(role, base_size_override) *
         ResolveEffectiveFontScale();
}

float StepFontScalePreset(float current_scale, int direction) {
  if (!std::isfinite(current_scale) || current_scale <= 0.0f) {
    current_scale = 1.0f;
  }
  if (direction == 0) {
    return 1.0f;
  }
  if (direction > 0) {
    for (float preset : kTextScalePresets) {
      if (preset > current_scale + kScaleEpsilon) {
        return preset;
      }
    }
    return std::clamp(current_scale, 0.5f, 2.0f);
  }
  for (auto it = kTextScalePresets.rbegin(); it != kTextScalePresets.rend();
       ++it) {
    if (*it < current_scale - kScaleEpsilon) {
      return *it;
    }
  }
  return std::clamp(current_scale, 0.5f, 2.0f);
}

TextRoleScope::TextRoleScope(TextRole role, float base_size_override) {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr) {
    return;
  }
  ImFont* font = GetFontForRole(role);
  if (font == nullptr && ctx->Font == nullptr) {
    return;
  }
  const float size_base = GetTextRoleFontSizeBase(role, base_size_override);
  ImGui::PushFont(font, size_base);
  pushed_ = true;
}

TextRoleScope::~TextRoleScope() {
  if (pushed_ && ImGui::GetCurrentContext() != nullptr) {
    ImGui::PopFont();
  }
}

ScopedTabularFont::ScopedTabularFont(float font_size_base) {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr || ctx->Font == nullptr) {
    return;
  }
  ImFont* mono = GetMonoFont();
  const float resolved_size =
      (font_size_base > 0.0f && std::isfinite(font_size_base)) ? font_size_base
                                                               : 0.0f;
  ImGui::PushFont(mono, resolved_size);
  font_ = mono != nullptr ? mono : ctx->Font;
  pushed_ = true;
  active_ = (mono != nullptr);
}

ScopedTabularFont::~ScopedTabularFont() {
  if (pushed_ && ImGui::GetCurrentContext() != nullptr) {
    ImGui::PopFont();
  }
}

}  // namespace gui
}  // namespace yaze
