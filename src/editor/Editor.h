#pragma once

// The map editor on Dear ImGui: a docked layout (entities, add, viewport,
// inspector, problems, log) around one map or prefab document. The viewport
// draws the map the way the game loads it; ImGuizmo moves, turns and resizes
// what is selected; anything in the Add panel can be dragged into the
// viewport (or clicked, then placed with a click).
//
// Editor.cpp: start-up, the frame, files, commands and the selection.
// EditorViewport.cpp: the viewport (camera, picking, handles, placing, drawing).
// EditorPanels.cpp: the other panels and the inspector.
// EditorModel.cpp: the model inspector (a .glb's colliders and attachment
// points, kept in its sidecar), which takes the panels over while it is open.

#include "edit/Camera.h"
#include "edit/MapDocument.h"
#include "edit/MapEdits.h"
#include "edit/ModelInfo.h"
#include "edit/Scene.h"
#include "edit/Validate.h"
#include "editor/LogSink.h"
#include "editor/PlayTest.h"
#include "render/MapDraw.h"
#include "render/Model.h"
#include "render/Renderer.h"
#include "sim/ModelSetup.h"

#include <glm/mat4x4.hpp>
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
struct ImDrawList;

namespace tg::editor {

struct EditorOptions {
    std::string file; // a map or prefab to open, or a .glb to inspect; empty starts a new map
};

class Editor {
public:
    Editor();
    ~Editor();
    Editor(const Editor&) = delete;
    Editor& operator=(const Editor&) = delete;

    bool init(SDL_Window* window, const EditorOptions& options, std::shared_ptr<LogSink> log, std::string* error);
    void handleEvent(SDL_Event& event);
    // One frame: the panels, the scene and drawing. False on a fatal GPU error.
    bool frame(double dt);
    [[nodiscard]] bool wantsQuit() const { return m_quit; }
    [[nodiscard]] const char* backendName() const { return m_renderer.backendName(); }

private:
    struct DialogResult {
        bool save = false;  // a Save As answer (else Open)
        bool model = false; // an Open model answer
        std::string path;
    };
    struct CachedPrefab {
        std::filesystem::file_time_type time;
        Json json;
    };
    struct CachedColliders {
        std::filesystem::file_time_type time;
        std::filesystem::file_time_type setupTime; // its sidecar's (none: the default)
        std::vector<sim::PlacedShape> shapes;
    };
    // A map put aside while one of its prefabs is edited.
    struct Parked {
        edit::MapDocument doc;
        std::vector<std::string> selection;
        edit::OrbitCamera camera;
        std::string editingPrefab; // what was being edited then ("" for the map)
    };
    // What the Add panel hands the viewport: dragged, or clicked then placed.
    struct Placeable {
        std::string kind; // entity, prefab or model
        std::string name;
        bool operator==(const Placeable&) const = default;
    };
    // A preview of a placeable, built once at the origin and drawn where it would go.
    struct Ghost {
        Placeable what;
        edit::Scene scene;
    };
    enum class Tool { Select, Move, Turn, Resize };
    enum class CameraDrag { None, Orbit, Pan, Fly };
    // A drag of the handles: the selection as it was when it started.
    struct HandleDrag {
        std::uint64_t token = 0;
        glm::mat4 start{1.0f};  // the handles' matrix then
        std::vector<edit::Placement> placements;
        std::string component;  // resizing: "shape" or "trigger"
        bool cylinder = false;
        glm::vec3 startSize{1.0f}; // a cylinder: (radius, height, radius)
        // The model inspector: the collider or point being dragged, as it was.
        std::string modelItem;
        glm::vec3 startPosition{0.0f};
        float startYaw = 0.0f;
    };
    // The model being inspected: its .glb, and its sidecar as the document.
    struct ModelView {
        std::filesystem::path file; // the .glb
        std::string name;           // as maps name it ("props/crate"), or the file's name
        render::Model model;
        edit::ModelInfo info;
        std::optional<sim::ModelSetup> setup; // the sidecar as it stands; unset while it doesn't load
        std::vector<std::string> chassis;     // chassis whose model it is
    };

    // Start-up and the frame (Editor.cpp).
    void setupStyle(float scale);
    void renderUi(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, std::uint32_t width, std::uint32_t height);
    void drawDockSpace();
    void drawMenuBar();
    void handleShortcuts();
    void takeDialogResults();

