import Foundation

// Each proposal is scoped either to a catalog subtype or to one original
// carrier. A newly appended actor has no durable origin until the Mac saves it.
struct TabletActorPlan: Codable, Equatable {
  typealias Packet = TabletLibraryData
  struct Identity: Codable, Equatable {
    let version, dialogue: String
    let sprite, subtype: Int
    let room, entrance, origin, layer: Int?
    let scripts: [String]

    init(_ data: Packet, sprite: Int, subtype: Int, room: Packet? = nil,
         origin: Int? = nil, layer: Int? = nil) throws {
      guard data.matches(.init(kind:"dialogue",id:0,variant:0,version:data.version)),
            let rev = data.dialogueRevision, (0...255).contains(sprite),
            (-1...255).contains(subtype) else { throw Failure.source }
      if let room {
        guard room.version == data.version, room.kind == "room", (0..<336).contains(room.id),
              let origin, let actors = room.actors, actors.indices.contains(origin),
              actors[origin].sprite == sprite, (0...31).contains(subtype),
              let layer, (0...1).contains(layer) else { throw Failure.source }
      } else if origin != nil || layer != nil { throw Failure.source }
      version = data.version
      dialogue = rev
      self.sprite = sprite
      self.subtype = subtype
      self.room = room?.id
      entrance = room?.variant
      self.origin = origin
      self.layer = layer
      scripts = (data.actorScripts ?? []).filter { $0.sprite == sprite }
        .map { $0.path + "#" + $0.digest }.sorted()
    }

    var filename: String {
      "\(room ?? -1)-\(entrance ?? -1)-\(origin ?? -1)-\(sprite)-\(subtype)-\(layer ?? -1).json"
    }
  }

  enum Failure: Error { case source, invalid, conflict }
  enum Condition: String, Codable, CaseIterable {
    case always = "Always", form = "Active mask or form", owns = "Owns item"
    case flag = "Story flag set", choice = "Player choice"
  }
  enum Action: String, Codable, CaseIterable {
    case say = "Show message", reward = "Give item", flag = "Set story flag"
    case stop = "End interaction"
  }
  // Oracle Masks/all_masks.asm, !CurrentMask. These are proposal operands only.
  static let forms = ["Human","Deku","Zora","Wolf","Bunny Hood","Minish","GBC","Moosh",
                      "Garo Master","Horse","Farore","Goron","Frog","Fierce Deity","Mermaid"]
  struct Node: Codable, Equatable, Identifiable {
    let id: Int
    var condition: Condition = .always
    var operand = 0
    var action: Action = .stop
    var value = 0
    var yes: Int?
    var no: Int?
    var summary: String {
      let argument = condition == .form && TabletActorPlan.forms.indices.contains(operand)
        ? TabletActorPlan.forms[operand] : String(operand)
      let test = condition == .always ? "" : "If \(condition.rawValue) \(argument) · "
      let command = action == .stop ? action.rawValue : action.rawValue + String(format:" $%03X",value)
      return "#\(id)  " + test + command + " → " + (yes.map { "#\($0)" } ?? "end")
        + (condition == .always ? "" : " · Otherwise " + (no.map { "#\($0)" } ?? "end"))
    }
  }

  let identity: Identity
  var customDrop: Int?
  var nodes = [Node]()

