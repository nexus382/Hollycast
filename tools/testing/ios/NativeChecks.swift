// SPDX-License-Identifier: GPL-2.0-or-later
import Darwin
import UIKit
import Vision
import XCTest

final class NativeChecks: XCTestCase {
    private enum Mode {
        case blue
        case orange

        // RGB565 green values expanded to 8-bit. The guest alternates these
        // shades while its mode stays latched.
        var greens: [Int] {
            switch self {
            case .blue: return [73, 150]
            case .orange: return [85, 125]
            }
        }
    }

    @MainActor
    func testDismissFirstRunChecklist() throws {
        continueAfterFailure = false
        let app = activateInLandscape()
        try dismissFirstRunChecklist(in: app)
    }

    @MainActor
    private func dismissFirstRunChecklist(in app: XCUIApplication) throws {
        let window = app.windows.firstMatch
        try tapMenuText("Done", in: app, exact: true)
        let deadline = Date().addingTimeInterval(10)
        repeat {
            let screenshot = window.screenshot()
            let frame = try recognizeFlightFrame(in: screenshot)
            if !frame.contains("READY TO PLAY"), !frame.contains("CHOOSE GAME FOLDER"),
               (frame.contains("ALL GAMES") || frame.contains("CONTINUE PLAYING") || frame.contains("FAVOURITES")) {
                attach(screenshot, "checklist-dismissed-library")
                return
            }
            Thread.sleep(forTimeInterval: 0.4)
        } while Date() < deadline
        attach(window.screenshot(), "failed-checklist-dismissal")
        throw CheckError.menuTextMissing("library after Done")
    }

    @MainActor
    func testRotateLibraryToLandscape() {
        continueAfterFailure = false
        let app = activateInLandscape()
        attach(app.windows.firstMatch.screenshot(), "landscape-library")
    }

    @MainActor
    func testDismissPauseTipInRunningFixture() {
        continueAfterFailure = false
        let app = activateRunningApp()
        let tip = app.alerts["Help Tip"]
        guard tip.waitForExistence(timeout: 10) else { return }
        let pauseHelp = tip.staticTexts["To pause the game, press Up+Down or Left+Right on the virtual DPad."]
        XCTAssertTrue(pauseHelp.exists, "An unexpected Help Tip interrupted the fixture.")
        attach(app.windows.firstMatch.screenshot(), "guest-pause-tip")
        let ok = tip.buttons["OK"]
        XCTAssertTrue(ok.isHittable, "The pause tip could not be dismissed.")
        ok.tap()
        XCTAssertTrue(tip.waitForNonExistence(timeout: 10), "The pause tip stayed visible.")
    }

    @MainActor
    func testTouchBackgroundAndSaveState() throws {
        continueAfterFailure = false
        let app = XCUIApplication(bundleIdentifier: "org.hollycast.Hollycast")
        app.launchEnvironment["HOLLYCAST_IOS_SMOKE"] = "1"
        app.launchEnvironment["HOLLYCAST_IOS_AUDIO_EVIDENCE"] = "1"
        XCUIDevice.shared.orientation = .landscapeLeft
        app.launch()

        let help = app.alerts["Help Tip"].buttons["OK"]
        if help.waitForExistence(timeout: 5) {
            help.tap()
        }
        try waitForMode(.blue, in: app, artifact: "guest-before-touch")
        Thread.sleep(forTimeInterval: 3)

        try pressA(in: app)
        try waitForMode(.orange, in: app, artifact: "guest-after-native-A-touch")
        Thread.sleep(forTimeInterval: 3)

        try useStateMenu("Save State", in: app)
        try waitForMode(.orange, in: app, artifact: "guest-after-save")

        try pressA(in: app)
        try waitForMode(.blue, in: app, artifact: "guest-mutated-after-save")

        try useStateMenu("Load State", in: app)
        try waitForMode(.orange, in: app, artifact: "guest-restored")
        try pressA(in: app)
        try waitForMode(.blue, in: app, artifact: "guest-touch-after-load")

        app.terminate()
        app.launch()
        try waitForMode(.blue, in: app, artifact: "guest-after-cold-relaunch")
        try useStateMenu("Load State", in: app)
        try waitForMode(.orange, in: app, artifact: "guest-restored-after-cold-relaunch")
        Thread.sleep(forTimeInterval: 3)
        try checkBackgroundResume(of: app, in: .orange)
    }

