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

namespace tg::editor
{

struct EditorOptions
{
    std::string file; // a map, prefab or script to open, or a .glb to inspect; empty starts a new map
};

class Editor
{
public:
    Editor();
    ~Editor();
    Editor(const Editor&) = delete;
    Editor& operator=(const Editor&) = delete;

    bool Init(SDL_Window* window, const EditorOptions& options, std::shared_ptr<LogSink> log, std::string* error);
    void HandleEvent(SDL_Event& event);
    // One frame: the panels, the scene and drawing. False on a fatal GPU error.
    bool Frame(double dt);
    [[nodiscard]] bool WantsQuit() const
    {
        return m_quit;
    }
    [[nodiscard]] const char* BackendName() const
    {
        return m_renderer.BackendName();
    }

private:
    struct DialogResult
    {
        bool save = false;   // a Save As answer (else Open)
        bool model = false;  // an Open model answer
        bool script = false; // an Open script answer
        std::string path;
    };
    struct CachedPrefab
    {
        std::filesystem::file_time_type time;
        Json json;
    };
    struct CachedColliders
    {
        std::filesystem::file_time_type time;
        std::filesystem::file_time_type setupTime; // its sidecar's (none: the default)
        std::vector<sim::PlacedShape> shapes;
    };
    // A map put aside while one of its prefabs is edited.
    struct Parked
    {
        edit::MapDocument doc;
        std::vector<std::string> selection;
        edit::OrbitCamera camera;
        std::string editingPrefab; // what was being edited then ("" for the map)
    };
    // A script open in the node-graph editor (the map is parked meanwhile).
    struct GraphView
    {
        std::string name;            // "maps/gatehouse", or the file's name
        std::string showNode;        // to centre on once laid out (the debugger opened it there)
        std::string showFunction;    // ... in this function's graph
        // Which graph is shown: the script's own (empty), or a function's. Its
        // place in the file finds it again when an undo renames it.
        std::string function;
        std::size_t functionIndex = 0;
        std::vector<std::string> functionNames; // as of the last check, in the file's order
        std::map<std::string, std::pair<glm::vec2, float>> views; // pan and zoom of the graphs left
        edit::GraphDecls decls;                                   // node types, functions' included
        std::string debugCall; // in a function: the call whose trace is shown, or empty: every call
        // A function file: the scripts that import it, as of opening it. A script:
        // what to go back to from a function file opened from it, innermost last.
        std::vector<std::string> importers;
        struct Return
        {
            std::filesystem::path file;
            std::string name, function;
        };
        std::vector<Return> back;
        std::vector<std::string> functionFiles; // those there are, listed when the picker opens
        // What FunctionNodes last made, and of what.
        std::vector<std::string> offered;
        std::uint64_t offeredRevision = ~0ull;
        std::string offeredFunction;
        // The popup that makes a function.
        bool openFunctionPopup = false;
        bool functionPure = false;
        char functionName[65] = {};
        std::string functionError;
        script::CheckResult checked; // as the game would load it, at checkedRevision
        std::uint64_t checkedRevision = ~0ull;
        std::map<std::string, std::pair<glm::vec2, glm::vec2>> boxes; // node id -> (position, size)
        glm::vec2 pan{0.0f};                                          // the canvas point at the view's top-left
        float zoom = 1.0f;
        bool framed = false; // framed once the view's size is known
        int framesShown = 0;
        bool laidOut = false; // nodes the file doesn't place, placed (needs a frame: text sizes)
        // A link being drawn from a pin, and the verdict on the pin under the mouse.
        std::optional<edit::GraphPin> linking;
        std::string verdictFor;
        edit::GraphEdits verdict;
        // Dragging nodes and comments (or resizing a comment).
        struct Drag
        {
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
    struct Placeable
    {
        std::string kind; // entity, prefab or model
        std::string name;
        bool operator==(const Placeable&) const = default;
    };
    // A preview of a placeable, built once at the origin and drawn where it would go.
    struct Ghost
    {
        Placeable what;
        edit::Scene scene;
    };
    enum class Tool
    {
        SELECT,
        MOVE,
        TURN,
        RESIZE
    };
    enum class CameraDrag
    {
        NONE,
        ORBIT,
        PAN,
        FLY
    };
    // A drag of the handles: the selection as it was when it started.
    struct HandleDrag
    {
        std::uint64_t token = 0;
        glm::mat4 start{1.0f}; // the handles' matrix then
        std::vector<edit::Placement> placements;
        std::string component; // resizing: "shape" or "trigger"
        bool cylinder = false;
        glm::vec3 startSize{1.0f}; // a cylinder: (radius, height, radius)
        // The model inspector: the collider or point being dragged, as it was.
        std::string modelItem;
        glm::vec3 startPosition{0.0f};
        float startYaw = 0.0f;
    };
    // The model being inspected: its .glb, and its sidecar as the document.
    struct ModelView
    {
        std::filesystem::path file; // the .glb
        std::string name;           // as maps name it ("props/crate"), or the file's name
        render::Model model;
        edit::ModelInfo info;
        std::optional<sim::ModelSetup> setup; // the sidecar as it stands; unset while it doesn't load
        std::vector<std::string> chassis;     // chassis whose model it is
    };

