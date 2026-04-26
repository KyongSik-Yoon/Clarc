import Adwaita

// Message bubble matching Packages/ClarcChatKit/MessageBubble.swift visually:
//   - User bubbles: terracotta fill, white text, right-aligned, capped width
//   - Assistant bubbles: surface fill, primary text, left-aligned, full width
//
// Markdown rendering is stubbed to plain text in this PoC. Once the scaffold
// builds and runs, swap the assistant Text for a GtkSourceView-backed widget
// or pipe the markdown through `pulldown-cmark` via a small C bridge.
struct MessageBubble: View {

    let message: ChatMessage

    var view: Body {
        if message.role == .user {
            HStack {
                Spacer()
                Text(message.text)
                    .wrap(true)
                    .padding(12)
                    .style("clarc-bubble-user")
            }
        } else {
            HStack {
                Text(message.text.isEmpty ? "…" : message.text)
                    .wrap(true)
                    .padding(12)
                    .style("clarc-bubble-assistant")
                    .hexpand()
                    .halign(.start)
            }
        }
    }
}