    @MainActor
    func testGravityWaveFlight() throws {
        continueAfterFailure = false
        let app = XCUIApplication(bundleIdentifier: "org.hollycast.Hollycast")
        XCUIDevice.shared.orientation = .landscapeLeft
        app.launch()

        try openGravityWave(in: app)

        try pressA(in: app)
        let first = try waitForFlightFrame(in: app, artifact: "gravity-wave-first-flight", timeout: 35) {
            $0.activeHUD != nil
        }.activeHUD!
        let progress = try waitForFlightFrame(in: app, artifact: "gravity-wave-progress", timeout: 35) {
            guard let hud = $0.activeHUD else { return false }
            return hud.score > first.score && hud.distance > first.distance && hud.distance >= 2
        }.activeHUD!

        try pressFlightControl(in: app, fromBottom: 48.125)
        _ = try waitForFlightFrame(in: app, artifact: "gravity-wave-native-start-pauses", timeout: 15) {
            $0.isPaused
        }
        try pressFlightControl(in: app, fromBottom: 48.125)
        let resumed = try waitForFlightFrame(in: app, artifact: "gravity-wave-native-start-resumes", timeout: 25) {
            guard let hud = $0.activeHUD else { return false }
            return hud.score > progress.score && hud.distance > progress.distance
        }.activeHUD!

        try pressFlightControl(in: app, fromBottom: 48.125)
        _ = try waitForFlightFrame(in: app, artifact: "gravity-wave-before-abort", timeout: 15) {
            $0.isPaused
        }
        // B sits one button width to the right and above A in the grouped layout.
        try pressFlightControl(in: app, fromRight: 48.125, fromBottom: 103.125)
        _ = try waitForFlightFrame(in: app, artifact: "gravity-wave-native-b-returns-to-title", timeout: 20) {
            $0.isTitle
        }
        try pressA(in: app)
        let window = app.windows.firstMatch
        let start = ProcessInfo.processInfo.systemUptime
        var firstFrames: [XCUIScreenshot] = []
        // A fast flight can pass the previous score while Vision reads the first image.
        repeat {
            firstFrames.append(window.screenshot())
            if firstFrames.count == 6 || ProcessInfo.processInfo.systemUptime - start >= 2.4 { break }
            Thread.sleep(forTimeInterval: 0.18)
        } while true

        var resetHUD: FlightFrame.HUD?
        func sawRestartProgress(in screenshot: XCUIScreenshot) throws -> Bool {
            let frame = try recognizeFlightFrame(in: screenshot)
            print("gravity-wave-restart-observation: \(frame.evidence)")
            if frame.isDefeat || frame.isPaused || (resetHUD != nil && frame.isTitle) {
                attach(screenshot, "failed-gravity-wave-restart-interrupted")
                throw CheckError.missingFlightFrame("gravity-wave-restart-interrupted")
            }
            guard let hud = frame.activeHUD else { return false }
            if let resetHUD {
                guard hud.score > resetHUD.score && hud.distance > resetHUD.distance else { return false }
                attach(screenshot, "gravity-wave-native-a-restart-progress")
                return true
            }
            if hud.score < resumed.score && hud.distance < resumed.distance {
                resetHUD = hud
                attach(screenshot, "gravity-wave-native-a-restarts")
            }
            return false
        }

        for screenshot in firstFrames {
            if try sawRestartProgress(in: screenshot) { return }
        }
        while ProcessInfo.processInfo.systemUptime - start < 30 {
            if try sawRestartProgress(in: window.screenshot()) { return }
            Thread.sleep(forTimeInterval: 0.5)
        }
        for (index, screenshot) in firstFrames.enumerated() {
            attach(screenshot, "failed-gravity-wave-restart-burst-\(index)")
        }
        throw CheckError.missingFlightFrame("gravity-wave-native-a-restart-progress")
    }

