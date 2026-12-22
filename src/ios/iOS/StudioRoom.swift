import SwiftUI

extension StudioRoom {
  /// Use exactly the same entrance, sheets, priority map and coverage checks
  /// for the shelf thumbnail as for the open room. Unresolved tiles retain
  /// their Mac pixels. A saved layout is a separate construction document.
  static func localDrawing(_ room: TabletLibraryData, key: TabletLibraryKey) throws
    -> (image:CGImage?, skipped:Int)? {
    let draft = TabletPainting.folder.appendingPathComponent(key.version + ".json")
    let priority = priorityFile(key)
    let hasPriority = FileManager.default.fileExists(atPath:priority.path)
    guard room.matches(key), room.canInspectRoomArt, let assembly = room.art?.assembly,
          hasPriority || FileManager.default.fileExists(atPath:draft.path),
          let object = room.objects?.first(where:{
            assembly.indices.contains($0.index) && !assembly[$0.index].isEmpty &&
              !room.artwork(for:$0,key:key).isEmpty
          }) else { return nil }
    let model = try TabletPainting(data:room,key:key,object:object,folder:TabletPainting.folder)
    let priorities = hasPriority ? try JSONDecoder().decode([String:Bool].self,from:Data(contentsOf:priority)) : [:]
    guard model.pixels != model.original || !priorities.isEmpty else { return nil }
    guard let scene = StudioRoom(room,model) else { return (nil,0) }
    return (scene.render(model,priorities),scene.skipped)
  }
}

/// The room is the document. Inspect, construct and paint all start from this
/// room/entrance pair. Pushing a tool leaves the selection and viewport alive.
struct StudioRoomWorkspace: View {
  enum Panel: String, CaseIterable { case object = "Object", sprites = "Sprites", room = "Room" }

  let client: YazePencilClient
  let page: Int
  let room: TabletLibraryData
  let image: UIImage
  @Binding var key: TabletLibraryKey
  @State var selection: Int?
  let refresh: () -> Void
  @AppStorage("Yaze.World.sync") private var enabled = true
  @State private var panel = Panel.object
  @State private var camera = StudioCamera()
  @State private var focused = false
  @State private var entrancesOpen = false
  @State private var cached = Set<String>()
  @State private var grid = false
  @State private var pan = false
  @State private var query = ""
  @State private var local: CGImage?
  @State private var showSource = false
  @State private var missed = 0
  @State private var warning = ""
  @State private var currentActor: Int?
  @State private var spriteThumbs: [Int: UIImage] = [:]
  private enum Tool: Hashable, Identifiable {
    var id: Self { self }
    case build, paint(Int), palette(Int), sources(Int), roomPalette, sheetPreview(TabletLibraryKey)
  }
  @State private var tool: Tool?
  @Environment(\.horizontalSizeClass) private var widthClass

  private var objects: [TabletLibraryData.Object] { room.objects ?? [] }
  private var actors: [TabletLibraryData.Actor] { room.actors ?? [] }
  private var selected: TabletLibraryData.Object? { objects.first { $0.index == selection } }
  private var canBuild: Bool { room.canInspectRoomArt && room.art?.assembly != nil && room.matches(key) }

  private func loadDrawing() {
    local = nil
    warning = ""
    missed = 0
    do {
      guard let drawing = try StudioRoom.localDrawing(room,key:key) else { return }
      local = drawing.image
      missed = drawing.skipped
      if local == nil { warning = "The saved room has no verified overlay for local sheet edits." }
    } catch { warning = "Couldn’t load the local drawing. Showing the Mac snapshot." }
  }

  private func tap(_ touch: StudioTouch) {
    guard touch.phase == .ended, room.matches(key) else { return }
    if panel == .sprites {
      let x = touch.location.x, y = touch.location.y
      let hits = actors.indices.filter { i in
        let actor = actors[i]
        return hypot(x - CGFloat(actor.x*2+1), y - CGFloat(actor.y*2+1)) <= max(1.2, 22/touch.step)
      }
      if let index = hits.firstIndex(where: { $0 == currentActor }) {
        currentActor = hits[(index + 1) % hits.count]
      } else { currentActor = hits.first }
      return
    }
    selection = TabletRoomPicking.pick(objects, assembly: room.art?.assembly, point: touch.location,
                                       step: touch.step, current: selection)
    panel = .object
    if selection != nil { UISelectionFeedbackGenerator().selectionChanged() }
  }

