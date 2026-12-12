// Gesher: what a Precision Touchpad DirectManipulation viewport's content
// transform means as Android input (docs/input.md): a two-finger pan is the
// wheel scroll Windows gave the window before DirectManipulation owned the
// contact (fractional notches, inertia included), a scale change is a pinch.
// No Windows or COM types: touchpad_pinch.cc feeds it the viewport's
// transforms, and tools/test_touchpad_pinch_contracts.py runs it on the host.
#pragma once

#include <cmath>
#include <cstdlib>

namespace gesher {

// Android's ViewConfiguration scroll factor (config_verticalScrollFactor and
// config_horizontalScrollFactor, 64dp): the pixels one AXIS_VSCROLL or
// AXIS_HSCROLL notch scrolls, so content follows the fingers.
constexpr float kScrollFactorDp = 64.0f;
constexpr int kDefaultDensityDpi = 160;  // DeviceProfile.DENSITY_DPI's default

// The density in GESHER_DISPLAY ("WxH@DPI", DeviceProfile.describe(), as the
// app process gets it), else kDefaultDensityDpi.
inline int DisplayDensityDpi(const char* display) {
  if (display == nullptr) return kDefaultDensityDpi;
  const char* at = display;
  while (*at != '\0' && *at != '@') ++at;
  if (*at != '@') return kDefaultDensityDpi;
  char* end = nullptr;
  const long dpi = std::strtol(at + 1, &end, 10);
  if (end == at + 1 || dpi < 1 || dpi > 10000) return kDefaultDensityDpi;
  while (*end == ' ' || *end == '\t') ++end;
  return *end == '\0' ? static_cast<int>(dpi) : kDefaultDensityDpi;
}

// Window pixels per wheel notch at `density_dpi`.
inline float PixelsPerScrollNotch(int density_dpi) {
  if (density_dpi < 1) density_dpi = kDefaultDensityDpi;
  return kScrollFactorDp * static_cast<float>(density_dpi) / 160.0f;
}

class TouchpadGesture {
 public:
  // A content update's meaning: nothing, a pinch starting (then its first
  // factor in pinch_factor when it already scaled), a pinch step, or a
  // scroll in wheel notches (scroll_y + away from the user, scroll_x + to the
  // right: WM_MOUSEWHEEL / WM_MOUSEHWHEEL's directions).
  struct Step {
    bool pinch_begin = false;
    bool pinch_update = false;
    float pinch_factor = 1.0f;
    bool scroll = false;
    float scroll_x = 0.0f;
    float scroll_y = 0.0f;
  };

  // Scale changes smaller than this from the gesture's start are not a pinch.
  static constexpr float kPinchStartEpsilon = 1e-4f;
  // Any scale change: the frame's translation is the zoom's, not a pan.
  static constexpr float kScaleChangeEpsilon = 1e-6f;
  // Pans smaller than this (pixels) wait to add up with the next update.
  static constexpr float kMinScrollPixels = 0.01f;
  // A larger jump in one update is the viewport being moved (recentered),
  // not the fingers: it starts from there without a scroll.
  static constexpr float kMaxScrollPixels = 20000.0f;

  explicit TouchpadGesture(float pixels_per_notch = PixelsPerScrollNotch(kDefaultDensityDpi))
      : pixels_per_notch_(pixels_per_notch > 0.0f ? pixels_per_notch : 1.0f) {}

  // The manipulation started: the content transform it starts from.
  void Begin(float scale, float tx, float ty) {
    active_ = true;
    pinching_ = pinched_ = false;
    start_scale_ = Finite(scale, 1.0f) > 0.0f ? Finite(scale, 1.0f) : 1.0f;
    last_scale_ = start_scale_;
    last_tx_ = Finite(tx, 0.0f);
    last_ty_ = Finite(ty, 0.0f);
  }

  // The viewport's content transform moved (scale, translation in pixels).
  Step Update(float scale, float tx, float ty) {
    Step step;
    if (!active_ || !std::isfinite(scale) || scale <= 0.0f || !std::isfinite(tx) ||
        !std::isfinite(ty)) {
      return step;
    }
    const bool scaled = std::fabs(scale - last_scale_) >= kScaleChangeEpsilon * last_scale_;
    if (pinching_ || pinched_ || scaled) {
      // A zoom moves the translation too (around its center): never a scroll.
      last_tx_ = tx;
      last_ty_ = ty;
      if (pinched_ && !pinching_) return step;  // the pinch ended: no scroll until Begin
      if (!pinching_) {
        if (std::fabs(scale / start_scale_ - 1.0f) < kPinchStartEpsilon) {
          // Scale noise short of a pinch: later frames at this scale pan.
          last_scale_ = scale;
          return step;
        }
        pinching_ = pinched_ = true;
        step.pinch_begin = true;
        last_scale_ = start_scale_;
      }
      const float factor = scale / last_scale_;
      if (std::isfinite(factor) && factor > 0.0f &&
          std::fabs(factor - 1.0f) >= kPinchStartEpsilon) {
        last_scale_ = scale;
        step.pinch_update = true;
        step.pinch_factor = factor;
      }
      return step;
    }
    const float dx = tx - last_tx_, dy = ty - last_ty_;
    if (std::fabs(dx) < kMinScrollPixels && std::fabs(dy) < kMinScrollPixels) return step;
    last_tx_ = tx;
    last_ty_ = ty;
    if (std::fabs(dx) > kMaxScrollPixels || std::fabs(dy) > kMaxScrollPixels) return step;
    // The content moved down (dy > 0): what is above comes into view, a
    // scroll away from the user (+); moved right: a scroll to the left (-).
    step.scroll = true;
    step.scroll_y = dy / pixels_per_notch_;
    step.scroll_x = -dx / pixels_per_notch_;
    return step;
  }

  // The fingers lifted (inertia may follow): true if a pinch was running and
  // needs its end. The rest of this manipulation scrolls nothing: a pinch's
  // leftover pan is not a scroll.
  bool EndPinch() {
    const bool was_pinching = pinching_;
    pinching_ = false;
    return was_pinching;
  }

  // The manipulation ended (or was stopped): true if a pinch was running and
  // needs its end.
  bool End() {
    const bool was_pinching = pinching_;
    active_ = false;
    pinching_ = pinched_ = false;
    last_scale_ = start_scale_ = 1.0f;
    return was_pinching;
  }

  bool active() const { return active_; }
  bool pinching() const { return pinching_; }
  float pixels_per_notch() const { return pixels_per_notch_; }

 private:
  static float Finite(float value, float fallback) {
    return std::isfinite(value) ? value : fallback;
  }

  float pixels_per_notch_;
  bool active_ = false;
  bool pinching_ = false;
  bool pinched_ = false;  // this manipulation was a pinch
  float start_scale_ = 1.0f;
  float last_scale_ = 1.0f;
  float last_tx_ = 0.0f;
  float last_ty_ = 0.0f;
};

}  // namespace gesher