    func testGravityWavePausePrompts() {
        func isPaused(_ text: String) -> Bool {
            FlightFrame(text: [.init(value: text, bounds: .zero)]).isPaused
        }

        XCTAssertTrue(isPaused("PAUSED START RESUME"))
        // The local iPad capture showed PAUSED, but Vision read its A as an R.
        XCTAssertTrue(isPaused("PRUSED START RESUME BABORT RUN"))
        XCTAssertFalse(isPaused("SCORE 0000034 000.6 KM SHIELD BOOST"))
        XCTAssertFalse(isPaused("GRAVITY WAVE START FLIGHT SOUND TEST"))
        XCTAssertFalse(isPaused("START RESUME"))
        XCTAssertFalse(isPaused("B ABORT RUN"))
    }

    @MainActor
    func testGravityWaveSustainedFlight() throws {
        continueAfterFailure = false
        let app = activateInLandscape()
        try openGravityWave(in: app)
        try pressA(in: app)
        let initialHUD = try waitForFlightFrame(in: app, artifact: "sustained-first-flight", timeout: 60) {
            $0.activeHUD != nil
        }.activeHUD
        let start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
        let startUTC = Int64(Date().timeIntervalSince1970 * 1_000)
        let rateRun = UUID().uuidString
        func rateMarker(_ phase: String, at ns: UInt64, utcMs: Int64) {
            print("gravity-rate-marker run=\(rateRun) test_pid=\(getpid()) phase=\(phase) clock=uptime-raw ns=\(ns) utc_ms=\(utcMs)")
        }
        rateMarker("begin", at: start, utcMs: startUTC)
        if let initialHUD {
            print("sustained-active seconds=0 score=\(initialHUD.score) distance_tenths_km=\(initialHUD.distance)")
        }
        var progressBaseline = initialHUD
        var lastObservedHUD = initialHUD
        var lastProgress: TimeInterval = 0
        var nextCheckpoint: TimeInterval = 60
        var steerLeft = true
        var recovering = false

        repeat {
            guard app.state == .runningForeground else {
                throw CheckError.missingFlightFrame("sustained-app-left-foreground")
            }
            let screenshot = app.windows.firstMatch.screenshot()
            let frame = try recognizeFlightFrame(in: screenshot)
            let observedAt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
            let observedUTC = Int64(Date().timeIntervalSince1970 * 1_000)
            let elapsed = TimeInterval(observedAt - start) / 1_000_000_000
            let seconds = Int(elapsed)
            let menu = frame.isPaused || frame.contains("READY TO PLAY")
                || frame.contains("CHOOSE GAME FOLDER") || frame.isTrackUpdateModal
            let hud = frame.activeHUD
            if frame.isTitle || menu {
                let phase = frame.isTitle ? "title" : "menu"
                rateMarker(phase, at: observedAt, utcMs: observedUTC)
                print("sustained-state seconds=\(seconds) state=\(phase)")
                progressBaseline = nil
                lastObservedHUD = nil
            } else if frame.isDefeat {
                if !recovering {
                    attach(screenshot, "sustained-loss-\(seconds)")
                    print("sustained-loss seconds=\(seconds)")
                }
                recovering = true
                progressBaseline = nil
                lastObservedHUD = nil
            } else if let hud {
                recovering = false
                print("sustained-active seconds=\(seconds) score=\(hud.score) distance_tenths_km=\(hud.distance)")
                if let observed = lastObservedHUD, hud.score < observed.score || hud.distance < observed.distance {
                    print("sustained-hud-discontinuity seconds=\(seconds) previous_score=\(observed.score) previous_distance_tenths_km=\(observed.distance)")
                    // A new baseline needs a later HUD with both fields advancing.
                    progressBaseline = hud
                } else if let baseline = progressBaseline, hud.score > baseline.score, hud.distance > baseline.distance {
                    lastProgress = elapsed
                    progressBaseline = hud
                    if elapsed >= nextCheckpoint {
                        attach(screenshot, "sustained-flight-\(seconds)")
                        print("sustained-progress seconds=\(seconds) score=\(hud.score) distance_tenths_km=\(hud.distance)")
                        if elapsed >= 1500 {
                            rateMarker("end", at: observedAt, utcMs: observedUTC)
                            return
                        }
                        nextCheckpoint += 60
                    }
                } else if progressBaseline == nil {
                    progressBaseline = hud
                }
                lastObservedHUD = hud
            }
            if elapsed - lastProgress > 65 {
                attach(screenshot, "failed-sustained-live-progress")
                print("failed-sustained-live-progress: \(frame.evidence)")
                throw CheckError.missingFlightFrame("sustained-live-progress")
            }

            if frame.isDefeat {
                try pressA(in: app)
            } else if hud != nil && !menu && !frame.isTitle {
                try steerFlight(in: app, left: steerLeft)
                steerLeft.toggle()
                try pressA(in: app, duration: 1.5)
            }
            Thread.sleep(forTimeInterval: 1.5)
        } while true
    }

