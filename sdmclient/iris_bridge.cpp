/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifdef SUPPORTS_PXLW_IRIS7

#include "iris_bridge.h"

#include <debug_handler.h>
#include <sys/system_properties.h>

#include <cstring>

#define __CLASS__ "IrisBridge"

namespace sdm {

namespace {

constexpr uint64_t kPrimary = 0;
constexpr int kPrimaryId = 0;
constexpr int kPrimaryType = 0;
constexpr int64_t kHoldTimeoutNs = 500 * 1000 * 1000LL;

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
  config_allowed_ = wrapper_->GetCurrentIrisConfig().info[0] != 0;
  announced_ = true;
}

bool IrisBridge::HoldConfigChange(int64_t now_ns) {
  if (!active_ || config_allowed_) {
    hold_since_ = 0;
    hold_expired_ = false;
    return false;
  }
  if (hold_expired_) {
    return false;
  }
  if (!hold_since_) {
    hold_since_ = now_ns;
  }
  if (now_ns - hold_since_ > kHoldTimeoutNs) {
    DLOGW("The chip keeps the refresh rate for too long, going on without it");
    hold_expired_ = true;
    return false;
  }
  return true;
}

}  // namespace sdm

#endif  // SUPPORTS_PXLW_IRIS7
