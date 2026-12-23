#include "editor/EditorUi.h"

#include "core/Log.h"
#include "render/Renderer.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi_Platform_SDL.h>
#include <RmlUi_Renderer_SDL_GPU.h>

#include <SDL3/SDL.h>

#include <algorithm>

namespace tg::editor {

namespace {

constexpr float kReferenceHeight = 900.0f; // 1 dp = 1 px at this height

// The SDL system interface, with RmlUi's log sent to ours.
class SystemInterface final : public SystemInterface_SDL {
public:
    using SystemInterface_SDL::SystemInterface_SDL;
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override
    {
        if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT)
            TG_ERROR("ui: {}", message);
        else if (type == Rml::Log::LT_WARNING)
            TG_WARN("ui: {}", message);
        return true;
    }
};

struct RowModel {
    int index = 0;
    Rml::String name, summary;
    bool selected = false;
};
struct LogModel {
    Rml::String text, level;
};

std::optional<edit::Field> fieldNamed(const Rml::String& name)
{
    for (const edit::Field f : {edit::Field::Name, edit::Field::X, edit::Field::Y, edit::Field::Z, edit::Field::Yaw})
        if (edit::fieldLabel(f) == name)
            return f;
    return std::nullopt;
}

} // namespace

struct EditorUi::Impl {
    SDL_Window* window = nullptr;
    render::Renderer* renderer = nullptr;
    std::unique_ptr<SystemInterface> system;
    std::unique_ptr<RenderInterface_SDL_GPU> render;
    Rml::Context* context = nullptr;
    Rml::ElementDocument* doc = nullptr;
    Rml::DataModelHandle model;
    bool initialised = false;
    std::vector<UiAction> actions;

    // Bound variables.
    Rml::String title, status, undoLabel, redoLabel, filter;
    bool statusBad = false, canUndo = false, canRedo = false;
    std::vector<RowModel> rows;
    int entityCount = 0;
    std::vector<Rml::String> prefabs, models;
    std::vector<LogModel> log;
    bool scrollLog = false;
    bool hasSelection = false;
    Rml::String inspId, inspSummary, inspName, inspX, inspY, inspZ, inspYaw;
    std::vector<Rml::String> inspComponents;

    void resize()
    {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        context->SetDimensions({w, h});
        context->SetDensityIndependentPixelRatio(std::max(1.0f, static_cast<float>(h) / kReferenceHeight));
    }

    // The value a text field holds right now.
    static Rml::String fieldValue(Rml::Event& ev)
    {
        if (auto* input = dynamic_cast<Rml::ElementFormControlInput*>(ev.GetCurrentElement()))
            return input->GetValue();
        return ev.GetParameter<Rml::String>("value", "");
    }

    void editField(const Rml::VariantList& args, Rml::Event& ev, bool onBlur)
    {
        if (args.empty())
            return;
        // A change event comes with every key: only Enter commits; leaving the field does too.
        if (!onBlur && !ev.GetParameter<bool>("linebreak", false))
            return;
        const auto field = fieldNamed(args[0].Get<Rml::String>());
        if (!field)
            return;
        UiAction a;
        a.kind = UiAction::Kind::Edit;
        a.field = *field;
        a.text = fieldValue(ev);
        actions.push_back(std::move(a));
    }