  private func draw(_ context: inout GraphicsContext, _ view: StudioCamera.Projection) {
    let step = view.step
    let background = !showSource ? local : nil
    if let background {
      context.draw(Image(decorative:background, scale:1).interpolation(.none), in:view.bounds)
    } else { context.draw(Image(uiImage:image).interpolation(.none), in:view.bounds) }
    if grid {
      for i in 1..<64 {
        let t = CGFloat(i)*step
        var path = Path()
        path.move(to: CGPoint(x:t,y:0)); path.addLine(to: CGPoint(x:t,y:view.bounds.height))
        path.move(to: CGPoint(x:0,y:t)); path.addLine(to: CGPoint(x:view.bounds.width,y:t))
        context.stroke(path, with: .color(.white.opacity(i%8 == 0 ? 0.55 : 0.18)), lineWidth: 1)
      }
    }
    if panel == .sprites {
      context.withCGContext { cg in
        UIGraphicsPushContext(cg)
        defer { UIGraphicsPopContext() }
        for (i, actor) in actors.enumerated() {
          let center = CGPoint(x: CGFloat(actor.x*2+1)*step, y: CGFloat(actor.y*2+1)*step)
          TabletEntityVisuals.drawMarker(
            in: cg, at: center, tileSide: max(18, step * 2),
            kind: "Sprite", code: actor.sprite, name: actor.name,
            thumbnail: spriteThumbs[actor.sprite],
            showLabel: step >= 9, proposed: i == currentActor, bounds: view.bounds)
        }
      }
    } else if let selected {
      if let assembly = room.art?.assembly, assembly.indices.contains(selected.index) {
        var shape = Path()
        for cell in assembly[selected.index] {
          shape.addRect(CGRect(x:CGFloat(cell.x)*step,y:CGFloat(cell.y)*step,width:step,height:step))
        }
        context.fill(shape, with:.color(.mint.opacity(0.36)))
        context.stroke(shape, with:.color(.white.opacity(0.65)), lineWidth:0.6)
      }
      for item in objects where item.id == selected.id {
        let center = TabletRoomPicking.center(item, side:view.bounds.width)
        let active = item.index == selection, r = max(5,step/2) + (active ? 4 : 0)
        let path = Path(ellipseIn:CGRect(x:center.x-r,y:center.y-r,width:2*r,height:2*r))
        context.stroke(path,with:.color(.black),lineWidth:4)
        context.stroke(path,with:.color(active ? .white : .mint),lineWidth:2)
      }
    }
  }

  @ViewBuilder private var selectionDetails: some View {
    if let selected {
      let group = objects.filter { $0.id == selected.id }
      let position = group.firstIndex(where: { $0.index == selection }) ?? 0
      Text(selected.name).font(.headline)
      Text(String(format:"$%03X · #%d · (%d, %d)",selected.id,selected.index,selected.x,selected.y))
        .font(.caption.monospacedDigit()).foregroundStyle(.secondary)
      let entries = room.artwork(for:selected,key:key)
      if !entries.isEmpty && canBuild {
        HStack(spacing: 14) {
          Button { tool = .paint(selected.index) } label: {
            Label("Paint object",systemImage:"paintbrush.pointed.fill").frame(maxWidth:.infinity)
          }.buttonStyle(.borderedProminent).controlSize(.large)
          Button("Palette", systemImage:"paintpalette") { tool = .palette(selected.index) }.labelStyle(.iconOnly)
          Button("Tiles & sources", systemImage:"square.grid.3x3") { tool = .sources(selected.index) }.labelStyle(.iconOnly)
        }
      } else {
        Text("No verified artwork for this placement. The room remains available for inspection.").font(.callout)
      }
      if group.count > 1 {
        HStack {
          Button("Previous occurrence", systemImage: "chevron.left") {
            selection = group[(position+group.count-1)%group.count].index
          }
          Text("\(position+1) of \(group.count)").monospacedDigit()
          Button("Next occurrence", systemImage: "chevron.right") {
            selection = group[(position+1)%group.count].index
          }
          Spacer()
          Button("Deselect",systemImage:"xmark.circle") { selection = nil }
        }.labelStyle(.iconOnly).buttonStyle(StudioButtonStyle())
      }
    } else {
      Text("Tap a piece to inspect it. Tap again to cycle overlapping pieces.")
        .font(.callout).foregroundStyle(.secondary)
    }
  }

