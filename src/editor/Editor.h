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
// EditorGraph.cpp: the node-graph editor for scripts, likewise: the viewport
// becomes a canvas of nodes and links.

#include "edit/Camera.h"
#include "edit/GraphEdits.h"
#include "edit/MapDocument.h"
#include "edit/MapEdits.h"
#include "edit/ModelInfo.h"
#include "edit/Scene.h"
#include "edit/Validate.h"
#include "editor/LogSink.h"
#include "editor/PlayTest.h"
#include "editor/ScriptDebugClient.h"
#include "render/MapDraw.h"
#include "render/Model.h"
#include "render/Renderer.h"
#include "sim/ModelSetup.h"
#include "sim/Visuals.h"

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

struct SDL_Window;
union SDL_Event;
struct ImDrawList;

namespace tg::editor {

struct EditorOptions {
    std::string file; // a map, prefab or script to open, or a .glb to inspect; empty starts a new map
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
        bool script = false; // an Open script answer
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
    // A script open in the node-graph editor (the map is parked meanwhile).
    struct GraphView {
        std::string name;            // "maps/gatehouse", or the file's name
        std::string showNode;        // to centre on once laid out (the debugger opened it there)
        script::CheckResult checked; // as the game would load it, at checkedRevision
        std::uint64_t checkedRevision = ~0ull;
        std::map<std::string, std::pair<glm::vec2, glm::vec2>> boxes; // node id -> (position, size)
        glm::vec2 pan{0.0f}; // the canvas point at the view's top-left
        float zoom = 1.0f;
        bool framed = false;      // framed once the view's size is known
        int framesShown = 0;
        bool laidOut = false;     // nodes the file doesn't place, placed (needs a frame: text sizes)
        // A link being drawn from a pin, and the verdict on the pin under the mouse.
        std::optional<edit::GraphPin> linking;
        std::string verdictFor;
        edit::GraphEdits verdict;
        // Dragging nodes and comments (or resizing a comment).
        struct Drag {
            std::uint64_t token = 0;
            glm::vec2 mouseStart{0.0f};
            std::vector<std::pair<std::string, glm::vec2>> nodes;
            std::vector<std::pair<std::size_t, glm::vec2>> comments;
            std::optional<std::size_t> resizing;
            glm::vec2 sizeStart{0.0f};
            glm::vec2 applied{0.0f}; // the move last made
        };
        std::optional<Drag> drag;
        bool pressed = false; // a left press on the canvas not yet a drag or a click
        glm::vec2 pressAt{0.0f};
        std::string pressHit; // what it was on
        bool boxSelecting = false;
        bool panning = false;
        glm::vec2 rightPressAt{0.0f};
        // The node palette (right click, or a link dropped on nothing).
        bool openPalette = false;
        glm::vec2 paletteAt{0.0f};
        std::optional<edit::GraphPin> paletteFrom;
        char paletteFilter[64] = {};
        // A pin's literal being edited in a popup.
        std::optional<edit::GraphPin> literalPin;
        bool openLiteral = false;
        // The parked map's entities, for entity pins: id -> name.
        std::vector<std::pair<std::string, std::string>> entities;
        bool checkEntities = false; // a map's script: entity literals must name one
        // Showing one event or hook alone: the nodes of other events' chains are
        // hidden (those there when it was chosen: nodes added since stay shown).
        std::string focus;
        std::set<std::string> focusKnown;
        std::set<std::string> hidden;
        std::set<std::size_t> hiddenComments; // frames around hidden nodes only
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
    void showOpenScriptDialog();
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
    const render::Model& kitModel(const std::string& name); // from data/models, as the game draws pickups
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
    void selectAllModel(); // Ctrl+A in the model inspector: its colliders and points
    void selectAll();      // Ctrl+A and Edit > Select all, in whichever mode is open
    [[nodiscard]] std::optional<std::size_t> primaryModelCollider() const;

