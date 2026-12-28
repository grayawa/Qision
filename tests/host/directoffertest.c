// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of which of the app's images gpu-host may draw into (gpu/host/direct_offer.h).
//   cc -std=gnu11 -Wall tests/host/directoffertest.c -o directoffertest && ./directoffertest
// The two ends together, with a link between them: app/xr/tests/host_test.c.
#include <stdio.h>

#include "../../gpu/host/direct_offer.h"

static int failures;
#define CHECK(cond) \
  do { \
    if (!(cond)) ++failures, fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
  } while (0)

int main(void) {
  struct DirectOffer o = {0};
  // Nothing offered, or an image of a set the window does not have.
  CHECK(direct_offer_take(&o, 1, 0) == -1);
  CHECK(direct_offer_made(&o, 1, 2, 0));
  CHECK(direct_offer_take(&o, 0, 0) == -1 && direct_offer_take(&o, 2, 0) == -1);
  // An image is taken once, and none while it is drawn into.
  o.hold_ns = 42;
  CHECK(direct_offer_take(&o, 1, 41) == -1 && o.free);
  CHECK(direct_offer_take(&o, 1, 42) == 2);
  o.hold_ns = 0;
  CHECK(direct_offer_take(&o, 1, 0) == -1 && !direct_offer_made(&o, 1, 0, 0));
  direct_offer_sent(&o, 1, true);
  CHECK(!o.drawn && direct_offer_take(&o, 1, 0) == -1);
  // An offer is good only of an app that has had the last frame.
  CHECK(!direct_offer_made(&o, 1, 0, 0) && direct_offer_made(&o, 1, 0, 1));
  // A frame that goes to the app the other way voids it, and the one of an image drawn into.
  direct_offer_sent(&o, 2, false);
  CHECK(direct_offer_take(&o, 1, 0) == -1);
  CHECK(direct_offer_made(&o, 1, 0, 2) && direct_offer_take(&o, 1, 0) == 0);
  direct_offer_sent(&o, 3, false);
  CHECK(o.drawn == kDirectDrawnInVain && direct_offer_take(&o, 1, 0) == -1);
  // The app may offer again at once, but the window has first to be done with the one it holds.
  CHECK(direct_offer_made(&o, 1, 1, 3) && direct_offer_take(&o, 1, 0) == -1);
  direct_offer_not_sent(&o);
  CHECK(direct_offer_take(&o, 1, 0) == 1);
  // What nobody was shown leaves the offer as it was.
  direct_offer_not_sent(&o);
  CHECK(direct_offer_take(&o, 1, 0) == 1);
  direct_offer_sent(&o, 4, true);
  // No image while a picture the other way has not come through the window's queue, unless it never will.
  CHECK(direct_offer_made(&o, 1, 2, 4));
  direct_offer_presented(&o, 1000), direct_offer_presented(&o, 2000);
  CHECK(direct_offer_take(&o, 1, 2000) == -1);
  direct_offer_arrived(&o);
  CHECK(direct_offer_take(&o, 1, 2000) == -1);
  direct_offer_arrived(&o), direct_offer_arrived(&o);
  CHECK(!o.on_way && direct_offer_take(&o, 1, 2000) == 2);
  direct_offer_not_sent(&o);
  direct_offer_presented(&o, 5000);
  CHECK(direct_offer_take(&o, 1, 5000 + DIRECT_COPY_LOST_NS) == -1);
  CHECK(direct_offer_take(&o, 1, 5001 + DIRECT_COPY_LOST_NS) == 2);
  // Another app: it knows of no frame, and the last one's image is drawn into in vain.
  direct_offer_relinked(&o);
  CHECK(o.drawn == kDirectDrawnInVain && !o.free && !o.last);
  direct_offer_not_sent(&o);
  CHECK(!o.free && direct_offer_made(&o, 1, 0, 0) && direct_offer_take(&o, 1, 0) == 0);
  if (failures) return 1;
  puts("directoffertest: ok");
  return 0;
}
