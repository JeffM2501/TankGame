#include "editor/Editor.h"

#include "core/Log.h"
#include "core/Paths.h"
#include "core/Version.h"
#include "edit/EntityFields.h"
#include "sim/Defs.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <fstream>
#include <system_error>

namespace tg::editor {

namespace {

const SDL_DialogFileFilter kMapFilters[] = {{"Maps and prefabs", "json"}, {"All files", "*"}};

// Every file with this extension under a folder, as names relative to it without the extension.
std::vector<std::string> listNames(const std::filesystem::path& dir, const std::string& extension)
{
    std::vector<std::string> names;
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec) || it->path().extension() != extension)
            continue;
        std::filesystem::path relative = std::filesystem::relative(it->path(), dir, ec);
        relative.replace_extension();
        names.push_back(relative.generic_string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::filesystem::file_time_type modified(const std::filesystem::path& file)
{
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(file, ec);
    return ec ? std::filesystem::file_time_type{} : t;
}

ImVec4 rgb(int r, int g, int b, float a = 1.0f)
{
    return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f, a);
}

std::string capitalised(std::string s)
{
    if (!s.empty())
        s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

} // namespace

Editor::Editor() = default;

Editor::~Editor()
{
    m_playTest.reset(); // the play-test server and client go with the editor
    if (m_imguiReady) {
        m_renderer.setUiLayer({});
        ImGui_ImplSDLGPU3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
}

bool Editor::init(SDL_Window* window, const EditorOptions& options, std::shared_ptr<LogSink> log, std::string* error)
{
    m_window = window;
    m_log = std::move(log);
    const auto dataDir = findDataDir();
    if (!dataDir) {
        *error = "cannot find the data folder (set TANKGAME_DATA)";
        return false;
    }
    m_dataDir = *dataDir;
    const std::filesystem::path shaderDir = std::filesystem::path(SDL_GetBasePath()) / "shaders";
    if (!m_renderer.init(window, shaderDir, error))
        return false;
    m_renderer.skyColor = {0.42f, 0.52f, 0.62f};
    // How pickups and flags look, as the game draws them (without the defs: boxes).
    {
        std::string why;
        if (const auto defs = sim::loadDefs(m_dataDir, &why))
            m_visuals = defs->visuals;
        else
            TG_WARN("defs: {} (pickups and flags are drawn as boxes)", why);
        reloadTextures();
        loadMaterials();
    }

    // Dear ImGui, docking on, its layout kept in the user's settings folder.
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigWindowsMoveFromTitleBarOnly = true; // a drag in the viewport is the view's
    io.ConfigDragClickToInputText = true;        // a click (no drag) on a number field types into it
    if (char* pref = SDL_GetPrefPath(kGameName, "editor")) {
        m_iniPath = std::string(pref) + "imgui.ini";
        SDL_free(pref);
        io.IniFilename = m_iniPath.c_str();
    }
    float scale = SDL_GetWindowDisplayScale(window);
    if (scale <= 0.0f)
        scale = 1.0f;
    setupStyle(scale);
    const std::filesystem::path font = m_dataDir / "ui" / "fonts" / "LatoLatin-Regular.ttf";
    if (!io.Fonts->AddFontFromFileTTF(font.string().c_str(), 16.0f))
        io.Fonts->AddFontDefault();
    ImGui_ImplSDL3_InitForSDLGPU(window);
    ImGui_ImplSDLGPU3_InitInfo info{};
    info.Device = m_renderer.device();
    info.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(m_renderer.device(), window);
    info.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
    if (!ImGui_ImplSDLGPU3_Init(&info)) {
        *error = "Dear ImGui's SDL_GPU backend failed to start";
        return false;
    }
    m_imguiReady = true;
    m_renderer.setUiLayer([this](SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, std::uint32_t w, std::uint32_t h) {
        renderUi(cmd, target, w, h);
    });

    m_playTest = std::make_unique<PlayTest>(m_log);
    m_shapes.create(m_renderer);
    m_ground = m_renderer.createMesh(render::makeGroundPlane(0.5f));
    const std::filesystem::path start = options.file;
    if (start.extension() == ".glb") { // a model to inspect, over a new map
        newMap();
        openModel(start);
    } else if (options.file.empty() || !openFile(options.file)) {
        newMap();
    }
    return true;
}

void Editor::setupStyle(float scale)
{
    // Dark and compact, after the synapse editor's theme.
    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    style.WindowRounding = 0.0f;
    style.ChildRounding = 2.0f;
    style.FrameRounding = 2.0f;
    style.PopupRounding = 3.0f;
    style.ScrollbarRounding = 2.0f;
    style.GrabRounding = 2.0f;
    style.TabRounding = 3.0f;
    style.WindowPadding = ImVec2(6.0f, 6.0f);
    style.FramePadding = ImVec2(5.0f, 3.0f);
    style.ItemSpacing = ImVec2(6.0f, 4.0f);
    style.ItemInnerSpacing = ImVec2(4.0f, 3.0f);
    style.ScrollbarSize = 12.0f;
    style.WindowMenuButtonPosition = ImGuiDir_Right;
    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = ImVec4(0.88f, 0.89f, 0.91f, 1.0f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.44f, 0.46f, 0.50f, 1.0f);
    c[ImGuiCol_WindowBg] = rgb(40, 40, 40);
    c[ImGuiCol_ChildBg] = rgb(46, 46, 46);
    c[ImGuiCol_PopupBg] = ImVec4(0.12f, 0.12f, 0.14f, 0.98f);
    c[ImGuiCol_Border] = rgb(59, 59, 59);
    c[ImGuiCol_FrameBg] = rgb(56, 56, 56);
    c[ImGuiCol_FrameBgHovered] = rgb(66, 66, 66);
    c[ImGuiCol_FrameBgActive] = rgb(72, 72, 72);
    c[ImGuiCol_TitleBg] = rgb(36, 36, 36);
    c[ImGuiCol_TitleBgActive] = rgb(30, 30, 34);
    c[ImGuiCol_MenuBarBg] = rgb(32, 32, 32);
    c[ImGuiCol_ScrollbarBg] = rgb(40, 40, 40);
    c[ImGuiCol_ScrollbarGrab] = rgb(102, 102, 102);
    c[ImGuiCol_ScrollbarGrabHovered] = rgb(122, 122, 122);
    c[ImGuiCol_ScrollbarGrabActive] = rgb(152, 152, 152);
    c[ImGuiCol_CheckMark] = rgb(240, 170, 60);
    c[ImGuiCol_SliderGrab] = rgb(120, 120, 120);
    c[ImGuiCol_SliderGrabActive] = rgb(240, 170, 60);
    c[ImGuiCol_Button] = rgb(56, 56, 56);
    c[ImGuiCol_ButtonHovered] = rgb(70, 70, 70);
    c[ImGuiCol_ButtonActive] = rgb(90, 90, 90);
    c[ImGuiCol_Header] = rgb(62, 82, 110);
    c[ImGuiCol_HeaderHovered] = rgb(58, 66, 78);
    c[ImGuiCol_HeaderActive] = rgb(72, 98, 132);
    c[ImGuiCol_Separator] = rgb(61, 61, 61);
    c[ImGuiCol_SeparatorHovered] = rgb(81, 81, 81);
    c[ImGuiCol_SeparatorActive] = ImVec4(0.85f, 0.48f, 0.12f, 1.0f);
    c[ImGuiCol_ResizeGripHovered] = rgb(62, 128, 211);
    c[ImGuiCol_ResizeGripActive] = rgb(128, 171, 211);
    c[ImGuiCol_Tab] = rgb(30, 30, 34);
    c[ImGuiCol_TabHovered] = rgb(70, 74, 84);
    c[ImGuiCol_TabSelected] = rgb(64, 64, 64);
    c[ImGuiCol_TabDimmed] = rgb(36, 36, 38);
    c[ImGuiCol_TabDimmedSelected] = rgb(52, 52, 52);
    c[ImGuiCol_DockingPreview] = ImVec4(0.85f, 0.48f, 0.12f, 0.6f);
    c[ImGuiCol_DockingEmptyBg] = rgb(24, 24, 26);
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
}

void Editor::renderUi(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, std::uint32_t width, std::uint32_t height)
{
    ImDrawData* data = ImGui::GetDrawData();
    if (!data || data->DisplaySize.x <= 0.0f || data->DisplaySize.y <= 0.0f)
        return;
    // The window shrank after this frame was laid out: its panels would draw
    // past the smaller swapchain image. Skip them this once; the next frame
    // is laid out at the new size.
    if (data->DisplaySize.x * data->FramebufferScale.x > static_cast<float>(width) + 0.5f ||
        data->DisplaySize.y * data->FramebufferScale.y > static_cast<float>(height) + 0.5f)
        return;
    ImGui_ImplSDLGPU3_PrepareDrawData(data, cmd);
    SDL_GPUColorTargetInfo color{};
    color.texture = target;
    color.load_op = SDL_GPU_LOADOP_LOAD;
    color.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &color, 1, nullptr);
    ImGui_ImplSDLGPU3_RenderDrawData(data, cmd, pass);
    SDL_EndGPURenderPass(pass);
}

// ---------------------------------------------------------------------------
// The frame
// ---------------------------------------------------------------------------

void Editor::handleEvent(SDL_Event& event)
{
    ImGui_ImplSDL3_ProcessEvent(&event);
    if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
        requestQuit();
}

bool Editor::frame(double dt)
{
    takeDialogResults();
    if (m_playTest) {
        m_playTest->update();
        if (const std::string why = m_playTest->takeFailure(); !why.empty())
            setStatus("The play-test server stopped: " + why, true);
    }
    updateDebugger();

    ImGui_ImplSDLGPU3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    ImGuizmo::BeginFrame();

    drawMenuBar();
    drawDockSpace();
    drawOutliner();
    drawAddPanel();
    drawInspector();
    drawProblems();
    drawLog();
    drawPlayTestPanel();
    drawMaterialsPanel();
    drawDebugPanel();
    drawViewport();
    drawMakePrefabPopup();
    handleShortcuts();

    rebuildScene();
    checkProblems();
    flyCamera(static_cast<float>(dt));
    drawScene();

    ImGui::Render();
    const float density = SDL_GetWindowPixelDensity(m_window);
    m_renderer.setSceneRect(m_viewMin * density, m_viewMax * density);
    m_renderer.setFog(m_fog && !inModel() && !inGraph());
    return m_renderer.render(viewProjection(), m_camera.position());
}

void Editor::drawDockSpace()
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImGuiID dockspace = ImGui::GetID("EditorDockSpace");
    // The default layout, the first time (or when asked for): the map's
    // entities and the Add panel on the left, the inspector on the right,
    // problems and the log under the viewport.
    if (m_resetLayout || !ImGui::DockBuilderGetNode(dockspace)) {
        ImGui::DockBuilderRemoveNode(dockspace);
        ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(dockspace, viewport->WorkSize);
        ImGuiID main = dockspace;
        const ImGuiID right = ImGui::DockBuilderSplitNode(main, ImGuiDir_Right, 0.24f, nullptr, &main);
        ImGuiID left = ImGui::DockBuilderSplitNode(main, ImGuiDir_Left, 0.21f, nullptr, &main);
        const ImGuiID leftBottom = ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.45f, nullptr, &left);
        const ImGuiID bottom = ImGui::DockBuilderSplitNode(main, ImGuiDir_Down, 0.22f, nullptr, &main);
        ImGui::DockBuilderDockWindow("Entities", left);
        ImGui::DockBuilderDockWindow("Add", leftBottom);
        ImGui::DockBuilderDockWindow("Inspector", right);
        ImGui::DockBuilderDockWindow("Materials", right);
        ImGui::DockBuilderDockWindow("Problems", bottom);
        ImGui::DockBuilderDockWindow("Log", bottom);
        ImGui::DockBuilderDockWindow("Play-test", bottom);
        ImGui::DockBuilderDockWindow("Debug", bottom);
        ImGui::DockBuilderDockWindow("Viewport", main);
        ImGui::DockBuilderFinish(dockspace);
        m_resetLayout = false;
    }
    // The map is drawn under ImGui, in the viewport window's rectangle. That window
    // has no background, and neither may the dockspace behind it: with a window
    // docked in the central node ImGui would fill the whole dockspace with WindowBg.
    // The other docked windows draw their own backgrounds.
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::DockSpaceOverViewport(dockspace, viewport, ImGuiDockNodeFlags_PassthruCentralNode);
    ImGui::PopStyleColor();
}

