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

namespace tg::editor
{

namespace
{

const SDL_DialogFileFilter MAP_FILTERS[] = {{"Maps and prefabs", "json"}, {"All files", "*"}};

// Every file with this extension under a folder, as names relative to it without the extension.
std::vector<std::string> ListNames(const std::filesystem::path& dir, const std::string& extension)
{
    std::vector<std::string> names;
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
    {
        if (!it->is_regular_file(ec) || it->path().extension() != extension)
        {
            continue;
        }
        std::filesystem::path relative = std::filesystem::relative(it->path(), dir, ec);
        relative.replace_extension();
        names.push_back(relative.generic_string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::filesystem::file_time_type Modified(const std::filesystem::path& file)
{
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(file, ec);
    return ec ? std::filesystem::file_time_type{} : t;
}

ImVec4 Rgb(int r, int g, int b, float a = 1.0f)
{
    return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f, a);
}

std::string Capitalised(std::string s)
{
    if (!s.empty())
    {
        s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    }
    return s;
}

} // namespace

Editor::Editor() = default;

Editor::~Editor()
{
    m_playTest.reset(); // the play-test server and client go with the editor
    if (m_imguiReady)
    {
        m_renderer.SetUiLayer({});
        ImGui_ImplSDLGPU3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
}

bool Editor::Init(SDL_Window* window, const EditorOptions& options, std::shared_ptr<LogSink> log, std::string* error)
{
    m_window = window;
    m_log = std::move(log);
    const auto dataDir = FindDataDir();
    if (!dataDir)
    {
        *error = "cannot find the data folder (set TANKGAME_DATA)";
        return false;
    }
    m_dataDir = *dataDir;
    const std::filesystem::path shaderDir = std::filesystem::path(SDL_GetBasePath()) / "shaders";
    if (!m_renderer.Init(window, shaderDir, error))
    {
        return false;
    }
    m_renderer.skyColor = {0.42f, 0.52f, 0.62f};
    // How pickups and flags look, as the game draws them (without the defs: boxes).
    {
        std::string why;
        if (const auto defs = sim::LoadDefs(m_dataDir, &why))
        {
            m_visuals = defs->visuals;
        }
        else
        {
            TG_WARN("defs: {} (pickups and flags are drawn as boxes)", why);
        }
        ReloadTextures();
        LoadMaterials();
    }

    // Dear ImGui, docking on, its layout kept in the user's settings folder.
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigWindowsMoveFromTitleBarOnly = true; // a drag in the viewport is the view's
    io.ConfigDragClickToInputText = true;        // a click (no drag) on a number field types into it
    if (char* pref = SDL_GetPrefPath(GAME_NAME, "editor"))
    {
        m_iniPath = std::string(pref) + "imgui.ini";
        SDL_free(pref);
        io.IniFilename = m_iniPath.c_str();
    }
    float scale = SDL_GetWindowDisplayScale(window);
    if (scale <= 0.0f)
    {
        scale = 1.0f;
    }
    SetupStyle(scale);
    const std::filesystem::path font = m_dataDir / "ui" / "fonts" / "LatoLatin-Regular.ttf";
    if (!io.Fonts->AddFontFromFileTTF(font.string().c_str(), 16.0f))
    {
        io.Fonts->AddFontDefault();
    }
    ImGui_ImplSDL3_InitForSDLGPU(window);
    ImGui_ImplSDLGPU3_InitInfo info{};
    info.Device = m_renderer.Device();
    info.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(m_renderer.Device(), window);
    info.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
    if (!ImGui_ImplSDLGPU3_Init(&info))
    {
        *error = "Dear ImGui's SDL_GPU backend failed to start";
        return false;
    }
    m_imguiReady = true;
    m_renderer.SetUiLayer(
        [this](SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, std::uint32_t w, std::uint32_t h)
        {
            RenderUi(cmd, target, w, h);
        });

    m_playTest = std::make_unique<PlayTest>(m_log);
    m_shapes.Create(m_renderer);
    m_ground = m_renderer.CreateMesh(render::MakeGroundPlane(0.5f));
    const std::filesystem::path start = options.file;
    if (start.extension() == ".glb")
    { // a model to inspect, over a new map
        NewMap();
        OpenModel(start);
    }
    else if (options.file.empty() || !OpenFile(options.file))
    {
        NewMap();
    }
    return true;
}

void Editor::SetupStyle(float scale)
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
    c[ImGuiCol_WindowBg] = Rgb(40, 40, 40);
    c[ImGuiCol_ChildBg] = Rgb(46, 46, 46);
    c[ImGuiCol_PopupBg] = ImVec4(0.12f, 0.12f, 0.14f, 0.98f);
    c[ImGuiCol_Border] = Rgb(59, 59, 59);
    c[ImGuiCol_FrameBg] = Rgb(56, 56, 56);
    c[ImGuiCol_FrameBgHovered] = Rgb(66, 66, 66);
    c[ImGuiCol_FrameBgActive] = Rgb(72, 72, 72);
    c[ImGuiCol_TitleBg] = Rgb(36, 36, 36);
    c[ImGuiCol_TitleBgActive] = Rgb(30, 30, 34);
    c[ImGuiCol_MenuBarBg] = Rgb(32, 32, 32);
    c[ImGuiCol_ScrollbarBg] = Rgb(40, 40, 40);
    c[ImGuiCol_ScrollbarGrab] = Rgb(102, 102, 102);
    c[ImGuiCol_ScrollbarGrabHovered] = Rgb(122, 122, 122);
    c[ImGuiCol_ScrollbarGrabActive] = Rgb(152, 152, 152);
    c[ImGuiCol_CheckMark] = Rgb(240, 170, 60);
    c[ImGuiCol_SliderGrab] = Rgb(120, 120, 120);
    c[ImGuiCol_SliderGrabActive] = Rgb(240, 170, 60);
    c[ImGuiCol_Button] = Rgb(56, 56, 56);
    c[ImGuiCol_ButtonHovered] = Rgb(70, 70, 70);
    c[ImGuiCol_ButtonActive] = Rgb(90, 90, 90);
    c[ImGuiCol_Header] = Rgb(62, 82, 110);
    c[ImGuiCol_HeaderHovered] = Rgb(58, 66, 78);
    c[ImGuiCol_HeaderActive] = Rgb(72, 98, 132);
    c[ImGuiCol_Separator] = Rgb(61, 61, 61);
    c[ImGuiCol_SeparatorHovered] = Rgb(81, 81, 81);
    c[ImGuiCol_SeparatorActive] = ImVec4(0.85f, 0.48f, 0.12f, 1.0f);
    c[ImGuiCol_ResizeGripHovered] = Rgb(62, 128, 211);
    c[ImGuiCol_ResizeGripActive] = Rgb(128, 171, 211);
    c[ImGuiCol_Tab] = Rgb(30, 30, 34);
    c[ImGuiCol_TabHovered] = Rgb(70, 74, 84);
    c[ImGuiCol_TabSelected] = Rgb(64, 64, 64);
    c[ImGuiCol_TabDimmed] = Rgb(36, 36, 38);
    c[ImGuiCol_TabDimmedSelected] = Rgb(52, 52, 52);
    c[ImGuiCol_DockingPreview] = ImVec4(0.85f, 0.48f, 0.12f, 0.6f);
    c[ImGuiCol_DockingEmptyBg] = Rgb(24, 24, 26);
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
}

void Editor::RenderUi(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, std::uint32_t width, std::uint32_t height)
{
    ImDrawData* data = ImGui::GetDrawData();
    if (!data || data->DisplaySize.x <= 0.0f || data->DisplaySize.y <= 0.0f)
    {
        return;
    }
    // The window shrank after this frame was laid out: its panels would draw
    // past the smaller swapchain image. Skip them this once; the next frame
    // is laid out at the new size.
    if (data->DisplaySize.x * data->FramebufferScale.x > static_cast<float>(width) + 0.5f ||
        data->DisplaySize.y * data->FramebufferScale.y > static_cast<float>(height) + 0.5f)
    {
        return;
    }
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

void Editor::HandleEvent(SDL_Event& event)
{
    ImGui_ImplSDL3_ProcessEvent(&event);
    if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
    {
        RequestQuit();
    }
}

bool Editor::Frame(double dt)
{
    TakeDialogResults();
    if (m_playTest)
    {
        m_playTest->Update();
        if (const std::string why = m_playTest->TakeFailure(); !why.empty())
        {
            SetStatus("The play-test server stopped: " + why, true);
        }
    }
    UpdateDebugger();

    ImGui_ImplSDLGPU3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    ImGuizmo::BeginFrame();

    DrawMenuBar();
    DrawDockSpace();
    DrawOutliner();
    DrawAddPanel();
    DrawInspector();
    DrawProblems();
    DrawLog();
    DrawPlayTestPanel();
    DrawMaterialsPanel();
    DrawDebugPanel();
    DrawViewport();
    DrawMakePrefabPopup();
    HandleShortcuts();

    RebuildScene();
    CheckProblems();
    FlyCamera(static_cast<float>(dt));
    DrawScene();

    ImGui::Render();
    const float density = SDL_GetWindowPixelDensity(m_window);
    m_renderer.SetSceneRect(m_viewMin * density, m_viewMax * density);
    const bool mapView = !InModel() && !InGraph();
    m_renderer.SetFog(m_fog && mapView);
    const bool post = m_postEffects && mapView;
    m_renderer.SetEffects({.bloom = post, .fxaa = post, .ssao = post});
    return m_renderer.Render(ViewProjection(), m_camera.Position());
}

void Editor::DrawDockSpace()
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImGuiID dockspace = ImGui::GetID("EditorDockSpace");
    // The default layout, the first time (or when asked for): the map's
    // entities and the Add panel on the left, the inspector on the right,
    // problems and the log under the viewport.
    if (m_resetLayout || !ImGui::DockBuilderGetNode(dockspace))
    {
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

void Editor::DrawMenuBar()
{
    if (!ImGui::BeginMainMenuBar())
    {
        return;
    }
    if (ImGui::BeginMenu("File"))
    {
        if (ImGui::MenuItem("New map", "Ctrl+N") && ConfirmDiscard())
        {
            NewMap();
        }
        if (ImGui::MenuItem("Open...", "Ctrl+O") && ConfirmDiscard())
        {
            ShowOpenDialog();
        }
        if (ImGui::MenuItem("Open model..."))
        {
            ShowOpenModelDialog();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Inspect a .glb: its colliders and attachment points, kept in a sidecar beside it");
        }
        ImGui::Separator();
        if (ImGui::MenuItem("New script"))
        {
            NewScript();
        }
        if (ImGui::MenuItem("New shared functions"))
        {
            NewFunctionFile();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("A file in data/scripts/functions/, whose functions any script can import");
        }
        if (ImGui::MenuItem("Open script..."))
        {
            ShowOpenScriptDialog();
        }
        const bool onMap = !InGraph() && !InModel() && !IsPrefabDocument() && !m_doc.Path().empty();
        if (ImGui::MenuItem("Edit the map's script", nullptr, false, onMap))
        {
            const std::string name = "maps/" + m_doc.Path().stem().string();
            OpenScript(script::ScriptPath(m_dataDir, name), name);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("data/scripts/maps/<map>.json: runs in every room that plays this map");
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Save", "Ctrl+S"))
        {
            Save();
        }
        if (ImGui::MenuItem("Save as...", "Ctrl+Shift+S"))
        {
            ShowSaveDialog();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Back to the map", nullptr, false, !m_parked.empty()))
        {
            BackToMap();
        }
        if (ImGui::MenuItem("Reload prefabs, models and textures", "Ctrl+R"))
        {
            ReloadAssets();
            ReloadTextures();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Quit"))
        {
            RequestQuit();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit"))
    {
        const std::string undoText = "Undo " + m_doc.UndoLabel(), redoText = "Redo " + m_doc.RedoLabel();
        if (ImGui::MenuItem(undoText.c_str(), "Ctrl+Z", false, m_doc.CanUndo()))
        {
            Undo();
        }
        if (ImGui::MenuItem(redoText.c_str(), "Ctrl+Y", false, m_doc.CanRedo()))
        {
            Redo();
        }
        ImGui::Separator();
        const bool any = InModel() || InGraph() ? !m_selection.empty() : !SelectedIndices().empty();
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, any))
        {
            DuplicateSelection();
        }
        if (ImGui::MenuItem("Delete", "Del", false, any))
        {
            DeleteSelection();
        }
        if (ImGui::MenuItem("Select all", "Ctrl+A"))
        {
            SelectAll();
        }
        if (ImGui::MenuItem("Select none", "Esc"))
        {
            m_selection.clear();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Make prefab from selection...", nullptr, false,
                            any && m_editingPrefab.empty() && !InModel() && !InGraph()))
        {
            m_openMakePrefab = true;
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Play"))
    {
        if (ImGui::MenuItem("Play-test", "F5", false, m_editingPrefab.empty()))
        {
            StartPlayTest();
        }
        if (ImGui::MenuItem("Stop", "Shift+F5", false, m_playTest && m_playTest->ServerRunning()))
        {
            StopPlayTest();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View"))
    {
        if (ImGui::MenuItem("Frame selection", "F", false, !SelectedIndices().empty()))
        {
            FrameSelection();
        }
        if (ImGui::MenuItem("Whole map", "H"))
        {
            FrameMap();
        }
        ImGui::Separator();
        ImGui::MenuItem("Materials", nullptr, &m_showMaterials);
        if (ImGui::MenuItem("Reset layout"))
        {
            m_resetLayout = true;
            m_showMaterials = true;
        }
        ImGui::EndMenu();
    }
    // The document and where it stands, on the right.
    const std::string title = DocumentTitle();
    const float width = ImGui::CalcTextSize(title.c_str()).x;
    ImGui::SameLine(ImGui::GetWindowWidth() - width - ImGui::GetStyle().ItemSpacing.x * 3);
    ImGui::TextDisabled("%s", title.c_str());
    ImGui::EndMainMenuBar();
}

void Editor::HandleShortcuts()
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput)
    {
        return;
    }
    const bool ctrl = io.KeyCtrl, shift = io.KeyShift;
    const auto pressed = [](ImGuiKey key)
    {
        return ImGui::IsKeyPressed(key, false);
    };
    if (ctrl)
    {
        if (pressed(ImGuiKey_S))
        {
            if (shift)
            {
                ShowSaveDialog();
            }
            else
            {
                Save();
            }
        }
        else if (pressed(ImGuiKey_Y) || (shift && pressed(ImGuiKey_Z)))
        {
            Redo();
        }
        else if (pressed(ImGuiKey_Z))
        {
            Undo();
        }
        else if (pressed(ImGuiKey_O))
        {
            if (ConfirmDiscard())
            {
                ShowOpenDialog();
            }
        }
        else if (pressed(ImGuiKey_N))
        {
            if (ConfirmDiscard())
            {
                NewMap();
            }
        }
        else if (pressed(ImGuiKey_D))
        {
            DuplicateSelection();
        }
        else if (pressed(ImGuiKey_A))
        {
            SelectAll();
        }
        else if (pressed(ImGuiKey_R))
        {
            ReloadAssets();
            ReloadTextures();
        }
        return;
    }
    if (pressed(ImGuiKey_F5))
    {
        if (shift)
        {
            StopPlayTest();
        }
        else
        {
            StartPlayTest();
        }
        return;
    }
    // The script debugger: F9 breakpoint, F8 continue (or pause), F10 step over, F11 step.
    if (pressed(ImGuiKey_F9))
    {
        ToggleGraphBreakpoints();
        return;
    }
    if (pressed(ImGuiKey_F8))
    {
        DebugCommand(m_debugger.GetStop() ? "continue" : "pause");
        return;
    }
    if (pressed(ImGuiKey_F10) || pressed(ImGuiKey_F11))
    {
        if (m_debugger.GetStop())
        {
            DebugCommand(pressed(ImGuiKey_F10) ? "step_over" : "step");
        }
        return;
    }
    if (m_cameraDrag == CameraDrag::FLY)
    {
        return; // WASD QE fly the camera
    }
    if (pressed(ImGuiKey_Q))
    {
        m_tool = Tool::SELECT;
    }
    else if (pressed(ImGuiKey_W))
    {
        m_tool = Tool::MOVE;
    }
    else if (pressed(ImGuiKey_E))
    {
        m_tool = Tool::TURN;
    }
    else if (pressed(ImGuiKey_R))
    {
        m_tool = Tool::RESIZE;
    }
    else if (pressed(ImGuiKey_G))
    {
        m_snap = !m_snap;
    }
    else if (pressed(ImGuiKey_F))
    {
        FrameSelection();
    }
    else if (pressed(ImGuiKey_H))
    {
        FrameMap();
    }
    else if (pressed(ImGuiKey_Delete))
    {
        DeleteSelection();
    }
    else if (pressed(ImGuiKey_Escape))
    {
        if (m_placing)
        {
            m_placing.reset();
        }
        else
        {
            m_selection.clear();
        }
    }
}

void Editor::TakeDialogResults()
{
    std::vector<DialogResult> results;
    {
        std::lock_guard lock(m_dialogMutex);
        results.swap(m_dialogResults);
    }
    for (const DialogResult& r : results)
    {
        if (r.save)
        {
            std::filesystem::path file = r.path;
            if (file.extension() != ".json")
            {
                file += ".json";
            }
            if (SaveFile(file) && std::exchange(m_playAfterSave, false))
            {
                StartPlayTest();
            }
        }
        else if (r.model)
        {
            OpenModel(r.path);
        }
        else if (r.script)
        {
            const std::filesystem::path file = r.path;
            std::error_code ec;
            const auto relative = std::filesystem::relative(file, m_dataDir / "scripts", ec);
            std::filesystem::path name = relative;
            OpenScript(file, !ec && !relative.empty() && relative.native()[0] != '.'
                                 ? name.replace_extension().generic_string()
                                 : file.filename().string());
        }
        else
        {
            OpenFile(r.path);
        }
    }
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------

void Editor::NewMap()
{
    m_parked.clear();
    m_modelView.reset();
    m_graphView.reset();
    m_editingPrefab.clear();
    m_doc = edit::MapDocument::Blank();
    m_selection.clear();
    m_placing.reset();
    UseFolders();
    m_sceneRevision = ~0ull;
    RebuildScene();
    FrameMap();
    SetStatus("New map");
}

bool Editor::OpenFile(const std::filesystem::path& file)
{
    std::string error;
    auto doc = edit::MapDocument::Load(file, &error);
    if (!doc)
    {
        TG_ERROR("{}", error);
        SetStatus("Could not open " + file.filename().string(), true);
        return false;
    }
    if (IsScriptJson(doc->GetJson()))
    { // a script: the node-graph editor, over the map
        if (m_doc.GetJson().is_null())
        {
            NewMap(); // opened at start-up: a new map to go back to
        }
        std::error_code ec;
        const auto relative = std::filesystem::relative(std::filesystem::absolute(file), m_dataDir / "scripts", ec);
        std::filesystem::path name = relative;
        OpenScript(file, !ec && !relative.empty() && relative.native()[0] != '.'
                             ? name.replace_extension().generic_string()
                             : file.filename().string());
        return InGraph();
    }
    m_parked.clear();
    m_modelView.reset();
    m_graphView.reset();
    m_editingPrefab.clear();
    m_doc = std::move(*doc);
    m_selection.clear();
    m_placing.reset();
    UseFolders();
    m_sceneRevision = ~0ull;
    RebuildScene();
    FrameMap();
    TG_INFO("opened {}", file.string());
    SetStatus("Opened " + file.filename().string());
    return true;
}

bool Editor::SaveFile(const std::filesystem::path& file)
{
    std::string error;
    if (!m_doc.Save(file, &error))
    {
        TG_ERROR("{}", error);
        SetStatus("Could not save: " + error, true);
        return false;
    }
    UseFolders();
    TG_INFO("saved {}", file.string());
    SetStatus("Saved " + file.filename().string());
    if (!m_editingPrefab.empty())
    {
        m_prefabCache.erase(m_editingPrefab);
    }
    if (InModel())
    {
        m_colliderCache.erase(m_modelView->name);
    }
    if (InGraph())
    { // saved somewhere new: named as the game names it
        std::error_code ec;
        const auto relative = std::filesystem::relative(std::filesystem::absolute(file), m_dataDir / "scripts", ec);
        std::filesystem::path name = relative;
        if (!ec && !relative.empty() && relative.native()[0] != '.')
        {
            m_graphView->name = name.replace_extension().generic_string();
        }
    }
    return true;
}

void Editor::Save()
{
    if (m_doc.Path().empty())
    {
        ShowSaveDialog();
    }
    else
    {
        SaveFile(m_doc.Path());
    }
}

void Editor::ShowOpenDialog()
{
    const std::string where = (m_dataDir / "maps").string();
    SDL_ShowOpenFileDialog(
        [](void* self, const char* const* files, int)
        {
            if (!files || !files[0])
            {
                return; // cancelled, or failed
            }
            auto* editor = static_cast<Editor*>(self);
            std::lock_guard lock(editor->m_dialogMutex);
            editor->m_dialogResults.push_back({false, false, false, files[0]});
        },
        this, m_window, MAP_FILTERS, 2, where.c_str(), false);
}

void Editor::ShowOpenModelDialog()
{
    static const SDL_DialogFileFilter filters[] = {{"glTF models", "glb"}};
    const std::string where = m_modelDir.string();
    SDL_ShowOpenFileDialog(
        [](void* self, const char* const* files, int)
        {
            if (!files || !files[0])
            {
                return;
            }
            auto* editor = static_cast<Editor*>(self);
            std::lock_guard lock(editor->m_dialogMutex);
            editor->m_dialogResults.push_back({false, true, false, files[0]});
        },
        this, m_window, filters, 1, where.c_str(), false);
}

void Editor::ShowOpenScriptDialog()
{
    static const SDL_DialogFileFilter filters[] = {{"Scripts", "json"}};
    const std::string where = (m_dataDir / "scripts").string();
    SDL_ShowOpenFileDialog(
        [](void* self, const char* const* files, int)
        {
            if (!files || !files[0])
            {
                return;
            }
            auto* editor = static_cast<Editor*>(self);
            std::lock_guard lock(editor->m_dialogMutex);
            editor->m_dialogResults.push_back({false, false, true, files[0]});
        },
        this, m_window, filters, 1, where.c_str(), false);
}

void Editor::SelectAll()
{
    if (InGraph())
    {
        return SelectAllGraph();
    }
    if (InModel())
    {
        return SelectAllModel();
    }
    m_selection.clear();
    for (const edit::DocJson& e : m_doc.Entities())
    {
        m_selection.push_back(edit::DescribeEntity(e).id);
    }
}

void Editor::ShowSaveDialog()
{
    // A new map is offered a file named after it: "Twin Bases" saves as twin_bases.json.
    std::string file;
    const edit::DocJson& doc = m_doc.GetJson();
    if (!InGraph() && !InModel() && doc.contains("header") && doc["header"].is_object() &&
        doc["header"].contains("name") && doc["header"]["name"].is_string())
    {
        for (const char c : doc["header"]["name"].get<std::string>())
        {
            if (std::isalnum(static_cast<unsigned char>(c)))
            {
                file += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            else if (!file.empty() && file.back() != '_')
            {
                file += '_';
            }
        }
        while (!file.empty() && file.back() == '_')
        {
            file.pop_back();
        }
        if (!file.empty())
        {
            file += ".json";
        }
    }
    const std::string where = !m_doc.Path().empty() ? m_doc.Path().string()
                              : InFunctionFile()    ? (m_dataDir / "scripts" / "functions").string() + "/"
                              : InGraph()           ? (m_dataDir / "scripts").string() + "/"
                                                    : (m_dataDir / "maps").string() + "/" + file;
    SDL_ShowSaveFileDialog(
        [](void* self, const char* const* files, int)
        {
            if (!files || !files[0])
            {
                return;
            }
            auto* editor = static_cast<Editor*>(self);
            std::lock_guard lock(editor->m_dialogMutex);
            editor->m_dialogResults.push_back({true, false, false, files[0]});
        },
        this, m_window, MAP_FILTERS, 2, where.c_str());
}

bool Editor::ConfirmDiscard()
{
    if (!m_doc.Dirty())
    {
        return true;
    }
    const std::string name = InGraph()                  ? "script " + m_graphView->name
                             : InModel()                ? "the setup of model " + m_modelView->name
                             : !m_editingPrefab.empty() ? "prefab " + m_editingPrefab
                             : m_doc.Path().empty()     ? std::string("the new map")
                                                        : m_doc.Path().filename().string();
    const std::string message = "Save the changes to " + name + "?";
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Save"},
        {0, 2, "Don't save"},
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"},
    };
    const SDL_MessageBoxData box{
        SDL_MESSAGEBOX_WARNING, m_window, "Unsaved changes", message.c_str(), 3, buttons, nullptr};
    int choice = 0;
    if (!SDL_ShowMessageBox(&box, &choice))
    {
        return false;
    }
    if (choice == 2)
    {
        return true;
    }
    if (choice != 1)
    {
        return false;
    }
    if (m_doc.Path().empty())
    {
        ShowSaveDialog(); // then do it again once saved
        return false;
    }
    return SaveFile(m_doc.Path());
}

void Editor::RequestQuit()
{
    if (!ConfirmDiscardMaterials())
    {
        return;
    }
    // Each prefab being edited, then the maps under it.
    while (true)
    {
        if (!ConfirmDiscard())
        {
            return;
        }
        if (m_parked.empty())
        {
            break;
        }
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

void Editor::UseFolders()
{
    if (!m_parked.empty())
    {
        return; // a prefab being edited uses its map's folders
    }
    // A map in a "maps" folder takes prefabs and models from beside it (as the
    // game does); anything else (a new map, a prefab) from the data folder.
    std::filesystem::path prefabs = m_dataDir / "prefabs";
    std::filesystem::path models = m_dataDir / "models";
    const std::filesystem::path& file = m_doc.Path();
    if (!file.empty() && file.parent_path().filename() == "maps")
    {
        std::error_code ec;
        if (std::filesystem::is_directory(sim::PrefabDirForMap(file), ec))
        {
            prefabs = sim::PrefabDirForMap(file);
        }
        if (std::filesystem::is_directory(sim::ModelDirForMap(file), ec))
        {
            models = sim::ModelDirForMap(file);
        }
    }
    if (prefabs != m_prefabDir || models != m_modelDir)
    {
        m_prefabDir = prefabs;
        m_modelDir = models;
        ReloadAssets();
    }
}

void Editor::ScanAssets()
{
    m_prefabNames = ListNames(m_prefabDir, ".json");
    m_modelNames = ListNames(m_modelDir, ".glb");
}

void Editor::ReloadAssets()
{
    m_prefabCache.clear();
    m_colliderCache.clear();
    m_models.clear();
    m_ghost.reset();
    m_sceneRevision = ~0ull;
    ScanAssets();
}

bool Editor::IsPrefabDocument() const
{
    if (InModel() || InGraph())
    {
        return false;
    }
    const edit::DocJson& j = m_doc.GetJson();
    return !m_editingPrefab.empty() || (j.contains("name") && !j.contains("header") && !j.contains("size"));
}

std::string Editor::DocumentTitle() const
{
    std::string title = InGraph()                  ? "Script " + m_graphView->name
                        : InModel()                ? "Model " + m_modelView->name
                        : !m_editingPrefab.empty() ? "Prefab " + m_editingPrefab
                        : m_doc.Path().empty()     ? std::string("New map")
                                                   : m_doc.Path().filename().string();
    if (m_doc.Dirty())
    {
        title += " *";
    }
    return title;
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

bool Editor::ApplyEdits(const std::string& label, const edit::Edits& edits, const std::string& error,
                        std::uint64_t token)
{
    if (!edits)
    {
        SetStatus(error, true);
        return false;
    }
    if (edits->empty())
    {
        return true;
    }
    // False here means the edits change nothing (they were checked already).
    if (m_doc.Apply(label, *edits, token) && token == 0)
    {
        SetStatus(Capitalised(label));
    }
    return true;
}

void Editor::StartPlayTest()
{
    if (!m_editingPrefab.empty() || IsPrefabDocument() || InModel() || InGraph())
    {
        SetStatus("Play-test plays a map: go back to the map first", true);
        return;
    }
    if (m_doc.Path().empty())
    {
        SetStatus("Save the map first: it plays once it is saved");
        m_playAfterSave = true;
        ShowSaveDialog();
        return;
    }
    // The server would refuse a map mapc refuses: say so here.
    RebuildScene();
    m_checkedRevision = ~0ull;
    if (m_sceneError.empty() && m_scene.Valid())
    {
        m_problems = edit::CheckDocument(m_doc, m_scene, "", m_modelDir, false);
    }
    m_checkedRevision = m_doc.Revision();
    if (!m_sceneError.empty() || std::any_of(m_problems.begin(), m_problems.end(),
                                             [](const edit::Problem& p)
                                             {
                                                 return p.error;
                                             }))
    {
        SetStatus("The map has errors (see Problems): fix them, then play", true);
        ImGui::SetWindowFocus("Problems###Problems");
        return;
    }
    if (!SaveFile(m_doc.Path())) // the save is what reloads a running play-test
    {
        return;
    }
    std::string error;
    switch (m_playTest->Play(m_doc.Path(), m_playSettings, &error))
    {
    case PlayTest::Started::SERVER:
        SetStatus("Play-test: starting the server, then the client");
        break;
    case PlayTest::Started::RELOADING:
        SetStatus("Play-test: saved; the room reloads");
        break;
    case PlayTest::Started::FAILED:
        SetStatus("Play-test: " + error, true);
        break;
    }
}

void Editor::StopPlayTest()
{
    if (m_playTest && m_playTest->ServerRunning())
    {
        m_playTest->Stop();
        SetStatus("Play-test stopped");
    }
}

void Editor::Undo()
{
    if (m_handleDrag)
    {
        return;
    }
    const std::string label = m_doc.UndoLabel();
    const edit::DocJson before = InGraph() ? m_doc.GetJson() : edit::DocJson();
    if (m_doc.Undo())
    {
        SetStatus("Undid " + label);
        if (InGraph())
        {
            ShowGraphChange(before);
        }
    }
}

void Editor::Redo()
{
    if (m_handleDrag)
    {
        return;
    }
    const std::string label = m_doc.RedoLabel();
    const edit::DocJson before = InGraph() ? m_doc.GetJson() : edit::DocJson();
    if (m_doc.Redo())
    {
        SetStatus("Redid " + label);
        if (InGraph())
        {
            ShowGraphChange(before);
        }
    }
}

void Editor::DeleteSelection()
{
    if (InModel())
    {
        return DeleteModelSelection();
    }
    if (InGraph())
    {
        return DeleteGraphSelection();
    }
    const auto indices = SelectedIndices();
    if (indices.empty())
    {
        return;
    }
    std::string error;
    if (ApplyEdits(indices.size() == 1 ? "delete an entity" : std::format("delete {} entities", indices.size()),
                   edit::DeleteEntities(m_doc, indices, &error), error))
    {
        m_selection.clear();
    }
}

void Editor::DuplicateSelection()
{
    if (InModel())
    {
        return DuplicateModelSelection();
    }
    if (InGraph())
    {
        return DuplicateGraphSelection();
    }
    const auto indices = SelectedIndices();
    if (indices.empty())
    {
        return;
    }
    std::string error;
    std::vector<std::string> ids;
    const float step = std::max(m_grid, 1.0f);
    if (ApplyEdits(indices.size() == 1 ? "duplicate an entity" : std::format("duplicate {} entities", indices.size()),
                   edit::DuplicateEntities(m_doc, indices, {step, 0.0f, step}, &ids, &error), error))
    {
        m_selection = ids;
    }
}

void Editor::Place(const Placeable& what, const glm::vec3& position)
{
    if (InModel())
    {
        return PlaceInModel(what, position);
    }
    std::optional<edit::DocJson> entity;
    if (what.kind == "entity")
    {
        entity = edit::NewEntity(m_doc, what.name, position);
    }
    else if (what.kind == "prefab")
    {
        entity = edit::NewPrefabEntity(m_doc, what.name, position);
    }
    else if (what.kind == "model")
    {
        entity = edit::NewModelEntity(m_doc, what.name, position);
    }
    if (!entity)
    {
        return;
    }
    const std::string id = (*entity)["id"].get<std::string>();
    if (ApplyEdits("place " + what.name, edit::AddEntities({*entity}), ""))
    {
        m_selection = {id};
    }
}

void Editor::MakePrefab(const std::string& name)
{
    const auto indices = SelectedIndices();
    if (indices.empty())
    {
        return;
    }
    // The pivot: the middle of the selection, on the lowest base, on the grid.
    glm::vec3 pivot{0.0f};
    float lowest = 1e30f;
    for (const std::size_t i : indices)
    {
        const edit::Placement p = edit::PlacementOf(m_doc, i);
        pivot += p.position;
        lowest = std::min(lowest, p.position.y);
    }
    pivot /= static_cast<float>(indices.size());
    pivot = {std::round(pivot.x / m_grid) * m_grid, lowest, std::round(pivot.z / m_grid) * m_grid};

    std::string error;
    auto made = edit::MakePrefab(m_doc, indices, name, pivot, &error);
    if (!made)
    {
        SetStatus(error, true);
        return;
    }
    const std::filesystem::path file = sim::PrefabFile(m_prefabDir, name);
    std::error_code ec;
    if (std::filesystem::exists(file, ec))
    {
        SetStatus("There is already a prefab called " + name, true);
        return;
    }
    std::filesystem::create_directories(file.parent_path(), ec);
    {
        std::ofstream out(file, std::ios::binary);
        out << made->prefab.dump(2) << "\n";
        if (!out)
        {
            SetStatus("Could not write " + file.string(), true);
            return;
        }
    }
    TG_INFO("wrote prefab {}", file.string());
    m_prefabCache.erase(name);
    ScanAssets();
    if (ApplyEdits("make prefab " + name, made->edits, ""))
    {
        m_selection = {made->instanceId};
    }
    SetStatus("Made prefab " + name + " (undo puts the entities back; the file stays)");
}

void Editor::EditPrefab(const std::string& name)
{
    if (!sim::IsValidPrefabName(name))
    {
        SetStatus("'" + name + "' is not a prefab", true);
        return;
    }
    std::string error;
    auto doc = edit::MapDocument::Load(sim::PrefabFile(m_prefabDir, name), &error);
    if (!doc)
    {
        SetStatus("Could not open the prefab: " + error, true);
        return;
    }
    m_handleDrag.reset();
    m_placing.reset();
    m_parked.push_back({std::move(m_doc), m_selection, m_camera, m_editingPrefab});
    m_doc = std::move(*doc);
    m_editingPrefab = name;
    m_selection.clear();
    m_sceneRevision = ~0ull;
    RebuildScene();
    glm::vec3 lo{1e30f}, hi{-1e30f};
    for (std::size_t i = 0; i < m_doc.EntityCount(); ++i)
    {
        if (const auto b = m_scene.GetBounds(i))
        {
            lo = glm::min(lo, b->min);
            hi = glm::max(hi, b->max);
        }
    }
    if (lo.x <= hi.x)
    {
        m_camera.Frame(lo, hi);
    }
    SetStatus("Editing prefab " + name + ". Save it, then go back: every instance shows the change.");
}

void Editor::BackToMap()
{
    if (m_parked.empty() || !ConfirmDiscard())
    {
        return;
    }
    m_prefabCache.erase(m_editingPrefab);
    if (InModel())
    { // the map sees the model's new setup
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
    SetStatus("Back to " + DocumentTitle());
}

void Editor::SetStatus(std::string text, bool bad)
{
    if (bad && !text.empty())
    {
        TG_WARN("{}", text);
    }
    m_status = std::move(text);
    m_statusBad = bad;
}

// ---------------------------------------------------------------------------
// The selection
// ---------------------------------------------------------------------------

void Editor::SelectOnly(std::optional<std::size_t> index)
{
    m_selection.clear();
    if (index && *index < m_doc.EntityCount())
    {
        m_selection.push_back(edit::DescribeEntity(m_doc.Entities()[*index]).id);
    }
}

void Editor::ToggleSelected(std::size_t index)
{
    if (index >= m_doc.EntityCount())
    {
        return;
    }
    const std::string id = edit::DescribeEntity(m_doc.Entities()[index]).id;
    const auto it = std::find(m_selection.begin(), m_selection.end(), id);
    if (it != m_selection.end())
    {
        m_selection.erase(it);
    }
    else
    {
        m_selection.push_back(id);
    }
}

void Editor::SelectRange(std::size_t index)
{
    const auto from = PrimaryIndex();
    if (!from || index >= m_doc.EntityCount())
    {
        SelectOnly(index);
        return;
    }
    const std::size_t lo = std::min(*from, index), hi = std::max(*from, index);
    for (std::size_t i = lo; i <= hi; ++i)
    {
        const std::string id = edit::DescribeEntity(m_doc.Entities()[i]).id;
        if (!IsSelected(id))
        {
            m_selection.push_back(id);
        }
    }
    // The one clicked becomes the one the inspector shows.
    const std::string clicked = edit::DescribeEntity(m_doc.Entities()[index]).id;
    std::erase(m_selection, clicked);
    m_selection.push_back(clicked);
}

void Editor::ClickSelect(std::optional<std::size_t> index, bool ctrl, bool shift)
{
    if (index && shift)
    {
        SelectRange(*index);
    }
    else if (index && ctrl)
    {
        ToggleSelected(*index);
    }
    else if (!ctrl && !shift)
    {
        SelectOnly(index);
    }
}

bool Editor::IsSelected(const std::string& id) const
{
    return !id.empty() && std::find(m_selection.begin(), m_selection.end(), id) != m_selection.end();
}

std::vector<std::size_t> Editor::SelectedIndices() const
{
    std::vector<std::size_t> out;
    for (const std::string& id : m_selection)
    {
        if (const auto i = m_doc.FindEntity(id))
        {
            out.push_back(*i);
        }
    }
    return out;
}

std::optional<std::size_t> Editor::PrimaryIndex() const
{
    for (auto it = m_selection.rbegin(); it != m_selection.rend(); ++it)
    {
        if (const auto i = m_doc.FindEntity(*it))
        {
            return i;
        }
    }
    return std::nullopt;
}

void Editor::FrameSelection()
{
    if (InGraph())
    {
        return FrameGraph(true);
    }
    if (InModel())
    {
        if (const auto m = ModelHandleMatrix())
        {
            const glm::vec3 at(m->operator[](3));
            m_camera.Frame(at - glm::vec3(1.0f), at + glm::vec3(1.0f));
        }
        return;
    }
    const auto indices = SelectedIndices();
    if (indices.empty())
    {
        return;
    }
    glm::vec3 lo{1e30f}, hi{-1e30f};
    for (const std::size_t i : indices)
    {
        if (const auto b = m_scene.GetBounds(i))
        {
            lo = glm::min(lo, b->min);
            hi = glm::max(hi, b->max);
        }
        else
        {
            const glm::vec3 p = edit::PlacementOf(m_doc, i).position;
            lo = glm::min(lo, p - glm::vec3(2.0f));
            hi = glm::max(hi, p + glm::vec3(2.0f));
        }
    }
    m_camera.Frame(lo, hi);
}

void Editor::FrameMap()
{
    if (InModel())
    {
        return FrameModel();
    }
    if (InGraph())
    {
        return FrameGraph(false);
    }
    const glm::vec2 size = m_scene.Valid() && !IsPrefabDocument() ? m_scene.GetMap().size : glm::vec2(60.0f);
    m_camera.yaw = 0.6f;
    m_camera.pitch = 0.75f;
    m_camera.Frame({-size.x * 0.5f, 0.0f, -size.y * 0.5f}, {size.x * 0.5f, 8.0f, size.y * 0.5f});
    m_camera.distance *= 0.8f;
}

// ---------------------------------------------------------------------------
// The scene
// ---------------------------------------------------------------------------

edit::Scene Editor::BuildScene(const edit::DocJson& json, std::string* error)
{
    const sim::PrefabSource folder = sim::PrefabFolder(m_prefabDir);
    const sim::PrefabSource prefabs = [&](const std::string& name, std::string* why) -> std::optional<Json>
    {
        // Files are read again only when they change on disk.
        const auto time = sim::IsValidPrefabName(name) ? Modified(sim::PrefabFile(m_prefabDir, name))
                                                       : std::filesystem::file_time_type{};
        if (const auto it = m_prefabCache.find(name); it != m_prefabCache.end() && it->second.time == time)
        {
            return it->second.json;
        }
        auto loaded = folder(name, why);
        if (loaded)
        {
            m_prefabCache[name] = {time, *loaded};
        }
        return loaded;
    };
    const sim::ModelSource modelFolder = sim::ModelFolder(m_modelDir);
    const sim::ModelSource models = [&](const std::string& name,
                                        std::string* why) -> std::optional<std::vector<sim::PlacedShape>>
    {
        const bool valid = sim::IsValidPrefabName(name);
        const auto time = valid ? Modified(sim::ModelFile(m_modelDir, name)) : std::filesystem::file_time_type{};
        const auto setupTime =
            valid ? Modified(sim::ModelSetupFile(sim::ModelFile(m_modelDir, name))) : std::filesystem::file_time_type{};
        if (const auto it = m_colliderCache.find(name);
            it != m_colliderCache.end() && it->second.time == time && it->second.setupTime == setupTime)
        {
            return it->second.shapes;
        }
        auto shapes = modelFolder(name, why);
        if (shapes)
        {
            m_colliderCache[name] = {time, setupTime, *shapes};
        }
        return shapes;
    };
    edit::Scene scene;
    scene.Build(json, prefabs, models, error);
    return scene;
}

void Editor::RebuildScene()
{
    if (m_sceneRevision == m_doc.Revision())
    {
        return;
    }
    m_sceneRevision = m_doc.Revision();
    if (InModel())
    {
        return RefreshModelSetup();
    }
    if (InGraph())
    {
        return RefreshGraph();
    }
    std::string error;
    edit::Scene scene = BuildScene(m_doc.GetJson(), &error);
    if (scene.Valid())
    {
        m_scene = std::move(scene);
        if (!m_sceneError.empty())
        {
            TG_INFO("the map loads again");
        }
        m_sceneError.clear();
        m_checkedRevision = ~0ull; // checked once the handles are let go
    }
    else
    {
        // Keep showing the last version that loaded, and say why this one doesn't.
        if (error != m_sceneError)
        {
            TG_WARN("the map does not load: {}", error);
        }
        m_sceneError = error;
        m_problems = edit::CheckDocument(m_doc, scene, error, m_modelDir, IsPrefabDocument());
        m_checkedRevision = m_doc.Revision();
    }
    m_hover.reset();
}

void Editor::CheckProblems()
{
    if (InGraph())
    {
        return RefreshGraph();
    }
    if (InModel())
    {
        if (m_checkedRevision != m_doc.Revision() && !m_handleDrag)
        {
            m_checkedRevision = m_doc.Revision();
            CheckModel();
        }
        return;
    }
    if (m_checkedRevision == m_doc.Revision() || m_handleDrag || ImGui::IsAnyItemActive() || !m_sceneError.empty() ||
        !m_scene.Valid())
    {
        return;
    }
    m_checkedRevision = m_doc.Revision();
    m_problems = edit::CheckDocument(m_doc, m_scene, "", m_modelDir, IsPrefabDocument());
}

} // namespace tg::editor
