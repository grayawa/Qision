<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Security / 安全问题

Please report a security fault in private: on this repository's page choose **Security** → **Report a vulnerability**. Do not open an issue for it.
请私下报告安全漏洞：在本仓库页面选 **Security** → **Report a vulnerability**，不要公开提交。

**What counts:** another Android app reading or changing visionOS's data through Pision; a file or a web page that makes Pision
run code outside the app; Pision sending data that this repository does not mention; a fault in how the firmware is checked.

**Known, not a report:** apps you add are not confined and can read other apps' data in visionOS ([README](README.md#installing-ipa-files));
whoever may use `adb` on the headset can reach much of what is on it.

Say which version of Pision and of PICO OS you use, and how to see the fault. One person looks after Pision, so there is no
promised time for an answer. Faults in iDroid's code that also exist in iDroid: tell us first, and we say where they belong.