  private var objectList: some View {
    let groups = Dictionary(grouping:objects,by:\.id)
    let rows = groups.keys.sorted().map { id in
      TabletBrowserItem(id:.object(id),name:groups[id]?.first?.name ?? "Object",
                        uses:groups[id]?.count ?? 0,selected:selected?.id == id)
    }.filter { $0.matches(query) }
    return LazyVStack(alignment:.leading,spacing:0) {
      ForEach(rows) { item in
        Button {
          if case .object(let id) = item.id, let first = groups[id]?.first {
            selection = first.index
            camera.center = CGPoint(x:(CGFloat(first.x)+0.5)/64,y:(CGFloat(first.y)+0.5)/64)
          }
        } label: {
          HStack {
            Text(item.name).multilineTextAlignment(.leading)
            Spacer()
            Text("×\(item.uses)").foregroundStyle(.secondary)
            if item.selected { Image(systemName:"checkmark") }
          }.frame(minHeight:44).contentShape(Rectangle())
        }.accessibilityAddTraits(item.selected ? .isSelected : [])
      }
      if rows.isEmpty { Text("No matching objects").foregroundStyle(.secondary) }
    }
  }

  @ViewBuilder private var mechanics: some View {
    NavigationLink {
      TabletRoomMechanics(client:client,page:page,enabled:enabled,room:room)
    } label: { Label("Room mechanics",systemImage:"slider.horizontal.3") }
  }

  @ViewBuilder private var spritePanel: some View {
    if let i = currentActor, actors.indices.contains(i) {
      let actor = actors[i]
      Text("\(i+1) · \(actor.name)").font(.headline)
      NavigationLink {
        TabletSpriteStudio(client:client,page:page,enabled:enabled,version:room.version,room:room,focus:actor.sprite)
      } label: { Label("Sprite art & animation",systemImage:"figure.walk.motion") }
    }
    NavigationLink {
      TabletSpriteStudio(client:client,page:page,enabled:enabled,version:room.version,room:room)
    } label: { Label("Sprite directory",systemImage:"person.2") }
    mechanics
    ForEach(actors.indices,id:\.self) { i in
      let actor = actors[i]
      Button {
        currentActor = i
        camera.center = CGPoint(x:CGFloat(actor.x*2+1)/64,y:CGFloat(actor.y*2+1)/64)
      } label: {
        HStack(spacing:10) {
          TabletEntityBadge(kind:"Sprite", thumbnail:spriteThumbs[actor.sprite], size:30)
          VStack(alignment:.leading, spacing:1) {
            Text("\(i+1) · \(actor.name)").multilineTextAlignment(.leading)
            Text(String(format:"$%02X · (%d, %d)",actor.sprite,actor.x,actor.y))
              .font(.caption.monospacedDigit()).foregroundStyle(.secondary)
          }
          Spacer()
          if currentActor == i { Image(systemName:"checkmark") }
        }.frame(minHeight:44)
      }
    }
  }

