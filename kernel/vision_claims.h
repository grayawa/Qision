// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: what an installed app's signature may claim on visionOS. On a real headset AMFI does not start an app that
// claims an entitlement Apple did not grant it. Here nobody checks who signed an app, so a claim of one of the rights
// that only Apple's programs have (over arkitd, the input events, the sandbox, a permission of the user) would be
// believed by every program that asks for it. Such claims are taken out of the signature before anyone sees them, and
// the app starts with the others.
#pragma once
#include <cstdint>
#include <string_view>

namespace idroid::vision_claims {

// Whether an entitlement is one that no app of others has.
bool apples_own(std::string_view entitlement);

// Take those out of the two forms that a signature has its entitlements in, a blob with its 8 bytes of header (magic
// and length, big endian), in place. The new length, header included. What cannot be read, or hides a name, goes whole:
// then the length is 8. `dropped` counts what went.
uint32_t clean_xml(uint8_t* blob, uint32_t len, int* dropped);
uint32_t clean_der(uint8_t* blob, uint32_t len, int* dropped);

}  // namespace idroid::vision_claims
