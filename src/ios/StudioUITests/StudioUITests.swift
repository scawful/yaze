import XCTest

// Use scripts/pencil/test_studio_ui.sh to install the synthetic, isolated project.
final class StudioUITests: XCTestCase {
  private let app = XCUIApplication(bundleIdentifier: "org.halext.yaze-ios.studio-test")
  private var canvasLabel = ""
  private var canvas: XCUIElement {
    app.descendants(matching:.any).matching(
      NSPredicate(format:"identifier == %@ AND label == %@", "studio.canvas", canvasLabel)
    ).firstMatch
  }

  override func setUpWithError() throws {
    #if !targetEnvironment(simulator)
    throw XCTSkip("Studio tests require a disposable Simulator.")
    #endif
    continueAfterFailure = false
    let linked = name.contains("testLinked")
    app.launchArguments = ["-Yaze.World.sync", linked ? "YES" : "NO", "-Yaze.Tablet.resume", "NO", "-AppleLanguages", "(en)"]
    app.launchEnvironment["YAZE_STUDIO_OFFLINE_TEST"] = "1"
    app.launch()
  }

  private func capture(_ name: String) {
    let attachment = XCTAttachment(screenshot:XCUIScreen.main.screenshot())
    attachment.name = name
    attachment.lifetime = .keepAlways
    add(attachment)
  }

  private func tap(_ id: String) {
    let button = app.buttons[id].firstMatch
    if !button.exists && !button.waitForExistence(timeout:8) {
      capture("Missing \(id)")
      XCTFail("Missing control \(id)\n\(app.debugDescription)")
      return
    }
    button.tap()
  }

  private func verifyCanvas(_ label: String, timeout: TimeInterval = 8) {
    canvasLabel = label
    if !canvas.waitForExistence(timeout:timeout) {
      capture("Missing " + label)
      XCTFail("Missing " + label + "\n" + app.debugDescription)
      return
    }
    XCTAssertEqual(canvas.label,label)
    XCTAssertTrue(canvas.isHittable)
    XCTAssertTrue(app.sheets.allElementsBoundByIndex.isEmpty)
    XCTAssertTrue(app.popovers.allElementsBoundByIndex.isEmpty)
    capture(label)
  }

  private func point(_ x: CGFloat, _ y: CGFloat) -> XCUICoordinate {
    canvas.coordinate(withNormalizedOffset:CGVector(dx:x,dy:y))
  }

  private func editAndSave() {
    tap("Ink 3")
    point(0.43,0.5).press(forDuration:0.08,thenDragTo:point(0.53,0.5))
    capture("First stroke")
    XCTAssertTrue(app.buttons["Save"].isEnabled, "First stroke must survive a rightward drag")
    tap("Ink 6")
    point(0.5,0.5).tap()
    XCTAssertTrue(app.buttons["Save"].isEnabled)
    tap("Undo")
    XCTAssertTrue(app.buttons["Save"].isEnabled)
    XCTAssertTrue(app.buttons["Redo"].isEnabled)
    tap("Redo")
    tap("Save")
    XCTAssertFalse(app.buttons["Save"].isEnabled)
    capture("Saved drawing")
  }

  func testLocalDrawing() {
    XCTAssertTrue(app.buttons["My drawings"].waitForExistence(timeout:12))
    if !app.buttons["Dungeon"].exists {
      verifyCanvas("Home sprite canvas")
      tap("Ink 5")
      point(0.45,0.45).tap()
      XCTAssertTrue(app.buttons["Undo"].isEnabled)
      tap("Undo")
      tap("Redo")
      capture("Home with loose frame")
      app.terminate()
      app.launch()
      XCTAssertTrue(app.buttons["Clear"].waitForExistence(timeout:8))
      XCTAssertTrue(app.buttons["Clear"].isEnabled)
      tap("Edit full sheet")
    } else {
      tap("My drawings")
      tap("New sprite sheet")
    }
    verifyCanvas("Sheet pixel canvas")
    canvas.pinch(withScale:2.5,velocity:2)
    XCTAssertFalse(app.buttons["Save"].isEnabled)
    XCTAssertNotEqual(canvas.value as? String,"100 percent")
    editAndSave()
    app.terminate()
    app.launch()
    let fresh = app.buttons.matching(NSPredicate(format:"identifier BEGINSWITH %@", "home.drawing.")).firstMatch
    XCTAssertTrue(fresh.waitForExistence(timeout:8))
    XCTAssertEqual(fresh.label,"Drawing 1")
    fresh.tap()
    verifyCanvas("Sheet pixel canvas")
    XCTAssertFalse(app.buttons["Save"].isEnabled)
  }

