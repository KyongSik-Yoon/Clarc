import Foundation

// Color palette mirrored from Packages/ClarcCore/Theme/ClaudeTheme.swift.
//
// On Linux the runtime palette lives in `Resources/style.css` (GTK CSS) so
// the actual rendering is done by libadwaita's CSS engine. This file exists
// so Swift code can refer to the same semantic names when constructing
// custom widgets (e.g. inline color attribution on a label).
public enum Theme {
    public static let accentHex          = "#D97757"   // terracotta — Clarc signature
    public static let accentSubtleHex    = "#FBEEE6"

    public static let backgroundHex      = "#FAF9F7"
    public static let surfacePrimaryHex  = "#FFFFFF"
    public static let surfaceElevatedHex = "#F4F2EE"

    public static let userBubbleHex      = "#D97757"
    public static let assistantBubbleHex = "#FFFFFF"

    public static let textPrimaryHex     = "#262624"
    public static let textSecondaryHex   = "#5C5B57"

    public static let cornerRadiusSmall  = 8
    public static let cornerRadiusMedium = 12
    public static let cornerRadiusLarge  = 16
    public static let cornerRadiusPill   = 20
}