  func validate(_ data: Packet) throws {
    let items = Set(TabletMechanicsDraft.choices(data).map(\.item))
    let messages = Set((data.messages ?? []).map(\.id))
    guard identity.version == data.version, identity.dialogue == data.dialogueRevision,
          nodes.count <= 48, customDrop.map(items.contains) != false else { throw Failure.invalid }
    var children = Set<Int>()
    for (i,node) in nodes.enumerated() {
      guard i == node.id, node.condition != .always || node.no == nil,
            node.action != .stop || node.yes == nil else { throw Failure.invalid }
      for target in [node.yes,node.no].compactMap({ $0 }) {
        guard target > i, nodes.indices.contains(target), children.insert(target).inserted
        else { throw Failure.invalid }
      }
      switch node.condition {
      case .always: guard node.operand == 0 else { throw Failure.invalid }
      case .form: guard Self.forms.indices.contains(node.operand) else { throw Failure.invalid }
      case .owns: guard items.contains(node.operand) else { throw Failure.invalid }
      case .flag: guard (0...65535).contains(node.operand) else { throw Failure.invalid }
      case .choice: guard (1...3).contains(node.operand) else { throw Failure.invalid }
      }
      switch node.action {
      case .say: guard messages.contains(node.value) else { throw Failure.invalid }
      case .reward: guard items.contains(node.value) else { throw Failure.invalid }
      case .flag: guard (0...65535).contains(node.value) else { throw Failure.invalid }
      case .stop: guard node.value == 0 else { throw Failure.invalid }
      }
    }
    guard children.count == max(0,nodes.count-1) else { throw Failure.invalid }
  }

  mutating func append(parent: Int, otherwise: Bool) throws {
    guard nodes.indices.contains(parent), nodes.count < 48 else { throw Failure.invalid }
    if otherwise {
      guard nodes[parent].condition != .always, nodes[parent].no == nil else { throw Failure.invalid }
      nodes[parent].no = nodes.count
    } else {
      guard nodes[parent].action != .stop, nodes[parent].yes == nil else { throw Failure.invalid }
      nodes[parent].yes = nodes.count
    }
    nodes.append(.init(id:nodes.count))
  }

  mutating func prune(_ id: Int) {
    var removed: Set<Int> = [id]
    for node in nodes where removed.contains(node.id) {
      removed.formUnion([node.yes,node.no].compactMap { $0 })
    }
    let kept = nodes.filter { !removed.contains($0.id) }
    let ids = Dictionary(uniqueKeysWithValues:kept.enumerated().map { ($1.id,$0) })
    nodes = kept.enumerated().map { index,node in
      Node(id:index,condition:node.condition,operand:node.operand,action:node.action,value:node.value,
           yes:node.yes.flatMap { ids[$0] },no:node.no.flatMap { ids[$0] })
    }
  }

  struct Branch: Identifiable {
    let id, depth: Int
    let label: String
  }

  var tree: [Branch] {
    var rows = [Branch]()
    var seen = Set<Int>()
    func visit(_ id: Int?, _ depth: Int, _ label: String) {
      guard let id, nodes.indices.contains(id), seen.insert(id).inserted else { return }
      let n = nodes[id]
      rows.append(Branch(id:id,depth:depth,label:label + n.summary))
      visit(n.yes,depth+1,n.condition == .always ? "Next  " : "Yes  ")
      visit(n.no,depth+1,"No  ")
    }
    visit(0,0,"")
    return rows
  }

  func changes(from old: Self) -> [String] {
    var lines = [String]()
    if old.customDrop != customDrop {
      lines.append("Scripted drop  " + (old.customDrop.map(String.init) ?? "unchanged") +
                   " → " + (customDrop.map(String.init) ?? "unchanged"))
    }
    for i in 0..<max(old.nodes.count,nodes.count) {
      let a = old.nodes.indices.contains(i) ? old.nodes[i] : nil
      let b = nodes.indices.contains(i) ? nodes[i] : nil
      if a != b {
        if let a { lines.append("− " + a.summary) }
        if let b { lines.append("+ " + b.summary) }
      }
    }
    return lines
  }

  func reopen(_ bytes: Data?, data: Packet) throws -> Self {
    guard let bytes else { return self }
    let saved = try JSONDecoder().decode(Self.self,from:bytes)
    guard saved.identity == identity else { throw Failure.source }
    try saved.validate(data)
    return saved
  }

