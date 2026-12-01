<!-- Portions Copyright 2026 The Hollycast Authors -->
# Community cheats

Pause an offline game and open **Tools → Memory Inspector** or open the inspector from **Cheats**. Search for a visible value, such as the number of lives, or start with an unknown value. Resume the game, change the value, then pause and narrow your results by its new value or how it changed. You can also browse RAM by address. Select an address, give the cheat a name and a write value, then enable it in **Cheats** and check its effect in gameplay. The inspector works without a RetroAchievements account and is unavailable in Hardcore mode.

**Submit a cheat** opens a GitHub issue draft for the selected local cheat. Review its ROM filename, game title, region, version and operations before posting. Check the working box only after observing the effect on that release. If GitHub asks you to paste the submission, the complete entry is on the clipboard.

**Community cheats** shows the submitted release and the status for the currently loaded release. Unknown and other releases stay untested. The catalog ships with the app. **Refresh catalog** reads the reviewed catalog on the HollyCast dev branch. Added codes start disabled.

Submissions arrive as issues. The player's `reported_status` records their experience. Every submission starts with `verification_status` set to `untested`. A maintainer reviews the issue, tests the code, and manually adds the entry to the `cheats` array in `catalog.json`. Set `verification_status` to `working` after confirming the submitted release.

To check another region or pressing, load it, try the same code and use **Community cheats → Copy release details**. Add that object to the original entry's `tested_releases` array after confirming it works. Every other release stays untested.

The Dreamcast fingerprint identifies the disc header, including its disc number and mastering date. An arcade fingerprint identifies the catalogued ROM set.

To enter an existing Dreamcast CodeBreaker or GameShark code, choose **Cheats → Add** and paste the whole sequence. The inspector creates 8-, 16-, or 32-bit set/freeze cheats. The importer also understands the supported master-code form (`0710`), delay (`0B0`), global enable condition (`0C`), and 16-bit write-once (`0F`). These prefixes describe decoded codes. Encrypted codes can begin with other digits.

The catalog keeps write-once operations, global conditions and delays distinct from regular writes. A global condition or delay affects all enabled local cheats. Submit the complete sequence together so the maintainer can reproduce it.
