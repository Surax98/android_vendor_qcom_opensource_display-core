/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifdef SUPPORTS_PXLW_IRIS7

#include "iris_bridge.h"

#include <debug_handler.h>
#include <sys/system_properties.h>

#include <cstring>
#include <thread>

#define __CLASS__ "IrisBridge"

namespace sdm {

namespace {

constexpr uint64_t kPrimary = 0;
constexpr int kPrimaryId = 0;
constexpr int kPrimaryType = 0;
constexpr int64_t kMs = 1000 * 1000LL;
// Without a video on the screen nothing can be interpolated: do not wait for the service forever.
constexpr int64_t kHoldTimeoutNs = 2000 * kMs;
// The chip needs frames to start the interpolation.
constexpr int64_t kSettleNs = 500 * kMs;
// Every frame passes for this long after a window has moved. The service waits 100 ms for the chip.
constexpr int64_t kMovesNs = 200 * kMs;
// Longest wait of a redraw, a bit more than one picture of a slow video.
constexpr int64_t kRedrawNs = 70 * kMs;

constexpr char kMemcProperty[] = "persist.vendor.display.iris_memc";
// Tells init when to (re)start the interpolation, see iris_memc.rc.
constexpr char kReadyProperty[] = "vendor.display.iris_ready";

// Mark of a layer, in place of the one the stock SurfaceFlinger sends as metadata.
constexpr int32_t kMarkKey = 0x400;
constexpr int32_t kMarkVideo = 0x10;
constexpr int32_t kMarkNormal = 0x20;
constexpr int32_t kMarkDim = 0x40;
constexpr int32_t kMarkLandscape = 1 << 17;

constexpr int32_t kTransformRot90 = 4;
constexpr int32_t kHandleMagic = 0x676d736d;
constexpr int32_t kBufferTypeVideo = 1;
constexpr int32_t kPowerModeOff = 0;
constexpr int32_t kPowerModeOn = 2;

int64_t Now() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

bool SameRect(const IrisRect &a, const IrisRect &b) {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

bool SameRect(const IrisFRect &a, const IrisFRect &b) {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

}  // namespace

IrisBridge *IrisBridge::Get() {
  static IrisBridge *bridge = [] {
    auto *wrapper = pxlw::PxlwIrisWrapper::GetInstance();
    return wrapper ? new IrisBridge(wrapper) : nullptr;
  }();
  return bridge;
}

bool IrisBridge::Wanted() {
  // Only the frame thread gets here. Reading a known property is a load from shared memory.
  static const prop_info *info = nullptr;
  static uint32_t serial = 0;
  static bool wanted = false;
  if (!info) {
    info = __system_property_find(kMemcProperty);
    if (!info) {
      return false;
    }
    serial = ~__system_property_serial(info);
  }
  if (uint32_t now = __system_property_serial(info); now != serial) {
    serial = now;
    __system_property_read_callback(
        info,
        [](void *cookie, const char *, const char *value, uint32_t) {
          *static_cast<bool *>(cookie) = !strcmp(value, "1") || !strcmp(value, "true");
        },
        &wanted);
  }
  return wanted;
}

void IrisBridge::OnInit(const Config &config, void (*refresh)(void *), void *context) {
  std::lock_guard<std::mutex> guard(lock_);
  config_ = config;
  config_valid_ = true;
  refresh_ = refresh;
  refresh_context_ = context;
  wrapper_->SetRefreshCB(refresh, context);
  wrapper_->InitPrimaryDisplay(static_cast<int>(config.vsync_period_ns), config.x_pixels,
                               config.y_pixels);
}

void IrisBridge::OnColorMode(int32_t mode, int32_t intent) {
  wrapper_->SetColorModeWithRenderIntent(kPrimaryId, kPrimaryType, mode, intent);
}

void IrisBridge::OnPower(int32_t mode, bool before) {
  // Always, also with the switch off: the service takes the display for off until it is told
  // otherwise, and then refuses every command (leaving bypass, picture functions, interpolation).
  std::lock_guard<std::mutex> guard(lock_);
  if (before) {
    wrapper_->BeforeSetPowerMode(kPrimary, mode, false);
  } else {
    wrapper_->AfterSetPowerMode(kPrimary, mode, false);
  }
  if (mode == kPowerModeOff) {
    config_allowed_ = true;
    busy_since_ = 0;
    // A frame that was announced but never shown must not silence the ones after screen on.
    announced_ = false;
  }
  // The service forgets the interpolation whenever the display goes off.
  display_on_ = mode == kPowerModeOn && !before;
  UpdateReady();
}

void IrisBridge::UpdateReady() {
  const bool ready = active_ && display_on_;
  if (ready != ready_) {
    ready_ = ready;
    __system_property_set(kReadyProperty, ready ? "1" : "0");
  }
}

void IrisBridge::SendConfig() {
  pxlw::IrisDisplayConfig info = {};
  info.x_pixels = config_.x_pixels;
  info.y_pixels = config_.y_pixels;
  info.h_total = config_.h_total;
  info.v_total = config_.v_total;
  info.x_dpi = config_.x_dpi;
  info.y_dpi = config_.y_dpi;
  info.smart_panel = config_.smart_panel;
  info.fps = config_.fps;
  info.vsync_period_ns = config_.vsync_period_ns;
  wrapper_->SetActiveConfig(kPrimaryId, kPrimaryType, config_.index, &info);
  wrapper_->SetFrameBufferResolution(kPrimaryId, kPrimaryType, config_.x_pixels, config_.y_pixels);
}

void IrisBridge::OnConfig(const Config &config) {
  std::lock_guard<std::mutex> guard(lock_);
  config_ = config;
  config_valid_ = true;
  if (active_) {
    SendConfig();
  }
}

int32_t IrisBridge::Mark(const Layer &layer) const {
  // The service takes the orientation from the last layer, whatever that is: mark them all.
  const int32_t orientation = landscape_ ? kMarkLandscape : 0;
  switch (layer.kind) {
    case Kind::kVideo:
      return orientation | kMarkVideo;
    case Kind::kDim:
      return orientation | kMarkDim;
    default:
      return orientation | kMarkNormal;
  }
}

void IrisBridge::SendLayer(const Layer &layer, State *state, bool created) {
  const uint64_t display = kPrimary;
  const long id = static_cast<long>(layer.id);
  const Layer &last = state->last;

  if (created) {
    wrapper_->CreateLayer(display, id);
  }
  if (created || layer.composition != last.composition) {
    wrapper_->SetLayerCompositionType(display, id, layer.composition);
  }
  if (int32_t mark = Mark(layer); created || mark != state->mark) {
    const float value = static_cast<float>(mark);
    wrapper_->SetLayerPerFrameMetadata(display, id, 1, &kMarkKey, &value);
    state->mark = mark;
  }
  if (created || !SameRect(layer.frame, last.frame)) {
    wrapper_->SetLayerDisplayFrame(display, id, layer.frame);
  }
  if (created || !SameRect(layer.crop, last.crop)) {
    wrapper_->SetLayerSourceCrop(display, id, layer.crop);
  }
  if (created || layer.transform != last.transform) {
    wrapper_->SetLayerTransform(display, id, layer.transform);
  }
  if (created || layer.z != last.z) {
    wrapper_->SetLayerZOrder(display, id, layer.z);
  }
  if (layer.buffer_id && (created || layer.buffer_id != last.buffer_id)) {
    // The service recognises a new picture by the address of the handle.
    state->current = (state->current + 1) % kHandles;
    pxlw::IrisHandle &handle = state->handles[state->current];
    handle = {};
    handle.version = 12;
    handle.num_fds = 2;
    handle.num_ints = 26;
    handle.fd = -1;
    handle.fd_metadata = -1;
    handle.magic = kHandleMagic;
    handle.width = layer.width;
    handle.height = layer.height;
    handle.unaligned_width = layer.unaligned_width;
    handle.unaligned_height = layer.unaligned_height;
    handle.format = layer.format;
    handle.buffer_type = layer.kind == Kind::kVideo ? kBufferTypeVideo : 0;
    wrapper_->SetLayerBuffer(display, id, reinterpret_cast<const native_handle *>(&handle), -1);
  }
  state->last = layer;
}

void IrisBridge::OnFrame(const std::vector<Layer> &layers) {
  const bool wanted = Wanted();
  if (!wanted && !active_) {
    return;
  }

  std::lock_guard<std::mutex> guard(lock_);
  if (!wanted) {
    for (const auto &entry : layers_) {
      wrapper_->DestroyLayer(kPrimary, static_cast<long>(entry.first));
    }
    layers_.clear();
    // Let the service see that the video is gone.
    wrapper_->PresentDisplay(kPrimary);
    active_ = false;
    config_allowed_ = true;
    busy_since_ = 0;
    UpdateReady();
    DLOGI("Chip functions off");
    return;
  }

  if (!active_) {
    if (!config_valid_) {
      return;
    }
    DLOGI("Chip functions on, %u Hz", config_.fps);
    active_ = true;
    SendConfig();
    UpdateReady();
  }

  for (auto it = layers_.begin(); it != layers_.end();) {
    bool found = false;
    for (const auto &layer : layers) {
      if (layer.id == it->first) {
        found = true;
        break;
      }
    }
    if (found) {
      ++it;
    } else {
      wrapper_->DestroyLayer(kPrimary, static_cast<long>(it->first));
      it = layers_.erase(it);
    }
  }
  landscape_ = false;
  for (const auto &layer : layers) {
    landscape_ |= layer.kind == Kind::kVideo && (layer.transform & kTransformRot90);
  }
  for (const auto &layer : layers) {
    auto [it, created] = layers_.try_emplace(layer.id);
    SendLayer(layer, &it->second, created);
  }

  wrapper_->PresentDisplay(kPrimary);
  const bool allowed = wrapper_->GetCurrentIrisConfig().TimingSwitchAllowed();
  if (allowed) {
    busy_since_ = 0;
  } else if (!busy_since_) {
    busy_since_ = Now();
  }
  config_allowed_ = allowed;
  announced_ = true;
}

bool IrisBridge::HoldConfigChange(int64_t now_ns, bool video, bool *out_refresh) {
  if (!active_ || config_allowed_) {
    hold_since_ = 0;
    return false;
  }
  if (!hold_since_) {
    hold_since_ = now_ns;
  }
  // The pictures of a video bring enough frames if it takes longer.
  *out_refresh = !video || now_ns - hold_since_ < kSettleNs;
  if (!video && now_ns - hold_since_ > kHoldTimeoutNs) {
    DLOGW("The chip keeps the refresh rate without a video, going on without it");
    return false;
  }
  return true;
}

bool IrisBridge::HoldRedraw(int64_t now_ns, uint64_t video_buffer) {
  const int64_t busy_since = busy_since_;
  if (!active_ || config_allowed_ || !busy_since || now_ns - busy_since < kSettleNs) {
    return false;
  }
  if (!video_buffer || video_buffer != video_buffer_ || now_ns - moves_time_ < kMovesNs) {
    return false;
  }
  const int64_t left = video_time_ + kRedrawNs - now_ns;
  if (left <= 0) {
    return false;
  }
  RefreshLater(left);
  return true;
}

void IrisBridge::OnCommitted(int64_t now_ns, uint64_t video_buffer) {
  if (video_buffer != video_buffer_) {
    video_buffer_ = video_buffer;
    video_time_ = now_ns;
  }
  if (refresh_wanted_hint_) {
    std::lock_guard<std::mutex> guard(refresh_lock_);
    refresh_wanted_ = false;
    refresh_wanted_hint_ = false;
  }
}

void IrisBridge::RefreshLater(int64_t delay_ns) {
  std::lock_guard<std::mutex> guard(refresh_lock_);
  if (refresh_wanted_) {
    return;
  }
  // Only once per hold: the redraws that follow belong to the same picture of the video.
  refresh_at_ = std::chrono::steady_clock::now() + std::chrono::nanoseconds(delay_ns);
  refresh_wanted_ = true;
  refresh_wanted_hint_ = true;
  if (!refresh_thread_) {
    refresh_thread_ = true;
    // The bridge lives as long as the process.
    std::thread(&IrisBridge::RefreshThread, this).detach();
  }
  refresh_cv_.notify_one();
}

void IrisBridge::RefreshThread() {
  std::unique_lock<std::mutex> lock(refresh_lock_);
  while (true) {
    refresh_cv_.wait(lock, [this] { return refresh_wanted_; });
    const auto at = refresh_at_;
    if (at > std::chrono::steady_clock::now()) {
      // A new picture in the meantime only clears the wish, nobody has to wake this thread for it.
      refresh_cv_.wait_until(lock, at);
      continue;
    }
    refresh_wanted_ = false;
    lock.unlock();
    refresh_(refresh_context_);
    lock.lock();
  }
}

}  // namespace sdm

#endif  // SUPPORTS_PXLW_IRIS7
