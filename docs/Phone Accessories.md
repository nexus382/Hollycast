<!-- Portions Copyright 2026 The Hollycast Authors -->
# Use a phone as a VMU, wheel or fishing rod

Use a phone browser with a supported standalone host. Open **Settings → Phone Accessories** for pairing. The original Controls and On-screen display shortcuts also work.

## Mirror a VMU or play a mini-game

Connect both devices to the same local network. Enable **Connect Phone**, choose the card and scan its QR code. Wait until the Dreamcast finishes saving before opening a mini-game. Choose **Return to Dreamcast** and wait for synchronization before closing the browser. See [Phone VMU](Phone%20VMU.md) for linking and recovery.

## Pair a wheel or rod

1. Stop any browser Remote Play session or active phone controller first. Under **Settings → Controls**, choose the Dreamcast port the game uses.
2. For steering, select **Controller**, or **Racing Controller** if the game supports it. For fishing, select **Fishing Controller**.
3. Choose **Motion via Cloudflare** for a temporary HTTPS page with sensor access, or local Wi-Fi for touch controls on the same network. Enable **Use Phone as Steering Wheel** or **Use Phone As Fishing Rod Controller** and scan the private QR code. Watch the game on the host screen.
4. For a wheel, hold the phone in landscape, tap **Enable tilt** and **Center wheel**. Adjust dead zone and full-lock angle in **Wheel settings**. For a rod, hold it upright, allow motion access and use **Recenter**. If sensors are unavailable, steer with the on-screen stick or use **Cast** and the reel controls.

## Tune the controls

For a wheel, start with **Standard**. Try **Arcade** for quicker turns or **Simulation** for a wider steering range. Choose drag, fixed or digital pedals, then adjust smoothing and steering direction. Recheck the center after rotating the phone.

For a rod, open **Motion settings** and practice a swing. Adjust the cast thresholds and steering dead zone. Return the phone to its resting position between casts. Circle the reel to vary speed or hold the reel button for steady input.

## Save a setup

In wheel settings or rod **Motion settings**, save up to 20 named profiles per controller. Reusing a name updates it. Wheel profiles keep steering, pedal and button choices. Rod profiles keep cast and steering adjustments. Profiles belong to the browser and page address. A new Cloudflare address has separate storage. Use the same local address for repeat touch play.

If pairing stops working, release the controls and check that the correct port is still enabled. Scan the current QR code again after restarting pairing. See [connection recovery](remote-play.md#phone-controller-connection-and-recovery) for the difference between Direct Wi-Fi and fallback connections.
