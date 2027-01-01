/*
 * SPDX-FileCopyrightText: 2025 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Interface of pxlw::PxlwIrisWrapper in the vendor libpwirishalwrapper.so.
 * The slot order is the one of the library: never reorder, never add.
 */

#pragma once
#include <cstddef>
#include <cstdint>

struct native_handle;

namespace sdm {
struct LayerStack;                    // never pass ours: the library reads the sm8650 layout
struct DisplayConfigVariableInfo;     // same: pass IrisDisplayConfig instead
}

struct IrisRect { int32_t left, top, right, bottom; };
struct IrisFRect { float left, top, right, bottom; };

namespace pxlw {

// What SetActiveConfig() reads (sm8650 layout of DisplayConfigVariableInfo).
struct IrisDisplayConfig {
  uint32_t x_pixels, y_pixels, h_total, v_total;
  float x_dpi, y_dpi;
  bool is_yuv, smart_panel;
  uint32_t fps, vsync_period_ns;
  uint8_t reserved[220];
};
static_assert(offsetof(IrisDisplayConfig, x_dpi) == 0x10);
static_assert(offsetof(IrisDisplayConfig, is_yuv) == 0x18);
static_assert(offsetof(IrisDisplayConfig, fps) == 0x1c);
static_assert(offsetof(IrisDisplayConfig, vsync_period_ns) == 0x20);

// What SetLayerBuffer() reads from the handle (sm8650 private_handle_t).
struct IrisHandle {
  int32_t version, num_fds, num_ints;  // native_handle header: 12, 2, 26
  int32_t fd, fd_metadata;
  int32_t magic;                       // 0x676d736d
  int32_t flags;
  int32_t width, height, unaligned_width, unaligned_height;
  int32_t format, buffer_type;
  int32_t reserved[18];
};
static_assert(offsetof(IrisHandle, magic) == 0x14);
static_assert(offsetof(IrisHandle, flags) == 0x18);
static_assert(offsetof(IrisHandle, width) == 0x1c);
static_assert(offsetof(IrisHandle, format) == 0x2c);
static_assert(offsetof(IrisHandle, buffer_type) == 0x30);

// A hidl_vec<int32_t>. The library hands over its memory with the reply.
struct IrisList {
  int32_t *data;
  uint32_t size;
  bool owned;

  IrisList() : data(nullptr), size(0), owned(false) {}
  ~IrisList() {
    if (owned) {
      delete[] data;
    }
  }
  IrisList(const IrisList &) = delete;
  IrisList &operator=(const IrisList &) = delete;
};
static_assert(sizeof(IrisList) == 0x10);

// IrisFixedConfig of the service, returned through x8
struct IrisConfigInfo {
  int32_t hdr_mode;
  IrisList luminance;
  int32_t reserved[14];
  IrisList state;  // see below

  // First value of the state list: 0 while the chip interpolates or changes its mode. The service
  // sets it before PresentDisplay() returns, also when its own thread does the work.
  bool TimingSwitchAllowed() const { return !state.size || state.data[0]; }
};
static_assert(offsetof(IrisConfigInfo, luminance) == 0x8);
static_assert(offsetof(IrisConfigInfo, state) == 0x50);
static_assert(sizeof(IrisConfigInfo) == 0x60);

class PxlwIrisWrapper {
 public:
  static PxlwIrisWrapper *GetInstance();
  static int GetIrisDisplayType(int, int);

  // Not virtual. Called on a thread of the service that wants a new frame.
  void SetRefreshCB(void (*)(void *), void *);

  virtual ~PxlwIrisWrapper();                                                          // 0, 1
  virtual void SetAP2ndPowerCB(void (*)(void *, bool), void *);                        // 2
  virtual bool HasIris();                                                              // 3
  virtual bool HasIrisDual();
  virtual bool HasSoftIris();
  virtual bool HasIrisDualWithoutCSC();
  virtual int BuildLayerStack(int, int, sdm::LayerStack *, int *);                     // 7
  virtual int Present(int, int, bool &, sdm::LayerStack *);
  virtual int SetActiveConfig(int, int, IrisDisplayConfig *);                          // 9
  virtual int SetActiveConfig(int, int, unsigned int, IrisDisplayConfig *);            // 10
  virtual int HandleEvent(int, int, int32_t event, int);
  virtual int SetFrameBufferResolution(int, int, unsigned int, unsigned int);          // 12
  virtual int setHwComposeInfo(unsigned int *, unsigned int);
  virtual int BeforeCommitLayerStack(int, int, int &);
  virtual int BeforeCommitLayerStack(int, int, int &, int &);
  virtual int BeforeCommitLayerStack(int, int, int &, int &, int &);
  virtual int AfterCommitLayerStack(int, int, int, int);                               // 17
  virtual int Dump(int, int, int);
  virtual int SetColorModeWithRenderIntent(int, int, int, int);                        // 19
  virtual int SetPanelBrightness(int, int, float);
  virtual int SetHdrLayer(int, int, int, int, int, int *);
  virtual int InitPrimaryDisplay(int, unsigned int, unsigned int);                     // 22
  virtual int CreateLayer(unsigned long, long);
  virtual int DestroyLayer(unsigned long, long);
  virtual int SetLayerPerFrameMetadata(unsigned long, long, unsigned int, const int *, const float *);  // 25
  virtual int SetClientTarget(unsigned long, int);
  virtual int SetLayerBuffer(unsigned long, long, const native_handle *, int);         // 27
  virtual int SetLayerCompositionType(unsigned long, long, int);
  virtual int SetLayerDisplayFrame(unsigned long, long, IrisRect);
  virtual int SetLayerSourceCrop(unsigned long, long, IrisFRect);
  virtual int SetLayerTransform(unsigned long, long, int);
  virtual int SetLayerZOrder(unsigned long, long, unsigned int);                       // 32
  virtual int BeforeSetPowerMode(unsigned long, int, bool);
  virtual int AfterSetPowerMode(unsigned long, int, bool);
  virtual int SetLayerSetEmpty(int, int, bool);
  virtual int ChangeLayerType(long, int, int);
  virtual int SetDisplayConnected(unsigned long, bool);
  virtual IrisConfigInfo GetCurrentIrisConfig();                                       // 38
  virtual int SetOsdAutoRefresh(int);
  virtual int ReportDualChannelStatus(int);                                            // 40
  virtual int GetOsdState();
  virtual int GetOsdOverFlow();
  virtual int PresentDisplay(unsigned long);                                           // 43
  virtual int setIrisColorTransform(float *, bool);
  virtual int HandleToneMap(int, int, sdm::LayerStack *);
  virtual int setIrisEdrBacklightCtrl(unsigned int, unsigned int, int);
  virtual int checkIrisEdrProcess(int &);
  virtual int commitIrisEdrProcess();                                                  // 48
};

}  // namespace pxlw
