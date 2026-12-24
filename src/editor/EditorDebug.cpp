// Script debugging in the editor: the Debug panel (connect to a server's
// debug port, pick a room, step through its scripts), breakpoints on graph
// nodes, and showing where a paused room stopped. The canvas draws the trace
// (EditorGraph.cpp); the connection is ScriptDebugClient.

#include "editor/Editor.h"

#include "core/FixedTimestep.h"
#include "core/Log.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <SDL3/SDL.h>

#include <algorithm>

namespace tg::editor {

namespace {

constexpr ImVec4 kGood(0.48f, 0.89f, 0.58f, 1.0f);
constexpr ImVec4 kBad(1.0f, 0.48f, 0.42f, 1.0f);
constexpr ImVec4 kPausedColor(1.0f, 0.83f, 0.3f, 1.0f);

} // namespace

std::string Editor::debugKeyFor(const std::filesystem::path& file) const
{
    std::error_code ec;
    const auto path = std::filesystem::weakly_canonical(file, ec);
    const auto dir = std::filesystem::weakly_canonical(m_dataDir / "scripts", ec);
    const auto relative = std::filesystem::relative(path, dir, ec);
    if (!ec && !relative.empty() && relative.native()[0] != '.' && !relative.is_absolute()) {
        std::filesystem::path name = relative;
        return name.replace_extension().generic_string();
    }
    return path.generic_string();
}

std::string Editor::graphDebugKey() const
{
    if (!inGraph())
        return {};
    return m_doc.path().empty() ? m_graphView->name : debugKeyFor(m_doc.path());
}

void Editor::updateDebugger()
{
    const double now = monotonicSeconds();
    // Follow the play-test: once its server listens, debug its room.
    const bool playTestUp = m_playTest && m_playTest->serverListening();
    const std::string playTestAddress = "127.0.0.1:" + std::to_string(m_playTest ? m_playTest->port() + 1 : 0);
    if (!playTestUp) {
        if (m_debugTriedPlayTest && m_debugger.address() == playTestAddress &&
            m_debugger.state() != ScriptDebugClient::State::Idle)
            m_debugger.disconnect(); // the server went
        m_debugTriedPlayTest = false;
    } else if (m_debugFollowPlayTest && !m_debugTriedPlayTest) {
        m_debugTriedPlayTest = true;
        if (m_debugger.state() == ScriptDebugClient::State::Idle) {
            std::string error;
            std::snprintf(m_debugAddress, sizeof m_debugAddress, "%s", playTestAddress.c_str());
            if (m_debugger.connect(playTestAddress, 0, &error))
                m_debugger.attach("Play-test");
            else
                TG_WARN("debugger: {}", error);
        }
    }
    m_debugger.update(now);
    for (const auto& [bad, text] : m_debugger.takeLines()) {
        if (bad)
            TG_WARN("{}", text);
        else
            TG_INFO("{}", text);
    }
    if (m_debugger.takeNewStop()) {
        SDL_RaiseWindow(m_window); // a breakpoint: bring the editor up, as a debugger does
        showDebugStop();
    }
    // Running again (or gone): the "Paused ..." status no longer holds.
    if (!m_debugger.stop() && m_status.starts_with("Paused "))
        setStatus("");
}

void Editor::debugCommand(const char* command)
{
    m_debugger.command(command);
}

void Editor::showDebugStop()
{
    const auto& stop = m_debugger.stop();
    if (!stop)
        return;
    if (inGraph() && graphDebugKey() == stop->script) {
        centerGraphOn(stop->node);
        setStatus("Paused at '" + stop->node + "' (" + stop->event + "). F8: continue  F10: step over  F11: step");
        return;
    }
    if (const ScriptDebugClient::Script* s = m_debugger.script(stop->script))
        setStatus("Paused in " + s->name + " at '" + stop->node + "': Show it from the Debug panel");
}

void Editor::openDebugScript(const ScriptDebugClient::Script& script, const std::string& node)
{
    if (inGraph() && graphDebugKey() == script.key) {
        if (!node.empty())
            centerGraphOn(node);
        return;
    }
    if (script.file.empty()) {
        setStatus("The server didn't say where " + script.name + " is", true);
        return;
    }
    const std::string name = script.key.find(':') == std::string::npos && script.key.front() != '/'
                                 ? script.key
                                 : std::filesystem::path(script.file).filename().string();
    openScript(std::filesystem::path(script.file), name);
    if (inGraph() && !node.empty())
        m_graphView->showNode = node; // once its boxes are laid out
}

void Editor::toggleGraphBreakpoints()
{
    if (!inGraph())
        return;
    const std::string key = graphDebugKey();
    const auto nodes = selectedGraphNodes();
    if (nodes.empty()) {
        setStatus("Select a node to put a breakpoint on (F9)");
        return;
    }
    for (const std::string& id : nodes)
        m_debugger.toggleBreakpoint(key, id);
    const bool on = m_debugger.hasBreakpoint(key, nodes.front());
    setStatus(std::string(on ? "Breakpoint on " : "No breakpoint on ") +
              (nodes.size() == 1 ? "'" + nodes.front() + "'" : std::to_string(nodes.size()) + " nodes") +
              (m_debugger.state() == ScriptDebugClient::State::Attached ? "" : " (it works once the debugger is attached)"));
}

void Editor::drawDebugControls(bool compact)
{
    const bool attached = m_debugger.state() == ScriptDebugClient::State::Attached;
    const bool paused = m_debugger.stop().has_value();
    ImGui::BeginDisabled(!attached);
    if (paused) {
        if (ImGui::Button(compact ? "Continue" : "Continue (F8)"))
            debugCommand("continue");
        ImGui::SameLine();
        if (ImGui::Button(compact ? "Step over" : "Step over (F10)"))
            debugCommand("step_over");
        ImGui::SameLine();
        if (ImGui::Button(compact ? "Step" : "Step (F11)"))
            debugCommand("step");
    } else if (ImGui::Button(compact ? "Pause" : "Pause (F8)")) {
        debugCommand("pause");
    }
    ImGui::EndDisabled();
    if (compact && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip(paused ? "F8: continue  F10: step over  F11: step" : "Pause at the next node that runs (F8)");
}

void Editor::drawDebugPanel()
{
    // A layout saved before this panel existed: put it beside the play-test.
    if (ImGuiWindow* play = ImGui::FindWindowByName("Play-test"); play && play->DockId)
        ImGui::SetNextWindowDockID(play->DockId, ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Debug")) {
        ImGui::End();
        return;
    }
    using State = ScriptDebugClient::State;
    const State state = m_debugger.state();
    if (m_debugAddress[0] == '\0')
        std::snprintf(m_debugAddress, sizeof m_debugAddress, "127.0.0.1:%d", m_playSettings.port + 1);

    ImGui::TextWrapped("Debugs a room's scripts on a local server (no sign-in) started with --debug-port; the "
                       "play-test's is on the port after its own. Breakpoints (F9 on a node) pause the room.");
    ImGui::Checkbox("Debug the play-test", &m_debugFollowPlayTest);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("Connect to the play-test's server when it starts, and debug its room");

    ImGui::SetNextItemWidth(170.0f);
    ImGui::BeginDisabled(state != State::Idle);
    const bool enter = ImGui::InputText("##address", m_debugAddress, sizeof m_debugAddress,
                                        ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (state == State::Idle) {
        if (ImGui::Button("Connect") || enter) {
            std::string error;
            if (!m_debugger.connect(m_debugAddress, static_cast<std::uint16_t>(m_playSettings.port + 1), &error))
                setStatus("Can't connect: " + error, true);
        }
    } else if (ImGui::Button("Disconnect")) {
        m_debugger.disconnect();
    }
    switch (state) {
    case State::Idle: ImGui::TextDisabled("Not connected"); break;
    case State::Connecting: ImGui::TextDisabled("Connecting to %s...", m_debugger.address().c_str()); break;
    case State::Connected:
    case State::Attached:
        ImGui::TextColored(kGood, "Connected to %s (%s)", m_debugger.address().c_str(), m_debugger.server().c_str());
        break;
    }

    if (state == State::Connected || state == State::Attached) {
        const auto& rooms = m_debugger.rooms();
        if (state == State::Attached)
            for (std::size_t i = 0; i < rooms.size(); ++i)
                if (rooms[i].name == m_debugger.room())
                    m_debugRoomPick = static_cast<int>(i);
        m_debugRoomPick = std::clamp(m_debugRoomPick, 0, std::max(0, static_cast<int>(rooms.size()) - 1));
        ImGui::SetNextItemWidth(170.0f);
        const char* preview = rooms.empty() ? "(no rooms)" : rooms[static_cast<std::size_t>(m_debugRoomPick)].name.c_str();
        ImGui::BeginDisabled(state == State::Attached);
        if (ImGui::BeginCombo("##room", preview)) {
            for (std::size_t i = 0; i < rooms.size(); ++i)
                if (ImGui::Selectable((rooms[i].name + "  (" + rooms[i].map + ")").c_str(),
                                      static_cast<int>(i) == m_debugRoomPick))
                    m_debugRoomPick = static_cast<int>(i);
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (state == State::Attached) {
            if (ImGui::Button("Detach"))
                m_debugger.detach();
        } else {
            ImGui::BeginDisabled(rooms.empty());
            if (ImGui::Button("Attach"))
                m_debugger.attach(rooms[static_cast<std::size_t>(m_debugRoomPick)].name);
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Refresh"))
                m_debugger.refreshRooms();
        }
    }

    if (state == State::Attached) {
        ImGui::Separator();
        bool tracing = m_debugger.tracing();
        if (ImGui::Checkbox("Trace", &tracing))
            m_debugger.setTracing(tracing);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("Show on the graph which nodes run, how often, and their latest values");
        ImGui::SameLine();
        drawDebugControls(false);

        if (const auto& stop = m_debugger.stop()) {
            const ScriptDebugClient::Script* s = m_debugger.script(stop->script);
            ImGui::TextColored(kPausedColor, "Paused%s at '%s' in %s (%s)", stop->breakpoint ? " at a breakpoint" : "",
                               stop->node.c_str(), s ? s->name.c_str() : stop->script.c_str(), stop->event.c_str());
            ImGui::SameLine();
            if (s && ImGui::SmallButton("Show"))
                openDebugScript(*s, stop->node);
            if (!stop->inputs.empty() &&
                ImGui::BeginTable("##stopInputs", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp)) {
                for (const auto& p : stop->inputs) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%s", p.pin.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(p.value.c_str());
                }
                ImGui::EndTable();
            }
            ImGui::TextDisabled("The room waits; its players see it frozen.");
        } else {
            ImGui::TextColored(kGood, "Running");
        }

        ImGui::Separator();
        ImGui::TextDisabled("The room's scripts, bottom layer first");
        const std::string open = graphDebugKey();
        for (const ScriptDebugClient::Script& s : m_debugger.scripts()) {
            ImGui::PushID(s.key.c_str());
            const std::size_t breakpoints = m_debugger.breakpoints(s.key).size();
            const bool isOpen = !open.empty() && open == s.key;
            if (ImGui::SmallButton(isOpen ? "Shown" : "Open"))
                openDebugScript(s, {});
            ImGui::SameLine();
            ImGui::Text("%s", s.name.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%s", s.key.c_str());
            if (breakpoints) {
                ImGui::SameLine();
                ImGui::TextColored(kBad, "%zu breakpoint%s", breakpoints, breakpoints == 1 ? "" : "s");
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear"))
                    m_debugger.clearBreakpoints(s.key);
            }
            ImGui::PopID();
        }
    }
    ImGui::End();
}

} // namespace tg::editor
