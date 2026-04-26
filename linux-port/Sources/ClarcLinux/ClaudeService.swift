import Foundation
#if canImport(FoundationNetworking)
import FoundationNetworking
#endif

// Linux-side port of Clarc/Services/ClaudeService.swift.
//
// Differences vs the macOS original:
//   - No `os.Logger`; uses FileHandle.standardError for diagnostics so the
//     same code compiles without Apple's unified logging framework.
//   - Binary discovery walks Linux-conventional paths and falls back to the
//     user's login shell (PATH typically lives in ~/.zshrc or ~/.bashrc).
//   - Uses `bytes.lines` from FoundationEssentials, available on Linux Swift 6.
//
// The actor contract and stream shape are identical to the macOS service so
// the existing UI layer (once ported) can call it without changes.
public actor ClaudeService {

    public enum ClaudeError: Error, CustomStringConvertible {
        case binaryNotFound
        case spawnFailed(String)

        public var description: String {
            switch self {
            case .binaryNotFound: "claude CLI binary not found in PATH"
            case .spawnFailed(let detail): "spawn failed: \(detail)"
            }
        }
    }

    private var processes: [UUID: Process] = [:]
    private var stdinHandles: [UUID: FileHandle] = [:]

    public init() {}

    // MARK: - Binary discovery

    private static var candidatePaths: [String] {
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        return [
            "/usr/bin/claude",
            "/usr/local/bin/claude",
            "\(home)/.local/bin/claude",
            "\(home)/.npm-global/bin/claude",
            "\(home)/.bun/bin/claude",
        ]
    }

    public func findClaudeBinary() async -> String? {
        let fm = FileManager.default
        for path in Self.candidatePaths where fm.isExecutableFile(atPath: path) {
            return path
        }
        // Fallback: ask the login shell — covers nvm/asdf/volta installs.
        if let shell = ProcessInfo.processInfo.environment["SHELL"],
           let output = try? await runShell(shell, ["-ilc", "command -v claude"]) {
            let path = output.trimmingCharacters(in: .whitespacesAndNewlines)
            if !path.isEmpty, fm.isExecutableFile(atPath: path) {
                return path
            }
        }
        return nil
    }

    // MARK: - Send

    /// Spawn the CLI and return a stream of decoded events.
    ///
    /// Lifecycle: caller iterates the AsyncStream until it finishes (CLI exits
    /// or `cancel(streamId:)` is invoked). Each line of stdout is decoded into
    /// a `StreamEvent`; unparseable lines surface as `.unknown` so the UI can
    /// degrade gracefully instead of dropping the stream.
    public func send(
        streamId: UUID,
        prompt: String,
        cwd: String,
        sessionId: String? = nil,
        model: String? = nil
    ) -> AsyncStream<StreamEvent> {
        AsyncStream<StreamEvent> { continuation in
            let task = Task.detached { [weak self] in
                guard let self else { continuation.finish(); return }
                do {
                    let (proc, stdoutPipe, stdinHandle) = try await self.spawn(
                        streamId: streamId,
                        prompt: prompt,
                        cwd: cwd,
                        sessionId: sessionId,
                        model: model
                    )
                    proc.terminationHandler = { _ in
                        // Allow the read loop one tick to drain the final lines
                        // already buffered before signaling completion.
                        Task { try? await Task.sleep(nanoseconds: 200_000_000); continuation.finish() }
                    }
                    _ = stdinHandle  // retained inside actor; silences warning here
                    for try await line in stdoutPipe.fileHandleForReading.bytes.lines where !line.isEmpty {
                        continuation.yield(StreamEventDecoder.decode(line: line))
                    }
                    continuation.finish()
                } catch {
                    FileHandle.standardError.write(Data("[ClaudeService] \(error)\n".utf8))
                    continuation.finish()
                }
            }
            continuation.onTermination = { _ in task.cancel() }
        }
    }

    public func cancel(streamId: UUID) {
        guard let process = processes[streamId], process.isRunning else { return }
        process.interrupt()
    }

    // MARK: - Internals

    private func spawn(
        streamId: UUID,
        prompt: String,
        cwd: String,
        sessionId: String?,
        model: String?
    ) async throws -> (Process, Pipe, FileHandle) {
        guard let binary = await findClaudeBinary() else { throw ClaudeError.binaryNotFound }

        var args: [String] = [
            "-p",
            "--input-format", "stream-json",
            "--output-format", "stream-json",
            "--verbose",
            "--include-partial-messages",
        ]
        if let sessionId { args += ["--resume", sessionId] }
        if let model { args += ["--model", model] }

        let stdin = Pipe(), stdout = Pipe(), stderr = Pipe()
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: binary)
        proc.arguments = args
        proc.currentDirectoryURL = URL(fileURLWithPath: cwd)
        proc.standardInput = stdin
        proc.standardOutput = stdout
        proc.standardError = stderr
        proc.environment = ProcessInfo.processInfo.environment

        do {
            try proc.run()
        } catch {
            throw ClaudeError.spawnFailed(error.localizedDescription)
        }

        // Send the initial user prompt as one NDJSON line on stdin.
        let userMessage: [String: Any] = [
            "type": "user",
            "message": [
                "role": "user",
                "content": [["type": "text", "text": prompt]],
            ],
        ]
        let payload = try JSONSerialization.data(withJSONObject: userMessage)
        let stdinHandle = stdin.fileHandleForWriting
        stdinHandle.write(payload)
        stdinHandle.write(Data([0x0A]))

        processes[streamId] = proc
        stdinHandles[streamId] = stdinHandle
        return (proc, stdout, stdinHandle)
    }

    private func runShell(_ shell: String, _ arguments: [String]) async throws -> String {
        let proc = Process()
        let pipe = Pipe()
        proc.executableURL = URL(fileURLWithPath: shell)
        proc.arguments = arguments
        proc.standardOutput = pipe
        proc.standardError = FileHandle.nullDevice
        try proc.run()
        await withCheckedContinuation { (cont: CheckedContinuation<Void, Never>) in
            proc.terminationHandler = { _ in cont.resume() }
        }
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        return String(data: data, encoding: .utf8) ?? ""
    }
}