void Editor::drawMenuBar()
{
    if (!ImGui::BeginMainMenuBar())
        return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New map", "Ctrl+N") && confirmDiscard())
            newMap();
        if (ImGui::MenuItem("Open...", "Ctrl+O") && confirmDiscard())
            showOpenDialog();
        if (ImGui::MenuItem("Open model..."))
            showOpenModelDialog();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("Inspect a .glb: its colliders and attachment points, kept in a sidecar beside it");
        ImGui::Separator();
        if (ImGui::MenuItem("New script"))
            newScript();
        if (ImGui::MenuItem("Open script..."))
            showOpenScriptDialog();
        const bool onMap = !inGraph() && !inModel() && !isPrefabDocument() && !m_doc.path().empty();
        if (ImGui::MenuItem("Edit the map's script", nullptr, false, onMap)) {
            const std::string name = "maps/" + m_doc.path().stem().string();
            openScript(script::scriptPath(m_dataDir, name), name);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("data/scripts/maps/<map>.json: runs in every room that plays this map");
        ImGui::Separator();
        if (ImGui::MenuItem("Save", "Ctrl+S"))
            save();
        if (ImGui::MenuItem("Save as...", "Ctrl+Shift+S"))
            showSaveDialog();
        ImGui::Separator();
        if (ImGui::MenuItem("Back to the map", nullptr, false, !m_parked.empty()))
            backToMap();
        if (ImGui::MenuItem("Reload prefabs, models and textures", "Ctrl+R")) {
            reloadAssets();
            reloadTextures();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Quit"))
            requestQuit();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        const std::string undoText = "Undo " + m_doc.undoLabel(), redoText = "Redo " + m_doc.redoLabel();
        if (ImGui::MenuItem(undoText.c_str(), "Ctrl+Z", false, m_doc.canUndo()))
            undo();
        if (ImGui::MenuItem(redoText.c_str(), "Ctrl+Y", false, m_doc.canRedo()))
            redo();
        ImGui::Separator();
        const bool any = inModel() || inGraph() ? !m_selection.empty() : !selectedIndices().empty();
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, any))
            duplicateSelection();
        if (ImGui::MenuItem("Delete", "Del", false, any))
            deleteSelection();
        if (ImGui::MenuItem("Select all", "Ctrl+A"))
            selectAll();
        if (ImGui::MenuItem("Select none", "Esc"))
            m_selection.clear();
        ImGui::Separator();
        if (ImGui::MenuItem("Make prefab from selection...", nullptr, false,
                            any && m_editingPrefab.empty() && !inModel() && !inGraph()))
            m_openMakePrefab = true;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Play")) {
        if (ImGui::MenuItem("Play-test", "F5", false, m_editingPrefab.empty()))
            playTest();
        if (ImGui::MenuItem("Stop", "Shift+F5", false, m_playTest && m_playTest->serverRunning()))
            stopPlayTest();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        if (ImGui::MenuItem("Frame selection", "F", false, !selectedIndices().empty()))
            frameSelection();
        if (ImGui::MenuItem("Whole map", "H"))
            frameMap();
        ImGui::Separator();
        ImGui::MenuItem("Materials", nullptr, &m_showMaterials);
        if (ImGui::MenuItem("Reset layout")) {
            m_resetLayout = true;
            m_showMaterials = true;
        }
        ImGui::EndMenu();
    }
    // The document and where it stands, on the right.
    const std::string title = documentTitle();
    const float width = ImGui::CalcTextSize(title.c_str()).x;
    ImGui::SameLine(ImGui::GetWindowWidth() - width - ImGui::GetStyle().ItemSpacing.x * 3);
    ImGui::TextDisabled("%s", title.c_str());
    ImGui::EndMainMenuBar();
}