    bool bind()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("editor");
        if (!c)
            return false;
        if (auto s = c.RegisterStruct<RowModel>()) {
            s.RegisterMember("index", &RowModel::index);
            s.RegisterMember("name", &RowModel::name);
            s.RegisterMember("summary", &RowModel::summary);
            s.RegisterMember("selected", &RowModel::selected);
        }
        c.RegisterArray<std::vector<RowModel>>();
        if (auto s = c.RegisterStruct<LogModel>()) {
            s.RegisterMember("text", &LogModel::text);
            s.RegisterMember("level", &LogModel::level);
        }
        c.RegisterArray<std::vector<LogModel>>();
        c.RegisterArray<std::vector<Rml::String>>();
        c.Bind("title", &title);
        c.Bind("status", &status);
        c.Bind("status_bad", &statusBad);
        c.Bind("can_undo", &canUndo);
        c.Bind("can_redo", &canRedo);
        c.Bind("undo_label", &undoLabel);
        c.Bind("redo_label", &redoLabel);
        c.Bind("filter", &filter);
        c.Bind("rows", &rows);
        c.Bind("entity_count", &entityCount);
        c.Bind("prefabs", &prefabs);
        c.Bind("models", &models);
        c.Bind("log", &log);
        c.Bind("has_selection", &hasSelection);
        c.Bind("insp_id", &inspId);
        c.Bind("insp_summary", &inspSummary);
        c.Bind("insp_name", &inspName);
        c.Bind("insp_x", &inspX);
        c.Bind("insp_y", &inspY);
        c.Bind("insp_z", &inspZ);
        c.Bind("insp_yaw", &inspYaw);
        c.Bind("insp_components", &inspComponents);
        c.BindEventCallback("menu", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
            if (!args.empty())
                actions.push_back({UiAction::Kind::Menu, args[0].Get<Rml::String>()});
        });
        c.BindEventCallback("select", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
            if (!args.empty())
                actions.push_back({UiAction::Kind::Select, {}, args[0].Get<int>()});
        });
        c.BindEventCallback("edit", [this](Rml::DataModelHandle, Rml::Event& ev, const Rml::VariantList& args) {
            editField(args, ev, false);
        });
        c.BindEventCallback("commit", [this](Rml::DataModelHandle, Rml::Event& ev, const Rml::VariantList& args) {
            editField(args, ev, true);
        });
        model = c.GetModelHandle();
        return true;
    }
};

EditorUi::EditorUi() : m(std::make_unique<Impl>()) {}

EditorUi::~EditorUi()
{
    shutdown();
}

bool EditorUi::init(render::Renderer& renderer, const std::filesystem::path& dataDir, std::string* error)
{
    m->renderer = &renderer;
    m->window = renderer.window();
    m->system = std::make_unique<SystemInterface>(m->window);
    m->render = std::make_unique<RenderInterface_SDL_GPU>(renderer.device(), m->window);
    Rml::SetSystemInterface(m->system.get());
    Rml::SetRenderInterface(m->render.get());
    if (!Rml::Initialise()) {
        *error = "RmlUi failed to initialise";
        return false;
    }
    m->initialised = true;

    const std::filesystem::path uiDir = dataDir / "ui";
    for (const char* font : {"LatoLatin-Regular.ttf", "LatoLatin-Bold.ttf"})
        if (!Rml::LoadFontFace((uiDir / "fonts" / font).generic_string())) {
            *error = std::string("cannot load font ") + font;
            return false;
        }
    m->context = Rml::CreateContext("editor", {1280, 720});
    if (!m->context || !m->bind()) {
        *error = "cannot create the UI context";
        return false;
    }
    m->resize();
    m->doc = m->context->LoadDocument((uiDir / "editor.rml").generic_string());
    if (!m->doc) {
        *error = "cannot load data/ui/editor.rml";
        return false;
    }
    m->doc->Show();

    renderer.setUiLayer([this](SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, std::uint32_t w, std::uint32_t h) {
        m->render->BeginFrame(cmd, target, w, h);
        m->context->Render();
        m->render->EndFrame();
    });
    return true;
}

void EditorUi::shutdown()
{
    if (!m->initialised)
        return;
    if (m->renderer)
        m->renderer->setUiLayer({});
    Rml::Shutdown();
    m->render->Shutdown();
    m->render.reset();
    m->system.reset();
    m->context = nullptr;
    m->doc = nullptr;
    m->initialised = false;
}

