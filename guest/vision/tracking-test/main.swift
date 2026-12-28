// SPDX-License-Identifier: GPL-3.0-or-later
import Foundation

// `TrackingTest --refusals [SECONDS [WAIT]]`: only the refusal test, without a window, for a system without a display and
// for a program that is no installed app. SECONDS: how long to listen for input events; WAIT: before it begins, for a job
// that starts with the system.
if let at = CommandLine.arguments.firstIndex(of: "--refusals") {
  let numbers = CommandLine.arguments[(at + 1)...].map { Int32($0) ?? 0 }
  sleep(UInt32(max(numbers.count > 1 ? numbers[1] : 0, 0)))
  exit(refusals_run(stdout, numbers.first ?? 0) == 0 ? 0 : 1)
}
TrackingTest.main()