    @MainActor
    private func openGravityWave(in app: XCUIApplication) throws {
        // The first-run checklist can cover a library row that OCR can still read.
        var initial = try waitForFlightFrame(in: app, artifact: "gravity-wave-library", timeout: 40) {
            $0.isTrackUpdateModal || $0.contains("READY TO PLAY") || $0.contains("GRAVITY WAVE")
        }
        if initial.isTrackUpdateModal {
            try tapMenuText("Later", in: app, exact: true)
            initial = try waitForFlightFrame(in: app, artifact: "gravity-wave-update-dismissed", timeout: 25) {
                !$0.isTrackUpdateModal && ($0.contains("READY TO PLAY") || $0.contains("GRAVITY WAVE"))
            }
        }
        if initial.contains("READY TO PLAY") {
            try dismissFirstRunChecklist(in: app)
            _ = try waitForFlightFrame(in: app, artifact: "gravity-wave-checklist-dismissed", timeout: 25) {
                !$0.contains("READY TO PLAY") && $0.contains("GRAVITY WAVE")
            }
        }
        try tapMenuText("Play", in: app, exact: true)
        let help = app.alerts["Help Tip"].buttons["OK"]
        if help.waitForExistence(timeout: 5) {
            help.tap()
        }
        _ = try waitForFlightFrame(in: app, artifact: "gravity-wave-title", timeout: 45) {
            $0.isTitle
        }
    }

    @MainActor
    private func steerFlight(in app: XCUIApplication, left: Bool) throws {
        let window = app.windows.firstMatch
        let frame = window.frame
        guard frame.width > frame.height else { throw CheckError.landscapeRequired }
        // Default grouped D-pad outer buttons and centerline in UIKit points.
        let x = left ? 55.0 : 165.0
        window.coordinate(withNormalizedOffset: CGVector(
            dx: x / frame.width, dy: 1 - 103.125 / frame.height
        )).press(forDuration: 0.60)
    }

    private struct FlightFrame {
        struct Text {
            let value: String
            let bounds: CGRect
        }

        struct HUD {
            let score: Int
            // The game displays kilometres to one decimal place.
            let distance: Int
        }

        let text: [Text]

        func contains(_ caption: String) -> Bool {
            allText.contains(caption)
        }

        private var allText: String {
            text.map(\.value).joined(separator: " ")
        }

        var isTitle: Bool {
            contains("START FLIGHT") && (contains("GRAVITY WAVE")
                || contains("ONE PILOT ENDLESS SKY") || contains("SOUND TEST"))
        }

        var isTrackUpdateModal: Bool {
            contains("HOLLYCAST UPDATES") && contains("UPDATE TRACK") && contains("UPDATE AND RESTART")
        }

        var isPaused: Bool {
            guard hasResumePrompt else { return false }
            return contains("PAUSED") || allText.filter(\.isLetter).contains("BABORTRUN")
        }

        private var hasResumePrompt: Bool {
            contains("START RESUME") || contains("STARTRESUME")
        }

        var isDefeat: Bool {
            contains("START OR A RETRY") || (contains("FLIGHT LOST") && contains("FINAL SCORE"))
        }

        var activeHUD: HUD? {
            parsedHUD?.hud
        }