bool EditorUi::handleEvent(SDL_Event& event)
{
    if (!m->context)
        return false;
    if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
        m->resize();
    const bool keyboard = event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP ||
                          event.type == SDL_EVENT_TEXT_INPUT;
    if (keyboard && !typing())
        return false; // the view's shortcuts
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE) {
        blur();
        return true;
    }
    // The handler returns true while the event is still propagating: the mouse isn't over a panel.
    const bool propagating = RmlSDL::InputEventHandler(m->context, m->window, event);
    if (keyboard)
        return true;
    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
        return !propagating;
    default:
        return false;
    }
}

bool EditorUi::typing() const
{
    if (!m->context)
        return false;
    const Rml::Element* focus = m->context->GetFocusElement();
    return focus && focus->GetTagName() == "input";
}

void EditorUi::blur()
{
    if (!m->context)
        return;
    if (Rml::Element* focus = m->context->GetFocusElement(); focus && focus->GetTagName() == "input")
        focus->Blur(); // fires the field's blur event, which commits it
}

void EditorUi::setTitle(const std::string& title)
{
    if (m->title != title) {
        m->title = title;
        m->model.DirtyVariable("title");
    }
}

void EditorUi::setUndo(bool canUndo, const std::string& undoLabel, bool canRedo, const std::string& redoLabel)
{
    const Rml::String u = undoLabel.empty() ? Rml::String() : " " + undoLabel;
    const Rml::String r = redoLabel.empty() ? Rml::String() : " " + redoLabel;
    if (m->canUndo != canUndo || m->canRedo != canRedo || m->undoLabel != u || m->redoLabel != r) {
        m->canUndo = canUndo;
        m->canRedo = canRedo;
        m->undoLabel = u;
        m->redoLabel = r;
        m->model.DirtyAllVariables();
    }
}

void EditorUi::setStatus(const std::string& text, bool bad)
{
    if (m->status != text || m->statusBad != bad) {
        m->status = text;
        m->statusBad = bad;
        m->model.DirtyVariable("status");
        m->model.DirtyVariable("status_bad");
    }
}

void EditorUi::setRows(std::vector<OutlinerRow> rows, std::size_t total)
{
    m->rows.clear();
    m->rows.reserve(rows.size());
    for (OutlinerRow& r : rows)
        m->rows.push_back({r.index, std::move(r.name), std::move(r.summary), r.selected});
    m->entityCount = static_cast<int>(total);
    m->model.DirtyVariable("rows");
    m->model.DirtyVariable("entity_count");
}

void EditorUi::setInspector(const InspectorState& s)
{
    m->hasSelection = s.visible;
    m->inspId = s.id;
    m->inspSummary = s.summary;
    m->inspName = s.name;
    m->inspX = s.x;
    m->inspY = s.y;
    m->inspZ = s.z;
    m->inspYaw = s.yaw;
    m->inspComponents.assign(s.components.begin(), s.components.end());
    for (const char* v : {"has_selection", "insp_id", "insp_summary", "insp_name", "insp_x", "insp_y", "insp_z",
                          "insp_yaw", "insp_components"})
        m->model.DirtyVariable(v);
}

void EditorUi::setAssets(std::vector<std::string> prefabs, std::vector<std::string> models)
{
    m->prefabs.assign(prefabs.begin(), prefabs.end());
    m->models.assign(models.begin(), models.end());
    m->model.DirtyVariable("prefabs");
    m->model.DirtyVariable("models");
}

void EditorUi::setLog(const std::vector<LogLine>& lines)
{
    m->log.clear();
    for (const LogLine& l : lines)
        m->log.push_back({l.text, l.level});
    m->model.DirtyVariable("log");
    m->scrollLog = true;
}

const std::string& EditorUi::filter() const
{
    return m->filter;
}

void EditorUi::update()
{
    if (!m->context)
        return;
    m->context->Update();
    if (m->scrollLog) { // keep the newest line in view, once it is laid out
        m->scrollLog = false;
        if (Rml::Element* panel = m->doc ? m->doc->GetElementById("log") : nullptr)
            panel->SetScrollTop(panel->GetScrollHeight());
    }
}

std::vector<UiAction> EditorUi::takeActions()
{
    return std::exchange(m->actions, {});
}

} // namespace tg::editor