  @ViewBuilder private func destination(_ route: Tool) -> some View {
    switch route {
    case .build:
      NavigationStack { TabletRoomBuilder(room:room, key:key, focus:selection, close:{ tool = nil }, local:local) }
    case .roomPalette:
      NavigationStack {
        TabletPaletteBrowser(client:client, area:page, enabled:enabled, query:.dungeon(key))
          .toolbar {
            ToolbarItem(placement:.cancellationAction) { Button("Done") { tool = nil } }
          }
      }
    case .sheetPreview(let sheetKey):
      NavigationStack {
        TabletLibraryPreview(client:client, page:page, enabled:enabled, key:sheetKey, closeSheet:{ tool = nil })
      }
    case .paint(let index), .palette(let index), .sources(let index):
      if let object = objects.first(where: { $0.index == index }) {
        switch route {
        case .paint:
          NavigationStack {
            TabletObjectStudio(client:client, area:page, enabled:enabled, key:key, room:room, object:object,
                               close:{ tool = nil })
          }
        case .palette:
          StudioPage { TabletPaletteStudio(room:room, key:key, object:object, client:client, area:page, enabled:enabled) }
        default:
          StudioPage {
            TabletPlacementArt(client:client, area:page, enabled:enabled, binding:key,
                               object:object, room:room, entries:room.artwork(for:object, key:key))
          }
        }
      } else { StudioPage { Text("This placement is unavailable. Reopen the room.") } }
    }
  }

  @ViewBuilder private var roomPanel: some View {
    let source = KitGraphicsSource(key, data:room)
    mechanics
    NavigationLink { TabletDoors(room:room) } label: {
      Label("Doors",systemImage:"door.left.hand.open")
    }.disabled(room.doorRows == nil)
    NavigationLink {
      TabletKitStudio(client:client,page:page,enabled:enabled,room:room,key:key).id(key)
    } label: { Label("Wall kits & doors",systemImage:"square.stack.3d.up") }
      .disabled(source.resolved == nil)
    Text(source.label).font(.caption).foregroundStyle(.secondary)
    NavigationLink {
      TabletObjectVariants(client:client,page:page,enabled:enabled,room:room,key:key,focus:selection).id(key)
    } label: { Label("Object variants",systemImage:"square.on.square") }
      .disabled(!enabled || !canBuild)
    NavigationLink {
      TabletDialogue(client:client,page:page,enabled:enabled,version:room.version,room:room)
    } label: { Label("Dialogue and chests",systemImage:"text.bubble") }
    if let packets = room.routePackets {
      ForEach(packets.indices,id:\.self) { i in
        let packet = packets[i]
        NavigationLink {
          TabletRouteStudio(packet:packet,version:room.version,image:image)
            .id("\(room.version)-\(room.id)-\(room.variant)-\(packet.kind.rawValue)-\(packet.layer)")
        } label: {
          Label(packet.kind == .pipeA6 ? "Sky pipe and camera" :
            packet.kind == .camera ? "Entrance camera" : "Rails and camera · layer \(packet.layer)",
            systemImage:"point.topleft.down.to.point.bottomright.curvepath")
        }.disabled(!packet.valid || packet.room != room.id || packet.entrance != room.variant)
      }
    }
    Divider()
    Button {
      tool = .roomPalette
    } label: {
      Label("Room palette", systemImage: "paintpalette").frame(maxWidth: .infinity)
    }
    .buttonStyle(.borderedProminent)
    .disabled(!enabled)
    .accessibilityIdentifier("studio.room.palette")
    Text(String(format:"Blockset $%02X · Palette $%02X",room.blockset ?? 0,room.palette ?? 0))
    Text("Graphics sheets").font(.subheadline.weight(.semibold))
    LazyVGrid(columns:[GridItem(.adaptive(minimum:74),spacing:6)],spacing:6) {
      ForEach(Array((room.slots ?? []).enumerated()),id:\.offset) { slot, sheetID in
        let artPage = room.art?.pages.first(where:{ $0.slot == slot && $0.sheet == sheetID })
        let validSheet = (1...254).contains(sheetID)
        Button {
          tool = .sheetPreview(TabletLibraryKey(kind:"sheet",id:sheetID,variant:0,version:key.version))
        } label: {
          VStack(spacing:3) {
            if let png = artPage?.image, let img = UIImage(data:png) {
              Image(uiImage:img).resizable().interpolation(.none).aspectRatio(4,contentMode:.fit)
                .frame(height:22).background(Color.black.opacity(0.25))
            } else {
              RoundedRectangle(cornerRadius:4).fill(Color.secondary.opacity(0.18))
                .frame(height:22)
                .overlay { Image(systemName:"square.grid.3x3").font(.caption2).foregroundStyle(.secondary) }
            }
            Text(String(format:"%d · $%02X",slot,sheetID)).font(.caption2.monospacedDigit())
          }
          .padding(5)
          .frame(maxWidth:.infinity)
          .background(Color.studioAccent.opacity(validSheet ? 0.12 : 0.04), in:RoundedRectangle(cornerRadius:8))
        }
        .buttonStyle(.plain)
        .disabled(!validSheet)
        .accessibilityLabel(String(format:"Open sheet slot %d, sheet $%02X",slot,sheetID))
      }
    }
    Text("\(objects.count) objects · \(actors.count) sprites · \(room.doors ?? 0) doors").font(.callout)
    Button("Refresh from Mac",systemImage:"arrow.clockwise",action:refresh).disabled(!enabled)
  }

