import Foundation
import Security

final class KeychainStore {
  static func save(value: String, forKey key: String) throws {
    let data = Data(value.utf8)
    let deleteQuery: [String: Any] = [
      kSecClass as String: kSecClassGenericPassword,
      kSecAttrAccount as String: key
    ]
    let saveQuery: [String: Any] = [
      kSecClass as String: kSecClassGenericPassword,
      kSecAttrAccount as String: key,
      kSecValueData as String: data,
      kSecAttrAccessible as String: kSecAttrAccessibleAfterFirstUnlock
    ]

    SecItemDelete(deleteQuery as CFDictionary)
    let status = SecItemAdd(saveQuery as CFDictionary, nil)
    guard status == errSecSuccess else {
      throw NSError(domain: "KeychainStore", code: Int(status), userInfo: nil)
    }
  }

  static func load(key: String) throws -> String? {
    let query: [String: Any] = [
      kSecClass as String: kSecClassGenericPassword,
      kSecAttrAccount as String: key,
      kSecReturnData as String: true,
      kSecMatchLimit as String: kSecMatchLimitOne
    ]
    var item: CFTypeRef?
    let status = SecItemCopyMatching(query as CFDictionary, &item)
    if status == errSecItemNotFound {
      return nil
    }
    guard status == errSecSuccess, let data = item as? Data else {
      throw NSError(domain: "KeychainStore", code: Int(status), userInfo: nil)
    }
    return String(data: data, encoding: .utf8)
  }

  static func delete(key: String) throws {
    let query: [String: Any] = [
      kSecClass as String: kSecClassGenericPassword,
      kSecAttrAccount as String: key
    ]
    let status = SecItemDelete(query as CFDictionary)
    guard status == errSecSuccess || status == errSecItemNotFound else {
      throw NSError(domain: "KeychainStore", code: Int(status), userInfo: nil)
    }
  }
}
