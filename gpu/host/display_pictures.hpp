// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <map>

#include "../../kernel/display_link.h"

// One ordered link, under DisplayOut's lock. A reader cannot give us the
// same picture again until its acquired AImage has gone back with IDRL.
class DisplayPictures {
 public:
  void showing(const DisplayPacket& p) {
    retires_ = p.c == kDisplayVersion && (p.d & kDisplayRetiresBuffers);
  }

  bool known(uint64_t id) const { return sent_.count(id); }
  void shown(uint64_t id) { sent_[id].held = true; }

  // During a swapchain replacement even a 16-slot cache can fill up.
  // Tell the app which idle slot to forget before sending a new handle.
  template <class Send>
  bool make_room(Send send) {
    if (!retires_ || sent_.size() < kDisplayKnownBuffers) return true;
    for (const auto& picture : sent_) {
      if (picture.second.held) continue;
      retire(picture.first, send);
      return sent_.size() < kDisplayKnownBuffers;
    }
    return false;
  }

  template <class Send>
  void retire(uint64_t id, Send send) {
    auto it = sent_.find(id);
    if (it == sent_.end()) return;
    if (it->second.held) {
      it->second.retiring = true;
      return;
    }
    if (retires_ && !send(DisplayPacket{kDisplayRetire, uint32_t(id), uint32_t(id >> 32), 0, 0})) {
      it->second.retiring = true;
      return;
    }
    sent_.erase(it);
  }

  // End the previous mode's cache before acknowledging its handoff. A
  // surviving swapchain can still produce a frame, with a fresh IDBF.
  template <class Send>
  void handoff(Send send) {
    if (!retires_) return;
    for (auto it = sent_.begin(); it != sent_.end();) retire((it++)->first, send);
  }

  template <class Send>
  void released(uint64_t id, Send send) {
    auto it = sent_.find(id);
    if (it == sent_.end()) return;
    it->second.held = false;
    if (it->second.retiring) retire(id, send);
  }

  void disconnect() {
    sent_.clear();
    retires_ = false;
  }

 private:
  struct Picture {
    bool held = false;
    bool retiring = false;
  };
  bool retires_ = false;
  std::map<uint64_t, Picture> sent_;
};
