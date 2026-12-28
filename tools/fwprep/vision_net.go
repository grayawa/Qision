// SPDX-License-Identifier: GPL-3.0-or-later

package main

// visionOwnJobs puts Pision's DNS bridge (guest/dns, built for visionOS) into a visionOS job
// cache's LaunchDaemons where its binary is in the root: the job the phone has, and
// mDNSResponder gives up com.apple.dnssd.service to it. The phone's other daemons are built for
// iOS and stay out. The installer visionOS has is one of its own (vision_installer.go).
func visionOwnJobs(root string, jobs map[string]any) {
	ownJobs(root, jobs)
	delete(jobs, installerJobKey)
	delete(jobs, locationJobKey)
	visionTestJob(root, jobs)
	visionInstallerJob(root, jobs)
}