    // Start-up and the frame (Editor.cpp).
    void SetupStyle(float scale);
    void RenderUi(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, std::uint32_t width, std::uint32_t height);
    void DrawDockSpace();
    void DrawMenuBar();
    void HandleShortcuts();
    void TakeDialogResults();

    // Files.
    void NewMap();
    bool OpenFile(const std::filesystem::path& file);
    bool SaveFile(const std::filesystem::path& file);
    void Save();
    void ShowOpenDialog();
    void ShowOpenModelDialog();
    void ShowOpenScriptDialog();
    void ShowSaveDialog();
    // If the document has unsaved changes, asks what to do. True: go on.
    bool ConfirmDiscard();
    void RequestQuit();
    void UseFolders(); // where prefabs and models come from, for this document
    void ScanAssets();
    void ReloadAssets();
    // Saves the map and plays it on a local server (PlayTest).
    void StartPlayTest();
    void StopPlayTest();
    [[nodiscard]] bool IsPrefabDocument() const;
    [[nodiscard]] std::string DocumentTitle() const;

    // Commands.
    bool ApplyEdits(const std::string& label, const edit::Edits& edits, const std::string& error,
                    std::uint64_t token = 0);
    void Undo();
    void Redo();
    void DeleteSelection();
    void DuplicateSelection();
    void Place(const Placeable& what, const glm::vec3& position);
    void MakePrefab(const std::string& name);
    void EditPrefab(const std::string& name);
    void BackToMap();
    void SetStatus(std::string text, bool bad = false);

    // The selection.
    void SelectOnly(std::optional<std::size_t> index);
    void ToggleSelected(std::size_t index);
    void SelectRange(std::size_t index);
    void ClickSelect(std::optional<std::size_t> index, bool ctrl, bool shift);
    [[nodiscard]] bool IsSelected(const std::string& id) const;
    [[nodiscard]] std::vector<std::size_t> SelectedIndices() const;
    [[nodiscard]] std::optional<std::size_t> PrimaryIndex() const;
    void FrameSelection();
    void FrameMap();

    // The scene.
    void RebuildScene();
    void CheckProblems();
    edit::Scene BuildScene(const edit::DocJson& json, std::string* error);

    // The viewport (EditorViewport.cpp).
    void DrawViewport();
    void DrawViewportToolbar();
    void ViewportInput(glm::vec2 mouse, bool hovered);
    void DrawHandles();
    void StartHandleDrag(const glm::mat4& matrix);
    void ApplyHandleDrag(const glm::mat4& matrix);
    [[nodiscard]] std::optional<glm::mat4> HandleMatrix() const;
    [[nodiscard]] std::optional<glm::vec3> GroundPoint(glm::vec2 mouse) const;
    [[nodiscard]] std::optional<std::size_t> PickAt(glm::vec2 mouse) const;
    [[nodiscard]] bool Snapping() const;
    void FlyCamera(float dt);
    void DrawScene();
    void DrawMapEntity(const sim::MapEntity& e, const glm::vec3& offset, float alpha);
    void DrawHighlight(std::size_t source, const glm::vec4& color);
    void DrawGhost(const Placeable& what, const glm::vec3& at);
    const render::Model& GetModel(const std::string& name);
    const render::Model& KitModel(const std::string& name); // from data/models, as the game draws pickups
    [[nodiscard]] glm::mat4 ViewProjection() const;