void Editor::handleShortcuts()
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput)
        return;
    const bool ctrl = io.KeyCtrl, shift = io.KeyShift;
    const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    if (ctrl) {
        if (pressed(ImGuiKey_S)) {
            if (shift)
                showSaveDialog();
            else
                save();
        } else if (pressed(ImGuiKey_Y) || (shift && pressed(ImGuiKey_Z))) {
            redo();
        } else if (pressed(ImGuiKey_Z)) {
            undo();
        } else if (pressed(ImGuiKey_O)) {
            if (confirmDiscard())
                showOpenDialog();
        } else if (pressed(ImGuiKey_N)) {
            if (confirmDiscard())
                newMap();
        } else if (pressed(ImGuiKey_D)) {
            duplicateSelection();
        } else if (pressed(ImGuiKey_A)) {
            selectAll();
        } else if (pressed(ImGuiKey_R)) {
            reloadAssets();
            reloadTextures();
        }
        return;
    }
    if (pressed(ImGuiKey_F5)) {
        if (shift)
            stopPlayTest();
        else
            playTest();
        return;
    }
    // The script debugger: F9 breakpoint, F8 continue (or pause), F10 step over, F11 step.
    if (pressed(ImGuiKey_F9)) {
        toggleGraphBreakpoints();
        return;
    }
    if (pressed(ImGuiKey_F8)) {
        debugCommand(m_debugger.stop() ? "continue" : "pause");
        return;
    }
    if (pressed(ImGuiKey_F10) || pressed(ImGuiKey_F11)) {
        if (m_debugger.stop())
            debugCommand(pressed(ImGuiKey_F10) ? "step_over" : "step");
        return;
    }
    if (m_cameraDrag == CameraDrag::Fly)
        return; // WASD QE fly the camera
    if (pressed(ImGuiKey_Q))
        m_tool = Tool::Select;
    else if (pressed(ImGuiKey_W))
        m_tool = Tool::Move;
    else if (pressed(ImGuiKey_E))
        m_tool = Tool::Turn;
    else if (pressed(ImGuiKey_R))
        m_tool = Tool::Resize;
    else if (pressed(ImGuiKey_G))
        m_snap = !m_snap;
    else if (pressed(ImGuiKey_F))
        frameSelection();
    else if (pressed(ImGuiKey_H))
        frameMap();
    else if (pressed(ImGuiKey_Delete))
        deleteSelection();
    else if (pressed(ImGuiKey_Escape)) {
        if (m_placing)
            m_placing.reset();
        else
            m_selection.clear();
    }
}

