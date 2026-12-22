import SwiftUI

/// Only the explicit download/open actions use the network. Scrolling the catalog
/// reads thumbnails lazily from the cache for the selected revision and window.
struct StudioLibraryCell: View {
  let client: YazePencilClient
  let page: Int
  let item: TabletBrowserItem
  let key: TabletLibraryKey
  let downloaded, selecting, selected: Bool
  @State private var image: UIImage?
  private var room: Bool { key.kind == "room" }
  private var number: String { String(format: room ? "$%03X" : "$%02X", key.id) }

  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      ZStack {
        Color(uiColor: .tertiarySystemFill)
        if let image {
          Image(uiImage: image).resizable().interpolation(.none).scaledToFit()
        } else {
          Image(systemName: room ? "square.grid.3x3.square" : "square.grid.4x3.fill")
            .font(.largeTitle).foregroundStyle(.secondary)
        }
      }.aspectRatio(room ? 1.4 : 3.2, contentMode: .fit)
        .clipShape(RoundedRectangle(cornerRadius: 8))
      HStack {
        Text(number).font(.subheadline.monospaced().weight(.semibold))
        Spacer()
        Image(systemName: selecting ? (selected ? "checkmark.circle.fill" : "circle") :
                (downloaded ? "checkmark.circle" : "arrow.down.circle"))
          .foregroundStyle(selected || downloaded ? Color.studioAccent : .secondary)
      }
      Text(item.name).font(.callout.weight(.medium)).lineLimit(2).multilineTextAlignment(.leading)
      if !item.detail.isEmpty {
        Text(item.detail).font(.caption).foregroundStyle(.secondary).lineLimit(2).multilineTextAlignment(.leading)
      }
    }.padding(10).frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
      .background(Color(uiColor: .secondarySystemGroupedBackground), in: RoundedRectangle(cornerRadius: 14))
      .overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(selected ? Color.studioAccent : .clear, lineWidth: 2))
      .accessibilityElement(children: .ignore)
      .accessibilityLabel("\(room ? "Room" : "Sheet") \(number), \(item.name)")
      .accessibilityIdentifier("studio.\(key.kind).\(key.id)")
      .accessibilityValue(downloaded ? "Downloaded" : "Available on Mac")
      .accessibilityAddTraits(selected ? .isSelected : [])
      .task(id: "\(key.version)-\(key.filename)-\(downloaded)") {
        image = nil
        guard downloaded else { return }
        await Task.yield()
        if !Task.isCancelled, let png = try? client.cachedLibrary(key, page: page).image {
          image = UIImage(data: png)
        }
      }
  }
}