  private var inspector: some View {
    VStack(spacing:0) {
      Picker("Inspector",selection:$panel) {
        ForEach(Panel.allCases,id:\.self) { Text($0.rawValue) }
      }.pickerStyle(.segmented).padding(10)
      ScrollViewReader { reader in
        ScrollView {
          VStack(alignment:.leading,spacing:8) {
            Color.clear.frame(height:1).id("top")
            if !canBuild {
              Label("Preview only · Refresh from Room for verified art.",systemImage:"eye").font(.caption)
            }
            switch panel {
            case .object:
              selectionDetails
              Divider()
              TextField("Find a room object",text:$query).textFieldStyle(.roundedBorder)
              objectList
            case .sprites: spritePanel
            case .room: roomPanel
            }
            if [0x4A,0x4B,0x3B,0x5B,0x14D].contains(key.id) {
              Label("Extra assembly placements and collision need a matching Mac build.",
                    systemImage:"exclamationmark.triangle").font(.caption)
            }
          }.padding(.horizontal,14).padding(.bottom,20).frame(maxWidth:.infinity,alignment:.leading)
        }.scrollDismissesKeyboard(.immediately)
         .onChange(of:selection) { _, _ in reader.scrollTo("top",anchor:.top) }
         .onChange(of:currentActor) { _, _ in reader.scrollTo("top",anchor:.top) }
         .onChange(of:panel) { _, _ in reader.scrollTo("top",anchor:.top) }
      }
    }.buttonStyle(StudioButtonStyle())
  }

  private func entranceName(_ variant: Int) -> String {
    if variant == -1 { return "Room default" }
    if variant == -2 { return "Eon Abyss · GBC preview" }
    return String(format:"Entrance $%02X",variant)
  }

  private func entranceChoice(_ variant: Int) -> some View {
    let choice = TabletLibraryKey(kind:"room",id:key.id,variant:variant,version:key.version)
    let available = cached.contains(choice.filename)
    return Button {
      entrancesOpen = false
      if key != choice { key = choice }
    } label: {
      HStack(spacing:6) {
        if key == choice { Image(systemName:"checkmark.circle.fill") }
        Text(entranceName(variant)).multilineTextAlignment(.leading)
        Spacer(minLength:0)
        if key != choice && variant >= 0 {
          Image(systemName:available ? "internaldrive" : "arrow.down.circle")
        }
      }.padding(.horizontal,10).frame(minHeight:44)
        .background(Color.studioAccent.opacity(key == choice ? 0.18 : 0.06), in:RoundedRectangle(cornerRadius:10))
    }.buttonStyle(StudioButtonStyle())
      .accessibilityLabel(entranceName(variant))
      .accessibilityIdentifier((variant >= 0 && available ? "studio.entrance.saved." : "studio.entrance.") + String(variant))
      .accessibilityAddTraits(key == choice ? .isSelected : [])
      .disabled(!available && !enabled && key != choice)
  }

  private var entranceList: some View {
    ScrollView {
      VStack(alignment:.leading,spacing:8) {
        Text("Graphics entrance").font(.headline)
        entranceChoice(-1)
        LazyVGrid(columns:[GridItem(.adaptive(minimum:145))]) {
          ForEach(room.entrances ?? [],id:\.self) { entranceChoice($0) }
        }
        if enabled { entranceChoice(-2) }
        Text("Each entrance has its own graphics. Downloaded views stay available offline.")
          .font(.footnote).foregroundStyle(.secondary)
      }.padding(12)
    }
  }

