#pragma once

// The editor application: a map document, the scene built from it, the
// camera, selection, the panels and the 3D view.

#include "edit/Camera.h"
#include "edit/MapDocument.h"
#include "edit/Scene.h"
#include "editor/EditorUi.h"
#include "editor/LogSink.h"
#include "render/MapDraw.h"
#include "render/Model.h"
#include "render/Renderer.h"

#include <glm/vec2.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct SDL_Window;
union SDL_Event;

namespace tg::editor {

struct EditorOptions {
    std::string file; // a map or prefab to open; empty starts a new map
};

class Editor {
public:
    Editor();
    ~Editor();

    bool init(SDL_Window* window, const EditorOptions& options, std::shared_ptr<LogSink> log, std::string* error);
    void handleEvent(SDL_Event& event);
    // One frame: actions, the scene, the panels and drawing. False on a fatal GPU error.
    bool frame(double dt);
    [[nodiscard]] bool wantsQuit() const { return m_quit; }
    [[nodiscard]] const char* backendName() const { return m_renderer.backendName(); }

private:
    struct DialogResult {
        bool save = false; // a Save As answer (else Open)
        std::string path;
    };
    struct CachedPrefab {
        std::filesystem::file_time_type time;
        Json json;
    };
    struct CachedColliders {
        std::filesystem::file_time_type time;
        std::vector<sim::PlacedShape> shapes;
    };

    // Files.
    void newMap();
    bool openFile(const std::filesystem::path& file);
    bool saveFile(const std::filesystem::path& file);
    void save();
    void showOpenDialog();
    void showSaveDialog();
    // If the document has unsaved changes, asks what to do. True: go on.
    bool confirmDiscard();
    void useFolders(); // where prefabs and models come from, for this document
    void scanAssets();

    // Editing.
    void runActions();
    void commitField(edit::Field field, const std::string& text);
    void undo();
    void redo();
    void select(std::optional<std::size_t> index);
    [[nodiscard]] std::optional<std::size_t> selectedIndex() const;
    void frameSelection();
    void frameMap();

    // Panels.
    void rebuildScene();
    void refreshPanels();
    void setStatus(std::string text, bool bad = false);

    // The view.
    void handleViewEvent(const SDL_Event& event);
    [[nodiscard]] glm::vec2 viewportPixels() const;
    [[nodiscard]] glm::vec2 toPixels(float x, float y) const;
    [[nodiscard]] std::optional<std::size_t> pickAt(glm::vec2 pixel) const;
    void flyCamera(float dt);
    void draw();
    void drawEntity(std::size_t index);
    void drawHighlight(std::size_t source, const glm::vec4& color);
    const render::Model& model(const std::string& name);

    SDL_Window* m_window = nullptr;
    render::Renderer m_renderer;
    EditorUi m_ui;
    std::shared_ptr<LogSink> m_log;
    std::uint64_t m_logSerial = ~0ull;
    std::filesystem::path m_dataDir;
    std::filesystem::path m_prefabDir;
    std::filesystem::path m_modelDir;

    edit::MapDocument m_doc;
    edit::Scene m_scene;
    std::uint64_t m_sceneRevision = ~0ull;
    std::string m_sceneError;
    std::map<std::string, CachedPrefab> m_prefabCache;
    std::map<std::string, CachedColliders> m_colliderCache;
    std::map<std::string, render::Model> m_models;

    edit::OrbitCamera m_camera;
    std::string m_selected; // the selected entity's id
    std::optional<std::size_t> m_hover;

    // Panels: rebuilt when these change.
    std::uint64_t m_panelRevision = ~0ull;
    std::string m_panelSelected;
    std::string m_panelFilter;
    std::string m_title;
    std::string m_status;
    bool m_statusBad = false;

    // Mouse in the view.
    int m_dragButton = 0; // SDL button held since a press in the view, or 0
    bool m_dragOrbit = false;
    glm::vec2 m_dragStart{0.0f};
    float m_dragMoved = 0.0f;
    glm::vec2 m_mouse{0.0f}; // window coordinates

    render::ShapeMeshes m_shapes;
    render::MeshId m_ground = render::kInvalidMesh;

    std::mutex m_dialogMutex;
    std::vector<DialogResult> m_dialogResults;
    bool m_quit = false;
};

} // namespace tg::editor
