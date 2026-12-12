// Gesher: Windows DirectManipulation Precision Touchpad scroll and pinch.
// See touchpad_pinch.h and docs/input.md.

#undef NOGDI
#undef WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <directmanipulation.h>
#include <objbase.h>

#include <atomic>
#include <cmath>

#include "touchpad_pinch.h"

namespace gesher {
namespace {

// Spelled out so llvm-mingw builds do not depend on libuuid exporting every
// DirectManipulation GUID.
const CLSID kClsidDirectManipulationManager = {
    0x54e211b6, 0x3650, 0x4f75, {0x83, 0x34, 0xfa, 0x35, 0x95, 0x98, 0xe1, 0xc5}};
const IID kIidDirectManipulationManager = {
    0xfbf5d3b4, 0x70c7, 0x4163, {0x93, 0x22, 0x5a, 0x6f, 0x66, 0x0d, 0x6f, 0xbc}};
const IID kIidDirectManipulationContent = {
    0xb89962cb, 0x3d89, 0x442b, {0xbb, 0x58, 0x50, 0x98, 0xfa, 0x0f, 0x9f, 0x16}};
const IID kIidDirectManipulationUpdateManager = {
    0xb0ae62fd, 0xbe34, 0x46e7, {0x9c, 0xaa, 0xd3, 0x61, 0xfa, 0xcb, 0xb9, 0xcc}};
const IID kIidDirectManipulationViewport = {
    0x28b85a3d, 0x60a0, 0x48bd, {0x9b, 0xa1, 0x5c, 0xe8, 0xd9, 0xea, 0x3a, 0x6d}};
const IID kIidDirectManipulationViewportEventHandler = {
    0x952121da, 0xd69f, 0x45f9, {0xb0, 0xf9, 0xf2, 0x39, 0x44, 0x32, 0x1a, 0x6d}};

constexpr UINT kUpdateIntervalMs = 16;  // ~60 Hz while a manipulation is active
constexpr int kMaxIdleTimerTicks = 20;  // ~320 ms grace before stopping an idle timer

}  // namespace

class TouchpadPinch::Handler final : public IDirectManipulationViewportEventHandler {
 public:
  explicit Handler(TouchpadPinch* owner) : owner_(owner) {}

