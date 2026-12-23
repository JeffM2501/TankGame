#include "editor/Editor.h"

#include "core/Log.h"
#include "core/Paths.h"
#include "core/Version.h"

#include <SDL3/SDL.h>

#include <glm/ext/matrix_transform.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <system_error>

namespace tg::editor {

namespace {

constexpr float kClickSlop = 4.0f; // pixels the mouse may move and still be a click

const SDL_DialogFileFilter kMapFilters[] = {{"Maps and prefabs", "json"}, {"All files", "*"}};

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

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

// A shape grown a little all round, to draw a highlight over it.
sim::CollisionShape grown(sim::CollisionShape s, float by)
{
    s.half += glm::vec3(by);
    s.base.y -= by;
    return s;
}

} // namespace

Editor::Editor() = default;

Editor::~Editor()
{
    m_ui.shutdown();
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
    if (!m_ui.init(m_renderer, m_dataDir, error))
        return false;
    m_shapes.create(m_renderer);
    m_ground = m_renderer.createMesh(render::makeGroundPlane(0.5f));

    if (options.file.empty() || !openFile(options.file))
        newMap();
    return true;
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------

void Editor::newMap()
{
    m_doc = edit::MapDocument::blank();
    m_selected.clear();
    useFolders();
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
    m_doc = std::move(*doc);
    m_selected.clear();
    useFolders();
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
    return true;
}

void Editor::save()
{
    m_ui.blur(); // a field being typed in goes in first
    runActions();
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
            editor->m_dialogResults.push_back({false, files[0]});
        },
        this, m_window, kMapFilters, 2, where.c_str(), false);
}

void Editor::showSaveDialog()
{
    const std::string where = m_doc.path().empty() ? (m_dataDir / "maps").string() + "/" : m_doc.path().string();
    SDL_ShowSaveFileDialog(
        [](void* self, const char* const* files, int) {
            if (!files || !files[0])
                return;
            auto* editor = static_cast<Editor*>(self);
            std::lock_guard lock(editor->m_dialogMutex);
            editor->m_dialogResults.push_back({true, files[0]});
        },
        this, m_window, kMapFilters, 2, where.c_str());
}

bool Editor::confirmDiscard()
{
    m_ui.blur();
    runActions();
    if (!m_doc.dirty())
        return true;
    const std::string name = m_doc.path().empty() ? std::string("the new map") : m_doc.path().filename().string();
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

void Editor::useFolders()
{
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
        m_prefabCache.clear();
        m_colliderCache.clear();
        m_models.clear();
        m_sceneRevision = ~0ull;
        scanAssets();
    }
}

void Editor::scanAssets()
{
    m_ui.setAssets(listNames(m_prefabDir, ".json"), listNames(m_modelDir, ".glb"));
}

// ---------------------------------------------------------------------------
// Editing
// ---------------------------------------------------------------------------

void Editor::runActions()
{
    for (UiAction& a : m_ui.takeActions()) {
        switch (a.kind) {
        case UiAction::Kind::Menu:
            if (a.text == "new") {
                if (confirmDiscard())
                    newMap();
            } else if (a.text == "open") {
                if (confirmDiscard())
                    showOpenDialog();
            } else if (a.text == "save") {
                save();
            } else if (a.text == "saveas") {
                showSaveDialog();
            } else if (a.text == "undo") {
                undo();
            } else if (a.text == "redo") {
                redo();
            } else if (a.text == "frame") {
                frameSelection();
            } else if (a.text == "home") {
                frameMap();
            }
            break;
        case UiAction::Kind::Select:
            if (a.index >= 0)
                select(static_cast<std::size_t>(a.index));
            break;
        case UiAction::Kind::Edit:
            commitField(a.field, a.text);
            break;
        }
    }
}