void Editor::takeDialogResults()
{
    std::vector<DialogResult> results;
    {
        std::lock_guard lock(m_dialogMutex);
        results.swap(m_dialogResults);
    }
    for (const DialogResult& r : results) {
        if (r.save) {
            std::filesystem::path file = r.path;
            if (file.extension() != ".json")
                file += ".json";
            if (saveFile(file) && std::exchange(m_playAfterSave, false))
                playTest();
        } else if (r.model) {
            openModel(r.path);
        } else if (r.script) {
            const std::filesystem::path file = r.path;
            std::error_code ec;
            const auto relative = std::filesystem::relative(file, m_dataDir / "scripts", ec);
            std::filesystem::path name = relative;
            openScript(file, !ec && !relative.empty() && relative.native()[0] != '.'
                                 ? name.replace_extension().generic_string()
                                 : file.filename().string());
        } else {
            openFile(r.path);
        }
    }
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------

void Editor::newMap()
{
    m_parked.clear();
    m_modelView.reset();
    m_graphView.reset();
    m_editingPrefab.clear();
    m_doc = edit::MapDocument::blank();
    m_selection.clear();
    m_placing.reset();
    useFolders();
    m_sceneRevision = ~0ull;
    rebuildScene();
    frameMap();
    setStatus("New map");
}

bool Editor::openFile(const std::filesystem::path& file)
{
    std::string error;
    auto doc = edit::MapDocument::load(file, &error);
    if (!doc) {
        TG_ERROR("{}", error);
        setStatus("Could not open " + file.filename().string(), true);
        return false;
    }
    if (isScriptJson(doc->json())) { // a script: the node-graph editor, over the map
        if (m_doc.json().is_null())
            newMap(); // opened at start-up: a new map to go back to
        std::error_code ec;
        const auto relative = std::filesystem::relative(std::filesystem::absolute(file), m_dataDir / "scripts", ec);
        std::filesystem::path name = relative;
        openScript(file, !ec && !relative.empty() && relative.native()[0] != '.' ? name.replace_extension().generic_string()
                                                                                : file.filename().string());
        return inGraph();
    }
    m_parked.clear();
    m_modelView.reset();
    m_graphView.reset();
    m_editingPrefab.clear();
    m_doc = std::move(*doc);
    m_selection.clear();
    m_placing.reset();
    useFolders();
    m_sceneRevision = ~0ull;
    rebuildScene();
    frameMap();
    TG_INFO("opened {}", file.string());
    setStatus("Opened " + file.filename().string());
    return true;
}

bool Editor::saveFile(const std::filesystem::path& file)
{
    std::string error;
    if (!m_doc.save(file, &error)) {
        TG_ERROR("{}", error);
        setStatus("Could not save: " + error, true);
        return false;
    }
    useFolders();
    TG_INFO("saved {}", file.string());
    setStatus("Saved " + file.filename().string());
    if (!m_editingPrefab.empty())
        m_prefabCache.erase(m_editingPrefab);
    if (inModel())
        m_colliderCache.erase(m_modelView->name);
    if (inGraph()) { // saved somewhere new: named as the game names it
        std::error_code ec;
        const auto relative = std::filesystem::relative(std::filesystem::absolute(file), m_dataDir / "scripts", ec);
        std::filesystem::path name = relative;
        if (!ec && !relative.empty() && relative.native()[0] != '.')
            m_graphView->name = name.replace_extension().generic_string();
    }
    return true;
}

void Editor::save()
{
    if (m_doc.path().empty())
        showSaveDialog();
    else
        saveFile(m_doc.path());
}

void Editor::showOpenDialog()
{
    const std::string where = (m_dataDir / "maps").string();
    SDL_ShowOpenFileDialog(
        [](void* self, const char* const* files, int) {
            if (!files || !files[0])
                return; // cancelled, or failed
            auto* editor = static_cast<Editor*>(self);
            std::lock_guard lock(editor->m_dialogMutex);
            editor->m_dialogResults.push_back({false, false, false, files[0]});
        },
        this, m_window, kMapFilters, 2, where.c_str(), false);
}

void Editor::showOpenModelDialog()
{
    static const SDL_DialogFileFilter filters[] = {{"glTF models", "glb"}};
    const std::string where = m_modelDir.string();
    SDL_ShowOpenFileDialog(
        [](void* self, const char* const* files, int) {
            if (!files || !files[0])
                return;
            auto* editor = static_cast<Editor*>(self);
            std::lock_guard lock(editor->m_dialogMutex);
            editor->m_dialogResults.push_back({false, true, false, files[0]});
        },
        this, m_window, filters, 1, where.c_str(), false);
}

void Editor::showOpenScriptDialog()
{
    static const SDL_DialogFileFilter filters[] = {{"Scripts", "json"}};
    const std::string where = (m_dataDir / "scripts").string();
    SDL_ShowOpenFileDialog(
        [](void* self, const char* const* files, int) {
            if (!files || !files[0])
                return;
            auto* editor = static_cast<Editor*>(self);
            std::lock_guard lock(editor->m_dialogMutex);
            editor->m_dialogResults.push_back({false, false, true, files[0]});
        },
        this, m_window, filters, 1, where.c_str(), false);
}

void Editor::selectAll()
{
    if (inGraph())
        return selectAllGraph();
    if (inModel())
        return selectAllModel();
    m_selection.clear();
    for (const edit::DocJson& e : m_doc.entities())
        m_selection.push_back(edit::describeEntity(e).id);
}

void Editor::showSaveDialog()
{
    // A new map is offered a file named after it: "Twin Bases" saves as twin_bases.json.
    std::string file;
    const edit::DocJson& doc = m_doc.json();
    if (!inGraph() && !inModel() && doc.contains("header") && doc["header"].is_object() &&
        doc["header"].contains("name") && doc["header"]["name"].is_string()) {
        for (const char c : doc["header"]["name"].get<std::string>()) {
            if (std::isalnum(static_cast<unsigned char>(c)))
                file += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            else if (!file.empty() && file.back() != '_')
                file += '_';
        }
        while (!file.empty() && file.back() == '_')
            file.pop_back();
        if (!file.empty())
            file += ".json";
    }
    const std::string where = !m_doc.path().empty() ? m_doc.path().string()
                              : inGraph()           ? (m_dataDir / "scripts").string() + "/"
                                                    : (m_dataDir / "maps").string() + "/" + file;
    SDL_ShowSaveFileDialog(
        [](void* self, const char* const* files, int) {
            if (!files || !files[0])
                return;
            auto* editor = static_cast<Editor*>(self);
            std::lock_guard lock(editor->m_dialogMutex);
            editor->m_dialogResults.push_back({true, false, false, files[0]});
        },
        this, m_window, kMapFilters, 2, where.c_str());
}

bool Editor::confirmDiscard()
{
    if (!m_doc.dirty())
        return true;
    const std::string name = inGraph()                 ? "script " + m_graphView->name
                             : inModel()               ? "the setup of model " + m_modelView->name
                             : !m_editingPrefab.empty() ? "prefab " + m_editingPrefab
                             : m_doc.path().empty()     ? std::string("the new map")
                                                        : m_doc.path().filename().string();
    const std::string message = "Save the changes to " + name + "?";
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Save"},
        {0, 2, "Don't save"},
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"},
    };
    const SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING, m_window, "Unsaved changes", message.c_str(), 3, buttons,
                                 nullptr};
    int choice = 0;
    if (!SDL_ShowMessageBox(&box, &choice))
        return false;
    if (choice == 2)
        return true;
    if (choice != 1)
        return false;
    if (m_doc.path().empty()) {
        showSaveDialog(); // then do it again once saved
        return false;
    }
    return saveFile(m_doc.path());
}

