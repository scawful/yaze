import AVFoundation
import SwiftUI
import UIKit

/// Native camera QR code scanner for `yaze://pair?...` links.
struct QRPairingScannerView: View {
  @Environment(\.dismiss) private var dismiss
  var project = false
  let onScan: (String) -> Void

  @State private var authorizationStatus = AVCaptureDevice.authorizationStatus(for: .video)
  @State private var scannerError = ""

  var body: some View {
    NavigationStack {
      ZStack {
        Color.black.ignoresSafeArea()

        switch authorizationStatus {
        case .authorized:
          QRCameraPreviewController(
            onScan: { code in
              let generator = UINotificationFeedbackGenerator()
              generator.notificationOccurred(.success)
              onScan(code)
              dismiss()
            },
            onError: { err in
              scannerError = err
            }
          )
          .ignoresSafeArea()

          reticleOverlay

        case .notDetermined:
          VStack(spacing: 12) {
            ProgressView()
              .tint(.white)
            Text("Requesting Camera Access…")
              .foregroundStyle(.white)
          }
          .task {
            let granted = await AVCaptureDevice.requestAccess(for: .video)
            authorizationStatus = granted ? .authorized : .denied
          }

        default:
          ContentUnavailableView {
            Label("Camera Access Needed", systemImage: "camera.fill")
              .foregroundStyle(.white)
          } description: {
            Text(project ? "Allow camera access in Settings to scan a project code." : "Allow camera access in Settings, or paste a yaze://pair link in Desktop connection.")
              .foregroundStyle(.white.opacity(0.8))
          } actions: {
            Button("Open Settings") {
              if let url = URL(string: UIApplication.openSettingsURLString) {
                UIApplication.shared.open(url)
              }
            }
            .buttonStyle(.borderedProminent)
          }
        }

        if !scannerError.isEmpty {
          VStack {
            Spacer()
            Text(scannerError)
              .font(.caption)
              .padding(10)
              .background(.ultraThinMaterial)
              .clipShape(RoundedRectangle(cornerRadius: 10))
              .padding()
          }
        }
      }
      .navigationTitle(project ? "Scan project code" : "Scan desktop code")
      .navigationBarTitleDisplayMode(.inline)
      .toolbarBackground(.visible, for: .navigationBar)
      .toolbar {
        ToolbarItem(placement: .cancellationAction) {
          Button("Cancel") {
            dismiss()
          }
        }
      }
    }
  }

  private var reticleOverlay: some View {
    VStack(spacing: 18) {
      Spacer()
      RoundedRectangle(cornerRadius: 20)
        .stroke(Color.accentColor, lineWidth: 3)
        .frame(width: 240, height: 240)
        .background(Color.white.opacity(0.03).clipShape(RoundedRectangle(cornerRadius: 20)))

      Text(project ? "Open Pair Yaze on the Mac with your saved project." : "Run ~/.yaze/gateway/yaze-gateway pair-qr --open on your Mac")
        .font(.caption.weight(.medium))
        .multilineTextAlignment(.center)
        .foregroundStyle(.white)
        .padding(.horizontal, 14)
        .padding(.vertical, 8)
        .background(.black.opacity(0.65))
        .clipShape(Capsule())
      Spacer()
    }
    .padding()
  }
}

private struct QRCameraPreviewController: UIViewControllerRepresentable {
  let onScan: (String) -> Void
  let onError: (String) -> Void

  func makeUIViewController(context: Context) -> ScannerViewController {
    let controller = ScannerViewController()
    controller.onScan = onScan
    controller.onError = onError
    return controller
  }

  func updateUIViewController(_ uiViewController: ScannerViewController, context: Context) {}

  final class ScannerViewController: UIViewController, AVCaptureMetadataOutputObjectsDelegate {
    var onScan: ((String) -> Void)?
    var onError: ((String) -> Void)?

    private let session = AVCaptureSession()
    private var previewLayer: AVCaptureVideoPreviewLayer?
    private var didEmit = false

    override func viewDidLoad() {
      super.viewDidLoad()
      view.backgroundColor = .black
      configureSession()
    }

    override func viewDidLayoutSubviews() {
      super.viewDidLayoutSubviews()
      previewLayer?.frame = view.bounds
    }

    override func viewWillAppear(_ animated: Bool) {
      super.viewWillAppear(animated)
      didEmit = false
      if !session.isRunning {
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
          self?.session.startRunning()
        }
      }
    }

