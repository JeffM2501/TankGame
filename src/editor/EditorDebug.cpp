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

namespace tg::editor
{

namespace
{

constexpr ImVec4 GOOD(0.48f, 0.89f, 0.58f, 1.0f);
constexpr ImVec4 BAD(1.0f, 0.48f, 0.42f, 1.0f);
constexpr ImVec4 PAUSED_COLOR(1.0f, 0.83f, 0.3f, 1.0f);

} // namespace

std::string Editor::DebugKeyFor(const std::filesystem::path& file) const
{
    std::error_code ec;
    const auto path = std::filesystem::weakly_canonical(file, ec);
    const auto dir = std::filesystem::weakly_canonical(m_dataDir / "scripts", ec);
    const auto relative = std::filesystem::relative(path, dir, ec);
    if (!ec && !relative.empty() && relative.native()[0] != '.' && !relative.is_absolute())
    {
        std::filesystem::path name = relative;
        return name.replace_extension().generic_string();
    }
    return path.generic_string();
}

std::string Editor::GraphDebugKey() const
{
    if (!InGraph())
    {
        return {};
    }
    return m_doc.Path().empty() ? m_graphView->name : DebugKeyFor(m_doc.Path());
}

void Editor::UpdateDebugger()
{
    const double now = MonotonicSeconds();
    // Follow the play-test: once its server listens, debug its room.
    const bool playTestUp = m_playTest && m_playTest->ServerListening();
    const std::string playTestAddress = "127.0.0.1:" + std::to_string(m_playTest ? m_playTest->Port() + 1 : 0);
    if (!playTestUp)
    {
        if (m_debugTriedPlayTest && m_debugger.Address() == playTestAddress &&
            m_debugger.GetState() != ScriptDebugClient::State::IDLE)
        {
            m_debugger.Disconnect(); // the server went
        }
        m_debugTriedPlayTest = false;
    }
    else if (m_debugFollowPlayTest && !m_debugTriedPlayTest)
    {
        m_debugTriedPlayTest = true;
        if (m_debugger.GetState() == ScriptDebugClient::State::IDLE)
        {
            std::string error;
            std::snprintf(m_debugAddress, sizeof m_debugAddress, "%s", playTestAddress.c_str());
            if (m_debugger.Connect(playTestAddress, 0, &error))
            {
                m_debugger.Attach("Play-test");
            }
            else
            {
                TG_WARN("debugger: {}", error);
            }
        }
    }
    m_debugger.Update(now);
    for (const auto& [bad, text] : m_debugger.TakeLines())
    {
        if (bad)
        {
            TG_WARN("{}", text);
        }
        else
        {
            TG_INFO("{}", text);
        }
    }
    if (m_debugger.TakeNewStop())
    {
        SDL_RaiseWindow(m_window); // a breakpoint: bring the editor up, as a debugger does
        ShowDebugStop();
    }
    // Running again (or gone): the "Paused ..." status no longer holds.
    if (!m_debugger.GetStop() && m_status.starts_with("Paused "))
    {
        SetStatus("");
    }
}

void Editor::DebugCommand(const char* command)
{
    m_debugger.SendCommand(command);
}

void Editor::ShowDebugStop()
{
    const auto& stop = m_debugger.GetStop();
    if (!stop)
    {
        return;
    }
    const ScriptDebugClient::Place& at = stop->place;
    // An imported function's node is in its file, open or not.
    const auto shown = InGraph() ? m_debugger.GetStopIn(GraphDebugKey()) : std::nullopt;
    if (shown && (at.import.empty() || !shown->script.empty()))
    {
        ShowGraphNode(at.function, at.id);
        m_graphView->debugCall = m_graphView->function.empty() ? std::string() : shown->Call();
        SetStatus("Paused at '" + at.id + "'" +
                  (at.function.empty() ? "" : " in " + at.function + ", called by '" + shown->Call() + "'") + " (" +
                  stop->event + "). F8: continue  F10: step over  F11: step");
        return;
    }
    if (const ScriptDebugClient::Script* s = m_debugger.GetScript(stop->script))
    {
        SetStatus("Paused in " + s->name + " at '" + stop->node + "'" +
                  (at.import.empty() ? "" : " (" + script::FunctionFileName(at.import) + ")") +
                  ": Show it from the Debug panel");
    }
}

void Editor::OpenDebugScript(const ScriptDebugClient::Script& script, const ScriptDebugClient::Place& at)
{
    if (!at.import.empty())
    {
        if (OpenImport(at.import, at.function, at.id))
        {
            ScriptDebugClient::Place seen = at;
            seen.script = script.key;
            m_graphView->debugCall = seen.Call();
        }
        return;
    }
    if (InGraph() && GraphDebugKey() == script.key)
    {
        if (!at.id.empty())
        {
            ShowGraphNode(at.function, at.id);
            m_graphView->debugCall = m_graphView->function.empty() ? std::string() : at.Call();
        }
        return;
    }
    if (script.file.empty())
    {
        SetStatus("The server didn't say where " + script.name + " is", true);
        return;
    }
    const std::string name = script.key.find(':') == std::string::npos && script.key.front() != '/'
                                 ? script.key
                                 : std::filesystem::path(script.file).filename().string();
    OpenScript(std::filesystem::path(script.file), name);
    if (InGraph() && !at.id.empty())
    {
        m_graphView->showNode = at.id; // once its boxes are laid out
        m_graphView->showFunction = at.function;
    }
}

void Editor::ToggleGraphBreakpoints()
{
    if (!InGraph())
    {
        return;
    }
    const std::string key = GraphDebugKey();
    const auto nodes = SelectedGraphNodes();
    if (nodes.empty())
    {
        SetStatus("Select a node to put a breakpoint on (F9)");
        return;
    }
    for (const std::string& id : nodes)
    {
        m_debugger.ToggleBreakpoint(key, GraphBreakpoint(id));
    }
    const bool on = m_debugger.HasBreakpoint(key, GraphBreakpoint(nodes.front()));
    SetStatus(std::string(on ? "Breakpoint on " : "No breakpoint on ") +
              (nodes.size() == 1 ? "'" + nodes.front() + "'" : std::to_string(nodes.size()) + " nodes") +
              (on && !m_graphView->function.empty() ? ", in every call" : "") +
              (m_debugger.GetState() == ScriptDebugClient::State::ATTACHED
                   ? ""
                   : " (it works once the debugger is attached)"));
}

void Editor::DrawDebugControls(bool compact)
{
    const bool attached = m_debugger.GetState() == ScriptDebugClient::State::ATTACHED;
    const bool paused = m_debugger.GetStop().has_value();
    ImGui::BeginDisabled(!attached);
    if (paused)
    {
        if (ImGui::Button(compact ? "Continue" : "Continue (F8)"))
        {
            DebugCommand("continue");
        }
        ImGui::SameLine();
        if (ImGui::Button(compact ? "Step over" : "Step over (F10)"))
        {
            DebugCommand("step_over");
        }
        ImGui::SameLine();
        if (ImGui::Button(compact ? "Step" : "Step (F11)"))
        {
            DebugCommand("step");
        }
    }
    else if (ImGui::Button(compact ? "Pause" : "Pause (F8)"))
    {
        DebugCommand("pause");
    }
    ImGui::EndDisabled();
    if (compact && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip(paused ? "F8: continue  F10: step over  F11: step" : "Pause at the next node that runs (F8)");
    }
}

void Editor::DrawDebugPanel()
{
    // A layout saved before this panel existed: put it beside the play-test.
    if (ImGuiWindow* play = ImGui::FindWindowByName("Play-test"); play && play->DockId)
    {
        ImGui::SetNextWindowDockID(play->DockId, ImGuiCond_FirstUseEver);
    }
    if (!ImGui::Begin("Debug"))
    {
        ImGui::End();
        return;
    }
    using State = ScriptDebugClient::State;
    const State state = m_debugger.GetState();
    if (m_debugAddress[0] == '\0')
    {
        std::snprintf(m_debugAddress, sizeof m_debugAddress, "127.0.0.1:%d", m_playSettings.port + 1);
    }

    ImGui::TextWrapped("Debugs a room's scripts on a local server (no sign-in) started with --debug-port; the "
                       "play-test's is on the port after its own. Breakpoints (F9 on a node) pause the room.");
    ImGui::Checkbox("Debug the play-test", &m_debugFollowPlayTest);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("Connect to the play-test's server when it starts, and debug its room");
    }