  void Detach() { owner_ = nullptr; }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (out == nullptr) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, kIidDirectManipulationViewportEventHandler)) {
      *out = static_cast<IDirectManipulationViewportEventHandler*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override {
    return ref_count_.fetch_add(1, std::memory_order_relaxed) + 1;
  }

  ULONG STDMETHODCALLTYPE Release() override {
    ULONG n = ref_count_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (n == 0) delete this;
    return n;
  }

  HRESULT STDMETHODCALLTYPE OnViewportStatusChanged(
      IDirectManipulationViewport* /*viewport*/,
      DIRECTMANIPULATION_STATUS current,
      DIRECTMANIPULATION_STATUS /*previous*/) override {
    if (owner_ == nullptr) return S_OK;
    owner_->OnViewportStatus(current == DIRECTMANIPULATION_RUNNING   ? Status::kRunning
                             : current == DIRECTMANIPULATION_INERTIA ? Status::kInertia
                             : current == DIRECTMANIPULATION_READY   ? Status::kReady
                                                                     : Status::kOther);
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnViewportUpdated(
      IDirectManipulationViewport* /*viewport*/) override {
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnContentUpdated(
      IDirectManipulationViewport* /*viewport*/,
      IDirectManipulationContent* content) override {
    if (owner_ == nullptr || content == nullptr || !owner_->running_) return S_OK;
    float matrix[6] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    if (FAILED(content->GetContentTransform(matrix, 6))) return S_OK;
    owner_->OnContent(matrix[0], matrix[4], matrix[5]);
    return S_OK;
  }

 private:
  ~Handler() = default;

  std::atomic<ULONG> ref_count_{1};
  TouchpadPinch* owner_ = nullptr;
};

TouchpadPinch::TouchpadPinch(HWND hwnd, Callback callback, ScrollCallback scroll,
                             float pixels_per_notch)
    : hwnd_(hwnd),
      callback_(std::move(callback)),
      scroll_(std::move(scroll)),
      gesture_(pixels_per_notch) {}

std::unique_ptr<TouchpadPinch> TouchpadPinch::Attach(HWND hwnd, Callback callback,
                                                     ScrollCallback scroll,
                                                     float pixels_per_notch) {
  if (hwnd == nullptr || !callback || !scroll) return nullptr;
  std::unique_ptr<TouchpadPinch> pinch(
      new TouchpadPinch(hwnd, std::move(callback), std::move(scroll), pixels_per_notch));

  if (FAILED(CoCreateInstance(kClsidDirectManipulationManager, nullptr, CLSCTX_INPROC_SERVER,
                              kIidDirectManipulationManager,
                              reinterpret_cast<void**>(&pinch->manager_))) ||
      pinch->manager_ == nullptr) {
    return nullptr;
  }
  if (FAILED(pinch->manager_->GetUpdateManager(
          kIidDirectManipulationUpdateManager,
          reinterpret_cast<void**>(&pinch->update_manager_))) ||
      pinch->update_manager_ == nullptr) {
    return nullptr;
  }
  if (FAILED(pinch->manager_->CreateViewport(
          nullptr, hwnd, kIidDirectManipulationViewport,
          reinterpret_cast<void**>(&pinch->viewport_))) ||
      pinch->viewport_ == nullptr) {
    return nullptr;
  }

  // Pan as well as zoom: a touchpad contact DirectManipulation owns gets no
  // WM_MOUSEWHEEL / WM_MOUSEHWHEEL from Windows, so the viewport's pan (and its
  // inertia, as Windows' own touchpad wheel has) is the window's scroll. Rails
  // keep a mostly vertical or horizontal pan on its axis.
  const DIRECTMANIPULATION_CONFIGURATION config = static_cast<DIRECTMANIPULATION_CONFIGURATION>(
      DIRECTMANIPULATION_CONFIGURATION_INTERACTION |
      DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_X |
      DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_Y |
      DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_INERTIA |
      DIRECTMANIPULATION_CONFIGURATION_RAILS_X | DIRECTMANIPULATION_CONFIGURATION_RAILS_Y |
      DIRECTMANIPULATION_CONFIGURATION_SCALING);
  if (FAILED(pinch->viewport_->ActivateConfiguration(config))) return nullptr;
  if (FAILED(pinch->viewport_->SetViewportOptions(
          DIRECTMANIPULATION_VIEWPORT_OPTIONS_MANUALUPDATE))) {
    return nullptr;
  }

  pinch->handler_ = new Handler(pinch.get());
  if (FAILED(pinch->viewport_->AddEventHandler(hwnd, pinch->handler_, &pinch->handler_cookie_))) {
    return nullptr;
  }

  RECT rc = {};
  if (GetClientRect(hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
    pinch->width_ = rc.right - rc.left;
    pinch->height_ = rc.bottom - rc.top;
    pinch->viewport_->SetViewportRect(&rc);
    pinch->SetContentRect(pinch->width_, pinch->height_);
  }
  if (FAILED(pinch->viewport_->Enable())) return nullptr;
  if (FAILED(pinch->manager_->Activate(hwnd))) return nullptr;
  pinch->activated_ = true;
  pinch->ResetViewportTransform();
  return pinch;
}

TouchpadPinch::~TouchpadPinch() {
  StopTimer();
  if (handler_ != nullptr) handler_->Detach();
  if (viewport_ != nullptr) {
    if (handler_cookie_ != 0) {
      viewport_->RemoveEventHandler(handler_cookie_);
      handler_cookie_ = 0;
    }
    viewport_->Abandon();
    viewport_->Release();
    viewport_ = nullptr;
  }
  if (handler_ != nullptr) {
    handler_->Release();
    handler_ = nullptr;
  }
  if (update_manager_ != nullptr) {
    update_manager_->Release();
    update_manager_ = nullptr;
  }
  if (manager_ != nullptr) {
    if (activated_ && hwnd_ != nullptr) {
      manager_->Deactivate(hwnd_);
      activated_ = false;
    }
    manager_->Release();
    manager_ = nullptr;
  }
}

bool TouchpadPinch::OnPointerHitTest(WPARAM wparam) {
  if (viewport_ == nullptr) return false;
  const UINT32 pointer_id = GET_POINTERID_WPARAM(wparam);
  POINTER_INPUT_TYPE type = PT_POINTER;
  // Only Precision Touchpad contacts belong to DirectManipulation; touchscreen
  // (PT_TOUCH) and stylus (PT_PEN) continue through WM_POINTER*.
  if (!GetPointerType(pointer_id, &type) || type != PT_TOUCHPAD) return false;
  if (FAILED(viewport_->SetContact(pointer_id))) return false;
  OnTouchpadContact();
  return true;
}

void TouchpadPinch::OnTouchpadContact() {
  idle_timer_ticks_ = 0;
  StartTimer();
}

void TouchpadPinch::OnViewportStatus(Status current) {
  if (current == Status::kRunning || current == Status::kInertia) {
    if (!running_) {
      running_ = true;
      BeginGesture();
    } else if (current == Status::kRunning && last_status_ == Status::kInertia) {
      // New fingers during inertia: a new gesture from where the content is.
      EndPinch(/*stop_gesture=*/true);
      BeginGesture();
    }
    // The fingers lifted: a pinch ends, a pan's inertia keeps scrolling.
    if (current == Status::kInertia) EndPinch(/*stop_gesture=*/false);
    last_status_ = current;
    idle_timer_ticks_ = 0;
    StartTimer();
    return;
  }
  last_status_ = current;
  const bool was_running = running_;
  if (was_running) {
    running_ = false;
    EndPinch(/*stop_gesture=*/true);
  }
  StopTimer();
  if (current == Status::kReady) {
    if (pending_resize_) ApplyViewportSize();
    // Recenter after a manipulation. Recentering runs a manipulation of its
    // own, which starts and ends at the centered transform: no scroll, and its
    // READY finds the viewport centered already.
    if (was_running) ResetViewportTransform();
  }
}

void TouchpadPinch::OnTimer() {
  if (update_manager_ != nullptr) {
    update_manager_->Update(nullptr);
  }
  if (!timer_active_ || viewport_ == nullptr) return;
  DIRECTMANIPULATION_STATUS status = DIRECTMANIPULATION_READY;
  if (SUCCEEDED(viewport_->GetStatus(&status)) &&
      (status == DIRECTMANIPULATION_RUNNING || status == DIRECTMANIPULATION_INERTIA)) {
    idle_timer_ticks_ = 0;
    return;
  }
  // Resting fingers or a tap: stop the timer once the grace window expires so
  // the window thread does not wake at 60 Hz. A later RUNNING restarts it.
  if (++idle_timer_ticks_ >= kMaxIdleTimerTicks) {
    StopTimer();
  }
}

void TouchpadPinch::OnResize(int width, int height) {
  if (viewport_ == nullptr || width < 1 || height < 1) return;
  width_ = width;
  height_ = height;
  // Not under a running manipulation: its READY applies the size.
  if (running_) {
    pending_resize_ = true;
    return;
  }
  ApplyViewportSize();
  ResetViewportTransform();
}

void TouchpadPinch::ApplyViewportSize() {
  pending_resize_ = false;
  if (viewport_ == nullptr || width_ < 1 || height_ < 1) return;
  RECT rc = {0, 0, width_, height_};
  viewport_->SetViewportRect(&rc);
  SetContentRect(width_, height_);
}

void TouchpadPinch::Cancel(bool emit_end) {
  running_ = false;
  last_status_ = Status::kReady;
  StopTimer();
  if (gesture_.End() && emit_end) Emit(Phase::kEnd, 1.0f);
  if (viewport_ != nullptr) {
    viewport_->Stop();
    if (pending_resize_) ApplyViewportSize();
    ResetViewportTransform();
  }
}

void TouchpadPinch::BeginGesture() {
  // From the last transform this object saw (the centered one after a
  // recentering), not the live one: the first movement may already be in it.
  gesture_.Begin(known_scale_, known_tx_, known_ty_);
}

void TouchpadPinch::OnContent(float scale, float tx, float ty) {
  if (!gesture_.active()) gesture_.Begin(known_scale_, known_tx_, known_ty_);
  if (std::isfinite(scale) && scale > 0.0f && std::isfinite(tx) && std::isfinite(ty)) {
    known_scale_ = scale;
    known_tx_ = tx;
    known_ty_ = ty;
  }
  const TouchpadGesture::Step step = gesture_.Update(scale, tx, ty);
  if (step.pinch_begin) {
    QueryCursorClient(&anchor_x_, &anchor_y_);
    Emit(Phase::kBegin, 1.0f);
  }
  if (step.pinch_update) Emit(Phase::kUpdate, step.pinch_factor);
  if (step.scroll && scroll_) {
    float x = 0.0f, y = 0.0f;
    QueryCursorClient(&x, &y);
    scroll_(x, y, step.scroll_x, step.scroll_y);
  }
}

void TouchpadPinch::EndPinch(bool stop_gesture) {
  const bool was_pinching = stop_gesture ? gesture_.End() : gesture_.EndPinch();
  if (was_pinching) Emit(Phase::kEnd, 1.0f);
}

void TouchpadPinch::Emit(Phase phase, float scale_factor) {
  if (callback_) {
    callback_(phase, anchor_x_, anchor_y_, scale_factor);
  }
}

void TouchpadPinch::StartTimer() {
  if (timer_active_ || hwnd_ == nullptr) return;
  if (SetTimer(hwnd_, kTimerId, kUpdateIntervalMs, nullptr) != 0) {
    timer_active_ = true;
  }
}

void TouchpadPinch::StopTimer() {
  if (!timer_active_ || hwnd_ == nullptr) return;
  KillTimer(hwnd_, kTimerId);
  timer_active_ = false;
}

void TouchpadPinch::SetContentRect(int width, int height) {
  if (viewport_ == nullptr || width < 1 || height < 1) return;
  IDirectManipulationContent* content = nullptr;
  if (FAILED(viewport_->GetPrimaryContent(kIidDirectManipulationContent,
                                          reinterpret_cast<void**>(&content))) ||
      content == nullptr) {
    return;
  }
  RECT rc = {0, 0, width + 2 * kContentMargin, height + 2 * kContentMargin};
  content->SetContentRect(&rc);
  content->Release();
}

void TouchpadPinch::ResetViewportTransform() {
  if (viewport_ == nullptr || width_ < 1 || height_ < 1) return;
  // Scale 1 with the viewport at the content's center: a transform of
  // (1, 0, 0, 1, -kContentMargin, -kContentMargin), room to pan either way.
  // ZoomToRect applies at once; its status and content callbacks come later.
  const float m = static_cast<float>(kContentMargin);
  // A zoom does not come back exactly (DirectManipulation leaves a scale of
  // 0.9999965 or a translation off by a fraction of a pixel): close enough is
  // centered, rather than another recentering manipulation.
  float now[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
  const bool centered = ContentTransform(now) && std::fabs(now[0] - 1.0f) < 1e-3f &&
                        std::fabs(now[3] - 1.0f) < 1e-3f && std::fabs(now[4] + m) < 1.0f &&
                        std::fabs(now[5] + m) < 1.0f;
  if (!centered) {
    viewport_->ZoomToRect(m, m, m + static_cast<float>(width_),
                          m + static_cast<float>(height_), FALSE);
  }
  float after[6] = {1.0f, 0.0f, 0.0f, 1.0f, -m, -m};
  ContentTransform(after);
  known_scale_ = after[0];
  known_tx_ = after[4];
  known_ty_ = after[5];
}

bool TouchpadPinch::ContentTransform(float matrix[6]) const {
  if (viewport_ == nullptr) return false;
  IDirectManipulationContent* content = nullptr;
  if (FAILED(viewport_->GetPrimaryContent(kIidDirectManipulationContent,
                                          reinterpret_cast<void**>(&content))) ||
      content == nullptr) {
    return false;
  }
  const bool ok = SUCCEEDED(content->GetContentTransform(matrix, 6));
  content->Release();
  return ok;
}

void TouchpadPinch::QueryCursorClient(float* out_x, float* out_y) const {
  POINT pt = {0, 0};
  if (hwnd_ != nullptr && GetCursorPos(&pt) && ScreenToClient(hwnd_, &pt)) {
    *out_x = static_cast<float>(pt.x);
    *out_y = static_cast<float>(pt.y);
    return;
  }
  RECT rc = {};
  if (hwnd_ != nullptr && GetClientRect(hwnd_, &rc)) {
    *out_x = static_cast<float>(rc.right - rc.left) * 0.5f;
    *out_y = static_cast<float>(rc.bottom - rc.top) * 0.5f;
    return;
  }
  *out_x = 0.0f;
  *out_y = 0.0f;
}

}  // namespace gesher