void Editor::requestQuit()
{
    if (!confirmDiscardMaterials())
        return;
    // Each prefab being edited, then the maps under it.
    while (true) {
        if (!confirmDiscard())
            return;
        if (m_parked.empty())
            break;
        // Back to the document under it, whole: the frames drawn before the
        // window closes must not see a script's or model's selection on a map.
        Parked parked = std::move(m_parked.back());
        m_parked.pop_back();
        m_modelView.reset();
        m_modelHover.reset();
        m_graphView.reset();
        m_problems.clear();
        m_doc = std::move(parked.doc);
        m_selection = std::move(parked.selection);
        m_camera = parked.camera;
        m_editingPrefab = parked.editingPrefab;
        m_sceneRevision = ~0ull;
        m_checkedRevision = ~0ull;
    }
    m_quit = true;
}

void Editor::useFolders()
{
    if (!m_parked.empty())
        return; // a prefab being edited uses its map's folders
    // A map in a "maps" folder takes prefabs and models from beside it (as the
    // game does); anything else (a new map, a prefab) from the data folder.
    std::filesystem::path prefabs = m_dataDir / "prefabs";
    std::filesystem::path models = m_dataDir / "models";
    const std::filesystem::path& file = m_doc.path();
    if (!file.empty() && file.parent_path().filename() == "maps") {
        std::error_code ec;
        if (std::filesystem::is_directory(sim::prefabDirForMap(file), ec))
            prefabs = sim::prefabDirForMap(file);
        if (std::filesystem::is_directory(sim::modelDirForMap(file), ec))
            models = sim::modelDirForMap(file);
    }
    if (prefabs != m_prefabDir || models != m_modelDir) {
        m_prefabDir = prefabs;
        m_modelDir = models;
        reloadAssets();
    }
}