  func save(_ url: URL, data: Packet, before: Data?) throws -> Data {
    try validate(data)
    guard try TabletMechanicsDraft.read(url) == before else { throw Failure.conflict }
    try FileManager.default.createDirectory(at:url.deletingLastPathComponent(),withIntermediateDirectories:true)
    let bytes = try JSONEncoder().encode(self)
    try bytes.write(to:url,options:.atomic)
    return bytes
  }
}

#if os(iOS)
import SwiftUI

struct TabletActorActions: View {
  typealias Plan = TabletActorPlan
  typealias Packet = TabletLibraryData
  let data: Packet
  let sprite, subtype: Int
  var room: Packet? = nil
  var origin: Int? = nil
  var layer: Int? = nil
  @State private var draft: Plan?
  @State private var saved: Plan?
  @State private var baseline: Data?
  @State private var status = "Checking source…"
  @State private var selected = 0
  @State private var undo = [Plan]()
  @State private var redo = [Plan]()
  @State private var leave = false
  @Environment(\.dismiss) private var dismiss

  private var items: [Packet.Chest] { TabletMechanicsDraft.choices(data) }
  private var messages: [Packet.Message] { data.messages ?? [] }
  private var links: [Packet.Reference] { (data.spriteLinks ?? []).filter { $0.sprite == sprite } }
  private var scripts: [Packet.ActorScript] { (data.actorScripts ?? []).filter { $0.sprite == sprite } }
  private func file(_ plan: Plan) -> URL {
    URL.applicationSupportDirectory.appendingPathComponent("Yaze/ActorPlans")
      .appendingPathComponent(plan.identity.version).appendingPathComponent(plan.identity.filename)
  }
  private func load() {
    do {
      let id = try Plan.Identity(data,sprite:sprite,subtype:subtype,room:room,origin:origin,layer:layer)
      let initial = Plan(identity:id)
      baseline = try TabletMechanicsDraft.read(file(initial))
      let copy = try initial.reopen(baseline,data:data)
      draft = copy
      saved = copy
      status = baseline == nil ? "No proposal yet" : "Reopened iPad proposal"
    } catch { status = "Source or proposal mismatch. Existing file preserved." }
  }
  private func save() {
    guard let draft else { return }
    do {
      baseline = try draft.save(file(draft),data:data,before:baseline)
      saved = draft
      status = "Proposal saved on this iPad. Scripts unchanged."
    } catch { status = "Could not save. Check source, choices and any newer draft." }
  }
  private func edit(_ body: (inout Plan) throws -> Void) {
    guard let previous = draft else { return }
    var next = previous
    do {
      try body(&next)
      try next.validate(data)
      guard next != previous else { return }
      undo = Array(undo.suffix(31)) + [previous]
      redo.removeAll()
      draft = next
      selected = min(selected,max(0,next.nodes.count-1))
      status = "Unsaved proposal"
    } catch { status = "Unavailable choice or invalid branch. No changes." }
  }
  private func update(_ node: Plan.Node, _ change: (inout Plan.Node) -> Void) {
    edit { plan in
      guard plan.nodes.indices.contains(node.id), plan.nodes[node.id] == node else { throw Plan.Failure.conflict }
      change(&plan.nodes[node.id])
    }
  }