    // Files.
    void newMap();
    bool openFile(const std::filesystem::path& file);
    bool saveFile(const std::filesystem::path& file);
    void save();
    void showOpenDialog();
    void showOpenModelDialog();
    void showSaveDialog();
    // If the document has unsaved changes, asks what to do. True: go on.
    bool confirmDiscard();
    void requestQuit();
    void useFolders(); // where prefabs and models come from, for this document
    void scanAssets();
    void reloadAssets();
    // Saves the map and plays it on a local server (PlayTest).
    void playTest();
    void stopPlayTest();
    [[nodiscard]] bool isPrefabDocument() const;
    [[nodiscard]] std::string documentTitle() const;

    // Commands.
    bool applyEdits(const std::string& label, const edit::Edits& edits, const std::string& error,
                    std::uint64_t token = 0);
    void undo();
    void redo();
    void deleteSelection();
    void duplicateSelection();
    void place(const Placeable& what, const glm::vec3& position);
    void makePrefab(const std::string& name);
    void editPrefab(const std::string& name);
    void backToMap();
    void setStatus(std::string text, bool bad = false);

    // The selection.
    void selectOnly(std::optional<std::size_t> index);
    void toggleSelected(std::size_t index);
    void selectRange(std::size_t index);
    void clickSelect(std::optional<std::size_t> index, bool ctrl, bool shift);
    [[nodiscard]] bool isSelected(const std::string& id) const;
    [[nodiscard]] std::vector<std::size_t> selectedIndices() const;
    [[nodiscard]] std::optional<std::size_t> primaryIndex() const;
    void frameSelection();
    void frameMap();

    // The scene.
    void rebuildScene();
    void checkProblems();
    edit::Scene buildScene(const edit::DocJson& json, std::string* error);

    // The viewport (EditorViewport.cpp).
    void drawViewport();
    void drawViewportToolbar();
    void viewportInput(glm::vec2 mouse, bool hovered);
    void drawHandles();
    void startHandleDrag(const glm::mat4& matrix);
    void applyHandleDrag(const glm::mat4& matrix);
    [[nodiscard]] std::optional<glm::mat4> handleMatrix() const;
    [[nodiscard]] std::optional<glm::vec3> groundPoint(glm::vec2 mouse) const;
    [[nodiscard]] std::optional<std::size_t> pickAt(glm::vec2 mouse) const;
    [[nodiscard]] bool snapping() const;
    void flyCamera(float dt);
    void drawScene();
    void drawMapEntity(const sim::MapEntity& e, const glm::vec3& offset, float alpha);
    void drawHighlight(std::size_t source, const glm::vec4& color);
    void drawGhost(const Placeable& what, const glm::vec3& at);
    const render::Model& model(const std::string& name);
    [[nodiscard]] glm::mat4 viewProjection() const;

    // The model inspector (EditorModel.cpp).
    [[nodiscard]] bool inModel() const { return m_modelView.has_value(); }
    void openModel(const std::filesystem::path& glb);
    void refreshModelSetup();
    void checkModel();
    void drawModelOutliner();
    void drawModelAddPanel();
    void inspectModel();
    void inspectCollider(std::size_t index);
    void inspectPoint(const std::string& name);
    void drawModelScene();
    void drawModelLabels(ImDrawList* draw);
    [[nodiscard]] std::optional<std::string> pickModelAt(glm::vec2 mouse) const;
    [[nodiscard]] std::optional<glm::vec3> modelGroundPoint(glm::vec2 mouse) const;
    void modelClickSelect(const std::optional<std::string>& item, bool ctrl, bool shift);
    void placeInModel(const Placeable& what, const glm::vec3& position);
    void deleteModelSelection();
    void duplicateModelSelection();
    [[nodiscard]] std::optional<glm::mat4> modelHandleMatrix() const;
    [[nodiscard]] bool modelItemResizable() const;
    void startModelDrag(HandleDrag& drag);
    void applyModelDrag(const glm::mat4& matrix);
    void frameModel();
    // The colliders shown: the sidecar's when it lists them, else the .glb's nodes'.
    [[nodiscard]] const std::vector<sim::PlacedShape>& shownColliders() const;
    [[nodiscard]] bool sidecarHasColliders() const;
    // Edits that put the .glb's colliders in the sidecar (none if it has its own).
    [[nodiscard]] std::vector<edit::DocEdit> adoptNodeColliders() const;
    [[nodiscard]] std::optional<std::string> primaryModelItem() const;
    [[nodiscard]] std::optional<std::size_t> primaryModelCollider() const;

