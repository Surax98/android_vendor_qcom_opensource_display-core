/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

#include "pxlw_iris_wrapper.h"

namespace sdm {

// The only place that talks to the Pixelworks service. It takes plain values, because the closed
// library was built for another display HAL and must never see our structures.
//
// The service always gets the start mode, the colour mode and the power state.
// Everything that costs time per frame happens only while the user has switched a chip function on
// (persist.vendor.display.iris_memc).
class IrisBridge {
 public:
  struct Config {
    uint32_t index = 0;
    uint32_t x_pixels = 0, y_pixels = 0, h_total = 0, v_total = 0;
    float x_dpi = 0.0f, y_dpi = 0.0f;
    uint32_t fps = 0, vsync_period_ns = 0;
    bool smart_panel = false;
  };

  enum class Kind { kNormal, kVideo, kDim };

  struct Layer {
    int64_t id = 0;
    uint32_t z = 0;
    int32_t composition = 0;  // as requested by the client
    int32_t transform = 0;    // HAL transform bits
    IrisRect frame = {};
    IrisFRect crop = {};
    uint64_t buffer_id = 0;  // 0: no buffer
    int32_t width = 0, height = 0, unaligned_width = 0, unaligned_height = 0;
    int32_t format = 0;
    Kind kind = Kind::kNormal;
  };

  // nullptr if the vendor library has no wrapper
  static IrisBridge *Get();

  explicit IrisBridge(pxlw::PxlwIrisWrapper *wrapper) : wrapper_(wrapper) {}

  // Primary display only, all of them.
  // The service calls refresh(context) from its own thread when it needs a new frame, for example
  // to change the chip mode while the picture stands still.
  void OnInit(const Config &config, void (*refresh)(void *), void *context);
  void OnPower(int32_t mode, bool before);
  void OnConfig(const Config &config);
  void OnColorMode(int32_t mode, int32_t intent);
  // Once per frame, before it is prepared and without holding the display lock.
  void OnFrame(const std::vector<Layer> &layers);
  // After the frame was handed to the panel.
  void OnPresented() { announced_ = false; }

  // Reads the switch. The caller collects the layers only if this is true, or if Active().
  bool Wanted();
  // True until the layers were taken back after switching off.
  bool Active() const { return active_; }
  bool Announced() const { return announced_; }
  // The chip is busy with a mode change: a new refresh rate has to wait. Never longer than 500 ms.
  bool HoldConfigChange(int64_t now_ns);

 private:
  static constexpr int kHandles = 4;
  struct State {
    Layer last;
    int32_t mark = 0;
    int current = 0;
    pxlw::IrisHandle handles[kHandles];
  };

  int32_t Mark(const Layer &layer) const;
  void SendConfig();
  void UpdateReady();
  void SendLayer(const Layer &layer, State *state, bool created);

  pxlw::PxlwIrisWrapper *wrapper_;
  std::mutex lock_;
  Config config_;
  bool config_valid_ = false;
  std::map<int64_t, State> layers_;
  bool landscape_ = false;  // a video is shown across the panel
  bool display_on_ = false;
  bool ready_ = false;
  std::atomic<bool> active_{false};
  std::atomic<bool> announced_{false};
  std::atomic<bool> config_allowed_{true};
  int64_t hold_since_ = 0;
  bool hold_expired_ = false;
};

}  // namespace sdm