    // The model inspector (EditorModel.cpp).
    [[nodiscard]] bool InModel() const
    {
        return m_modelView.has_value();
    }
    void OpenModel(const std::filesystem::path& glb);
    void RefreshModelSetup();
    void CheckModel();
    void DrawModelOutliner();
    void DrawModelAddPanel();
    void InspectModel();
    void InspectCollider(std::size_t index);
    void InspectPoint(const std::string& name);
    void DrawModelScene();
    void DrawModelLabels(ImDrawList* draw);
    [[nodiscard]] std::optional<std::string> PickModelAt(glm::vec2 mouse) const;
    [[nodiscard]] std::optional<glm::vec3> ModelGroundPoint(glm::vec2 mouse) const;
    void ModelClickSelect(const std::optional<std::string>& item, bool ctrl, bool shift);
    void PlaceInModel(const Placeable& what, const glm::vec3& position);
    void DeleteModelSelection();
    void DuplicateModelSelection();
    [[nodiscard]] std::optional<glm::mat4> ModelHandleMatrix() const;
    [[nodiscard]] bool ModelItemResizable() const;
    void StartModelDrag(HandleDrag& drag);
    void ApplyModelDrag(const glm::mat4& matrix);
    void FrameModel();
    // The colliders shown: the sidecar's when it lists them, else the .glb's nodes'.
    [[nodiscard]] const std::vector<sim::PlacedShape>& ShownColliders() const;
    [[nodiscard]] bool SidecarHasColliders() const;
    // Edits that put the .glb's colliders in the sidecar (none if it has its own).
    [[nodiscard]] std::vector<edit::DocEdit> AdoptNodeColliders() const;
    [[nodiscard]] std::optional<std::string> PrimaryModelItem() const;
    void SelectAllModel(); // Ctrl+A in the model inspector: its colliders and points
    void SelectAll();      // Ctrl+A and Edit > Select all, in whichever mode is open
    [[nodiscard]] std::optional<std::size_t> PrimaryModelCollider() const;

