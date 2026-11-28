#pragma once
namespace media::vlc_composition {
// Optional borrowed handles on the parent-owned VLC video host at open().
// Each session gets a fresh surface and an initially nonsignaled manual-reset event.
inline constexpr wchar_t surfaceProperty[] = L"MediaPlayer.CompositionSurface.v1";
inline constexpr wchar_t readyProperty[] = L"MediaPlayer.CompositionReady.v1";
// Four-byte pagefile mapping. After Present1, one atomic LONG stores
// (display width << 16) | display height; both are physical square-pixel units.
inline constexpr wchar_t extentProperty[] = L"MediaPlayer.CompositionExtent.v1";
// Posted with zero parameters when readiness or the delivered extent changes.
// The UI rechecks its current session's event and mapping at dispatch time.
inline constexpr wchar_t changedMessage[] = L"MediaPlayer.CompositionChanged.v1";
inline constexpr wchar_t workerTarget[] = L"MEDIA_PLAYER_VLC_COMPOSITION_TARGET_V1";
}