  func testSheetEditing() {
    XCTAssertTrue(app.buttons["Graphics"].waitForExistence(timeout:12),app.debugDescription)
    capture("Home")
    tap("Graphics")
    XCTAssertTrue(app.buttons["studio.sheet.142"].waitForExistence(timeout:10))
    capture("Graphics library")
    tap("studio.sheet.142")
    verifyCanvas("Sheet pixel canvas")
    editAndSave()
    tap("Frame")
    verifyCanvas("Sprite pixel canvas")
    if app.buttons["studio.tools"].exists { tap("studio.tools") }
    tap("Zoom in")
    XCTAssertNotEqual(canvas.value as? String,"100 percent")
    tap("Fit canvas")
    XCTAssertEqual(canvas.value as? String,"100 percent")
    app.terminate()
    app.launch()
    tap("Graphics")
    tap("studio.sheet.142")
    verifyCanvas("Sheet pixel canvas")
    XCTAssertFalse(app.buttons["Save"].isEnabled)
  }

  func testHomeDocuments() {
    XCTAssertTrue(app.buttons["home.room.75.-1"].waitForExistence(timeout:12))
    XCTAssertTrue(app.buttons["home.imgui"].isHittable)
    XCTAssertTrue(app.buttons["studio.mac"].isHittable)
    XCTAssertTrue(app.tabBars.allElementsBoundByIndex.isEmpty)
    capture("Project Home")
    tap("home.room.75.-1")
    verifyCanvas("Dungeon room")
    tap("Done")
    tap("home.sheet.142.0")
    verifyCanvas("Sheet pixel canvas")
    tap("Done")
    tap("home.sprite.48.2")
    tap("Edit artwork")
    verifyCanvas("Sheet pixel canvas")
  }

  func testSearch() {
    let search = app.textFields["home.search"]
    XCTAssertTrue(search.waitForExistence(timeout:12))
    search.tap()
    search.typeText("$8E")
    XCTAssertTrue(app.buttons["find.sheet.142.0"].waitForExistence(timeout:5))
    XCTAssertFalse(app.buttons["find.room.75.-1"].exists)
    capture("Find sheet")
    tap("find.sheet.142.0")
    verifyCanvas("Sheet pixel canvas")
  }

  func testRosterAlias() {
    let search = app.textFields["home.search"]
    XCTAssertTrue(search.waitForExistence(timeout:12))
    search.tap()
    search.typeText("Bookbinder")
    tap("find.sprite.50.0")
    tap("Edit artwork")
    verifyCanvas("Sheet pixel canvas")
    XCTAssertTrue(app.buttons["Page 3"].exists)
    XCTAssertTrue(app.navigationBars["Bookbinder"].exists)
    app.terminate()
    app.launch()
    let recent = app.buttons.matching(NSPredicate(format:"identifier == %@ AND label CONTAINS %@",
                                                  "home.sprite.50.0", "Bookbinder")).firstMatch
    XCTAssertTrue(recent.waitForExistence(timeout:8))
    recent.tap()
    tap("Edit artwork")
    XCTAssertTrue(app.navigationBars["Bookbinder"].waitForExistence(timeout:8))
  }

