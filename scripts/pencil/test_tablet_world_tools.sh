#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
ios=src/ios/iOS
{
  echo 'import Foundation'
  echo "import CryptoKit"
  sed -n '/^struct YazePencilMap:/,/^}/p' "$ios/YazePencilCanvas.swift"
  sed -n '/^struct YazePencilViewport:/,/^}/p; /^struct WorldPin:/,/^}/p; /^struct WorldArea:/,/^}/p; /^struct TabletProperty:/,/^}/p' "$ios/YazePencilClient.swift"
  echo 'struct YazePencilStorage { static var directory:URL { URL(fileURLWithPath:CommandLine.arguments[1]) } }
enum YazePencilError:Error { case invalid }'
  sed -n '/^struct TabletWorldPage:/,/^  func file(/p' "$ios/YazePencilClient.swift" | sed '$d'
  echo '}'
} > "$tmp/models.swift"
swiftc -typecheck -target arm64-apple-ios17.0-simulator -sdk "$(xcrun --sdk iphonesimulator --show-sdk-path)" "$tmp/models.swift" "$ios/TabletWorldTools.swift"
swiftc -parse-as-library -D WORLD_ADAPTER_TEST "$tmp/models.swift" "$ios/TabletWorldTools.swift" scripts/pencil/TabletWorldToolsTests.swift -o "$tmp/test"
"$tmp/test" "$tmp" "$@"
