// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: ends visionOS's idle services while memory is short, and from a little before that (idle_exit.h has the
// rules). launchd starts them again when somebody asks. Once a minute the log says how many went and came back.
#pragma once
#include <cstdint>
#include <cstring>

namespace idroid::vision {

// Whether a program is left alone by the faster pace of a start (idle_exit.h), by its path in the guest. These were asked
// again, after 10 s or more without work, between second 30 and 120 of each of five recorded starts of 24N311 on the
// headset: accounts, contacts, health, Screen Time, the search, what installs and keeps assets. The first app that
// opens asks many of them, too. An end would only start them twice. After the start they are services like all others.
inline bool asked_again_in_a_start(const char* path) {
  static constexpr const char* kNames[] = {
      "CategoriesService", "ContextService", "IMDPersistenceAgent", "ManagedSettingsAgent", "MobileGestaltHelper",
      "ScreenTimeAgent", "ScreenTimeSettingsAgent", "UsageTrackingAgent", "accessoryd", "accountsd", "adid",
      "amsengagementd", "atc", "audioanalyticsd", "backupd", "biomed", "callservicesd", "cdpd", "chronod", "cloudd",
      "com.apple.datamigrator", "contactsd", "containermanagerd_system", "contextstored", "coreduetd", "countryd",
      "cryptexd", "ctkd", "dasd", "deviceconfigurationd", "dmd", "donotdisturbd", "eligibilityd",
      "facetimemessagestored", "familycircled", "filecoordinationd", "findmydeviced", "followupd",
      "generativeexperiencesd", "geod", "healthd", "icloudmailagent", "itunesstored", "linkd", "lockdownd",
      "managedassetsd", "mobileactivationd", "mobileassetd", "nehelper", "privacyaccountingd", "promotedcontentd",
      "remindd", "searchd", "softwareupdateservicesd", "suggestd", "togetherd", "usernotificationsd",
  };
  const char* slash = strrchr(path, '/');
  const char* name = slash ? slash + 1 : path;
  for (const char* n : kNames)
    if (strcmp(name, n) == 0) return true;
  return false;
}

// Once a second in the first process. `pct`: the share of memory available, `critical_ns`: for how long it has been
// under critical's mark.
void end_idle_services(long pct, int64_t critical_ns, int64_t now_ns);

}  // namespace idroid::vision
