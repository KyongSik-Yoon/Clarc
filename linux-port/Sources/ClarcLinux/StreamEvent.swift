import Foundation

// Minimal subset of Packages/ClarcCore/Models/StreamEvent.swift, ported to
// vanilla Swift (no SwiftUI / AppKit dependencies). The full model can be
// reused as-is once the PoC is promoted; this file only carries what the
// chat scaffold needs to render a stream end-to-end.

public enum StreamEvent: Sendable {
    case system(sessionId: String?, model: String?)
    case assistantText(String)
    case assistantToolUse(name: String, input: String)
    case userToolResult(content: String, isError: Bool)
    case result(durationMs: Double?, sessionId: String, isError: Bool)
    case unknown(String)
}

// NDJSON decoder. The CLI emits one JSON object per line on stdout when
// invoked with `--output-format stream-json`; the shape mirrors the
// Anthropic Messages API plus a few wrapper types from claude-code.
//
// Only the fields the PoC renders are decoded — anything else is folded
// into `.unknown` so future schema additions don't crash the stream.
enum StreamEventDecoder {
    static func decode(line: String) -> StreamEvent {
        guard let data = line.data(using: .utf8),
              let raw = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let type = raw["type"] as? String
        else {
            return .unknown(line)
        }

        switch type {
        case "system":
            let sessionId = raw["session_id"] as? String
            let model = raw["model"] as? String
            return .system(sessionId: sessionId, model: model)

        case "assistant":
            guard let message = raw["message"] as? [String: Any],
                  let content = message["content"] as? [[String: Any]]
            else {
                return .unknown(line)
            }
            // Take the first textual or tool_use block — sufficient for PoC.
            for block in content {
                let blockType = block["type"] as? String
                if blockType == "text", let text = block["text"] as? String {
                    return .assistantText(text)
                }
                if blockType == "tool_use",
                   let name = block["name"] as? String {
                    let input = (block["input"] as? [String: Any])
                        .flatMap { try? JSONSerialization.data(withJSONObject: $0) }
                        .flatMap { String(data: $0, encoding: .utf8) } ?? "{}"
                    return .assistantToolUse(name: name, input: input)
                }
            }
            return .unknown(line)

        case "user":
            guard let message = raw["message"] as? [String: Any],
                  let content = message["content"] as? [[String: Any]],
                  let first = content.first
            else {
                return .unknown(line)
            }
            let text = first["content"] as? String ?? ""
            let isError = first["is_error"] as? Bool ?? false
            return .userToolResult(content: text, isError: isError)

        case "result":
            let sessionId = raw["session_id"] as? String ?? ""
            let isError = raw["is_error"] as? Bool ?? false
            let duration = raw["duration_ms"] as? Double
            return .result(durationMs: duration, sessionId: sessionId, isError: isError)

        default:
            return .unknown(line)
        }
    }
}
