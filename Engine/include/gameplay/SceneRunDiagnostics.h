#pragma once

// 配布版のログからエディターが失敗箇所を特定するための見出し。
namespace SceneRunDiagnostics {
inline constexpr char StartupLoad[] = "Could not load startup scene: ";
inline constexpr char StartupPrepare[] = "Could not prepare startup scene: ";
inline constexpr char DestinationLoad[] = "Could not load destination scene: ";
inline constexpr char Destination[] = "Destination scene: ";
inline constexpr char Running[] = "Running scene: ";
inline constexpr char SourceObject[] = "Source object ID: ";
}