  private var entrance: some View {
    Button {
      if !entrancesOpen {
        cached = client.downloaded(page:page,version:key.version)
        focused = false
      }
      entrancesOpen.toggle()
    } label: {
      HStack(spacing:5) {
        Text(entrancesOpen ? "Done" : entranceName(key.variant))
        Image(systemName:entrancesOpen ? "chevron.up" : "chevron.down").font(.caption.bold())
      }
    }.buttonStyle(StudioButtonStyle()).foregroundStyle(Color.studioAccent)
      .accessibilityLabel(entrancesOpen ? "Done" : entranceName(key.variant))
      .accessibilityIdentifier("studio.entrance")
  }

  var body: some View {
    StudioLayout(focused:focused) {
      VStack(spacing:0) {
        HStack {
          entrance
          Spacer()
          if local != nil {
            Button(showSource ? "Show local" : "Compare") { showSource.toggle() }
          } else if key.variant == -1, let id = room.defaultEntrance, id >= 0 {
            Text(String(format:"$%02X · %@",id,room.entranceSource ?? "Auto")).font(.caption).lineLimit(1)
          } else { Text(key.variant == -1 ? "Check entrance" : "Comparison").font(.caption) }
        }.padding(.horizontal,12).frame(minHeight:44)
        StudioViewport(camera:$camera,size:CGSize(width:64,height:64),label:"Dungeon room",
                       panOnly:pan,pencilTap:{ pan.toggle() },touch:tap,draw:draw)
        if !warning.isEmpty { Text(warning).font(.caption) }
        if local != nil && !showSource {
          Text("Local sheet edits" + (missed > 0 ? " · \(missed) snapshot tiles" : "")).font(.caption)
        }
      }
    } tools: {
      StudioToolStrip {
        Button(pan ? "Select" : "Pan",systemImage:pan ? "cursorarrow" : "hand.draw") { pan.toggle() }
          .labelStyle(.iconOnly).foregroundStyle(pan ? Color.studioAccent : .primary)
        Button { tool = .build } label: {
          if widthClass == .compact { Text("Build").font(.body.weight(.medium)).padding(.horizontal,4) }
          else { Label("Build room", systemImage:"square.grid.3x3").padding(.horizontal,6) }
        }.disabled(!canBuild).accessibilityLabel("Build room").accessibilityIdentifier("studio.construct")
         .foregroundStyle(Color.studioAccent)
        Button("Graphics", systemImage:"photo.on.rectangle.angled") {
          panel = .room
          entrancesOpen = false
          focused = false
        }
        .labelStyle(.iconOnly)
        .foregroundStyle(panel == .room && !focused ? Color.studioAccent : .primary)
        .accessibilityLabel("Room graphics and sheets")
        .accessibilityIdentifier("studio.room.graphics")
        Button("Palette", systemImage:"paintpalette") {
          tool = .roomPalette
        }
        .labelStyle(.iconOnly)
        .disabled(!enabled)
        .accessibilityLabel("Room palette")
        StudioZoomTools(camera:$camera,focused:$focused,grid:$grid)
      }
    } inspector: {
      if entrancesOpen { entranceList } else { inspector }
    }
    .onChange(of:focused) { _, on in if on { entrancesOpen = false } }
    .toolbar {
      ToolbarItem(placement:.topBarTrailing) {
        StudioMacButton(page:page,target:key).labelStyle(.iconOnly)
      }
    }
    .accessibilityHidden(tool != nil)
    .fullScreenCover(item:$tool) { route in
      destination(route).tint(.studioAccent).environment(\.studioPage,page)
    }
    .onAppear(perform: loadDrawing)
    .task(id: key.version) {
      let loaded = await Task.detached(priority: .utility) {
        TabletEntityVisuals.loadSpriteThumbnails(page: page, version: key.version)
      }.value
      guard !Task.isCancelled else { return }
      spriteThumbs = loaded
    }
  }
}
