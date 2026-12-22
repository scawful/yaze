import SwiftUI

/// Offline-capable browser for paired Oracle planning data served read-only
/// from the Mac's `compiler-source/Data/` files (`location_registry.json`,
/// `planning/Story_Event_Graph.md`, `resource_claims.json`, `room_state.json`,
/// and `dungeon_metadata.json`).
struct TabletOracleReference: View {
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  let version: String
  var catalog: TabletLibraryData? = nil

  @State private var data: TabletLibraryData?
  @State private var section = 0
  @State private var query = ""
  @State private var status = "Loading project reference…"
  @State private var selectedRoom: TabletLibraryKey?

  private var key: TabletLibraryKey {
    .init(kind: "planning", id: 0, variant: 0, version: version)
  }

  private func load() async {
    data = try? client.cachedLibrary(key, page: page)
    if enabled {
      do {
        data = try await client.fetchLibrary(key, page: page)
        status = "Paired Mac snapshot"
        return
      } catch {
        if Task.isCancelled { return }
      }
    }
    status = data == nil
      ? "Connect to the updated Mac helper to download planning data."
      : "Last downloaded planning reference"
  }

  private func matches(_ fields: String...) -> Bool {
    let trimmed = query.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !trimmed.isEmpty else { return true }
    return fields.contains { $0.localizedCaseInsensitiveContains(trimmed) }
  }

  private func parseRoomID(_ hex: String) -> Int? {
    let cleaned = hex.trimmingCharacters(in: .whitespacesAndNewlines)
      .replacingOccurrences(of: "0x", with: "", options: .caseInsensitive)
      .replacingOccurrences(of: "$", with: "")
    guard let value = Int(cleaned, radix: 16), (0..<336).contains(value) else { return nil }
    return value
  }

  private func roomKey(for hex: String) -> TabletLibraryKey? {
    guard let id = parseRoomID(hex),
          catalog?.rooms?.contains(where: { $0.id == id }) == true else { return nil }
    return TabletLibraryKey(kind: "room", id: id, variant: -1, version: version)
  }

