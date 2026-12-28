// SPDX-License-Identifier: GPL-3.0-or-later

// The host's library (app/xr/jni/xr_host.c) for XrHostTest, on a computer: it says only which session runs.
static int runs, begun;

int Java_dev_pision_app_XrHost_nativeStart(void) { return runs ? 1 : (runs = ++begun, 1); }
void Java_dev_pision_app_XrHost_nativeStop(void) { runs = 0; }
void Java_dev_pision_app_XrHost_nativeFront(void) {}
int Java_dev_pision_app_XrHostTest_session(void) { return runs; }