  func testSpriteSheetCandidates() {
    let search = app.textFields["home.search"]
    XCTAssertTrue(search.waitForExistence(timeout:12))
    search.tap()
    search.typeText("Night moth")
    tap("find.sprite.52.-1")
    XCTAssertTrue(app.buttons["sprite.sheet.142"].waitForExistence(timeout:10))
    XCTAssertTrue(app.buttons["sprite.sheet.143"].exists)
    XCTAssertFalse(app.buttons["Edit pose"].exists)
    tap("sprite.sheet.142")
    verifyCanvas("Sheet pixel canvas")
  }

  func testImGuiAccess() {
    tap("home.imgui")
    XCTAssertTrue(app.buttons["imgui.home"].waitForExistence(timeout:16))
    XCTAssertTrue(app.buttons["imgui.editors"].waitForExistence(timeout:8))
    capture("ImGui workspace")
    tap("imgui.home")
    XCTAssertTrue(app.buttons["home.imgui"].waitForExistence(timeout:6))
    XCTAssertFalse(app.buttons["imgui.home"].exists)
    tap("home.imgui")
    tap("imgui.home")
    tap("home.room.75.-1")
    verifyCanvas("Dungeon room")
  }

  func testImGuiDocument() {
    // The data container UUID can change when Xcode installs the runner.
    // Open the copied bundle through the actual Projects browser.
    tap("Projects")
    let fixture = app.buttons["project.open.Fixture"].firstMatch
    XCTAssertTrue(fixture.waitForExistence(timeout:40))
    fixture.tap()
    let closed = XCTNSPredicateExpectation(predicate:NSPredicate(format:"exists == false"),object:fixture)
    if XCTWaiter.wait(for:[closed],timeout:45) != .completed {
      capture("Project open error")
      XCTFail("The portable project did not open.\n" + app.debugDescription)
      return
    }
    let picker = app.buttons["imgui.editors"].firstMatch
    XCTAssertTrue(picker.waitForExistence(timeout:40))
    for name in ["Dungeon","Graphics"] {
      if picker.value as? String != name {
        picker.tap()
        tap(name)
      }
      let active = XCTNSPredicateExpectation(predicate:NSPredicate(format:"value == %@",name),object:picker)
      XCTAssertEqual(XCTWaiter.wait(for:[active],timeout:15),.completed)
      capture("ImGui " + name)
      tap("imgui.home")
      XCTAssertTrue(app.buttons["home.imgui"].waitForExistence(timeout:8))
      XCTAssertEqual(app.buttons["home.imgui"].value as? String,name)
      tap("home.imgui")
      XCTAssertTrue(picker.waitForExistence(timeout:8))
      XCTAssertEqual(picker.value as? String,name)
    }
    tap("imgui.home")
  }

  func testRoomToPaint() {
    tap("Dungeon")
    tap("studio.room.75")
    verifyCanvas("Dungeon room")
    point(0.5,0.5).tap()
    tap("Paint object")
    verifyCanvas("Object pixel canvas")
    editAndSave()
    tap("Edit this sheet")
    verifyCanvas("Sheet pixel canvas")
  }

  func testConstruction() {
    tap("Dungeon")
    tap("studio.room.75")
    verifyCanvas("Dungeon room")
    tap("studio.construct")
    verifyCanvas("Room construction canvas")
    point(0.5,0.5).press(forDuration:0.12,thenDragTo:point(0.6,0.5))
    tap("Undo")
    tap("Redo")
    tap("Save")
    XCTAssertFalse(app.buttons["Save"].isEnabled)
  }

  func testSpriteEditing() {
    tap("Sprites")
    XCTAssertTrue(app.buttons["studio.sprite.48.2"].waitForExistence(timeout:10))
    capture("Sprites")
    tap("studio.sprite.48.2")
    tap("Edit artwork")
    verifyCanvas("Sheet pixel canvas")
    editAndSave()
    tap("Frame")
    verifyCanvas("Sprite pixel canvas")
  }

