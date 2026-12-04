#pragma once

#include <windows.h>
#include <stdint.h>

// 1.5.4 hang watchdog (diagnostics only; it never changes game behaviour).
// The game thread reports a heartbeat from every wait-bridge entry and from
// every dispatched message. A watchdog thread that sees no heartbeat for five
// seconds while the window no longer answers WM_NULL writes the last 32 wait
// decisions next to the other diagnostics files.
#ifdef XA66_TEST
inline void StartHangWatchdog() noexcept {}
inline void StopHangWatchdog() noexcept {}
inline void HangWatchdogTick(HWND = nullptr) noexcept {}
inline void HangWatchdogRecord(uintptr_t, int, int, int, unsigned) noexcept {}
#else
void StartHangWatchdog() noexcept;
void StopHangWatchdog() noexcept;
// `window` is the window the game is about to dispatch to; it only identifies
// the main window for the responsiveness probe.
void HangWatchdogTick(HWND window = nullptr) noexcept;
void HangWatchdogRecord(uintptr_t caller, int kind, int camp, int scene, unsigned code) noexcept;
#endif