    // The node-graph editor (EditorGraph.cpp).
    [[nodiscard]] bool inGraph() const { return m_graphView.has_value(); }
    void openScript(const std::filesystem::path& file, const std::string& name);
    void newScript();
    [[nodiscard]] static bool isScriptJson(const edit::DocJson& json);
    void refreshGraph();
    [[nodiscard]] script::CheckOptions graphCheckOptions() const;
    [[nodiscard]] glm::vec2 graphNodeSize(const script::NodeDecl* decl, const edit::DocJson& node) const;
    void drawGraphToolbar();
    void drawGraphCanvas();
    void drawGraphPalette();
    void drawGraphLiteralPopup();
    void drawGraphOutliner();
    void drawGraphAddPanel();
    void inspectGraph();
    void inspectGraphNode(const std::string& id);
    void inspectGraphComment(std::size_t index);
    void inspectGraphLink(std::size_t index);
    // A widget for a literal of this type; true when it changed `value`.
    bool graphLiteralWidget(const char* id, script::ValueType type, const std::vector<std::string>& options,
                            edit::DocJson& value);
    [[nodiscard]] std::string graphLiteralText(script::ValueType type, const edit::DocJson& value) const;
    void placeGraphNode(const std::string& type, glm::vec2 at, const std::optional<edit::GraphPin>& linkFrom = {});
    void deleteGraphSelection();
    void duplicateGraphSelection();
    void selectAllGraph();
    void frameGraph(bool selectionOnly);
    void centerGraphOn(const std::string& node);
    void setGraphFocus(const std::string& root); // "" shows every event
    [[nodiscard]] std::vector<std::string> selectedGraphNodes() const;
    bool applyGraph(const std::string& label, const edit::GraphEdits& edits, std::uint64_t token = 0);

    // The panels (EditorPanels.cpp).
    void drawOutliner();
    void drawAddPanel();
    void drawInspector();
    void drawProblems();
    void drawLog();
    void drawPlayTestPanel();
    // Map materials (EditorMaterials.cpp): defs/materials.json, edited in the
    // Materials panel; the viewport draws shapes in them as they change.
    void loadMaterials();     // from the file (dropping unsaved edits)
    void materialsChanged();  // after an edit: the looks follow
    bool saveMaterials();
    bool confirmDiscardMaterials(); // asks to save unsaved material edits; false: cancelled
    void reloadTextures();    // the texture list and images, read again
    void drawMaterialsPanel();
    void drawMaterialFields(sim::MapMaterialDef& m);
    [[nodiscard]] std::vector<std::string> materialNames() const;
    // How many shapes in the map name the material (no material: "box").
    [[nodiscard]] std::size_t materialUses(const std::string& material) const;
    // Script debugging (EditorDebug.cpp).
    void updateDebugger();
    void drawDebugPanel();
    void drawDebugControls(bool compact);
    void debugCommand(const char* command);
    // A script's key as the debug server names it (see game/ScriptDebug.h).
    [[nodiscard]] std::string debugKeyFor(const std::filesystem::path& file) const;
    [[nodiscard]] std::string graphDebugKey() const;
    void toggleGraphBreakpoints();
    void showDebugStop();
    void openDebugScript(const ScriptDebugClient::Script& script, const std::string& node);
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
    std::map<std::string, render::Model> m_kitModels;
    sim::TankVisuals m_visuals; // defs/visuals.json: how pickups look
    std::vector<Parked> m_parked; // maps whose prefab is being edited, innermost last
    std::string m_editingPrefab;  // its name, while one is
    std::optional<ModelView> m_modelView; // while a model is inspected (the map is parked)
    std::optional<std::string> m_modelHover; // the collider or point under the mouse
    bool m_modelXray = true;                 // the model drawn see-through
    ScriptDebugClient m_debugger;
    char m_debugAddress[128] = "";
    bool m_debugFollowPlayTest = true; // connect to the play-test's server and debug its room
    bool m_debugTriedPlayTest = false; // ... once per server start
    int m_debugRoomPick = 0;
    std::optional<GraphView> m_graphView;    // while a script is edited (the map is parked)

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
    bool m_fog = false; // the game's distance fog, in the map view (off: the far side stays clear)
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
    render::MapLooks m_looks; // defs/materials.json: how shapes and the ground look
    sim::MapMaterials m_materials; // as edited in the Materials panel
    std::string m_materialsError;  // why the file didn't load
    bool m_materialsDirty = false;
    bool m_showMaterials = true;
    std::string m_material;                 // selected in the panel
    std::vector<std::string> m_textureNames; // data/textures/*.png, without ".png"
    char m_materialName[64] = {};           // the Add and Rename box
    bool m_renameInMap = true;

    std::mutex m_dialogMutex;
    std::vector<DialogResult> m_dialogResults;
    bool m_quit = false;

    std::unique_ptr<PlayTest> m_playTest;
    PlayTestSettings m_playSettings;
    bool m_playAfterSave = false; // Play asked for a Save As first
    bool m_logShows[3] = {true, true, true}; // editor, server, client lines
};

} // namespace tg::editor