void Editor::commitField(edit::Field field, const std::string& text)
{
    const auto index = selectedIndex();
    if (!index)
        return;
    std::string error;
    const auto edits = edit::fieldEdits(m_doc, *index, field, text, &error);
    if (!edits) {
        setStatus(error, true);
        m_panelRevision = ~0ull; // put the field back as it was
        return;
    }
    if (edits->empty())
        return;
    const edit::EntityInfo info = edit::describeEntity(m_doc.entities()[*index]);
    const std::string label = "change " + edit::fieldLabel(field) + (info.name.empty() ? "" : " of " + info.name);
    if (m_doc.apply(label, *edits))
        setStatus("Changed " + edit::fieldLabel(field));
}

void Editor::undo()
{
    m_ui.blur();
    runActions();
    const std::string label = m_doc.undoLabel();
    if (m_doc.undo())
        setStatus("Undid " + label);
}

void Editor::redo()
{
    m_ui.blur();
    runActions();
    const std::string label = m_doc.redoLabel();
    if (m_doc.redo())
        setStatus("Redid " + label);
}

void Editor::select(std::optional<std::size_t> index)
{
    if (!index || *index >= m_doc.entityCount()) {
        m_selected.clear();
        return;
    }
    m_selected = edit::describeEntity(m_doc.entities()[*index]).id;
}

std::optional<std::size_t> Editor::selectedIndex() const
{
    if (m_selected.empty())
        return std::nullopt;
    return m_doc.findEntity(m_selected);
}

void Editor::frameSelection()
{
    const auto index = selectedIndex();
    if (!index)
        return;
    if (const auto b = m_scene.bounds(*index)) {
        m_camera.frame(b->min, b->max);
    } else {
        const edit::EntityInfo info = edit::describeEntity(m_doc.entities()[*index]);
        const glm::vec3 p(static_cast<float>(info.x), static_cast<float>(info.y), static_cast<float>(info.z));
        m_camera.frame(p - glm::vec3(2.0f), p + glm::vec3(2.0f));
    }
}

void Editor::frameMap()
{
    const glm::vec2 size = m_scene.valid() ? m_scene.map().size : glm::vec2(200.0f);
    m_camera.yaw = 0.6f;
    m_camera.pitch = 0.75f;
    m_camera.frame({-size.x * 0.5f, 0.0f, -size.y * 0.5f}, {size.x * 0.5f, 8.0f, size.y * 0.5f});
    m_camera.distance *= 0.8f;
}

// ---------------------------------------------------------------------------
// Panels
// ---------------------------------------------------------------------------

void Editor::rebuildScene()
{
    if (m_sceneRevision == m_doc.revision())
        return;
    m_sceneRevision = m_doc.revision();

    const sim::PrefabSource folder = sim::prefabFolder(m_prefabDir);
    const sim::PrefabSource prefabs = [&](const std::string& name, std::string* error) -> std::optional<Json> {
        // Files are read again only when they change on disk.
        const auto time = sim::isValidPrefabName(name) ? modified(sim::prefabFile(m_prefabDir, name))
                                                       : std::filesystem::file_time_type{};
        if (const auto it = m_prefabCache.find(name); it != m_prefabCache.end() && it->second.time == time)
            return it->second.json;
        auto json = folder(name, error);
        if (json)
            m_prefabCache[name] = {time, *json};
        return json;
    };
    const sim::ModelSource modelFolder = sim::modelFolder(m_modelDir);
    const sim::ModelSource models = [&](const std::string& name, std::string* error)
        -> std::optional<std::vector<sim::PlacedShape>> {
        const auto time = sim::isValidPrefabName(name) ? modified(sim::modelFile(m_modelDir, name))
                                                       : std::filesystem::file_time_type{};
        if (const auto it = m_colliderCache.find(name); it != m_colliderCache.end() && it->second.time == time)
            return it->second.shapes;
        auto shapes = modelFolder(name, error);
        if (shapes)
            m_colliderCache[name] = {time, *shapes};
        return shapes;
    };

    edit::Scene scene;
    std::string error;
    if (scene.build(m_doc.json(), prefabs, models, &error)) {
        m_scene = std::move(scene);
        if (!m_sceneError.empty())
            TG_INFO("the map loads again");
        m_sceneError.clear();
    } else if (error != m_sceneError) {
        // Keep showing the last version that loaded.
        TG_WARN("the map does not load: {}", error);
        m_sceneError = error;
    }
    m_hover.reset();
}