    // The panels (EditorPanels.cpp).
    void drawOutliner();
    void drawAddPanel();
    void drawInspector();
    void drawProblems();
    void drawLog();
    void drawPlayTestPanel();
    void drawMakePrefabPopup();
    void inspectMap();
    void inspectEntity(std::size_t index);
    void inspectComponent(std::size_t index, const sim::ComponentSpec& spec);
    // A text field that hands back its text when the user is done with it.
    std::optional<std::string> textField(const char* label, const std::string& value, std::size_t maxLength);
    // A token for the item just drawn: the same while it is being dragged, so
    // its changes merge into one undo step.
    std::uint64_t itemToken();

    SDL_Window* m_window = nullptr;
    render::Renderer m_renderer;
    std::shared_ptr<LogSink> m_log;
    std::filesystem::path m_dataDir;
    std::filesystem::path m_prefabDir;
    std::filesystem::path m_modelDir;
    std::vector<std::string> m_prefabNames, m_modelNames;
    std::string m_iniPath;
    bool m_imguiReady = false;
    bool m_resetLayout = false;

    edit::MapDocument m_doc;
    edit::Scene m_scene;
    std::uint64_t m_sceneRevision = ~0ull;
    std::string m_sceneError;
    std::vector<edit::Problem> m_problems;
    std::uint64_t m_checkedRevision = ~0ull;
    std::map<std::string, CachedPrefab> m_prefabCache;
    std::map<std::string, CachedColliders> m_colliderCache;
    std::map<std::string, render::Model> m_models;
    std::vector<Parked> m_parked; // maps whose prefab is being edited, innermost last
    std::string m_editingPrefab;  // its name, while one is
    std::optional<ModelView> m_modelView; // while a model is inspected (the map is parked)
    std::optional<std::string> m_modelHover; // the collider or point under the mouse
    bool m_modelXray = true;                 // the model drawn see-through

    std::vector<std::string> m_selection; // entity ids; the last is the one the inspector shows
    std::optional<std::size_t> m_hover;
    std::string m_status;
    bool m_statusBad = false;

    // The viewport.
    edit::OrbitCamera m_camera;
    glm::vec2 m_viewMin{0.0f}, m_viewMax{1.0f}; // the 3D area, in ImGui points
    bool m_viewHovered = false;
    CameraDrag m_cameraDrag = CameraDrag::None;
    bool m_clickPending = false; // a left press in the view that may still become a click
    glm::vec2 m_clickStart{0.0f};
    Tool m_tool = Tool::Move;
    bool m_snap = true;
    float m_grid = 1.0f;
    bool m_angleSnap = true;
    float m_angleStep = 15.0f;
    std::optional<HandleDrag> m_handleDrag;
    glm::mat4 m_gizmoMatrix{1.0f}; // what ImGuizmo moves (kept through a drag)
    bool m_handlesHot = false; // the mouse is over a handle (or one is held)
    std::optional<Placeable> m_placing; // clicked in the Add panel: the next click places it
    std::optional<Placeable> m_dragging; // being dragged from the Add panel, over the viewport
    std::optional<glm::vec3> m_ghostAt;
    std::optional<Ghost> m_ghost;
    std::uint64_t m_nextToken = 1;
    std::uint64_t m_itemToken = 0;
    unsigned m_tokenItem = 0;

    // Text fields (textField): the one being typed in keeps its own copy.
    unsigned m_textItem = 0;
    std::string m_textBuffer;
    bool m_openMakePrefab = false;
    char m_prefabName[128] = {};

    render::ShapeMeshes m_shapes;
    render::MeshId m_ground = render::kInvalidMesh;

    std::mutex m_dialogMutex;
    std::vector<DialogResult> m_dialogResults;
    bool m_quit = false;

    std::unique_ptr<PlayTest> m_playTest;
    PlayTestSettings m_playSettings;
    bool m_playAfterSave = false; // Play asked for a Save As first
    bool m_logShows[3] = {true, true, true}; // editor, server, client lines
};

} // namespace tg::editor