void Editor::scanAssets()
{
    m_prefabNames = listNames(m_prefabDir, ".json");
    m_modelNames = listNames(m_modelDir, ".glb");
}

void Editor::reloadAssets()
{
    m_prefabCache.clear();
    m_colliderCache.clear();
    m_models.clear();
    m_ghost.reset();
    m_sceneRevision = ~0ull;
    scanAssets();
}

bool Editor::isPrefabDocument() const
{
    if (inModel() || inGraph())
        return false;
    const edit::DocJson& j = m_doc.json();
    return !m_editingPrefab.empty() || (j.contains("name") && !j.contains("header") && !j.contains("size"));
}

std::string Editor::documentTitle() const
{
    std::string title = inGraph()                 ? "Script " + m_graphView->name
                        : inModel()               ? "Model " + m_modelView->name
                        : !m_editingPrefab.empty() ? "Prefab " + m_editingPrefab
                        : m_doc.path().empty()   ? std::string("New map")
                                                 : m_doc.path().filename().string();
    if (m_doc.dirty())
        title += " *";
    return title;
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

bool Editor::applyEdits(const std::string& label, const edit::Edits& edits, const std::string& error,
                        std::uint64_t token)
{
    if (!edits) {
        setStatus(error, true);
        return false;
    }
    if (edits->empty())
        return true;
    // False here means the edits change nothing (they were checked already).
    if (m_doc.apply(label, *edits, token) && token == 0)
        setStatus(capitalised(label));
    return true;
}

void Editor::playTest()
{
    if (!m_editingPrefab.empty() || isPrefabDocument() || inModel() || inGraph()) {
        setStatus("Play-test plays a map: go back to the map first", true);
        return;
    }
    if (m_doc.path().empty()) {
        setStatus("Save the map first: it plays once it is saved");
        m_playAfterSave = true;
        showSaveDialog();
        return;
    }
    // The server would refuse a map mapc refuses: say so here.
    rebuildScene();
    m_checkedRevision = ~0ull;
    if (m_sceneError.empty() && m_scene.valid())
        m_problems = edit::checkDocument(m_doc, m_scene, "", m_modelDir, false);
    m_checkedRevision = m_doc.revision();
    if (!m_sceneError.empty() ||
        std::any_of(m_problems.begin(), m_problems.end(), [](const edit::Problem& p) { return p.error; })) {
        setStatus("The map has errors (see Problems): fix them, then play", true);
        ImGui::SetWindowFocus("Problems###Problems");
        return;
    }
    if (!saveFile(m_doc.path())) // the save is what reloads a running play-test
        return;
    std::string error;
    switch (m_playTest->play(m_doc.path(), m_playSettings, &error)) {
    case PlayTest::Started::Server:
        setStatus("Play-test: starting the server, then the client");
        break;
    case PlayTest::Started::Reloading:
        setStatus("Play-test: saved; the room reloads");
        break;
    case PlayTest::Started::Failed:
        setStatus("Play-test: " + error, true);
        break;
    }
}

void Editor::stopPlayTest()
{
    if (m_playTest && m_playTest->serverRunning()) {
        m_playTest->stop();
        setStatus("Play-test stopped");
    }
}

void Editor::undo()
{
    if (m_handleDrag)
        return;
    const std::string label = m_doc.undoLabel();
    if (m_doc.undo())
        setStatus("Undid " + label);
}

void Editor::redo()
{
    if (m_handleDrag)
        return;
    const std::string label = m_doc.redoLabel();
    if (m_doc.redo())
        setStatus("Redid " + label);
}

void Editor::deleteSelection()
{
    if (inModel())
        return deleteModelSelection();
    if (inGraph())
        return deleteGraphSelection();
    const auto indices = selectedIndices();
    if (indices.empty())
        return;
    std::string error;
    if (applyEdits(indices.size() == 1 ? "delete an entity" : std::format("delete {} entities", indices.size()),
                   edit::deleteEntities(m_doc, indices, &error), error))
        m_selection.clear();
}

void Editor::duplicateSelection()
{
    if (inModel())
        return duplicateModelSelection();
    if (inGraph())
        return duplicateGraphSelection();
    const auto indices = selectedIndices();
    if (indices.empty())
        return;
    std::string error;
    std::vector<std::string> ids;
    const float step = std::max(m_grid, 1.0f);
    if (applyEdits(indices.size() == 1 ? "duplicate an entity" : std::format("duplicate {} entities", indices.size()),
                   edit::duplicateEntities(m_doc, indices, {step, 0.0f, step}, &ids, &error), error))
        m_selection = ids;
}

void Editor::place(const Placeable& what, const glm::vec3& position)
{
    if (inModel())
        return placeInModel(what, position);
    std::optional<edit::DocJson> entity;
    if (what.kind == "entity")
        entity = edit::newEntity(m_doc, what.name, position);
    else if (what.kind == "prefab")
        entity = edit::newPrefabEntity(m_doc, what.name, position);
    else if (what.kind == "model")
        entity = edit::newModelEntity(m_doc, what.name, position);
    if (!entity)
        return;
    const std::string id = (*entity)["id"].get<std::string>();
    if (applyEdits("place " + what.name, edit::addEntities({*entity}), ""))
        m_selection = {id};
}

void Editor::makePrefab(const std::string& name)
{
    const auto indices = selectedIndices();
    if (indices.empty())
        return;
    // The pivot: the middle of the selection, on the lowest base, on the grid.
    glm::vec3 pivot{0.0f};
    float lowest = 1e30f;
    for (const std::size_t i : indices) {
        const edit::Placement p = edit::placementOf(m_doc, i);
        pivot += p.position;
        lowest = std::min(lowest, p.position.y);
    }
    pivot /= static_cast<float>(indices.size());
    pivot = {std::round(pivot.x / m_grid) * m_grid, lowest, std::round(pivot.z / m_grid) * m_grid};

    std::string error;
    auto made = edit::makePrefab(m_doc, indices, name, pivot, &error);
    if (!made) {
        setStatus(error, true);
        return;
    }
    const std::filesystem::path file = sim::prefabFile(m_prefabDir, name);
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) {
        setStatus("There is already a prefab called " + name, true);
        return;
    }
    std::filesystem::create_directories(file.parent_path(), ec);
    {
        std::ofstream out(file, std::ios::binary);
        out << made->prefab.dump(2) << "\n";
        if (!out) {
            setStatus("Could not write " + file.string(), true);
            return;
        }
    }
    TG_INFO("wrote prefab {}", file.string());
    m_prefabCache.erase(name);
    scanAssets();
    if (applyEdits("make prefab " + name, made->edits, ""))
        m_selection = {made->instanceId};
    setStatus("Made prefab " + name + " (undo puts the entities back; the file stays)");
}