void Editor::setStatus(std::string text, bool bad)
{
    m_status = std::move(text);
    m_statusBad = bad;
}

void Editor::refreshPanels()
{
    std::string title = m_doc.path().empty() ? std::string("New map") : m_doc.path().filename().string();
    if (m_doc.dirty())
        title += " *";
    m_ui.setTitle(title);
    const std::string windowTitle = std::string(kGameName) + " Editor - " + title;
    if (windowTitle != m_title) {
        m_title = windowTitle;
        SDL_SetWindowTitle(m_window, m_title.c_str());
    }
    m_ui.setUndo(m_doc.canUndo(), m_doc.undoLabel(), m_doc.canRedo(), m_doc.redoLabel());
    if (!m_sceneError.empty())
        m_ui.setStatus("Not loading: " + m_sceneError, true);
    else
        m_ui.setStatus(m_status, m_statusBad);

    if (m_log) {
        std::uint64_t serial = 0;
        if (m_log->serial() != m_logSerial) {
            const auto lines = m_log->lines(&serial);
            m_ui.setLog(lines);
            m_logSerial = serial;
        }
    }

    if (m_selected.size() > 0 && !selectedIndex())
        m_selected.clear(); // undone away
    const std::string& filter = m_ui.filter();
    if (m_panelRevision == m_doc.revision() && m_panelSelected == m_selected && m_panelFilter == filter)
        return;
    m_panelRevision = m_doc.revision();
    m_panelSelected = m_selected;
    m_panelFilter = filter;

    constexpr std::size_t kMaxRows = 2000;
    const std::string needle = lower(filter);
    std::vector<OutlinerRow> rows;
    const edit::DocJson& entities = m_doc.entities();
    for (std::size_t i = 0; i < entities.size() && rows.size() < kMaxRows; ++i) {
        edit::EntityInfo info = edit::describeEntity(entities[i]);
        const std::string name = info.name.empty() ? "(unnamed)" : info.name;
        if (!needle.empty() && lower(name + " " + info.summary).find(needle) == std::string::npos)
            continue;
        rows.push_back({static_cast<int>(i), name, info.summary, !m_selected.empty() && info.id == m_selected});
    }
    m_ui.setRows(std::move(rows), entities.size());

    InspectorState inspector;
    if (const auto index = selectedIndex()) {
        const edit::EntityInfo info = edit::describeEntity(entities[*index]);
        inspector.visible = true;
        inspector.id = info.id;
        inspector.summary = info.summary;
        inspector.name = info.name;
        inspector.x = edit::fieldText(info, edit::Field::X);
        inspector.y = edit::fieldText(info, edit::Field::Y);
        inspector.z = edit::fieldText(info, edit::Field::Z);
        inspector.yaw = edit::fieldText(info, edit::Field::Yaw);
        inspector.components = info.components;
    }
    m_ui.setInspector(inspector);
}

// ---------------------------------------------------------------------------
// Events and the view
// ---------------------------------------------------------------------------