  func testMultiPageSprite() {
    tap("Sprites")
    tap("Artwork")
    tap("studio.sprite.49.0")
    tap("Edit artwork")
    verifyCanvas("Sheet pixel canvas")
    tap("Page 2")
    tap("Ink 3")
    point(0.44,0.5).tap()
    XCTAssertTrue(app.buttons["Save"].isEnabled)
    tap("Page 3")
    tap("Ink 6")
    point(0.57,0.5).tap()
    tap("Undo")
    XCTAssertTrue(app.buttons["Save"].isEnabled)
    tap("Redo")
    tap("Save")
    XCTAssertFalse(app.buttons["Save"].isEnabled)
    capture("Multi-page drawing")
    app.terminate()
    app.launch()
    tap("Sprites")
    tap("studio.sprite.49.0")
    tap("Edit artwork")
    tap("Page 3")
    verifyCanvas("Sheet pixel canvas")
    XCTAssertFalse(app.buttons["Save"].isEnabled)
  }

  func testLibraryFilters() {
    tap("Graphics")
    tap("Filters")
    let offline = app.switches["Downloaded only"].firstMatch
    XCTAssertTrue(offline.waitForExistence(timeout:8))
    offline.coordinate(withNormalizedOffset:CGVector(dx:0.93,dy:0.5)).tap()
    XCTAssertTrue(app.buttons["studio.sheet.142"].waitForExistence(timeout:8))
    XCTAssertFalse(app.buttons["studio.sheet.143"].exists)
    XCTAssertTrue(app.popovers.allElementsBoundByIndex.isEmpty)
    capture("Downloaded sheets")
    tap("Offline")
    tap("studio.sheet.142")
    verifyCanvas("Sheet pixel canvas")
  }

  func testPoseEditing() {
    tap("Sprites")
    tap("studio.sprite.7.-1")
    tap("Edit pose")
    verifyCanvas("Sprite pixel canvas")
    tap("Next frame")
    tap("Ink 3")
    point(0.45,0.45).tap()
    XCTAssertTrue(app.buttons["Save"].isEnabled)
    tap("Ink 6")
    point(0.55,0.55).tap()
    tap("Undo")
    XCTAssertTrue(app.buttons["Save"].isEnabled)
    tap("Redo")
    tap("Save")
    XCTAssertFalse(app.buttons["Save"].isEnabled)
    capture("Painted pose")
    tap("Play preview")
    tap("Pause")
    tap("Sheet")
    verifyCanvas("Sheet pixel canvas")
  }

  func testLandscapeAndBack() {
    tap("Graphics")
    tap("studio.sheet.142")
    verifyCanvas("Sheet pixel canvas")
    XCUIDevice.shared.orientation = .landscapeLeft
    defer { XCUIDevice.shared.orientation = .portrait }
    tap("Focus canvas")
    capture("Landscape focus")
    tap("Ink 2")
    point(0.38,0.5).tap()
    XCTAssertTrue(app.buttons["Save"].isEnabled)
    tap("Back")
    tap("Keep editing")
    XCTAssertTrue(app.buttons["Save"].isEnabled)
    tap("Back")
    tap("Discard")
    XCTAssertTrue(app.buttons["studio.sheet.142"].waitForExistence(timeout:8))
    tap("studio.sheet.142")
    verifyCanvas("Sheet pixel canvas")
    XCTAssertFalse(app.buttons["Save"].isEnabled)
  }

  func testCachedSpritePalettes() {
    func ink2() -> String {
      let button = app.buttons["Ink 2"].firstMatch
      XCTAssertTrue(button.waitForExistence(timeout:10))
      let value = button.value as? String ?? ""
      XCTAssertTrue(value.hasPrefix("#") && value.count == 7)
      XCTAssertNotEqual(value, "#484848")
      capture("Ink 2 " + value)
      return value
    }
    XCTAssertTrue(app.buttons["home.sprite.14.-1"].waitForExistence(timeout:15))
    capture("Downloaded sprites")
    tap("home.sprite.14.-1")
    tap("Edit pose")
    verifyCanvas("Sprite pixel canvas")
    let single = ink2()
    tap("Sheet")
    verifyCanvas("Sheet pixel canvas")
    XCTAssertEqual(ink2(),single)
    app.terminate()
    app.launch()
    tap("home.sprite.239.-1")
    tap("Edit pose")
    verifyCanvas("Sprite pixel canvas")
    let first = ink2()
    tap("Frame 8")
    XCTAssertNotEqual(ink2(),first)
    XCTAssertFalse(app.buttons["Save"].isEnabled)
  }

