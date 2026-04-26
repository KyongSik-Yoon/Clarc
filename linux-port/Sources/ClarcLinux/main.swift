import Adwaita
import Foundation

// Application entry point. Mirrors the structure of Clarc/App/ClarcApp.swift:
// a single primary window scoped to a project's working directory, plus the
// chat scene as the root view. Settings, multi-window and inspector panels
// are intentionally out of scope for the PoC — the goal is to validate the
// rendering pipeline (libadwaita), input method behavior (kime), and the
// service-layer port (ClaudeService) end-to-end.
//
// The Adwaita-Swift API surface used below tracks the AparokshaUI/Adwaita
// `main` branch as of the PoC date; if signatures shift in a release tag,
// adjust the App / Window / scene declarations accordingly. The view code
// (ChatView, MessageBubble) does not depend on those entry-point shapes.

@main
struct ClarcLinuxApp: App {
    let id = "com.idealapp.clarc.linux"
    var app: GTUIApp!

    var scene: Scene {
        Window(id: "main") { window in
            ChatView()
                .topToolbar {
                    HeaderBar.empty()
                        .headerBarTitle {
                            Text("Clarc")
                                .style("title")
                        }
                }
        }
        .defaultSize(width: 980, height: 720)
        .title("Clarc")
        .resource("style.css")
    }
}
