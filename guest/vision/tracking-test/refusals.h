// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: what an ordinary program must not get at while arkitd has the wearer's hands and gaze (refusals.c).
#pragma once
#include <stdio.h>

// Tries each way and writes a line for it. `seconds`: how long to listen for input events, 0: not at all. Returns how many
// were not as they should be.
int refusals_run(FILE* out, int seconds);

typedef struct {
  int regions, writable;  // shared with other processes, and of them those this process may write to
  unsigned long long bytes, writable_bytes;
  int send_rights;
} SharedWith;
// What this process shares with others at the moment: before and after a session, to see what came with it.
SharedWith shared_now(void);
