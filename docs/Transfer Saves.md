<!-- Portions Copyright 2026 The Hollycast Authors -->
# Transfer VMUs and save states

Stop the game first. In standalone Hollycast, open **Settings → Controls → VMU Settings → Transfer Saves**. This tool is unavailable on Switch. The network methods appear only on builds that include them.

Choose a VMU to move a memory card with its in-game saves. Choose a save state to resume a snapshot of a running game. For states, use a trusted source, the same game revision and compatible Hollycast versions. A transfer is a one-time copy. Repeat it after making more progress on the other device.

## Send a file

1. Choose **Send / Export → File**. Select the cards or states you want, then **Export to folder**.
2. Copy the resulting `.hollysave` bundle to the destination device.
3. Choose **Receive / Import → File → Open save bundle**, pick the file and review the contents.

If the scan reports unreadable folders, check permissions before relying on the export as a backup.

## On the same local network

1. On the **receiver**, choose **Receive / Import → Local network → Get local code**. If several addresses appear, choose the one on the network shared with the sender.
2. On the **sender**, choose **Send / Export → Local network**. Select the saves, enter the **Local receiver code** within five minutes and choose **Send to Hollycast**.
3. Keep both apps open. Review the saves on the receiver. If the devices cannot reach each other, check whether guest Wi-Fi blocks communication between devices or use a file instead.

## Over the internet

1. On the **sender**, choose **Send / Export → Internet**, select the saves and choose **Create Internet code**. Share all eight digits privately.
2. On the **receiver**, choose **Receive / Import → Internet**, enter the code within five minutes and choose **Connect to sender**. If it expires, create a fresh code.
3. Compare the separate six-digit verification number on both screens. If it differs, cancel. If it matches, choose **Numbers match. Send saves** and **Numbers match. Receive saves** on the respective devices.
4. Leave both apps open while the encrypted transfer passes through the Cloudflare relay. The receiver reviews the contents before import. Neither player needs a Cloudflare account.

Use the code from Transfer Saves. A private game room code, a Remote Play PIN or an older Quick Tunnel link cannot join a save transfer.

## Review incoming saves

An existing name starts on **Skip**. Decide what should be active when you next launch the game.

| Choice | What happens |
| --- | --- |
| Skip | Your current save stays active. |
| Keep both for a VMU | The incoming card becomes active. Find the previous card under a dated name in the VMU manager. |
| Keep both for a state | The incoming state takes its original slot. The previous state moves to a free manual slot. |
| Replace for a state | The incoming state takes the slot. The outgoing state becomes its [backup](Save-state%20backups.md), replacing the previous backup. |

Choose **Import selected**. If you see **Review replacements**, check the affected slots before **Back up and replace**. Use **Go back** to change the selection. Check the result for backup names and slots. **Keep reviewing** returns to pending files if you close by mistake.

For browser mini-games and restoring phone snapshots, see [Phone VMU](Phone%20VMU.md).