  func testCachedEntrancePairs() {
    // The optional rooms harness supplies a default and one captured entrance
    // per room. Traverse both so a neighboring room cannot inherit the first.
    for n in 0..<2 {
      if n != 0 { app.terminate(); app.launch() }
      tap("Dungeon")
      let rooms = app.buttons.matching(NSPredicate(format:"identifier BEGINSWITH %@", "studio.room."))
      XCTAssertTrue(rooms.element(boundBy:n).waitForExistence(timeout:8))
      rooms.element(boundBy:n).tap()
      verifyCanvas("Dungeon room")
      tap("studio.entrance")
      let entry = app.buttons.matching(NSPredicate(format:"identifier BEGINSWITH %@", "studio.entrance.saved.")).firstMatch
      XCTAssertTrue(entry.waitForExistence(timeout:8))
      let label = entry.label
      entry.tap()
      XCTAssertTrue(app.buttons["studio.entrance"].waitForExistence(timeout:10))
      XCTAssertEqual(app.buttons["studio.entrance"].label,label)
      verifyCanvas("Dungeon room")
      tap("studio.construct")
      verifyCanvas("Room construction canvas")
      tap("Back")
      verifyCanvas("Dungeon room")
    }
  }

  // Optional bound-project control. The harness verifies both the original
  // stream and the modified rows on the Mac, without accepting a proposal.
  func testLinkedProject() {
    let search = app.textFields["home.search"]
    XCTAssertTrue(search.waitForExistence(timeout:50))
    search.tap()
    search.typeText("$065")
    tap("find.room.101.-1")
    verifyCanvas("Dungeon room",timeout:50)
    tap("studio.document.mac")
    tap("studio.showOnMac")
    XCTAssertTrue(app.staticTexts["Selected in Yaze on Mac. No edits were sent."].waitForExistence(timeout:18))
    tap("Done")
    tap("studio.construct")
    verifyCanvas("Room construction canvas",timeout:25)
    // $065, placement 96. Use document coordinates on both idioms.
    let size = canvas.frame.size
    let step = (min(size.width,size.height) - 12) / 64
    let y = 0.5 - 4*step/size.height
    let dx = 3*step/size.width
    point(0.5,y).press(forDuration:0.12,thenDragTo:point(0.5+dx,y))
    XCTAssertTrue(app.buttons["Save"].isEnabled,"The first drag must hit the north wall. Canvas \(canvas.frame)")
    capture("First wall move")
    point(0.5+dx,y).press(forDuration:0.12,thenDragTo:point(0.5+dx*2,y))
    tap("Undo")
    XCTAssertTrue(app.buttons["Save"].isEnabled)
    tap("Redo")
    tap("Save")
    tap("Send to Mac for review")
    let receipt = app.staticTexts.matching(NSPredicate(format:"label BEGINSWITH %@", "Mac review ")).firstMatch
    XCTAssertTrue(receipt.waitForExistence(timeout:50))
    capture("Placement review")
    app.terminate()
    app.launch()
    XCTAssertTrue(app.buttons["home.room.101.-1"].waitForExistence(timeout:12))
    search.tap()
    search.typeText("$8E")
    tap("find.sheet.142.0")
    verifyCanvas("Sheet pixel canvas",timeout:50)
    tap("studio.document.mac")
    tap("studio.showOnMac")
    XCTAssertTrue(app.staticTexts["Selected in Yaze on Mac. No edits were sent."].waitForExistence(timeout:18))
    tap("Done")
    editAndSave()
    tap("Send to Mac for review")
    XCTAssertTrue(receipt.waitForExistence(timeout:50))
    capture("Indexed review")
    app.terminate()
    app.launch()
    XCTAssertTrue(app.buttons["home.sheet.142.0"].waitForExistence(timeout:10))
    capture("Bound project Home")
    tap("home.sheet.142.0")
    verifyCanvas("Sheet pixel canvas")
    XCTAssertFalse(app.buttons["Save"].isEnabled)
    tap("Done")
    tap("home.room.101.-1")
    verifyCanvas("Dungeon room")
    tap("studio.construct")
    verifyCanvas("Room construction canvas",timeout:25)
    XCTAssertFalse(app.buttons["Save"].isEnabled)
    capture("Reopened placement")
  }