        private var parsedHUD: (hud: HUD, source: String)? {
            guard !isTrackUpdateModal, !contains("START FLIGHT"), !contains("SOUND TEST"),
                  !contains("PAUSED"), !hasResumePrompt,
                  !contains("FLIGHT LOST"), !contains("FINAL SCORE"),
                  !contains("START OR A RETRY") else { return nil }
            // Vision can return both HUD fields as one line. Keep the top
            // portion of the frame and find both fields by their own text.
            let header = text.filter { $0.bounds.midY > 0.70 }
                .sorted { $0.bounds.midX < $1.bounds.midX }.map(\.value).joined(separator: " ")
            if let score = numbers(in: header, using: Self.scorePattern)?.first,
               let km = numbers(in: header, using: Self.distancePattern), km.count == 2 {
                return (HUD(score: score, distance: km[0] * 10 + km[1]), "header")
            }

            // Keep Vision's original reading order for a combined SCORE/KM
            // reading. Sorting its observations by x can separate the fields.
            guard contains("SHIELD"), contains("BOOST"),
                  let fields = numbers(in: allText, using: Self.combinedHUDPattern),
                  fields.count == 3 else { return nil }
            return (HUD(score: fields[0], distance: fields[1] * 10 + fields[2]), "combined")
        }

        private static let combinedHUDPattern = try! NSRegularExpression(
            pattern: #"\bSC[O0]RE\s+([0-9]{7})\s+([0-9]{1,3})\s*[.,]\s*([0-9З])\s*[KК]\s*[MМ]\b"#)

        private static let scorePattern = try! NSRegularExpression(pattern: #"\bSC[O0]RE\s+([0-9]{7})\b"#)
        // Vision can read the pixel-font KM as КМ and tenths digit 3 as З.
        private static let distancePattern = try! NSRegularExpression(
            pattern: #"\b([0-9]{1,3})\s*[.,]\s*([0-9З])\s*[KК]\s*[MМ]\b"#)

        private func numbers(in body: String, using pattern: NSRegularExpression) -> [Int]? {
            guard let match = pattern.firstMatch(in: body, range: NSRange(body.startIndex..., in: body))
            else { return nil }
            let values = (1..<match.numberOfRanges).compactMap { index in
                Range(match.range(at: index), in: body).flatMap { range in
                    let value = body[range]
                    // Only the distance's one fractional digit permits З.
                    return value == "З" ? 3 : Int(value)
                }
            }
            return values.count == match.numberOfRanges - 1 ? values : nil
        }

        var evidence: String {
            if let parsed = parsedHUD {
                return "\(allText) [hud=\(parsed.source) score=\(parsed.hud.score) distance_tenths_km=\(parsed.hud.distance)]"
            }
            return "\(allText) [hud=unrecognized]"
        }
    }

    @MainActor
    private func waitForFlightFrame(in app: XCUIApplication, artifact: String, timeout: TimeInterval,
                                    matching: (FlightFrame) -> Bool) throws -> FlightFrame {
        let window = app.windows.firstMatch
        let deadline = Date().addingTimeInterval(timeout)
        repeat {
            let screenshot = window.screenshot()
            let frame = try recognizeFlightFrame(in: screenshot)
            if matching(frame) {
                attach(screenshot, artifact)
                print("\(artifact): \(frame.evidence)")
                return frame
            }
            if Date() >= deadline {
                attach(screenshot, "failed-\(artifact)")
                print("failed-\(artifact): \(frame.evidence)")
                throw CheckError.missingFlightFrame(artifact)
            }
            Thread.sleep(forTimeInterval: 0.5)
        } while true
    }

    @MainActor
    private func recognizeFlightFrame(in screenshot: XCUIScreenshot) throws -> FlightFrame {
        let request = VNRecognizeTextRequest()
        request.recognitionLanguages = ["en-US"]
        request.usesLanguageCorrection = false
        try VNImageRequestHandler(data: screenshot.pngRepresentation).perform([request])
        return FlightFrame(text: (request.results ?? []).compactMap { observation in
            observation.topCandidates(1).first.map {
                FlightFrame.Text(value: $0.string.uppercased(), bounds: observation.boundingBox)
            }
        })
    }

    @MainActor
    private func pressFlightControl(in app: XCUIApplication, fromRight: CGFloat? = nil,
                                    fromBottom: CGFloat) throws {
        let window = app.windows.firstMatch
        let frame = window.frame
        guard frame.width > frame.height else { throw CheckError.landscapeRequired }
        let x = fromRight.map { 1 - $0 / frame.width } ?? 0.5
        window.coordinate(withNormalizedOffset: CGVector(dx: x, dy: 1 - fromBottom / frame.height))
            .press(forDuration: 0.40)
    }

    @MainActor
    func testTouchAndResumeAfterSustainedRun() throws {
        continueAfterFailure = false
        let app = activateRunningApp()
        try waitForMode(.blue, in: app, artifact: "guest-after-25-minutes")
        Thread.sleep(forTimeInterval: 3)
        try pressA(in: app)
        try waitForMode(.orange, in: app, artifact: "guest-touch-after-25-minutes")
        Thread.sleep(forTimeInterval: 3)
        try checkBackgroundResume(of: app, in: .orange)
        try pressA(in: app)
        try waitForMode(.blue, in: app, artifact: "guest-touch-after-second-foreground")
    }

    @MainActor
    func testResumeRunningFixture() throws {
        continueAfterFailure = false
        let app = activateRunningApp()
        try waitForMode(.blue, in: app, artifact: "guest-before-background")
        Thread.sleep(forTimeInterval: 3)
        try checkBackgroundResume(of: app, in: .blue)
    }

    @MainActor
    private func checkBackgroundResume(of app: XCUIApplication, in mode: Mode) throws {
        XCUIDevice.shared.press(.home)
        let springboard = XCUIApplication(bundleIdentifier: "com.apple.springboard")
        let reachedHome = springboard.wait(for: .runningForeground, timeout: 10)
        attach(XCUIScreen.main.screenshot(), "system-home")
        XCTAssertTrue(reachedHome, "The Home action did not foreground SpringBoard.")
        Thread.sleep(forTimeInterval: 10)
        app.activate()
        XCTAssertTrue(app.wait(for: .runningForeground, timeout: 10))
        try waitForMode(mode, in: app, artifact: "guest-after-foreground")
        Thread.sleep(forTimeInterval: 3)
    }

    @MainActor
    private func pressA(in app: XCUIApplication, duration: TimeInterval = 0.60) throws {
        let window = app.windows.firstMatch
        let frame = window.frame
        guard frame.width > frame.height else {
            throw CheckError.landscapeRequired
        }
        // Grouped Control A's center is 120 reference units from the right and
        // 56 from the bottom. vgamepad.cpp's default iOS scaling converts this
        // to 103.125 and 48.125 UIKit points on the full-screen view.
        window.coordinate(withNormalizedOffset: CGVector(
            dx: 1 - 103.125 / frame.width, dy: 1 - 48.125 / frame.height
        )).press(forDuration: duration)
    }

    @MainActor
    private func activateInLandscape() -> XCUIApplication {
        let app = activateRunningApp()
        XCUIDevice.shared.orientation = .landscapeLeft
        return app
    }

    @MainActor
    private func activateRunningApp() -> XCUIApplication {
        let app = XCUIApplication(bundleIdentifier: "org.hollycast.Hollycast")
        let state = app.state
        XCTAssertTrue(state == .runningForeground || state == .runningBackground || state == .runningBackgroundSuspended)
        app.activate()
        XCTAssertTrue(app.wait(for: .runningForeground, timeout: 10))
        return app
    }

    @MainActor
    private func useStateMenu(_ caption: String, in app: XCUIApplication) throws {
        let fileMenuRegion = CGRect(x: 0, y: 0.65, width: 0.40, height: 0.35)
        if try tapVisibleText("File", in: app, exact: false, timeout: 2, region: fileMenuRegion) {
            // Verify that the native tap actually opened the dropdown. Reopen
            // it once if the first touch was missed or dismissed the popup.
            if try tapVisibleText(caption, in: app, exact: false, timeout: 5, region: fileMenuRegion) {
                return
            }
            if try tapVisibleText("File", in: app, exact: false, timeout: 2, region: fileMenuRegion),
               try tapVisibleText(caption, in: app, exact: false, timeout: 10, region: fileMenuRegion) {
                return
            }
            attach(app.windows.firstMatch.screenshot(), "missing-file-menu-\(caption)")
            throw CheckError.menuTextMissing(caption)
        } else {
            // The mapped iPad Tab key opens the in-game menu when the top
            // menu bar is hidden.
            app.typeKey(.tab, modifierFlags: [])
            try tapMenuText(caption, in: app)
        }
    }

    @MainActor
    private func tapMenuText(_ caption: String, in app: XCUIApplication, exact: Bool = false) throws {
        guard try tapVisibleText(caption, in: app, exact: exact, timeout: 10) else {
            attach(app.windows.firstMatch.screenshot(), "missing-menu-\(caption)")
            throw CheckError.menuTextMissing(caption)
        }
    }

    @MainActor
    private func tapVisibleText(_ caption: String, in app: XCUIApplication, exact: Bool,
                                timeout: TimeInterval, region: CGRect? = nil) throws -> Bool {
        let window = app.windows.firstMatch
        let deadline = Date().addingTimeInterval(timeout)
        repeat {
            let screenshot = window.screenshot()
            let request = VNRecognizeTextRequest()
            request.recognitionLanguages = ["en-US"]
            if let region { request.regionOfInterest = region }
            try VNImageRequestHandler(data: screenshot.pngRepresentation).perform([request])
            for observation in request.results ?? [] {
                guard let recognized = observation.topCandidates(1).first,
                      let range = recognized.string.range(of: caption, options: .caseInsensitive) else {
                    continue
                }
                if exact && recognized.string.trimmingCharacters(in: .whitespacesAndNewlines)
                        .caseInsensitiveCompare(caption) != .orderedSame {
                    continue
                }
                let box = (try? recognized.boundingBox(for: range))?.boundingBox ?? observation.boundingBox
                // Vision normalizes the observation to the OCR region.
                let imageRegion = region ?? CGRect(x: 0, y: 0, width: 1, height: 1)
                let x = imageRegion.minX + box.midX * imageRegion.width
                let y = imageRegion.minY + box.midY * imageRegion.height
                attach(screenshot, "menu-\(caption)")
                window.coordinate(withNormalizedOffset: CGVector(dx: x, dy: 1 - y)).tap()
                return true
            }
            Thread.sleep(forTimeInterval: 0.3)
        } while Date() < deadline
        return false
    }

    @MainActor
    private func waitForMode(_ mode: Mode, in app: XCUIApplication, artifact: String) throws {
        let deadline = Date().addingTimeInterval(25)
        var phases = Set<Int>()
        repeat {
            let screenshot = app.screenshot()
            if let image = screenshot.image.cgImage, let phase = classifyPhase(in: image, mode: mode),
               phases.insert(phase).inserted {
                attach(screenshot, "\(artifact)-phase-\(phase + 1)")
                if phases.count == mode.greens.count {
                    return
                }
            }
            Thread.sleep(forTimeInterval: 0.31)
        } while Date() < deadline
        attach(app.screenshot(), "failed-\(artifact)")
        throw CheckError.missingFixtureMode(artifact)
    }

    private func classifyPhase(in image: CGImage, mode: Mode) -> Int? {
        let center = CGRect(x: image.width / 4, y: image.height / 4,
                            width: image.width / 2, height: image.height / 2)
        guard let crop = image.cropping(to: center),
              let sRGB = CGColorSpace(name: CGColorSpace.sRGB) else {
            return nil
        }
        let size = 20
        var pixels = [UInt8](repeating: 0, count: size * size * 4)
        return pixels.withUnsafeMutableBytes { bytes in
            guard let context = CGContext(
                data: bytes.baseAddress, width: size, height: size,
                bitsPerComponent: 8, bytesPerRow: size * 4, space: sRGB,
                bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
            ) else {
                return nil
            }
            context.draw(crop, in: CGRect(x: 0, y: 0, width: size, height: size))
            let greens = mode.greens
            var counts = [0, 0]
            for i in stride(from: 0, to: bytes.count, by: 4) {
                let red = bytes[i]
                let green = Int(bytes[i + 1])
                let blue = bytes[i + 2]
                let expectedColor = switch mode {
                case .blue: red < 36 && blue > 200
                case .orange: red > 200 && blue < 36
                }
                if expectedColor {
                    for (phase, expected) in greens.enumerated() where abs(green - expected) < 20 {
                        counts[phase] += 1
                    }
                }
            }
            return counts.firstIndex { $0 > size * size / 2 }
        }
    }

    @MainActor
    private func attach(_ screenshot: XCUIScreenshot, _ title: String) {
        let attachment = XCTAttachment(screenshot: screenshot)
        attachment.name = title
        attachment.lifetime = .keepAlways
        add(attachment)
    }

    private enum CheckError: Error {
        case landscapeRequired
        case menuTextMissing(String)
        case missingFixtureMode(String)
        case missingFlightFrame(String)
    }
}
