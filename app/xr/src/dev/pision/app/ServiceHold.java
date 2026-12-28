// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/**
 * Pision: whether BackgroundService is wanted, and with which of its starts it may end. Android delivers a start some time
 * after it was asked for. A stop that comes before finds no service yet, and one that ends the service with a start on its
 * way ends the whole app, for that start promised a notice (startForegroundService). So the service ends itself, on
 * its own thread, and only with the number of the last start it has seen: Android then keeps it for a later one.
 */
final class ServiceHold {
    private boolean wanted;
    private int last;

    synchronized void want() {
        wanted = true;
    }

    synchronized void drop() {
        wanted = false;
    }

    /** A start has arrived. */
    synchronized void arrived(int startId) {
        last = startId;
    }

    /** The number to end the service with, or 0: it stays, or no start has arrived. */
    synchronized int over() {
        return wanted ? 0 : last;
    }
}
