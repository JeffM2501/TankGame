#pragma once

// The editor's panels (data/ui/editor.rml) on RmlUi: the tool bar, the
// outliner, the asset list, the inspector, the status line and the log.
// What the user does comes back as actions; the editor decides what each
// one means.

#include "edit/EntityFields.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

union SDL_Event;

namespace tg::render {
class Renderer;
}

namespace tg::editor {

struct UiAction {
    enum class Kind {
        Menu,   // text: new, open, save, saveas, undo, redo, frame, home
        Select, // index: an entry of the file's "entities"
        Edit,   // field and text: a field's new value (Enter or leaving the field)
    };
    Kind kind = Kind::Menu;
    std::string text;
    int index = -1;
    edit::Field field = edit::Field::Name;
};

struct OutlinerRow {
    int index = 0;
    std::string name;
    std::string summary;
    bool selected = false;
};

struct InspectorState {
    bool visible = false;
    std::string id, summary;
    std::string name, x, y, z, yaw;
    std::vector<std::string> components;
};

struct LogLine {
    std::string text;
    std::string level; // info, warn, error
};

class EditorUi {
public:
    EditorUi();
    ~EditorUi();
    EditorUi(const EditorUi&) = delete;
    EditorUi& operator=(const EditorUi&) = delete;

    bool init(render::Renderer& renderer, const std::filesystem::path& dataDir, std::string* error);
    void shutdown();

    // Returns true if the UI used the event (the view should ignore it).
    bool handleEvent(SDL_Event& event);
    // A text field has the keyboard.
    [[nodiscard]] bool typing() const;
    // Takes the keyboard from a text field (its value is committed first).
    void blur();

    void setTitle(const std::string& title);
    void setUndo(bool canUndo, const std::string& undoLabel, bool canRedo, const std::string& redoLabel);
    void setStatus(const std::string& text, bool bad);
    void setRows(std::vector<OutlinerRow> rows, std::size_t total);
    void setInspector(const InspectorState& state);
    void setAssets(std::vector<std::string> prefabs, std::vector<std::string> models);
    void setLog(const std::vector<LogLine>& lines);
    [[nodiscard]] const std::string& filter() const;

    void update();
    std::vector<UiAction> takeActions();

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace tg::editor