    // Script functions in the graph editor (EditorFunctions.cpp).
    struct ShownRun // a node's runs, over the calls shown
    {
        std::uint64_t count = 0;
        double lastSeen = 0.0;
        const ScriptDebugClient::NodeRun* latest = nullptr;
    };
    [[nodiscard]] edit::GraphRef Shown() const; // the graph that is open
    [[nodiscard]] const script::Graph& ShownChecked() const;
    [[nodiscard]] const script::NodeDecl* GraphDecl(const edit::DocJson& node) const;
    [[nodiscard]] edit::DocJson GraphVariables() const;
    [[nodiscard]] const std::vector<std::string>& FunctionNodes();
    [[nodiscard]] bool CanPlace(const script::NodeDecl& decl) const;
    void SetGraphFunction(const std::string& name); // "" opens the script's own graph; an imported one its file
    void FollowGraphFunction();
    void ShowGraphChange(const edit::DocJson& before);
    void ShowGraphNode(const std::string& function, const std::string& node);
    bool ApplyFunctionEdit(const std::string& label, const edit::GraphEdits& edits, std::uint64_t token = 0);
    void RenameGraphFunction(const std::string& name, const std::string& newName);
    void DeleteGraphFunction(const std::string& name);
    std::string MakeFunction(const std::string& name, bool pure);
    std::string MakeFunctionOf(const std::vector<std::string>& nodes, const std::string& name);
    void OpenFunctionPopup();
    void DrawFunctionPopup();
    void DrawFunctionToolbar();
    // Shared functions: function files (data/scripts/functions/) and what imports them.
    [[nodiscard]] bool InFunctionFile() const;
    [[nodiscard]] script::ImportLoader FunctionFileLoader();
    [[nodiscard]] std::vector<std::string> ScriptFiles(bool functions) const; // names, sorted
    bool OpenImport(const std::string& import, const std::string& function, const std::string& node = {});
    void BackFromImport();
    void ShareGraphFunction(const std::string& name);
    void InspectImports();
    void NewFunctionFile();
    [[nodiscard]] const char* OwnGraphName() const;
    void DrawFunctionList(const char* filter);
    void InspectFunction();
    void InspectGraphVariables();
    [[nodiscard]] std::string GraphBreakpoint(const std::string& node) const;
    [[nodiscard]] std::map<std::string, ShownRun> ShownTrace() const;
    [[nodiscard]] bool StoppedAt(const std::string& node) const;
    void DrawDebugCalls(const ScriptDebugClient::Script& script);
    // The node-graph editor (EditorGraph.cpp).
    [[nodiscard]] bool InGraph() const
    {
        return m_graphView.has_value();
    }
    bool OpenScript(const std::filesystem::path& file, const std::string& name); // false: it didn't
    void NewScript();
    [[nodiscard]] static bool IsScriptJson(const edit::DocJson& json);
    void RefreshGraph();
    [[nodiscard]] script::CheckOptions GraphCheckOptions() const;
    [[nodiscard]] glm::vec2 GraphNodeSize(const script::NodeDecl* decl, const edit::DocJson& node) const;
    void DrawGraphToolbar();
    void DrawGraphCanvas();
    void DrawGraphPalette();
    void DrawGraphLiteralPopup();
    void DrawGraphOutliner();
    void DrawGraphAddPanel();
    void InspectGraph();
    void InspectGraphNode(const std::string& id);
    void InspectGraphComment(std::size_t index);
    void InspectGraphLink(std::size_t index);
    // A widget for a literal of this type; true when it changed `value`.
    bool GraphLiteralWidget(const char* id, script::ValueType type, const std::vector<std::string>& options,
                            edit::DocJson& value);
    [[nodiscard]] std::string GraphLiteralText(script::ValueType type, const edit::DocJson& value) const;
    void PlaceGraphNode(const std::string& type, glm::vec2 at, const std::optional<edit::GraphPin>& linkFrom = {});
    void DeleteGraphSelection();
    void DuplicateGraphSelection();
    void SelectAllGraph();
    void FrameGraph(bool selectionOnly);
    void CenterGraphOn(const std::string& node);
    void SetGraphFocus(const std::string& root); // "" shows every event
    [[nodiscard]] std::vector<std::string> SelectedGraphNodes() const;
    bool ApplyGraph(const std::string& label, const edit::GraphEdits& edits, std::uint64_t token = 0);

    // The panels (EditorPanels.cpp).
    void DrawOutliner();
    void DrawAddPanel();
    void DrawInspector();
    void DrawProblems();
    void DrawLog();
    void DrawPlayTestPanel();
    // Map materials (EditorMaterials.cpp): defs/materials.json, edited in the
    // Materials panel; the viewport draws shapes in them as they change.
    void LoadMaterials();    // from the file (dropping unsaved edits)
    void MaterialsChanged(); // after an edit: the looks follow
    bool SaveMaterials();
    bool ConfirmDiscardMaterials(); // asks to save unsaved material edits; false: cancelled
    void ReloadTextures();          // the texture list and images, read again
    void DrawMaterialsPanel();
    void DrawMaterialFields(sim::MapMaterialDef& m);
    [[nodiscard]] std::vector<std::string> MaterialNames() const;
    // How many shapes in the map name the material (no material: "box").
    [[nodiscard]] std::size_t MaterialUses(const std::string& material) const;
    // Script debugging (EditorDebug.cpp).
    void UpdateDebugger();
    void DrawDebugPanel();
    void DrawDebugControls(bool compact);
    void DebugCommand(const char* command);
    // A script's key as the debug server names it (see game/ScriptDebug.h).
    [[nodiscard]] std::string DebugKeyFor(const std::filesystem::path& file) const;
    [[nodiscard]] std::string GraphDebugKey() const;
    void ToggleGraphBreakpoints();
    void ShowDebugStop();
    void OpenDebugScript(const ScriptDebugClient::Script& script, const ScriptDebugClient::Place& at);
    void DrawMakePrefabPopup();
    void InspectMap();
    void InspectEntity(std::size_t index);
    void InspectComponent(std::size_t index, const sim::ComponentSpec& spec);
    // A text field that hands back its text when the user is done with it.
    std::optional<std::string> TextField(const char* label, const std::string& value, std::size_t maxLength);
    // A token for the item just drawn: the same while it is being dragged, so
    // its changes merge into one undo step.
    std::uint64_t ItemToken();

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
    struct CachedFunctions
    {
        std::filesystem::file_time_type time;
        std::shared_ptr<const Json> json;
    };
    std::map<std::string, CachedFunctions> m_functionFiles; // function files scripts import, by name
    std::map<std::string, CachedColliders> m_colliderCache;
    std::map<std::string, render::Model> m_models;
    std::map<std::string, render::Model> m_kitModels;
    sim::TankVisuals m_visuals;              // defs/visuals.json: how pickups look
    std::vector<Parked> m_parked;            // maps whose prefab is being edited, innermost last
    std::string m_editingPrefab;             // its name, while one is
    std::optional<ModelView> m_modelView;    // while a model is inspected (the map is parked)
    std::optional<std::string> m_modelHover; // the collider or point under the mouse
    bool m_modelXray = true;                 // the model drawn see-through
    ScriptDebugClient m_debugger;
    char m_debugAddress[128] = "";
    bool m_debugFollowPlayTest = true; // connect to the play-test's server and debug its room
    bool m_debugTriedPlayTest = false; // ... once per server start
    int m_debugRoomPick = 0;
    std::optional<GraphView> m_graphView; // while a script is edited (the map is parked)

