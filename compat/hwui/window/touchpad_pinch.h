// Gesher: Windows DirectManipulation Precision Touchpad gestures
// (docs/input.md). Attached on the window's STA thread. Once DirectManipulation
// owns a touchpad contact, Windows no longer turns its two-finger pan into
// WM_MOUSEWHEEL / WM_MOUSEHWHEEL, so the viewport pans as well as zooms: pans
// (inertia included) become scroll callbacks in wheel notches, scale changes
// pinch begin/update/end callbacks. Touchscreen and pen contacts stay
// WM_POINTER* input.
#pragma once

#include <windows.h>

#include <functional>
#include <memory>

#include "touchpad_gesture.h"

struct IDirectManipulationManager;
struct IDirectManipulationUpdateManager;
struct IDirectManipulationViewport;

namespace gesher {

class TouchpadPinch {
 public:
  static constexpr UINT_PTR kTimerId = 0x6790;
  enum class Phase { kBegin, kUpdate, kEnd };
  using Callback = std::function<void(Phase phase, float x, float y, float scale_factor)>;
  // A two-finger pan at (x, y) client pixels, in wheel notches: notches_y +
  // away from the user, notches_x + to the right (WM_MOUSEWHEEL/HWHEEL's).
  using ScrollCallback = std::function<void(float x, float y, float notches_x, float notches_y)>;

  // Pixels of the viewport's content (client pixels) around the viewport on
  // each side: a pan never reaches its edge before the viewport recenters.
  static constexpr int kContentMargin = 100000;

  // Attaches a DirectManipulation pan-and-zoom viewport to `hwnd` (must be
  // called on the window's STA thread after COM initialization). Returns null
  // if DirectManipulation is unavailable on this system.
  static std::unique_ptr<TouchpadPinch> Attach(HWND hwnd, Callback callback,
                                               ScrollCallback scroll,
                                               float pixels_per_notch);

  ~TouchpadPinch();

  TouchpadPinch(const TouchpadPinch&) = delete;
  TouchpadPinch& operator=(const TouchpadPinch&) = delete;

  // Handles DM_POINTERHITTEST: routes PT_TOUCHPAD contacts to the viewport and
  // leaves PT_TOUCH / PT_PEN untouched. Returns true if the contact was
  // accepted by DirectManipulation.
  bool OnPointerHitTest(WPARAM wparam);

  // Pumps DirectManipulation updates (called on the window's timer while a
  // manipulation or its inertia is running).
  void OnTimer();

  // Updates the viewport bounds when the window client area resizes.
  void OnResize(int width, int height);

  // Stops any active pinch (for example on focus loss or teardown). With
  // emit_end it ends the gesture with kPinchEnd; without, the caller's next
  // event (a focus loss) makes the translator cancel it.
  void Cancel(bool emit_end = true);

  // What the viewport's event handler reports, public so input_probe can drive
  // the real viewport through them without a touchpad.
  enum class Status { kRunning, kInertia, kReady, kOther };
  // A touchpad contact now belongs to the viewport (DM_POINTERHITTEST): pump
  // updates for a while. A manipulation that starts later restarts the pump.
  void OnTouchpadContact();
  // The viewport's status changed.
  void OnViewportStatus(Status current);
  // The viewport's content transform (scale, translation): a scroll or pinch step.
  void OnContent(float scale, float tx, float ty);
  // The viewport's content transform now; false if it cannot be read.
  bool ContentTransform(float matrix[6]) const;
  // Scale 1 with the viewport at the center of its content, as after a gesture.
  void ResetViewportTransform();
  bool gesture_running() const { return running_; }

 private:
  friend struct TouchpadProbeAccess;  // probes/input/touchpad_probe.cc moves the viewport
  class Handler;
  TouchpadPinch(HWND hwnd, Callback callback, ScrollCallback scroll, float pixels_per_notch);

  void Emit(Phase phase, float scale_factor);
  void StartTimer();
  void StopTimer();
  // The manipulation became active: what it starts from.
  void BeginGesture();
  // Ends a running pinch (kEnd) and, with stop_gesture, the manipulation.
  void EndPinch(bool stop_gesture);
  // Content as large as kContentMargin around a w x h viewport.
  void SetContentRect(int width, int height);
  // The viewport and content rectangles for width_ x height_.
  void ApplyViewportSize();
  void QueryCursorClient(float* out_x, float* out_y) const;

  HWND hwnd_ = nullptr;
  Callback callback_;
  ScrollCallback scroll_;
  TouchpadGesture gesture_;
  IDirectManipulationManager* manager_ = nullptr;
  IDirectManipulationUpdateManager* update_manager_ = nullptr;
  IDirectManipulationViewport* viewport_ = nullptr;
  Handler* handler_ = nullptr;
  DWORD handler_cookie_ = 0;
  bool activated_ = false;
  bool timer_active_ = false;
  bool running_ = false;  // a manipulation is RUNNING or in INERTIA
  Status last_status_ = Status::kReady;
  bool pending_resize_ = false;  // resized during a manipulation: applied at READY
  // The last content transform seen (the centered one after a recentering):
  // where the next manipulation starts.
  float known_scale_ = 1.0f, known_tx_ = 0.0f, known_ty_ = 0.0f;
  int idle_timer_ticks_ = 0;
  int width_ = 0, height_ = 0;
  float anchor_x_ = 0.0f;
  float anchor_y_ = 0.0f;
};

}  // namespace gesher