void Editor::editPrefab(const std::string& name)
{
    if (!sim::isValidPrefabName(name)) {
        setStatus("'" + name + "' is not a prefab", true);
        return;
    }
    std::string error;
    auto doc = edit::MapDocument::load(sim::prefabFile(m_prefabDir, name), &error);
    if (!doc) {
        setStatus("Could not open the prefab: " + error, true);
        return;
    }
    m_handleDrag.reset();
    m_placing.reset();
    m_parked.push_back({std::move(m_doc), m_selection, m_camera, m_editingPrefab});
    m_doc = std::move(*doc);
    m_editingPrefab = name;
    m_selection.clear();
    m_sceneRevision = ~0ull;
    rebuildScene();
    glm::vec3 lo{1e30f}, hi{-1e30f};
    for (std::size_t i = 0; i < m_doc.entityCount(); ++i)
        if (const auto b = m_scene.bounds(i)) {
            lo = glm::min(lo, b->min);
            hi = glm::max(hi, b->max);
        }
    if (lo.x <= hi.x)
        m_camera.frame(lo, hi);
    setStatus("Editing prefab " + name + ". Save it, then go back: every instance shows the change.");
}

void Editor::backToMap()
{
    if (m_parked.empty() || !confirmDiscard())
        return;
    m_prefabCache.erase(m_editingPrefab);
    if (inModel()) { // the map sees the model's new setup
        m_colliderCache.erase(m_modelView->name);
        m_modelView.reset();
        m_modelHover.reset();
    }
    m_graphView.reset();
    m_problems.clear();
    Parked parked = std::move(m_parked.back());
    m_parked.pop_back();
    m_doc = std::move(parked.doc);
    m_selection = std::move(parked.selection);
    m_camera = parked.camera;
    m_editingPrefab = parked.editingPrefab;
    m_sceneRevision = ~0ull;
    m_checkedRevision = ~0ull;
    setStatus("Back to " + documentTitle());
}

void Editor::setStatus(std::string text, bool bad)
{
    if (bad && !text.empty())
        TG_WARN("{}", text);
    m_status = std::move(text);
    m_statusBad = bad;
}

// ---------------------------------------------------------------------------
// The selection
// ---------------------------------------------------------------------------

void Editor::selectOnly(std::optional<std::size_t> index)
{
    m_selection.clear();
    if (index && *index < m_doc.entityCount())
        m_selection.push_back(edit::describeEntity(m_doc.entities()[*index]).id);
}

void Editor::toggleSelected(std::size_t index)
{
    if (index >= m_doc.entityCount())
        return;
    const std::string id = edit::describeEntity(m_doc.entities()[index]).id;
    const auto it = std::find(m_selection.begin(), m_selection.end(), id);
    if (it != m_selection.end())
        m_selection.erase(it);
    else
        m_selection.push_back(id);
}

void Editor::selectRange(std::size_t index)
{
    const auto from = primaryIndex();
    if (!from || index >= m_doc.entityCount()) {
        selectOnly(index);
        return;
    }
    const std::size_t lo = std::min(*from, index), hi = std::max(*from, index);
    for (std::size_t i = lo; i <= hi; ++i) {
        const std::string id = edit::describeEntity(m_doc.entities()[i]).id;
        if (!isSelected(id))
            m_selection.push_back(id);
    }
    // The one clicked becomes the one the inspector shows.
    const std::string clicked = edit::describeEntity(m_doc.entities()[index]).id;
    std::erase(m_selection, clicked);
    m_selection.push_back(clicked);
}

void Editor::clickSelect(std::optional<std::size_t> index, bool ctrl, bool shift)
{
    if (index && shift)
        selectRange(*index);
    else if (index && ctrl)
        toggleSelected(*index);
    else if (!ctrl && !shift)
        selectOnly(index);
}