    std::vector<std::string> m_selection; // entity ids; the last is the one the inspector shows
    std::optional<std::size_t> m_hover;
    std::string m_status;
    bool m_statusBad = false;

    // The viewport.
    edit::OrbitCamera m_camera;
    glm::vec2 m_viewMin{0.0f}, m_viewMax{1.0f}; // the 3D area, in ImGui points
    bool m_viewHovered = false;
    CameraDrag m_cameraDrag = CameraDrag::NONE;
    bool m_clickPending = false; // a left press in the view that may still become a click
    glm::vec2 m_clickStart{0.0f};
    Tool m_tool = Tool::MOVE;
    bool m_snap = true;
    bool m_fog = false; // the game's distance fog, in the map view (off: the far side stays clear)
    bool m_postEffects = false; // the game's bloom, ambient occlusion and FXAA, in the map view (off: sharp from afar)
    float m_grid = 1.0f;
    bool m_angleSnap = true;
    float m_angleStep = 15.0f;
    std::optional<HandleDrag> m_handleDrag;
    glm::mat4 m_gizmoMatrix{1.0f};       // what ImGuizmo moves (kept through a drag)
    bool m_handlesHot = false;           // the mouse is over a handle (or one is held)
    std::optional<Placeable> m_placing;  // clicked in the Add panel: the next click places it
    std::optional<Placeable> m_dragging; // being dragged from the Add panel, over the viewport
    std::optional<glm::vec3> m_ghostAt;
    std::optional<Ghost> m_ghost;
    std::uint64_t m_nextToken = 1;
    std::uint64_t m_itemToken = 0;
    unsigned m_tokenItem = 0;

    // Text fields (TextField): the one being typed in keeps its own copy.
    unsigned m_textItem = 0;
    std::string m_textBuffer;
    bool m_openMakePrefab = false;
    char m_prefabName[128] = {};

    render::ShapeMeshes m_shapes;
    render::MeshId m_ground = render::INVALID_MESH;
    render::MapLooks m_looks;      // defs/materials.json: how shapes and the ground look
    sim::MapMaterials m_materials; // as edited in the Materials panel
    std::string m_materialsError;  // why the file didn't load
    bool m_materialsDirty = false;
    bool m_showMaterials = true;
    std::string m_material;                  // selected in the panel
    std::vector<std::string> m_textureNames; // data/textures/*.png, without ".png"
    char m_materialName[64] = {};            // the Add and Rename box
    bool m_renameInMap = true;

    std::mutex m_dialogMutex;
    std::vector<DialogResult> m_dialogResults;
    bool m_quit = false;

    std::unique_ptr<PlayTest> m_playTest;
    PlayTestSettings m_playSettings;
    bool m_playAfterSave = false;            // Play asked for a Save As first
    bool m_logShows[3] = {true, true, true}; // editor, server, client lines
};

} // namespace tg::editor