  func testLinkedDesktop() {
    // Full app, a dedicated loopback server and a private headless desktop.
    XCTAssertTrue(app.buttons["index.room.75"].waitForExistence(timeout:18))
    XCTAssertTrue(app.buttons["index.sheet.142"].exists)
    capture("Newly paired Home")
    for (library, item, label) in [("Dungeon","index.room.75","Dungeon room"),
                                   ("Graphics","index.sheet.142","Sheet pixel canvas")] {
      tap(item)
      verifyCanvas(label)
      tap("studio.document.mac")
      tap("studio.showOnMac")
      XCTAssertTrue(app.staticTexts["Selected in Yaze on Mac. No edits were sent."].waitForExistence(timeout:18))
      capture("Desktop " + library)
      tap("Done")
      verifyCanvas(label)
      if library == "Dungeon" {
        tap("studio.construct")
        verifyCanvas("Room construction canvas")
        point(0.5,0.5).press(forDuration:0.12,thenDragTo:point(0.6,0.5))
        tap("Undo")
        tap("Redo")
        tap("Save")
      } else { editAndSave() }
      tap("Send to Mac for review")
      let review = app.staticTexts.matching(NSPredicate(format:"label BEGINSWITH %@", "Mac review ")).firstMatch
      XCTAssertTrue(review.waitForExistence(timeout:16))
      capture(library + " receipt")
      app.terminate()
      app.launch()
    }
    tap("studio.mac")
    XCTAssertTrue(app.buttons["mac.open.sheet.142"].waitForExistence(timeout:15))
    capture("Open from Mac")
    tap("mac.open.room.75")
    verifyCanvas("Dungeon room")
    tap("Done")
    tap("mac.open.sheet.142")
    verifyCanvas("Sheet pixel canvas")
    app.terminate()
    app.launch()
    tap("Sprites")
    tap("studio.sprite.48.2")
    tap("Edit artwork")
    verifyCanvas("Sheet pixel canvas")
    editAndSave()
    tap("Send PNG to Mac")
    let delivered = app.staticTexts.matching(NSPredicate(format:"label BEGINSWITH %@", "Mac received the indexed PNG")).firstMatch
    XCTAssertTrue(delivered.waitForExistence(timeout:15))
    tap("studio.document.mac")
    XCTAssertTrue(app.staticTexts["PNG · Lamp keeper · Variation A"].waitForExistence(timeout:10))
    capture("Delivery receipt")
  }

  func testMacAndSync() {
    tap("studio.mac")
    XCTAssertTrue(app.navigationBars["Mac & Sync"].waitForExistence(timeout:8))
    capture("Mac and Sync")
  }

