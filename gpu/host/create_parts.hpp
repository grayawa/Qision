// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "reims_graphics_wire.h"

namespace idroid {

// Cuts the pipeline create `message` of `size` bytes, larger than ring 0, into messages of at most
// `most` bytes (a multiple of 8) and gives each to `put` in order: RGFX_CMD_PIPELINE_CREATE_PART,
// which the device puts together again. The create's header gets its size and `seqno` in the parts
// alone, as every message's does in the ring alone, and each part has that seqno.
template <typename Put>
void for_each_create_part(const uint8_t* message, uint32_t size, uint64_t seqno, uint32_t most, Put put) {
  RgfxPipelineCreatePart head = {};
  head.header.type = RGFX_CMD_PIPELINE_CREATE_PART;
  head.header.seqno = seqno;
  memcpy(&head.obj_id, message + sizeof(RgfxMsgHeader), sizeof head.obj_id);
  head.total = size;
  std::vector<uint8_t> part;
  for (uint32_t at = 0; at < size;) {
    const uint32_t bytes = std::min<uint32_t>(size - at, most - sizeof head);
    head.header.size = static_cast<uint32_t>(sizeof head) + bytes;
    head.offset = at;
    part.resize(head.header.size);
    memcpy(part.data(), &head, sizeof head);
    memcpy(part.data() + sizeof head, message + at, bytes);
    if (at == 0) {
      RgfxMsgHeader whole;
      memcpy(&whole, message, sizeof whole);
      whole.size = size;
      whole.seqno = seqno;
      memcpy(part.data() + sizeof head, &whole, sizeof whole);
    }
    put(part.data(), head.header.size);
    at += bytes;
  }
}

}  // namespace idroid
