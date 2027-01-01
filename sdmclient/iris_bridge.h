/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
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
  // The chip interpolates or is changing its mode: a new refresh rate has to wait, or the chip and
  // the panel lose each other. The service ends the interpolation when it hears of the new rate.
  // video: a video is on the screen. out_refresh: whether to ask for the next frame.
  bool HoldConfigChange(int64_t now_ns, bool video, bool *out_refresh);
  // The chip takes every frame for a new picture of the video. A redraw that brings none makes it
  // see no movement, and then a jump. True: leave this frame out, the next picture of the video
  // brings the rest of the screen along. Asks for a frame by itself if none comes.
  // video_buffer: identity of the picture of the video, 0 without a video.
  bool HoldRedraw(int64_t now_ns, uint64_t video_buffer);
  // A window moves or the GPU composes: let every frame through for a while. The service may be
  // ending the interpolation, and the chip needs frames for that.
  void OnScreenMoves(int64_t now_ns) { moves_time_ = now_ns; }
  // A frame went to the panel.
  void OnCommitted(int64_t now_ns, uint64_t video_buffer);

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
  void RefreshLater(int64_t delay_ns);
  void RefreshThread();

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
  std::atomic<int64_t> busy_since_{0};  // when the service stopped allowing a new refresh rate

  uint64_t video_buffer_ = 0;  // last one that was shown
  int64_t video_time_ = 0;
  int64_t moves_time_ = 0;

  void (*refresh_)(void *) = nullptr;
  void *refresh_context_ = nullptr;
  std::mutex refresh_lock_;
  std::condition_variable refresh_cv_;
  std::chrono::steady_clock::time_point refresh_at_;
  bool refresh_wanted_ = false;
  std::atomic<bool> refresh_wanted_hint_{false};  // spares OnCommitted() the lock
  bool refresh_thread_ = false;
};

}  // namespace sdm