void Editor::handleEvent(SDL_Event& event)
{
    if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
        if (confirmDiscard())
            m_quit = true;
        return;
    }
    if (event.type == SDL_EVENT_MOUSE_MOTION) {
        m_mouse = {event.motion.x, event.motion.y};
    }

    // Shortcuts that work while typing too.
    if (event.type == SDL_EVENT_KEY_DOWN && (event.key.mod & SDL_KMOD_CTRL) && event.key.key == SDLK_S) {
        if (event.key.mod & SDL_KMOD_SHIFT)
            showSaveDialog();
        else
            save();
        return;
    }

    // A drag that started in the view keeps going over the panels.
    const bool dragging = m_dragButton != 0 &&
                          (event.type == SDL_EVENT_MOUSE_MOTION || event.type == SDL_EVENT_MOUSE_BUTTON_UP);
    if (dragging) {
        m_ui.handleEvent(event);
        handleViewEvent(event);
        return;
    }
    if (m_ui.handleEvent(event)) {
        if (event.type == SDL_EVENT_MOUSE_MOTION)
            m_hover.reset();
        return;
    }
    handleViewEvent(event);
}

glm::vec2 Editor::viewportPixels() const
{
    const glm::ivec2 px = m_renderer.pixelSize();
    return {static_cast<float>(px.x), static_cast<float>(px.y)};
}

glm::vec2 Editor::toPixels(float x, float y) const
{
    return glm::vec2(x, y) * SDL_GetWindowPixelDensity(m_window);
}

std::optional<std::size_t> Editor::pickAt(glm::vec2 pixel) const
{
    const edit::Ray ray = m_camera.ray(pixel, viewportPixels());
    if (const auto hit = m_scene.pick(ray.origin, ray.dir))
        return hit->source;
    return std::nullopt;
}

void Editor::handleViewEvent(const SDL_Event& event)
{
    switch (event.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (m_dragButton == 0) {
            m_dragButton = event.button.button;
            m_dragStart = {event.button.x, event.button.y};
            m_dragMoved = 0.0f;
            m_dragOrbit = event.button.button == SDL_BUTTON_RIGHT ||
                          (event.button.button == SDL_BUTTON_LEFT && (SDL_GetModState() & SDL_KMOD_ALT));
            m_ui.blur();
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event.button.button == m_dragButton) {
            if (m_dragButton == SDL_BUTTON_LEFT && !m_dragOrbit && m_dragMoved < kClickSlop)
                select(pickAt(toPixels(event.button.x, event.button.y)));
            m_dragButton = 0;
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (m_dragButton != 0) {
            const glm::vec2 delta{event.motion.xrel, event.motion.yrel};
            m_dragMoved += std::abs(delta.x) + std::abs(delta.y);
            if (m_dragOrbit) {
                m_camera.orbit(delta);
            } else if (m_dragButton == SDL_BUTTON_MIDDLE) {
                int w = 0, h = 0;
                SDL_GetWindowSize(m_window, &w, &h);
                m_camera.pan(delta, static_cast<float>(h));
            }
        } else {
            m_hover = pickAt(toPixels(event.motion.x, event.motion.y));
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        m_camera.zoom(event.wheel.y);
        break;
    case SDL_EVENT_KEY_DOWN: {
        const bool ctrl = (event.key.mod & SDL_KMOD_CTRL) != 0;
        const bool shift = (event.key.mod & SDL_KMOD_SHIFT) != 0;
        if (ctrl && (event.key.key == SDLK_Y || (event.key.key == SDLK_Z && shift)))
            redo();
        else if (ctrl && event.key.key == SDLK_Z)
            undo();
        else if (ctrl && event.key.key == SDLK_O) {
            if (confirmDiscard())
                showOpenDialog();
        } else if (ctrl && event.key.key == SDLK_N) {
            if (confirmDiscard())
                newMap();
        } else if (!ctrl && m_dragButton != SDL_BUTTON_RIGHT) {
            if (event.key.key == SDLK_F)
                frameSelection();
            else if (event.key.key == SDLK_H)
                frameMap();
            else if (event.key.key == SDLK_ESCAPE)
                m_selected.clear();
            else if (event.key.key == SDLK_F5) {
                m_prefabCache.clear();
                m_colliderCache.clear();
                m_models.clear();
                m_sceneRevision = ~0ull;
                scanAssets();
                setStatus("Reloaded prefabs and models");
            }
        }
        break;
    }
    default:
        break;
    }
}

void Editor::flyCamera(float dt)
{
    if (m_dragButton != SDL_BUTTON_RIGHT || m_ui.typing())
        return;
    const bool* keys = SDL_GetKeyboardState(nullptr);
    glm::vec3 move{0.0f};
    if (keys[SDL_SCANCODE_W])
        move.z += 1.0f;
    if (keys[SDL_SCANCODE_S])
        move.z -= 1.0f;
    if (keys[SDL_SCANCODE_D])
        move.x += 1.0f;
    if (keys[SDL_SCANCODE_A])
        move.x -= 1.0f;
    if (keys[SDL_SCANCODE_E])
        move.y += 1.0f;
    if (keys[SDL_SCANCODE_Q])
        move.y -= 1.0f;
    if (move == glm::vec3(0.0f))
        return;
    float speed = std::max(10.0f, m_camera.distance * 0.8f);
    if (keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT])
        speed *= 3.0f;
    m_camera.fly(move * speed * dt);
}

bool Editor::frame(double dt)
{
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
                saveFile(file);
            } else {
                openFile(r.path);
            }
        }
    }
    runActions();
    rebuildScene();
    refreshPanels();
    flyCamera(static_cast<float>(dt));
    draw();
    m_ui.update();
    const glm::vec2 viewport = viewportPixels();
    return m_renderer.render(m_camera.viewProjection(viewport), m_camera.position());
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

