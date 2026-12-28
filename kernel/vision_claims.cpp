// SPDX-License-Identifier: GPL-3.0-or-later

#include "vision_claims.h"

#include <cstring>
#include <memory>
#include <new>

namespace idroid::vision_claims {
namespace {

constexpr uint32_t kHeader = 8;

void put_be32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}

uint32_t finish(uint8_t* blob, uint32_t len) {
  put_be32(blob + 4, len);
  return len;
}

uint32_t all_gone(uint8_t* blob, int* dropped) {
  ++*dropped;
  return finish(blob, kHeader);
}

// ---- XML: a property list whose top is one <dict>.
struct Text {
  std::string_view all;
  size_t at = 0;

  bool starts(std::string_view what) const { return all.substr(at).starts_with(what); }
  // Past blanks and comments.
  bool skip_space() {
    for (;;) {
      while (at < all.size() && strchr(" \t\r\n", all[at])) ++at;
      if (!starts("<!--")) return at < all.size();
      const size_t end = all.find("-->", at + 4);
      if (end == all.npos) return false;
      at = end + 3;
    }
  }
  // To the first thing in the property list, past what comes before it.
  bool skip_head() {
    for (;;) {
      if (!skip_space()) return false;
      if (!starts("<?") && !starts("<!DOCTYPE") && !starts("<plist")) return true;
      const size_t end = all.find('>', at);
      if (end == all.npos || all.substr(at, end - at).find('[') != all.npos) return false;  // names of its own
      at = end + 1;
    }
  }
  // Past one element with everything in it, beginning at its tag.
  bool skip_element() {
    int depth = 0;
    do {
      at = all.find('<', at);
      if (at == all.npos) return false;
      if (starts("<!--")) {
        if (!skip_space()) return false;
        continue;
      }
      if (starts("<!") || starts("<?")) return false;
      const size_t end = all.find('>', at);
      if (end == all.npos) return false;
      if (all[at + 1] == '/') --depth;
      else if (all[end - 1] != '/') ++depth;
      at = end + 1;
    } while (depth > 0);
    return depth == 0;
  }
};

// A name of Apple's anywhere in an entry's value: the kernel looks a name up in the text without minding where it is.
bool hides_one(std::string_view value) {
  for (size_t at = value.find("<key>"); at != value.npos; at = value.find("<key>", at + 5)) {
    const std::string_view name = value.substr(at + 5);
    if (apples_own(name.substr(0, name.find('<')))) return true;
  }
  return false;
}

// ---- DER: [APPLICATION 16] { INTEGER 1, [16] { SEQUENCE { UTF8String name, value }… } }, and the older SET of the same
// pairs.
struct Tlv {
  const uint8_t* start;
  const uint8_t* body;
  size_t len;
  uint8_t tag;
  const uint8_t* end() const { return body + len; }
};

bool read(const uint8_t* p, const uint8_t* end, Tlv* out) {
  if (end - p < 2 || (p[0] & 0x1f) == 0x1f) return false;
  *out = {.start = p, .body = p + 2, .len = p[1], .tag = p[0]};
  if (p[1] & 0x80) {
    const int n = p[1] & 0x7f;
    if (n < 1 || n > 4 || end - p < 2 + n) return false;
    out->len = 0;
    for (int i = 0; i < n; ++i) out->len = out->len << 8 | p[2 + i];
    out->body += n;
  }
  return out->len <= static_cast<size_t>(end - out->body);
}

// The tag and the length of a value of `len` bytes, in the shortest form; how many bytes.
size_t put_head(uint8_t* p, uint8_t tag, size_t len) {
  p[0] = tag;
  if (len < 0x80) return p[1] = static_cast<uint8_t>(len), 2;
  int n = 1;
  while (n < 4 && len >> (8 * n)) ++n;
  p[1] = static_cast<uint8_t>(0x80 | n);
  for (int i = 0; i < n; ++i) p[2 + i] = static_cast<uint8_t>(len >> (8 * (n - 1 - i)));
  return static_cast<size_t>(2 + n);
}

}  // namespace

bool apples_own(std::string_view name) {
  for (std::string_view prefix : {"com.apple.private.", "com.apple.hid.", "com.apple.iohideventsystem.", "com.apple.security.exception.",
                                  "com.apple.security.temporary-exception.", "com.apple.system-task-ports"})
    if (name.starts_with(prefix)) return true;
  return name == "task_for_pid-allow" || name == "platform-application";
}