  @ViewBuilder private var evidence: some View {
    Section("Script references · All subtypes of this ID") {
      if scripts.isEmpty { Text("No source trace in this download.") }
      ForEach(scripts.indices,id:\.self) { i in
        let script = scripts[i]
        DisclosureGroup(script.path) {
          Text("Source " + script.digest.prefix(12)).font(.caption.monospaced())
          ForEach(script.events.indices,id:\.self) { j in
            let e = script.events[j]
            let tag = "L\(e.line) · \(e.state)"
            if e.kind == "action", let value = e.value {
              Text("\(tag) → Action \(value) · " + (e.target ?? "Target unresolved"))
            } else if e.kind == "call" {
              Text("\(tag) → " + (e.target ?? "Unknown call"))
            } else if let value = e.value {
              Text(tag + String(format:" → $%03X",value) + " · " + e.kind)
            }
          }
          if script.events.isEmpty { Text("No supported literal calls") }
        }
      }
      Text("Arrows show literal calls. Action names use the file’s single jump table when available. Shared IDs suggest possible dialogue only. Call order does not establish a branch.")
        .font(.caption)
      ForEach(links) { link in
        if let row = messages.first(where:{ $0.id == link.message }) {
          DisclosureGroup(String(format:"$%03X · %@",row.id,link.name)) {
            Text(row.text)
            Button("Start proposal with this message") {
              edit { $0.nodes = [.init(id:0,action:.say,value:row.id)] }
            }.disabled(draft == nil || draft?.nodes.isEmpty == false)
          }
        } else { Text(String(format:"Missing message $%03X",link.message)) }
      }
    }
  }

  private func itemPicker(_ title: String, _ value: Int, change: @escaping (Int) -> Void) -> some View {
    Picker(title,selection:Binding(get:{ value },set:change)) {
      ForEach(items,id:\.item) { item in
        Text(String(format:"$%02X · %@",item.item,item.name)).tag(item.item)
      }
    }
  }

  @ViewBuilder private func editor(_ n: Plan.Node) -> some View {
    Section("Branch #\(n.id)") {
      Picker("Condition",selection:Binding(get:{ n.condition },set:{ kind in
        update(n) {
          $0.condition = kind
          $0.operand = kind == .choice ? 1 : kind == .owns ? items.first?.item ?? -1 : 0
        }
      })) {
        ForEach(Plan.Condition.allCases,id:\.self) { kind in
          Text(kind.rawValue).tag(kind).disabled((kind == .always && n.no != nil) || (kind == .owns && items.isEmpty))
        }
      }
      switch n.condition {
      case .form:
        Picker("Active form",selection:Binding(get:{ n.operand },set:{ v in update(n) { $0.operand = v } })) {
          ForEach(Plan.forms.indices,id:\.self) { i in Text(Plan.forms[i]).tag(i) }
        }
        Text("Masks/all_masks.asm · CurrentMask · Active form, independent of inventory").font(.caption)
      case .owns: itemPicker("Item owned",n.operand) { v in update(n) { $0.operand = v } }
      case .flag,.choice:
        Stepper("Value \(n.operand)",value:Binding(get:{ n.operand },set:{ v in update(n) { $0.operand = v } }),
                in:n.condition == .choice ? 1...3 : 0...65535)
      case .always: EmptyView()
      }
      Picker("Then",selection:Binding(get:{ n.action },set:{ action in
        update(n) {
          $0.action = action
          $0.value = action == .reward ? items.first?.item ?? -1 : action == .say ? messages.first?.id ?? -1 : 0
        }
      })) {
        ForEach(Plan.Action.allCases,id:\.self) { action in
          Text(action.rawValue).tag(action)
            .disabled((action == .stop && n.yes != nil) || (action == .reward && items.isEmpty))
        }
      }
      switch n.action {
      case .say:
        Picker("Message",selection:Binding(get:{ n.value },set:{ v in update(n) { $0.value = v } })) {
          ForEach(messages) { row in Text(String(format:"$%03X ",row.id) + row.text.prefix(46)).tag(row.id) }
        }.pickerStyle(.navigationLink)
        Text(messages.first { $0.id == n.value }?.text ?? "Missing message")
      case .reward: itemPicker("Reward",n.value) { v in update(n) { $0.value = v } }
      case .flag:
        Stepper("Flag \(n.value)",value:Binding(get:{ n.value },set:{ v in update(n) { $0.value = v } }),in:0...65535)
      case .stop: EmptyView()
      }
      if n.action != .stop { branch(n,otherwise:false) }
      if n.condition != .always { branch(n,otherwise:true) }
      Button("Remove this branch and descendants",role:.destructive) { edit { $0.prune(n.id) } }
    }
  }