const render::Model& Editor::model(const std::string& name)
{
    if (const auto it = m_models.find(name); it != m_models.end())
        return it->second;
    std::string error;
    auto loaded = render::loadModel(m_renderer, sim::modelFile(m_modelDir, name), &error);
    if (!loaded)
        TG_WARN("model '{}': {}", name, error);
    return m_models.emplace(name, loaded ? std::move(*loaded) : render::Model{}).first->second;
}

void Editor::draw()
{
    const glm::vec2 size = m_scene.valid() ? m_scene.map().size : glm::vec2(200.0f);
    // The ground: the playable area, and a darker margin round it.
    m_renderer.drawMesh(m_ground,
                        glm::scale(glm::translate(glm::mat4(1.0f), {0, -0.05f, 0}), {size.x * 4.0f, 1, size.y * 4.0f}),
                        {0.30f, 0.32f, 0.28f, 1.0f}, render::Material::Grid, 4.0f);
    m_renderer.drawMesh(m_ground, glm::scale(glm::mat4(1.0f), {size.x, 1, size.y}), {0.47f, 0.50f, 0.42f, 1.0f},
                        render::Material::Grid, 4.0f);
    const glm::vec4 edge{0.95f, 0.95f, 0.95f, 0.45f};
    for (const auto& [base, extent] :
         {std::pair{glm::vec3(0, 0, size.y * 0.5f), glm::vec3(size.x, 0.2f, 0.3f)},
          std::pair{glm::vec3(0, 0, -size.y * 0.5f), glm::vec3(size.x, 0.2f, 0.3f)},
          std::pair{glm::vec3(size.x * 0.5f, 0, 0), glm::vec3(0.3f, 0.2f, size.y)},
          std::pair{glm::vec3(-size.x * 0.5f, 0, 0), glm::vec3(0.3f, 0.2f, size.y)}})
        render::drawShape(m_renderer, m_shapes, sim::CollisionShape::make(sim::ShapeKind::Box, base, extent, 0.0f), edge,
                          "", false);

    if (!m_scene.valid())
        return;
    for (std::size_t i = 0; i < m_scene.map().entities.size(); ++i)
        drawEntity(i);

    const auto selected = selectedIndex();
    if (m_hover && m_hover != selected)
        drawHighlight(*m_hover, {1.0f, 1.0f, 1.0f, 0.16f});
    if (selected)
        drawHighlight(*selected, {1.0f, 0.72f, 0.2f, 0.38f});
}

