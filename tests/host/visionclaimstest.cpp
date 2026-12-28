// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: what is taken out of an installed app's entitlements (kernel/vision_claims.h), in both forms they have, and
// that a text or a DER made to hide a name does not keep it.
//   scripts/test-host.sh
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "../../kernel/vision_claims.h"

using namespace idroid::vision_claims;
using std::string;

static int g_failed;
#define CHECK(x) do { if (!(x)) { printf("visionclaimstest:%d: %s\n", __LINE__, #x); ++g_failed; } } while (0)

// The blob with its header, cleaned; "" when nothing is left. It is in a block of its exact size, for a sanitizer.
static string clean(uint32_t (*how)(uint8_t*, uint32_t, int*), const string& body, int* dropped) {
  std::vector<uint8_t> blob(8 + body.size(), 0xfa);
  memcpy(blob.data() + 8, body.data(), body.size());
  const uint32_t len = static_cast<uint32_t>(blob.size());
  for (int i = 0; i < 4; ++i) blob[4 + i] = static_cast<uint8_t>(len >> (24 - 8 * i));
  *dropped = 0;
  const uint32_t now = how(blob.data(), len, dropped);
  CHECK(now >= 8 && now <= len);
  CHECK((uint32_t{blob[4]} << 24 | uint32_t{blob[5]} << 16 | uint32_t{blob[6]} << 8 | blob[7]) == now);
  CHECK((now == len) == (*dropped == 0));
  return {reinterpret_cast<char*>(blob.data()) + 8, now - 8};
}

static const string kHead = "<?xml version=\"1.0\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD\" \"x\">\n<!-- a note --><plist version=\"1.0\">\n";
static string plist(const string& entries) { return kHead + "<dict>" + entries + "</dict>\n</plist>\n"; }
static string tlv(char tag, const string& body) {
  string out(1, tag);
  if (body.size() < 0x80) out += static_cast<char>(body.size());
  else out += "\x82", out += static_cast<char>(body.size() >> 8), out += static_cast<char>(body.size());
  return out + body;
}
static string pair(const string& name, const string& value) { return tlv(0x30, tlv(0x0c, name) + value); }
static string der(const string& pairs) { return tlv(0x70, string("\x02\x01\x01", 3) + tlv('\xb0', pairs)); }

int main() {
  int dropped;
  const string id = "<key>application-identifier</key>\n<string>T.a</string>", list = "<key>g</key><array><string>1</string><true/></array>",
               gaze = "<key>com.apple.private.arkit.authorization</key><array><string>eyeTracking</string></array>";
  auto xml = [&](const string& body) { return clean(clean_xml, body, &dropped); };

  // Nothing to take: the text stays as it is, notes and blanks included.
  for (const string& same : {plist(""), plist("\n " + id + "\n\t<!-- why -->" + list + "\n"), kHead + "<dict/></plist>", string()})
    CHECK(xml(same) == same && dropped == 0);
  CHECK(xml(plist("\n " + id + gaze + "\n" + list + "\n")) == plist(id + list) && dropped == 1);
  CHECK(xml(plist(gaze + list)) == plist(list) && xml(plist(list + gaze)) == plist(list) && xml(plist(gaze)) == plist(""));
  CHECK(xml(plist("<key>task_for_pid-allow</key><true/>" + id)) == plist(id));
  // A value with a tree in it goes with its name, and stays with another's.
  const string tree = "<dict><key>x</key><dict><key>y</key><array/></dict><!-- <dict> --></dict>";
  CHECK(xml(plist("<key>com.apple.hid.a</key>" + tree + list)) == plist(list));
  CHECK(xml(plist("<key>mine</key>" + tree)) == plist("<key>mine</key>" + tree) && dropped == 0);
  // Hidden: in another's value, in a note, as an entity, in the head, in the tail, before a second <dict>.
  CHECK(xml(plist("<key>mine</key><dict>" + gaze + "</dict>" + list)) == plist(list));
  CHECK(xml(plist("<!--" + gaze + "-->" + list)) == plist(list));
  CHECK(xml(plist("<key>&#99;om.apple.private.arkit.authorization</key><true/>" + list)) == plist(list));
  CHECK(xml("<!--" + gaze + "-->" + plist(list)).empty() && xml(plist(list) + "<!--" + gaze + "-->").empty());
  CHECK(xml("<!-- <dict></dict> -->" + plist(gaze + list)) == "<!-- <dict></dict> -->" + plist(list));
  CHECK(xml(kHead + "<dict></dict><dict>" + gaze + "</dict></plist>").empty());
  CHECK(xml("<!DOCTYPE plist [<!ENTITY a \"b\">]><plist>" + string("<dict>") + list + "</dict></plist>").empty());
  // What is no property list of this kind goes whole.
  for (const string& bad : {string("x"), string("<dict>"), plist("<true/>"), plist("<key>a</key>"), plist("<key>a</key><key>b</key><true/>"),
                            plist("<key>a</key><array>"), plist("<key><![CDATA[com.apple.private.a]]></key><true/>"), string("bplist00")})
    CHECK(xml(bad).empty() && dropped == 1);

  auto bin = [&](const string& body) { return clean(clean_der, body, &dropped); };
  const string yes("\x01\x01\xff", 3), did = pair("application-identifier", tlv(0x0c, "T.a")), dgaze = pair("com.apple.private.arkit.authorization", tlv(0x30, tlv(0x0c, "eyeTracking"))),
               big = pair("z", tlv(0x0c, string(300, 'z')));
  for (const string& same : {der(""), der(did), der(did + big), tlv(0x31, did), string()}) CHECK(bin(same) == same && dropped == 0);
  CHECK(bin(der(did + dgaze + big)) == der(did + big) && dropped == 1);
  CHECK(bin(der(dgaze + did)) == der(did) && bin(der(did + dgaze)) == der(did) && bin(der(dgaze)) == der(""));
  // The heads get shorter with what is in them.
  CHECK(bin(der(did + pair("com.apple.hid.a", tlv(0x0c, string(400, 'a'))))) == der(did));
  CHECK(bin(tlv(0x31, did + dgaze)) == tlv(0x31, did));
  for (const string& bad : {string("x"), der(did) + "x", tlv(0x30, did), der(tlv(0x31, "")), der(pair("", "") + "\x30"), string("\x70\x84\xff\xff\xff\xff", 6),
                            tlv(0x70, tlv('\xb0', did)), der(tlv(0x30, yes + yes))})
    CHECK(bin(bad).empty() && dropped == 1);
  // Cut anywhere, it is refused or left out, and nothing outside is read.
  const string whole = der(did + dgaze + big), text = plist(id + gaze + list);
  for (size_t n = 1; n < whole.size(); ++n) CHECK(bin(whole.substr(0, n)).empty());
  for (size_t n = 1; n < text.size(); ++n) CHECK(xml(text.substr(0, n)).find("com.apple.private.") == string::npos);
  puts(g_failed ? "FAILED" : "ok");
  return g_failed != 0;
}