  private func branch(_ n: Plan.Node, otherwise: Bool) -> some View {
    let target = otherwise ? n.no : n.yes
    let title = otherwise ? "Otherwise" : "Next"
    return Button(title + (target.map { " → #\($0)" } ?? " · Add branch")) {
      if let target { selected = target }
      else {
        edit { try $0.append(parent:n.id,otherwise:otherwise) }
        if let last = draft?.nodes.last { selected = last.id }
      }
    }
  }

  @ViewBuilder private func proposal(_ plan: Plan, _ prior: Plan) -> some View {
    Section("Custom item drop · Proposal only") {
      Picker("On defeat",selection:Binding(get:{ plan.customDrop ?? -1 },set:{ value in
        edit { $0.customDrop = value < 0 ? nil : value }
      })) {
        Text("Leave script unchanged").tag(-1)
        ForEach(items,id:\.item) { item in
          Text(String(format:"$%02X · %@",item.item,item.name)).tag(item.item)
        }
      }.disabled(items.isEmpty)
      Text("Choices come from indexed chest rewards. A custom pickup needs script review. Native keys are separate in Room mechanics.").font(.caption)
    }
    Section("Proposed dialogue tree") {
      if plan.nodes.isEmpty {
        Button("Add opening action") { edit { $0.nodes = [.init(id:0)] } }
      }
      ForEach(plan.tree) { branch in
        Button { selected = branch.id } label: {
          Label(branch.label,systemImage:selected == branch.id ? "checkmark.circle.fill" : "circle")
            .padding(.leading,CGFloat(min(branch.depth,5))*12)
        }
      }
    }
    if plan.nodes.indices.contains(selected) { editor(plan.nodes[selected]) }
    Section("Review changes since last iPad save") {
      let diff = plan.changes(from:prior)
      if diff.isEmpty { Text("No pending changes") }
      ForEach(diff.indices,id:\.self) { Text(diff[$0]).font(.callout.monospaced()) }
      Button("Save proposal on iPad") { save() }.disabled(plan == prior)
      if baseline != nil && plan == prior {
        ShareLink(item:file(plan)) { Label("Share proposal for review",systemImage:"square.and.arrow.up") }
      }
    }
  }

  var body: some View {
    List {
      Section {
        Text(status)
        Text(room.map { String(format:"Room $%03X · Actor #%d · Layer %d",$0.id,(origin ?? -1)+1,layer ?? -1) }
             ?? "Catalog proposal · No placement selected")
        Text("Source scripts remain unchanged. New branches and rewards require Mac review.").font(.caption)
      }
      evidence
      if let draft, let saved { proposal(draft,saved) }
    }.navigationTitle(String(format:"Actor $%02X",sprite) + (subtype < 0 ? "" : " · Subtype \(subtype)"))
      .task { if draft == nil { load() } }
      .navigationBarBackButtonHidden(draft != saved)
      .toolbar {
        if draft != saved {
          ToolbarItem(placement:.topBarLeading) { Button("Back") { leave = true } }
        }
        ToolbarItemGroup(placement:.topBarTrailing) {
          Button("Undo") {
            if let copy = undo.popLast(), let current = draft { redo.append(current); draft = copy; selected = 0; status = copy == saved ? "No pending changes" : "Unsaved proposal" }
          }.disabled(undo.isEmpty)
          Button("Redo") {
            if let copy = redo.popLast(), let current = draft { undo.append(current); draft = copy; selected = 0; status = copy == saved ? "No pending changes" : "Unsaved proposal" }
          }.disabled(redo.isEmpty)
        }
      }
      .safeAreaInset(edge:.top) {
        if draft != saved && leave {
          StudioExitBar(save: { save(); if draft == saved { dismiss() } },
                        discard: { dismiss() }, cancel: { leave = false })
        }
      }
      .onChange(of:draft == saved) { _, value in if value { leave = false } }
  }
}
#endif
