<!-- Portions Copyright 2026 The Hollycast Authors -->
# Community cheats

Pause a game and open **Cheats**. **Find in RAM** searches main memory for the current value of something visible in the game, such as the number of lives. Resume, change that value, pause again, and refine the search. Select a matching address and a write value to create a named local cheat. Enable the cheat and check its effect in gameplay.

**Submit a cheat** opens a GitHub issue draft for the selected local cheat. Review its ROM filename, game title, region, version and operations before posting. Check the working box only after observing the effect on that release. If GitHub asks you to paste the submission, the complete entry is on the clipboard.

**Community cheats** shows the submitted release and the status for the currently loaded release. Unknown and other releases stay untested. The catalog ships with the app. **Refresh catalog** reads the reviewed catalog on the HollyCast dev branch. Added codes start disabled.

Submissions arrive as issues. The player's `reported_status` records their experience. Every submission starts with `verification_status` set to `untested`. A maintainer reviews the issue, tests the code, and manually adds the entry to the `cheats` array in `catalog.json`. Set `verification_status` to `working` after confirming the submitted release.

To check another region or pressing, load it, try the same code and use **Community cheats → Copy release details**. Add that object to the original entry's `tested_releases` array after confirming it works. Every other release stays untested.

The Dreamcast fingerprint identifies the disc header, including its disc number and mastering date. An arcade fingerprint identifies the catalogued ROM set. The v1 catalog accepts direct 8-, 16-, and 32-bit set/freeze operations.