  @ViewBuilder
  private func locationsSection(_ planning: TabletLibraryData) -> some View {
    let rows = (planning.locations ?? []).filter { item in
      matches(item.id, item.kind, item.name, item.entrance, item.entranceRoom,
              item.owScreen, item.boss, item.dungeonItem, item.theme)
        || item.rooms.contains { matches($0.roomId, $0.name, $0.floor) }
    }
    if rows.isEmpty {
      ContentUnavailableView("No matching locations", systemImage: "map",
                             description: Text("Try a dungeon name, theme, boss, or $ID."))
    } else {
      ForEach(rows) { loc in
        DisclosureGroup {
          VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 10) {
              if !loc.entrance.isEmpty { Text("Entrance \(loc.entrance)").font(.caption.monospaced()) }
              if !loc.owScreen.isEmpty { Text("OW \(loc.owScreen)").font(.caption.monospaced()) }
              if let b = loc.blockset { Text("Blk \(b)").font(.caption.monospaced()) }
              if let p = loc.palette { Text("Pal \(p)").font(.caption.monospaced()) }
            }.foregroundStyle(.secondary)
            if !loc.boss.isEmpty {
              Label("Boss: \(loc.boss)", systemImage: "shield.lefthalf.filled").font(.caption)
            }
            if !loc.dungeonItem.isEmpty {
              Label("Item: \(loc.dungeonItem)", systemImage: "cube.box").font(.caption)
            }
            if !loc.bigChestRoom.isEmpty {
              Text("Big chest room: \(loc.bigChestRoom)").font(.caption.monospaced()).foregroundStyle(.secondary)
            }
            if !loc.entranceRoom.isEmpty, let target = roomKey(for: loc.entranceRoom) {
              Button {
                selectedRoom = target
              } label: {
                Label("Open entrance room \(loc.entranceRoom)", systemImage: "square.grid.3x3")
                  .font(.caption.weight(.semibold))
              }.buttonStyle(.bordered).controlSize(.small)
            }
            if !loc.rooms.isEmpty {
              ForEach(loc.rooms, id: \.roomId) { room in
                if let target = roomKey(for: room.roomId) {
                  Button {
                    selectedRoom = target
                  } label: {
                    HStack {
                      Text(room.roomId).font(.caption.monospaced()).foregroundStyle(Color.studioAccent)
                      Text(room.name.isEmpty ? "Room" : room.name).font(.caption).foregroundStyle(.primary)
                      Spacer()
                      if !room.floor.isEmpty {
                        Text(room.floor).font(.caption2.monospaced()).foregroundStyle(.secondary)
                      }
                      Image(systemName: "chevron.forward").font(.caption2).foregroundStyle(.secondary)
                    }.frame(minHeight: 34)
                  }.buttonStyle(.plain)
                } else {
                  HStack {
                    Text(room.roomId).font(.caption.monospaced()).foregroundStyle(.secondary)
                    Text(room.name).font(.caption)
                    Spacer()
                    if !room.floor.isEmpty {
                      Text(room.floor).font(.caption2.monospaced()).foregroundStyle(.secondary)
                    }
                  }
                }
              }
            }
          }.padding(.vertical, 4)
        } label: {
          VStack(alignment: .leading, spacing: 2) {
            HStack(spacing: 6) {
              Text(loc.kind.uppercased())
                .font(.caption2.weight(.semibold))
                .foregroundStyle(Color.studioAccent)
              Text(loc.name).font(.subheadline.weight(.semibold))
            }
            HStack(spacing: 8) {
              if !loc.entranceRoom.isEmpty { Text("Entry \(loc.entranceRoom)") }
              if !loc.rooms.isEmpty { Text("\(loc.rooms.count) rooms") }
              if !loc.theme.isEmpty { Text(loc.theme) }
            }.font(.caption).foregroundStyle(.secondary)
          }
        }
      }
    }
  }

  @ViewBuilder
  private func eventsSection(_ planning: TabletLibraryData) -> some View {
    let rows = (planning.events ?? []).filter { item in
      matches(item.id, item.name, item.flags, item.locations, item.scripts, item.textIds, item.notes)
    }
    if rows.isEmpty {
      ContentUnavailableView("No matching story events", systemImage: "point.3.connected.trianglepath.dotted",
                             description: Text("Try EV-001, a flag name, or a room ID."))
    } else {
      ForEach(rows) { ev in
        DisclosureGroup {
          VStack(alignment: .leading, spacing: 5) {
            if !ev.flags.isEmpty { detailLine("Flags", ev.flags) }
            if !ev.locations.isEmpty { detailLine("Locations", ev.locations) }
            if !ev.scripts.isEmpty { detailLine("Scripts", ev.scripts) }
            if !ev.textIds.isEmpty { detailLine("Text IDs", ev.textIds) }
            if !ev.evidence.isEmpty { detailLine("Evidence", ev.evidence) }
            if !ev.verified.isEmpty { detailLine("Verified", ev.verified) }
            if !ev.notes.isEmpty {
              Text(ev.notes).font(.caption).foregroundStyle(.secondary).padding(.top, 2)
            }
          }.padding(.vertical, 4)
        } label: {
          HStack(spacing: 8) {
            Text(ev.id).font(.caption.monospaced().weight(.bold)).foregroundStyle(Color.studioAccent)
            Text(ev.name).font(.subheadline).lineLimit(2)
          }
        }
      }
    }
  }

  @ViewBuilder
  private func claimsSection(_ planning: TabletLibraryData) -> some View {
    let rows = (planning.claims ?? []).filter { item in
      matches(item.id, item.surface, item.resource, item.owner, item.label, item.mode, item.start, item.end)
    }
    if rows.isEmpty {
      ContentUnavailableView("No matching claims", systemImage: "lock.rectangle.stack")
    } else {
      ForEach(rows) { claim in
        VStack(alignment: .leading, spacing: 3) {
          HStack(spacing: 6) {
            Text(claim.surface).font(.caption2.monospaced().weight(.semibold))
              .foregroundStyle(Color.studioAccent)
            Text(claim.resource).font(.caption.monospaced()).lineLimit(1)
            Spacer()
            if !claim.mode.isEmpty {
              Text(claim.mode).font(.caption2).foregroundStyle(.secondary)
            }
          }
          if !claim.label.isEmpty { Text(claim.label).font(.subheadline) }
          Text("Owner: \(claim.owner)").font(.caption).foregroundStyle(.secondary)
          if !claim.start.isEmpty || !claim.end.isEmpty {
            Text("\(claim.start) .. \(claim.end)").font(.caption2.monospaced()).foregroundStyle(.secondary)
          }
        }.padding(.vertical, 2)
      }
    }
  }

  @ViewBuilder
  private func statesSection(_ planning: TabletLibraryData) -> some View {
    let rows = (planning.roomStates ?? []).filter { item in
      matches(item.room, item.mode, item.clearTags.joined(separator: " "))
    }
    let metaRows = (planning.dungeons ?? []).filter { item in
      matches(item.id, item.name, item.entranceRoom)
    }
    if !metaRows.isEmpty {
      Section("Dungeon metadata") {
        ForEach(metaRows) { d in
          HStack {
            VStack(alignment: .leading, spacing: 2) {
              Text(d.name).font(.subheadline.weight(.semibold))
              HStack(spacing: 8) {
                if !d.entranceRoom.isEmpty { Text("Entry \(d.entranceRoom)") }
                if let b = d.expectedBlockset { Text("Blk \(b)") }
                if let p = d.expectedPalette { Text("Pal \(p)") }
              }.font(.caption.monospaced()).foregroundStyle(.secondary)
            }
            Spacer()
            Text("\(d.roomCount) rms").font(.caption.monospacedDigit()).foregroundStyle(.secondary)
          }
        }
      }
    }
    Section("Stays-solved room states") {
      if rows.isEmpty {
        Text("No matching room state entries.").font(.caption).foregroundStyle(.secondary)
      } else {
        ForEach(rows) { row in
          HStack {
            Text("$\(row.room)").font(.subheadline.monospaced().weight(.semibold))
              .foregroundStyle(Color.studioAccent)
            VStack(alignment: .leading, spacing: 2) {
              Text(row.mode).font(.subheadline)
              if !row.clearTags.isEmpty {
                Text("Clear tags: \(row.clearTags.joined(separator: ", "))")
                  .font(.caption).foregroundStyle(.secondary)
              }
            }
            Spacer()
            if let target = roomKey(for: row.room) {
              Button("Open") { selectedRoom = target }
                .font(.caption.weight(.semibold)).buttonStyle(.bordered).controlSize(.small)
            }
          }
        }
      }
    }
  }

  private func detailLine(_ label: String, _ value: String) -> some View {
    VStack(alignment: .leading, spacing: 1) {
      Text(label).font(.caption2.weight(.semibold)).foregroundStyle(.secondary)
      Text(value).font(.caption).textSelection(.enabled)
    }
  }

  var body: some View {
    List {
      Section {
        HStack {
          Text(status).font(.caption).foregroundStyle(.secondary)
          Spacer()
          if let rev = data?.planningRevision {
            Text(rev.prefix(8)).font(.caption2.monospaced()).foregroundStyle(.secondary)
          }
        }
        Picker("Section", selection: $section) {
          Text("Locations").tag(0)
          Text("Story").tag(1)
          Text("Claims").tag(2)
          Text("States").tag(3)
        }.pickerStyle(.segmented)
          .accessibilityIdentifier("reference.section")
      }
      if let data {
        switch section {
        case 0: locationsSection(data)
        case 1: eventsSection(data)
        case 2: claimsSection(data)
        default: statesSection(data)
        }
      }
    }
    .navigationTitle("Project reference")
    .searchable(text: $query, prompt: "Name, owner, flag, or $ID")
    .navigationDestination(item: $selectedRoom) { roomKey in
      TabletLibraryPreview(client: client, page: page, enabled: enabled, key: roomKey, remember: true)
    }
    .refreshable { await load() }
    .task { if data == nil { await load() } }
  }
}