void Editor::drawEntity(std::size_t index)
{
    const sim::MapEntity& e = m_scene.map().entities[index];
    const float yaw = glm::radians(e.transform.yawDegrees);
    const glm::vec3 p = e.transform.position;
    bool drawn = false;
    if (e.shape) {
        const auto shape = sim::CollisionShape::make(edit::shapeKind(e.shape->type), p, e.shape->size, yaw);
        const glm::vec4 color = e.target ? render::materialColor("target") : render::materialColor(e.shape->material);
        render::drawShape(m_renderer, m_shapes, shape, color, e.shape->material);
        drawn = true;
    }
    if (e.model) {
        const glm::mat4 root = glm::rotate(glm::translate(glm::mat4(1.0f), p), yaw, glm::vec3(0, 1, 0));
        render::drawModel(m_renderer, model(e.model->name), root, {}, glm::vec4(e.model->tint, 1.0f));
        drawn = true;
    }
    if (e.spawn) {
        const glm::vec3 team = render::teamColor(e.spawn->team);
        const float r = e.spawn->radius;
        m_renderer.drawMesh(m_shapes.cylinder,
                            glm::scale(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 0.03f, 0)), {2 * r, 0.04f, 2 * r}),
                            glm::vec4(team, 0.16f), render::Material::Unlit);
        m_renderer.drawMesh(m_shapes.cylinder,
                            glm::scale(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 0.75f, 0)), {1.2f, 1.5f, 1.2f}),
                            glm::vec4(team, 1.0f));
        drawn = true;
    }
    if (e.pickup) {
        const glm::vec4 color = e.pickup->type == sim::PickupType::Armor ? glm::vec4(0.35f, 0.75f, 1.0f, 1.0f)
                                                                         : glm::vec4(0.95f, 0.80f, 0.30f, 1.0f);
        m_renderer.drawMesh(m_shapes.cube,
                            glm::rotate(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 0.6f, 0)), yaw + 0.785f,
                                        glm::vec3(0, 1, 0)) *
                                glm::scale(glm::mat4(1.0f), glm::vec3(0.8f)),
                            color);
        drawn = true;
    }
    if (e.flag) {
        const glm::vec3 team = render::teamColor(e.flag->team);
        m_renderer.drawMesh(m_shapes.cylinder,
                            glm::scale(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 0.04f, 0)), {5.0f, 0.06f, 5.0f}),
                            glm::vec4(team, 0.35f), render::Material::Unlit);
        m_renderer.drawMesh(m_shapes.cube, glm::scale(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 1.5f, 0)),
                                                      {0.12f, 3.0f, 0.12f}),
                            {0.75f, 0.75f, 0.78f, 1.0f});
        m_renderer.drawMesh(m_shapes.cube, glm::scale(glm::translate(glm::mat4(1.0f), p + glm::vec3(0.8f, 2.5f, 0)),
                                                      {1.5f, 0.9f, 0.06f}),
                            glm::vec4(team, 1.0f));
        drawn = true;
    }
    if (e.trigger) {
        render::drawShape(m_renderer, m_shapes, sim::CollisionShape::make(sim::ShapeKind::Box, p, e.trigger->size, yaw),
                          {1.0f, 0.55f, 0.15f, 0.16f}, "", false);
        drawn = true;
    }
    if (!drawn) // nothing to show: a marker to click
        render::drawShape(m_renderer, m_shapes,
                          sim::CollisionShape::make(sim::ShapeKind::Box, p, glm::vec3(edit::Scene::kMarkerSize), yaw),
                          {0.8f, 0.8f, 0.85f, 0.4f}, "", false);
}

void Editor::drawHighlight(std::size_t source, const glm::vec4& color)
{
    for (const edit::PickVolume& v : m_scene.volumes())
        if (m_scene.sources()[v.entity] == source)
            render::drawShape(m_renderer, m_shapes, grown(v.shape, 0.06f), color, "", false);
}

} // namespace tg::editor
