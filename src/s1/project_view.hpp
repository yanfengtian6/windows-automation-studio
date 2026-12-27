#pragma once

#include "local.hpp"

#include <functional>

namespace s1 {

namespace project_controls {
enum Id {
    newProject = 301, openProject, saveProject, saveAs, importProject, exportProject,
    metadataLabel, metadata, flowLabel, flowChoice, flowConfigLabel, flowConfig, addFlow,
    stepLabel, stepList, addStep, editStep, deleteStep, upStep, downStep,
    actionLabel, action, elementLabel, element, stepOptionsLabel, stepOptions,
    inputLabel, inputValues, checkStep, runFlow, cancelFlow, state, syncResources
};
inline constexpr wchar_t viewClass[] = L"AutomationStudio.Project";
}

class ProjectView {
public:
    using Submit = std::function<void(Json, bool)>;
    void open(HWND owner, Submit submit, Json seed);
    void update(const std::wstring& status);
    bool dialog(MSG& message) const;

private:
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT message, WPARAM wp, LPARAM lp);
    HWND control(int id) const;
    void create();
    void layout();
    void load(const std::wstring& path, bool import);
    void save(bool copy, bool choosePath);
    void selectFlow(size_t index);
    void capture();
    void refreshSteps(int selected);
    void showStep(int selected);
    void changeStep(int command);
    void command(int id, int notification);
    std::wstring fileDialog(bool writing);
    bool confirmReplace() const;

    HWND window_ = nullptr;
    HFONT font_ = nullptr;
    Submit submit_;
    Json seed_, document_;
    size_t flow_ = 0;
    std::wstring path_;
    std::string saved_;
    std::wstring status_;
};

} // namespace s1