  func testOraclePlanningToolsAndDialogue() {
    XCTAssertTrue(app.buttons["home.planning.reference"].waitForExistence(timeout:12), app.debugDescription)
    capture("Home planning strip")

    tap("home.planning.reference")
    XCTAssertTrue(app.navigationBars["Project reference"].waitForExistence(timeout:8))
    XCTAssertTrue(app.staticTexts["Cistern Test Hall"].waitForExistence(timeout:8))
    capture("Reference locations")
    tap("Story")
    XCTAssertTrue(app.staticTexts["EV-001"].waitForExistence(timeout:8))
    tap("Claims")
    XCTAssertTrue(app.staticTexts["rom:bank$2A"].waitForExistence(timeout:8))
    tap("States")
    XCTAssertTrue(app.staticTexts["$04B"].waitForExistence(timeout:8))
    tap("Home")

    tap("home.tools")
    tap("home.tools.palettes")
    XCTAssertTrue(app.navigationBars["Palettes"].waitForExistence(timeout:8))
    XCTAssertTrue(app.buttons["palettes.openOverworld"].waitForExistence(timeout:8))
    capture("Palettes hub")
    tap("Home")

    tap("home.tools")
    tap("home.tools.dialogue")
    XCTAssertTrue(app.navigationBars["Dialogue"].waitForExistence(timeout:8))
    XCTAssertTrue(app.buttons["dialogue.scope.2"].waitForExistence(timeout:8))
    tap("dialogue.scope.2")
    XCTAssertTrue(app.staticTexts["Compiler source"].waitForExistence(timeout:8))
    capture("Dialogue expanded filter")
    tap("dialogue.scope.0")
    let firstMsg = app.buttons.matching(NSPredicate(format:"label CONTAINS %@", "$012")).firstMatch
    XCTAssertTrue(firstMsg.waitForExistence(timeout:8))
    firstMsg.tap()
    let editor = app.textViews["dialogue.editor"].firstMatch
    XCTAssertTrue(editor.waitForExistence(timeout:8))
    editor.tap()
    editor.typeText(" This extra clause intentionally exceeds thirty-two characters.")
    XCTAssertTrue(app.staticTexts.matching(NSPredicate(format:"label CONTAINS %@", "(max 32)")).firstMatch.waitForExistence(timeout:8))
    capture("Dialogue textbox warning")
    tap("Save draft")
    XCTAssertTrue(app.staticTexts.matching(NSPredicate(format:"label BEGINSWITH %@", "Saved locally.")).firstMatch.waitForExistence(timeout:8))
    app.terminate()
    app.launch()
    tap("home.tools")
    tap("home.tools.dialogue")
    tap("dialogue.scope.3")
    XCTAssertTrue(app.staticTexts["Draft"].waitForExistence(timeout:8))
    capture("Dialogue drafts persisted")
  }

  func testOverworldAndDungeonGraphics916() {
    XCTAssertTrue(app.buttons["home.overworld"].waitForExistence(timeout:12), app.debugDescription)
    XCUIDevice.shared.orientation = .landscapeLeft
    defer { XCUIDevice.shared.orientation = .portrait }
    let deadline = Date().addingTimeInterval(5)
    while app.frame.width < app.frame.height && Date() < deadline {
      RunLoop.current.run(until:Date().addingTimeInterval(0.2))
    }
    Thread.sleep(forTimeInterval:0.6)

    tap("Dungeon")
    if !app.buttons["studio.room.75"].waitForExistence(timeout:5) {
      tap("Dungeon")
    }
    tap("studio.room.75")
    verifyCanvas("Dungeon room")
    tap("studio.room.graphics")
    XCTAssertTrue(app.buttons["studio.room.palette"].waitForExistence(timeout:8))
    let slot0 = app.buttons["Open sheet slot 0, sheet $8E"].firstMatch
    XCTAssertTrue(slot0.waitForExistence(timeout:8))
    capture("Dungeon room graphics panel")
    slot0.tap()
    verifyCanvas("Sheet pixel canvas")
    tap("Done")
    verifyCanvas("Dungeon room")
    tap("Sprites")
    XCTAssertTrue(app.buttons.matching(NSPredicate(format:"label CONTAINS %@", "Glow moth")).firstMatch.waitForExistence(timeout:8))
    capture("Dungeon sprites icons")
    tap("BackButton")
    if !app.buttons["home.overworld"].waitForExistence(timeout:4) {
      tap("Home")
    }

    tap("home.overworld")
    XCTAssertTrue(app.buttons["Graphics shelf"].waitForExistence(timeout:12), app.debugDescription)
    XCTAssertTrue(app.buttons["Map palette"].exists)
    XCTAssertTrue(app.buttons["Shelf layout"].exists)
    capture("Overworld full toolbar")
    tap("Graphics shelf")
    capture("Overworld graphics shelf")
    tap("Shelf layout")
    tap("Bottom")
    capture("Overworld bottom shelf")
  }
}