    ImGui::SetNextItemWidth(170.0f);
    ImGui::BeginDisabled(state != State::IDLE);
    const bool enter =
        ImGui::InputText("##address", m_debugAddress, sizeof m_debugAddress, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (state == State::IDLE)
    {
        if (ImGui::Button("Connect") || enter)
        {
            std::string error;
            if (!m_debugger.Connect(m_debugAddress, static_cast<std::uint16_t>(m_playSettings.port + 1), &error))
            {
                SetStatus("Can't connect: " + error, true);
            }
        }
    }
    else if (ImGui::Button("Disconnect"))
    {
        m_debugger.Disconnect();
    }
    switch (state)
    {
    case State::IDLE:
        ImGui::TextDisabled("Not connected");
        break;
    case State::CONNECTING:
        ImGui::TextDisabled("Connecting to %s...", m_debugger.Address().c_str());
        break;
    case State::CONNECTED:
    case State::ATTACHED:
        ImGui::TextColored(GOOD, "Connected to %s (%s)", m_debugger.Address().c_str(), m_debugger.Server().c_str());
        break;
    }

    if (state == State::CONNECTED || state == State::ATTACHED)
    {
        const auto& rooms = m_debugger.Rooms();
        if (state == State::ATTACHED)
        {
            for (std::size_t i = 0; i < rooms.size(); ++i)
            {
                if (rooms[i].name == m_debugger.GetRoom())
                {
                    m_debugRoomPick = static_cast<int>(i);
                }
            }
        }
        m_debugRoomPick = std::clamp(m_debugRoomPick, 0, std::max(0, static_cast<int>(rooms.size()) - 1));
        ImGui::SetNextItemWidth(170.0f);
        const char* preview =
            rooms.empty() ? "(no rooms)" : rooms[static_cast<std::size_t>(m_debugRoomPick)].name.c_str();
        ImGui::BeginDisabled(state == State::ATTACHED);
        if (ImGui::BeginCombo("##room", preview))
        {
            for (std::size_t i = 0; i < rooms.size(); ++i)
            {
                if (ImGui::Selectable((rooms[i].name + "  (" + rooms[i].map + ")").c_str(),
                                      static_cast<int>(i) == m_debugRoomPick))
                {
                    m_debugRoomPick = static_cast<int>(i);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (state == State::ATTACHED)
        {
            if (ImGui::Button("Detach"))
            {
                m_debugger.Detach();
            }
        }
        else
        {
            ImGui::BeginDisabled(rooms.empty());
            if (ImGui::Button("Attach"))
            {
                m_debugger.Attach(rooms[static_cast<std::size_t>(m_debugRoomPick)].name);
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Refresh"))
            {
                m_debugger.RefreshRooms();
            }
        }
    }

    if (state == State::ATTACHED)
    {
        ImGui::Separator();
        bool tracing = m_debugger.Tracing();
        if (ImGui::Checkbox("Trace", &tracing))
        {
            m_debugger.SetTracing(tracing);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Show on the graph which nodes run, how often, and their latest values");
        }
        ImGui::SameLine();
        DrawDebugControls(false);

        if (const auto& stop = m_debugger.GetStop())
        {
            const ScriptDebugClient::Script* s = m_debugger.GetScript(stop->script);
            ImGui::TextColored(PAUSED_COLOR, "Paused%s at '%s' in %s (%s)", stop->breakpoint ? " at a breakpoint" : "",
                               stop->place.id.c_str(), s ? s->name.c_str() : stop->script.c_str(), stop->event.c_str());
            ImGui::SameLine();
            if (s && ImGui::SmallButton("Show"))
            {
                OpenDebugScript(*s, stop->place);
            }
            if (s)
            {
                DrawDebugCalls(*s);
            }
            if (!stop->inputs.empty() &&
                ImGui::BeginTable("##stopInputs", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp))
            {
                for (const auto& p : stop->inputs)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%s", p.pin.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(p.value.c_str());
                }
                ImGui::EndTable();
            }
            ImGui::TextDisabled("The room waits; its players see it frozen.");
        }
        else
        {
            ImGui::TextColored(GOOD, "Running");
        }

        ImGui::Separator();
        ImGui::TextDisabled("The room's scripts, bottom layer first");
        const std::string open = GraphDebugKey();
        for (const ScriptDebugClient::Script& s : m_debugger.Scripts())
        {
            ImGui::PushID(s.key.c_str());
            const std::size_t breakpoints = m_debugger.Breakpoints(s.key).size();
            const bool isOpen = !open.empty() && open == s.key;
            if (ImGui::SmallButton(isOpen ? "Shown" : "Open"))
            {
                OpenDebugScript(s, {});
            }
            ImGui::SameLine();
            ImGui::Text("%s", s.name.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%s", s.key.c_str());
            if (breakpoints)
            {
                ImGui::SameLine();
                ImGui::TextColored(BAD, "%zu breakpoint%s", breakpoints, breakpoints == 1 ? "" : "s");
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear"))
                {
                    m_debugger.ClearBreakpoints(s.key);
                }
            }
            ImGui::PopID();
        }
        // Breakpoints in shared functions, which stop whichever script calls them.
        std::string clear, show;
        for (const auto& [key, nodes] : m_debugger.AllBreakpoints())
        {
            if (nodes.empty() || !key.starts_with(script::FUNCTION_FOLDER))
            {
                continue;
            }
            ImGui::PushID(key.c_str());
            if (ImGui::SmallButton(open == key ? "Shown" : "Open"))
            {
                show = key.substr(script::FUNCTION_FOLDER.size());
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(key.c_str());
            ImGui::SameLine();
            ImGui::TextColored(BAD, "%zu breakpoint%s", nodes.size(), nodes.size() == 1 ? "" : "s");
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear"))
            {
                clear = key;
            }
            ImGui::PopID();
        }
        if (!clear.empty())
        {
            m_debugger.ClearBreakpoints(clear);
        }
        if (!show.empty())
        {
            OpenImport(show, {});
        }
    }
    ImGui::End();
}

} // namespace tg::editor
