// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/** The notice that visionOS runs goes when it has ended, however the stop and Android's late starts fall. */
public final class ServiceHoldTest {
    /** Android's side of a started service: the starts asked for, the ones delivered, and what stopSelf(id) does. */
    private static final class Android {
        final ServiceHold hold = new ServiceHold();
        int asked, delivered;
        boolean runs;

        void start() {
            hold.want();
            ++asked;
        }

        void stop() {
            hold.drop();
            if (runs) look();
        }

        void deliver() {
            runs = true;
            hold.arrived(++delivered);
            look();
        }

        void look() {
            int id = hold.over();
            if (id != 0 && id == asked) runs = false;  // an earlier number ends nothing
        }
    }

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        Android a = new Android();
        a.start();
        a.deliver();
        check(a.runs, "it runs with visionOS");
        a.stop();
        check(!a.runs, "and goes with it");
        a = new Android();
        a.start();
        a.stop();  // visionOS did not start: the service has not begun yet
        a.deliver();
        check(!a.runs, "a stop before the service has begun");
        a = new Android();
        a.start();
        a.deliver();
        a.start();
        a.stop();
        check(a.runs, "not ended with a start on its way: Android would end the app");
        a.deliver();
        check(!a.runs, "but as soon as that start has come");
        a = new Android();
        a.start();
        a.deliver();
        a.hold.drop();  // visionOS restarts: the stop's turn comes after the new start
        a.start();
        a.look();
        a.deliver();
        check(a.runs, "a restart keeps it");
        System.out.println("ServiceHoldTest: ok");
    }
}
