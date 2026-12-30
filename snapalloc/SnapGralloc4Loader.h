// Copyright (C) 2026 The YAAP Project
// SPDX-License-Identifier: BSD-3-Clause-Clear

#ifndef __SNAP_GRALLOC4_LOADER_H__
#define __SNAP_GRALLOC4_LOADER_H__

#include <android-base/properties.h>
#include <debug_callback_intf.h>
#include <display_properties.h>
#include <dlfcn.h>
#include <log/log.h>

#include <memory>
#include <string>

namespace snapalloc {

// Same condition as in GrallocSnapHelper. It must not differ, because the allocator of the buffers
// decides with it which layout they have.
inline bool IsSnapAllocEnabled() {
  static const bool enabled = [] {
    const std::string property = android::base::GetProperty(ENABLE_SNAPALLOC_PROP, "0");
    return property == "1" || property == "true";
  }();
  return enabled;
}

// The object that serves the interface for buffers with the gralloc4 layout
template <typename Interface>
std::shared_ptr<Interface> FetchGralloc4(const char *symbol, ::sdm::DebugCallbackIntf *dbg) {
  static void *lib = dlopen("vendor.qti.hardware.display.snapalloc-gralloc4.so", RTLD_NOW);
  if (lib == nullptr) {
    ALOGE("%s: Unable to load the gralloc4 back end", __FUNCTION__);
    return nullptr;
  }
  using Fetch = std::shared_ptr<Interface> (*)(::sdm::DebugCallbackIntf *);
  auto fetch = reinterpret_cast<Fetch>(dlsym(lib, symbol));
  if (fetch == nullptr) {
    ALOGE("%s: Unable to find %s", __FUNCTION__, symbol);
    return nullptr;
  }
  return fetch(dbg);
}

}  // namespace snapalloc

#endif  // __SNAP_GRALLOC4_LOADER_H__