uint32_t clean_xml(uint8_t* blob, uint32_t len, int* dropped) {
  if (len <= kHeader) return len;
  char* const base = reinterpret_cast<char*>(blob) + kHeader;
  Text text{.all = {base, len - kHeader}};
  if (!text.skip_head()) return all_gone(blob, dropped);
  if (text.starts("<dict/>")) return hides_one(text.all) ? all_gone(blob, dropped) : len;
  // A name in a comment of the head would be found by the kernel, which looks for it in the text.
  if (!text.starts("<dict>") || hides_one(text.all.substr(0, text.at))) return all_gone(blob, dropped);
  text.at += 6;
  std::unique_ptr<char[]> out(new (std::nothrow) char[text.all.size()]);  // the entries that stay
  if (!out) return all_gone(blob, dropped);
  const size_t first = text.at;
  size_t kept = 0;
  const int before = *dropped;
  for (;;) {
    const size_t gap = text.at;
    if (!text.skip_space()) return all_gone(blob, dropped);
    if (hides_one(text.all.substr(gap, text.at - gap))) ++*dropped;  // in a comment
    if (text.starts("</dict>")) break;
    const size_t start = text.at;
    if (!text.starts("<key>")) return all_gone(blob, dropped);
    const size_t name_at = start + 5, name_end = text.all.find('<', name_at);
    if (name_end == text.all.npos || !text.all.substr(name_end).starts_with("</key>")) return all_gone(blob, dropped);
    const std::string_view name = text.all.substr(name_at, name_end - name_at);
    text.at = name_end + 6;
    const size_t value = text.at;
    if (!text.skip_space() || text.starts("</") || text.starts("<key>") || !text.skip_element()) return all_gone(blob, dropped);
    // An entity can write a name in a way that only a parser reads.
    if (apples_own(name) || name.find('&') != name.npos || hides_one(text.all.substr(value, text.at - value))) {
      ++*dropped;
      continue;
    }
    memcpy(out.get() + kept, base + start, text.at - start);
    kept += text.at - start;
  }
  const std::string_view tail = text.all.substr(text.at + 7);
  if (tail.find('<') != tail.npos && !tail.substr(tail.find('<')).starts_with("</plist>")) return all_gone(blob, dropped);
  if (hides_one(tail)) return all_gone(blob, dropped);
  if (*dropped == before) return len;
  const size_t rest = text.all.size() - text.at;
  memmove(base + first + kept, base + text.at, rest);
  memcpy(base + first, out.get(), kept);
  return finish(blob, static_cast<uint32_t>(kHeader + first + kept + rest));
}

uint32_t clean_der(uint8_t* blob, uint32_t len, int* dropped) {
  if (len <= kHeader) return len;
  const uint8_t* const end = blob + len;
  Tlv outer, version{}, list;
  if (!read(blob + kHeader, end, &outer) || outer.end() != end) return all_gone(blob, dropped);
  if (outer.tag == 0x70) {
    if (!read(outer.body, outer.end(), &version) || version.tag != 0x02 || !read(version.end(), outer.end(), &list) ||
        list.tag != 0xb0 || list.end() != outer.end())
      return all_gone(blob, dropped);
  } else if (outer.tag == 0x31) {
    list = outer;
  } else {
    return all_gone(blob, dropped);
  }
  std::unique_ptr<uint8_t[]> entries(new (std::nothrow) uint8_t[list.len ? list.len : 1]);
  if (!entries) return all_gone(blob, dropped);
  size_t kept = 0;
  const int before = *dropped;
  for (const uint8_t* p = list.body; p < list.end();) {
    Tlv entry, name;
    if (!read(p, list.end(), &entry) || entry.tag != 0x30 || !read(entry.body, entry.end(), &name) || name.tag != 0x0c)
      return all_gone(blob, dropped);
    p = entry.end();
    if (apples_own({reinterpret_cast<const char*>(name.body), name.len})) {
      ++*dropped;
      continue;
    }
    memcpy(entries.get() + kept, entry.start, static_cast<size_t>(entry.end() - entry.start));
    kept += static_cast<size_t>(entry.end() - entry.start);
  }
  if (*dropped == before) return len;
  // Shorter than before in every part, so it fits; the version is put where the new head ends.
  uint8_t head[6], outer_head[6], number[16];
  const size_t version_len = version.start ? static_cast<size_t>(version.end() - version.start) : 0;
  if (version_len > sizeof number) return all_gone(blob, dropped);
  if (version_len) memcpy(number, version.start, version_len);
  const size_t n = put_head(head, list.tag, kept);
  const bool nested = version.start != nullptr;
  const size_t inside = nested ? version_len + n + kept : 0, m = nested ? put_head(outer_head, outer.tag, inside) : 0;
  uint8_t* out = blob + kHeader;
  memcpy(out, outer_head, m), out += m;
  memcpy(out, number, version_len), out += version_len;
  memcpy(out, head, n), out += n;
  memcpy(out, entries.get(), kept), out += kept;
  return finish(blob, static_cast<uint32_t>(out - blob));
}

}  // namespace idroid::vision_claims
