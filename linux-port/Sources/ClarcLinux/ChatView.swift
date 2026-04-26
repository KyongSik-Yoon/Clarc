import Adwaita
import Foundation

// PoC chat scaffold. Layout matches Packages/ClarcChatKit/ChatView.swift:
//   [optional shortcut bar]
//   [scrollable message list]
//   [input bar]
//   [status line]
//
// The macOS version uses SwiftUI ScrollView + LazyVStack. Here we use
// ScrollView + VStack with manual recycling deferred to the post-PoC pass —
// once total message count grows past a few thousand, swap VStack for the
// libadwaita ListView + GListModel pattern via a thin Adwaita-Swift adapter.
//
// State is intentionally local (@State) to keep the PoC self-contained;
// promote to a shared `@Observable WindowState` model once ported.
struct ChatView: View {

    @State private var messages: [ChatMessage] = []
    @State private var draft: String = ""
    @State private var isStreaming: Bool = false
    @State private var sessionId: String? = nil
    @State private var statusText: String = "Ready"

    private let service = ClaudeService()

    var view: Body {
        VStack {
            ScrollView {
                VStack {
                    ForEach(messages) { message in
                        MessageBubble(message: message)
                    }
                }
                .padding(16)
            }
            .vexpand()

            inputBar

            statusLine
        }
        .style("clarc-chat-root")
    }

    // MARK: - Input bar

    private var inputBar: View {
        HStack {
            Entry("Send a message…", text: $draft)
                .style("clarc-input")
                .hexpand()
                .onSubmit { send() }

            Button {
                Image(icon: .default(icon: .goUpSymbolic))
                    .pixelSize(16)
            } action: {
                send()
            }
            .style("suggested-action")
            .style("circular")
            .insensitive(draft.isEmpty || isStreaming)
        }
        .padding(12)
        .style("clarc-input-bar")
    }

    private var statusLine: View {
        HStack {
            Text(statusText)
                .style("dim-label")
                .style("caption")
                .hexpand()
                .halign(.start)

            if isStreaming {
                Spinner().spinning(true)
            }
        }
        .padding(8)
        .style("clarc-status-line")
    }

    // MARK: - Actions

    private func send() {
        let prompt = draft.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !prompt.isEmpty, !isStreaming else { return }
        draft = ""
        isStreaming = true
        statusText = "Streaming…"

        let userMessage = ChatMessage(role: .user, text: prompt)
        messages.append(userMessage)

        let assistantMessage = ChatMessage(role: .assistant, text: "")
        messages.append(assistantMessage)
        let assistantIndex = messages.count - 1

        let cwd = FileManager.default.currentDirectoryPath
        let streamId = UUID()

        Task { [sessionId] in
            for await event in await service.send(
                streamId: streamId,
                prompt: prompt,
                cwd: cwd,
                sessionId: sessionId
            ) {
                await MainActor.run {
                    apply(event: event, to: assistantIndex)
                }
            }
            await MainActor.run {
                isStreaming = false
                statusText = "Ready"
            }
        }
    }

    private func apply(event: StreamEvent, to index: Int) {
        switch event {
        case .system(let sid, _):
            if let sid { sessionId = sid }
        case .assistantText(let chunk):
            guard messages.indices.contains(index) else { return }
            messages[index].text += chunk
        case .assistantToolUse(let name, _):
            statusText = "Tool: \(name)"
        case .userToolResult:
            break
        case .result(_, let sid, _):
            sessionId = sid
        case .unknown:
            break
        }
    }
}

// MARK: - Local view model

struct ChatMessage: Identifiable {
    enum Role { case user, assistant }
    let id: UUID = UUID()
    let role: Role
    var text: String
}