bool Editor::isSelected(const std::string& id) const
{
    return !id.empty() && std::find(m_selection.begin(), m_selection.end(), id) != m_selection.end();
}

std::vector<std::size_t> Editor::selectedIndices() const
{
    std::vector<std::size_t> out;
    for (const std::string& id : m_selection)
        if (const auto i = m_doc.findEntity(id))
            out.push_back(*i);
    return out;
}

std::optional<std::size_t> Editor::primaryIndex() const
{
    for (auto it = m_selection.rbegin(); it != m_selection.rend(); ++it)
        if (const auto i = m_doc.findEntity(*it))
            return i;
    return std::nullopt;
}

void Editor::frameSelection()
{
    if (inGraph())
        return frameGraph(true);
    if (inModel()) {
        if (const auto m = modelHandleMatrix()) {
            const glm::vec3 at(m->operator[](3));
            m_camera.frame(at - glm::vec3(1.0f), at + glm::vec3(1.0f));
        }
        return;
    }
    const auto indices = selectedIndices();
    if (indices.empty())
        return;
    glm::vec3 lo{1e30f}, hi{-1e30f};
    for (const std::size_t i : indices) {
        if (const auto b = m_scene.bounds(i)) {
            lo = glm::min(lo, b->min);
            hi = glm::max(hi, b->max);
        } else {
            const glm::vec3 p = edit::placementOf(m_doc, i).position;
            lo = glm::min(lo, p - glm::vec3(2.0f));
            hi = glm::max(hi, p + glm::vec3(2.0f));
        }
    }
    m_camera.frame(lo, hi);
}

void Editor::frameMap()
{
    if (inModel())
        return frameModel();
    if (inGraph())
        return frameGraph(false);
    const glm::vec2 size = m_scene.valid() && !isPrefabDocument() ? m_scene.map().size : glm::vec2(60.0f);
    m_camera.yaw = 0.6f;
    m_camera.pitch = 0.75f;
    m_camera.frame({-size.x * 0.5f, 0.0f, -size.y * 0.5f}, {size.x * 0.5f, 8.0f, size.y * 0.5f});
    m_camera.distance *= 0.8f;
}

// ---------------------------------------------------------------------------
// The scene
// ---------------------------------------------------------------------------

edit::Scene Editor::buildScene(const edit::DocJson& json, std::string* error)
{
    const sim::PrefabSource folder = sim::prefabFolder(m_prefabDir);
    const sim::PrefabSource prefabs = [&](const std::string& name, std::string* why) -> std::optional<Json> {
        // Files are read again only when they change on disk.
        const auto time = sim::isValidPrefabName(name) ? modified(sim::prefabFile(m_prefabDir, name))
                                                       : std::filesystem::file_time_type{};
        if (const auto it = m_prefabCache.find(name); it != m_prefabCache.end() && it->second.time == time)
            return it->second.json;
        auto loaded = folder(name, why);
        if (loaded)
            m_prefabCache[name] = {time, *loaded};
        return loaded;
    };
    const sim::ModelSource modelFolder = sim::modelFolder(m_modelDir);
    const sim::ModelSource models = [&](const std::string& name, std::string* why)
        -> std::optional<std::vector<sim::PlacedShape>> {
        const bool valid = sim::isValidPrefabName(name);
        const auto time = valid ? modified(sim::modelFile(m_modelDir, name)) : std::filesystem::file_time_type{};
        const auto setupTime = valid ? modified(sim::modelSetupFile(sim::modelFile(m_modelDir, name)))
                                     : std::filesystem::file_time_type{};
        if (const auto it = m_colliderCache.find(name);
            it != m_colliderCache.end() && it->second.time == time && it->second.setupTime == setupTime)
            return it->second.shapes;
        auto shapes = modelFolder(name, why);
        if (shapes)
            m_colliderCache[name] = {time, setupTime, *shapes};
        return shapes;
    };
    edit::Scene scene;
    scene.build(json, prefabs, models, error);
    return scene;
}

void Editor::rebuildScene()
{
    if (m_sceneRevision == m_doc.revision())
        return;
    m_sceneRevision = m_doc.revision();
    if (inModel())
        return refreshModelSetup();
    if (inGraph())
        return refreshGraph();
    std::string error;
    edit::Scene scene = buildScene(m_doc.json(), &error);
    if (scene.valid()) {
        m_scene = std::move(scene);
        if (!m_sceneError.empty())
            TG_INFO("the map loads again");
        m_sceneError.clear();
        m_checkedRevision = ~0ull; // checked once the handles are let go
    } else {
        // Keep showing the last version that loaded, and say why this one doesn't.
        if (error != m_sceneError)
            TG_WARN("the map does not load: {}", error);
        m_sceneError = error;
        m_problems = edit::checkDocument(m_doc, scene, error, m_modelDir, isPrefabDocument());
        m_checkedRevision = m_doc.revision();
    }
    m_hover.reset();
}

void Editor::checkProblems()
{
    if (inGraph())
        return refreshGraph();
    if (inModel()) {
        if (m_checkedRevision != m_doc.revision() && !m_handleDrag) {
            m_checkedRevision = m_doc.revision();
            checkModel();
        }
        return;
    }
    if (m_checkedRevision == m_doc.revision() || m_handleDrag || ImGui::IsAnyItemActive() || !m_sceneError.empty() ||
        !m_scene.valid())
        return;
    m_checkedRevision = m_doc.revision();
    m_problems = edit::checkDocument(m_doc, m_scene, "", m_modelDir, isPrefabDocument());
}

} // namespace tg::editor
