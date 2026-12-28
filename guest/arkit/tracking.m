// SPDX-License-Identifier: GPL-3.0-or-later
#include "tracking.h"

#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <stdlib.h>

struct PisionTracking {
  io_connect_t connection;
  mach_vm_address_t address;
};

static io_service_t find(void) {
  return IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PisionTracking"));
}

bool pision_tracking_there(void) {
  io_service_t s = find();
  if (s) IOObjectRelease(s);
  return s != IO_OBJECT_NULL;
}

PisionTracking *pision_tracking_open(uint32_t kinds) {
  io_service_t s = find();
  if (!s) return NULL;
  io_connect_t c = IO_OBJECT_NULL;
  kern_return_t kr = IOServiceOpen(s, mach_task_self(), kinds, &c);
  IOObjectRelease(s);
  if (kr) return NULL;
  mach_vm_address_t address = 0;
  mach_vm_size_t size = 0;
  kr = IOConnectMapMemory64(c, 0, mach_task_self(), &address, &size, kIOMapAnywhere | kIOMapReadOnly);
  const IdtmMemory *m = (const IdtmMemory *)address;
  if (kr || size < sizeof *m || m->magic != kIdtmMagic || m->version != kIdtrVersion || !m->slots ||
      m->slot_size < sizeof(IdtmSlot) || m->first_slot + (uint64_t)m->slots * m->slot_size > size) {
    IOServiceClose(c);
    return NULL;
  }
  PisionTracking *t = malloc(sizeof *t);
  if (!t) {
    IOServiceClose(c);
    return NULL;
  }
  *t = (PisionTracking){c, address};
  return t;
}

void pision_tracking_close(PisionTracking *t) {
  if (!t) return;
  // The mapping stays: every connection of this process has the same one, and ikernel clears it with the last.
  IOServiceClose(t->connection);
  free(t);
}

int pision_tracking_next(PisionTracking *t, uint64_t *have, unsigned ms, IdtrRecord *out) {
  // A record that is written over while it is copied has a newer one after it; three in a row would take a reader
  // that stood still for a whole round of the slots each time.
  for (int i = 0; i < 3; i++) {
    uint64_t in[2] = {*have, ms}, newest = 0;
    uint32_t n = 1;
    kern_return_t kr = IOConnectCallScalarMethod(t->connection, 0, in, 2, &newest, &n);
    if (kr) return kr == kIOReturnTimeout ? 0 : -1;
    if (newest <= *have) return 0;
    if (!idtm_take((const IdtmMemory *)t->address, newest, out)) continue;
    *have = newest;
    return 1;
  }
  return 0;
}

bool pision_tracking_now(PisionTracking *t, IdtrNow *out) { return idtm_now((const IdtmMemory *)t->address, out); }

bool pision_tracking_sensor(PisionTracking *t, const IdtrPose *place) {
  return !IOConnectCallStructMethod(t->connection, 1, place, sizeof *place, NULL, NULL);
}
