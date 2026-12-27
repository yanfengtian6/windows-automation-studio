#pragma once

namespace mock {

inline constexpr wchar_t windowClass[] = L"AutomationMockTarget.S0";
enum Control {
    edit = 100, apply, start, mode, check, radioA, radioB, list, tree, applied, state,
    input, inputState, duplicate, duplicate2, dialog, hang, quit
};

inline constexpr wchar_t initialParameter[] = L"1";
inline constexpr wchar_t testParameter[] = L"1575.42";
inline constexpr unsigned rebuildWindow = 0x8000 + 19; // WM_APP private fixture message
inline constexpr unsigned holdCompletion = 0x8000 + 20;

} // namespace mock