    override func viewWillDisappear(_ animated: Bool) {
      super.viewWillDisappear(animated)
      if session.isRunning {
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
          self?.session.stopRunning()
        }
      }
    }

    private func configureSession() {
      guard let device = AVCaptureDevice.default(for: .video) else {
        onError?("Camera unavailable on this device.")
        return
      }
      do {
        let input = try AVCaptureDeviceInput(device: device)
        guard session.canAddInput(input) else {
          onError?("Could not attach camera input.")
          return
        }
        session.addInput(input)

        let output = AVCaptureMetadataOutput()
        guard session.canAddOutput(output) else {
          onError?("Could not configure QR metadata output.")
          return
        }
        session.addOutput(output)
        output.setMetadataObjectsDelegate(self, queue: .main)
        output.metadataObjectTypes = [.qr]

        let preview = AVCaptureVideoPreviewLayer(session: session)
        preview.videoGravity = .resizeAspectFill
        preview.frame = view.bounds
        view.layer.addSublayer(preview)
        previewLayer = preview
      } catch {
        onError?("Camera error: \(error.localizedDescription)")
      }
    }

    func metadataOutput(
      _ output: AVCaptureMetadataOutput,
      didOutput metadataObjects: [AVMetadataObject],
      from connection: AVCaptureConnection
    ) {
      guard !didEmit,
            let object = metadataObjects.first as? AVMetadataMachineReadableCodeObject,
            let raw = object.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines),
            !raw.isEmpty else {
        return
      }
      didEmit = true
      session.stopRunning()
      onScan?(raw)
    }
  }
}

/// Shared disconnected placeholder with 1-tap Reconnect and QR pairing across all tabs.
struct CompanionDisconnectedView: View {
  let title: String
  let systemImage: String
  let subtitle: String
  var isProbing: Bool = false
  var onReconnect: (() -> Void)?
  var onScanQR: (() -> Void)?
  var onOpenConnect: (() -> Void)?

  var body: some View {
    ContentUnavailableView {
      Label(title, systemImage: systemImage)
    } description: {
      Text(subtitle)
    } actions: {
      VStack(spacing: 10) {
        if let onReconnect {
          Button(action: onReconnect) {
            HStack(spacing: 8) {
              if isProbing {
                ProgressView()
                  .controlSize(.small)
              } else {
                Image(systemName: "arrow.triangle.2.circlepath")
              }
              Text(isProbing ? "Connecting…" : "Reconnect")
            }
            .frame(minWidth: 160)
          }
          .buttonStyle(.borderedProminent)
          .disabled(isProbing)
        }

        HStack(spacing: 10) {
          if let onScanQR {
            Button(action: onScanQR) {
              Label("Scan QR", systemImage: "qrcode.viewfinder")
            }
            .buttonStyle(.bordered)
          }
          if let onOpenConnect {
            Button(action: onOpenConnect) {
              Label("Connection", systemImage: "slider.horizontal.3")
            }
            .buttonStyle(.bordered)
          }
        }
      }
    }
  }
}

/// Compact live connection route pill (`LAN`, `Bonjour`, `TS`, `…`, `Offline`) for tab toolbars.
struct ConnectionRoutePill: View {
  let route: GatewayAutoConnector.RouteKind
  var onTap: (() -> Void)? = nil

  private var shortLabel: String {
    switch route {
    case .lan: return "LAN"
    case .bonjour: return "Bonjour"
    case .tailscale: return "TS"
    case .connecting: return "Connecting…"
    case .offline: return "Offline"
    }
  }

  private var tint: Color {
    switch route {
    case .lan: return .green
    case .bonjour: return .teal
    case .tailscale: return .blue
    case .connecting: return .orange
    case .offline: return .red
    }
  }

  var body: some View {
    Button {
      onTap?()
    } label: {
      HStack(spacing: 5) {
        Circle()
          .fill(tint)
          .frame(width: 7, height: 7)
        Text(shortLabel)
          .font(.caption2.weight(.semibold))
          .foregroundStyle(tint)
      }
      .padding(.horizontal, 8)
      .padding(.vertical, 3)
      .background(tint.opacity(0.14))
      .clipShape(Capsule())
    }
    .buttonStyle(.plain)
    .accessibilityLabel("Connection route: \(route.rawValue)")
  }
}
