#pragma once

namespace s1::studio_controls {

enum Id {
    refresh = 100, pick, highlight, save, stop, windowSearch, enabledOnly, windows, treeId, searchText, searchTree,
    refreshElement, more, details, resourceName, resourceList, ruleBox, removeResource, verifyRule,
    actionId, valueId, applyResource, verifyResource, expectedValue, run, logBox, header, footer, activateFirst,
    verifyProperty, compareMode, requireChange, allowSatisfied, recoveryText, history, isolation, releaseIsolation, retryOriginal,
    project, taskBoard, dismissOriginal
};
inline constexpr int confirmPick = 1;
inline constexpr int escapePick = 2;
inline constexpr wchar_t studioClass[] = L"AutomationStudio.S1";
inline constexpr wchar_t borderClass[] = L"AutomationStudio.S1.Border";

}
