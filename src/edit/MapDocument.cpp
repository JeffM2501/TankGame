#include "edit/MapDocument.h"

#include <cctype>
#include <fstream>
#include <sstream>
#include <system_error>

namespace tg::edit
{

namespace
{

// An array index token: digits only (json_pointer allows "-" for the end,
// which callers resolve first).
std::optional<std::size_t> ArrayIndex(const std::string& token)
{
    if (token.empty() || token.size() > 9)
    {
        return std::nullopt;
    }
    for (const char c : token)
    {
        if (!std::isdigit(static_cast<unsigned char>(c)))
        {
            return std::nullopt;
        }
    }
    return static_cast<std::size_t>(std::stoul(token));
}

// The parent of a path, or nullptr if it is missing or not a container.
DocJson* ParentOf(DocJson& json, const DocPointer& path)
{
    const DocPointer parent = path.parent_pointer();
    if (!json.contains(parent))
    {
        return nullptr;
    }
    DocJson& p = json[parent];
    return p.is_object() || p.is_array() ? &p : nullptr;
}

} // namespace

MapDocument MapDocument::Blank()
{
    MapDocument doc;
    doc.m_json = DocJson::parse(R"({
  "format": 2,
  "header": { "name": "Untitled", "author": "", "license": "", "url": "" },
  "size": [200, 200],
  "entities": []
})");
    return doc;
}

std::optional<MapDocument> MapDocument::FromText(const std::string& text, std::string* error)
{
    MapDocument doc;
    try
    {
        doc.m_json = DocJson::parse(text, nullptr, true, true);
    }
    catch (const DocJson::exception& ex)
    {
        if (error)
        {
            *error = ex.what();
        }
        return std::nullopt;
    }
    if (!doc.m_json.is_object())
    {
        if (error)
        {
            *error = "the file is not a JSON object";
        }
        return std::nullopt;
    }
    doc.m_crlf = text.find("\r\n") != std::string::npos;
    return doc;
}

std::optional<MapDocument> MapDocument::Load(const std::filesystem::path& file, std::string* error)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
    {
        if (error)
        {
            *error = "cannot open " + file.string();
        }
        return std::nullopt;
    }
    std::ostringstream text;
    text << in.rdbuf();
    std::string reason;
    auto doc = FromText(text.str(), &reason);
    if (!doc)
    {
        if (error)
        {
            *error = file.string() + ": " + reason;
        }
        return std::nullopt;
    }
    doc->m_path = file;
    return doc;
}

std::string MapDocument::Text() const
{
    std::string out = m_json.dump(2) + "\n";
    if (!m_crlf)
    {
        return out;
    }
    std::string crlf;
    crlf.reserve(out.size() + out.size() / 16);
    for (const char c : out)
    {
        if (c == '\n')
        {
            crlf += '\r';
        }
        crlf += c;
    }
    return crlf;
}

bool MapDocument::Save(const std::filesystem::path& file, std::string* error)
{
    // Write beside it, then replace it, so a failed write never leaves half a map.
    std::filesystem::path temp = file;
    temp += ".saving";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        const std::string t = Text();
        out.write(t.data(), static_cast<std::streamsize>(t.size()));
        if (!out)
        {
            if (error)
            {
                *error = "cannot write " + temp.string();
            }
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, file, ec);
    if (ec)
    {
        std::filesystem::remove(temp, ec);
        if (error)
        {
            *error = "cannot replace " + file.string();
        }
        return false;
    }
    m_path = file;
    m_savedAt = m_position;
    return true;
}

std::optional<DocChange> MapDocument::Make(DocJson& json, const DocEdit& edit)
{
    DocChange change;
    change.path = edit.path;
    if (edit.path.empty())
    { // the whole document
        if (edit.kind != DocEdit::Kind::SET || !edit.value.is_object())
        {
            return std::nullopt;
        }
        if (json != edit.value)
        {
            change.before = json;
            change.after = edit.value;
            json = edit.value;
        }
        return change;
    }
    DocJson* parent = ParentOf(json, edit.path);
    if (!parent)
    {
        return std::nullopt;
    }
    const std::string key = edit.path.back();

    switch (edit.kind)
    {
    case DocEdit::Kind::SET:
        if (parent->is_object())
        {
            if (const auto it = parent->find(key); it != parent->end())
            {
                if (*it == edit.value)
                {
                    return change; // no change
                }
                change.before = *it;
            }
        }
        else
        {
            const auto i = ArrayIndex(key);
            if (!i || *i >= parent->size())
            {
                return std::nullopt;
            }
            if ((*parent)[*i] == edit.value)
            {
                return change;
            }
            change.before = (*parent)[*i];
        }
        change.after = edit.value;
        break;
    case DocEdit::Kind::INSERT:
    {
        if (!parent->is_array())
        {
            return std::nullopt;
        }
        const auto i = key == "-" ? std::optional<std::size_t>(parent->size()) : ArrayIndex(key);
        if (!i || *i > parent->size())
        {
            return std::nullopt;
        }
        change.path = edit.path.parent_pointer() / *i; // "-" resolved, so the change replays exactly
        change.after = edit.value;
        break;
    }
    case DocEdit::Kind::REMOVE:
        if (parent->is_object())
        {
            const auto it = parent->find(key);
            if (it == parent->end())
            {
                return std::nullopt;
            }
            change.before = *it;
        }
        else
        {
            const auto i = ArrayIndex(key);
            if (!i || *i >= parent->size())
            {
                return std::nullopt;
            }
            change.before = (*parent)[*i];
        }
        break;
    }
    Replay(json, change, true);
    return change;
}

void MapDocument::Replay(DocJson& json, const DocChange& change, bool forward)
{
    const std::optional<DocJson>& from = forward ? change.before : change.after;
    const std::optional<DocJson>& to = forward ? change.after : change.before;
    if (change.path.empty())
    {
        json = *to;
        return;
    }
    DocJson& parent = json[change.path.parent_pointer()];
    const std::string key = change.path.back();
    if (from && to)
    {
        json[change.path] = *to;
    }
    else if (to)
    { // insert
        if (parent.is_array())
        {
            parent.insert(parent.begin() + static_cast<std::ptrdiff_t>(*ArrayIndex(key)), *to);
        }
        else
        {
            parent[key] = *to;
        }
    }
    else if (from)
    { // remove
        if (parent.is_array())
        {
            parent.erase(*ArrayIndex(key));
        }
        else
        {
            parent.erase(key);
        }
    }
}

bool MapDocument::Apply(const std::string& label, const std::vector<DocEdit>& edits)
{
    return Apply(label, edits, 0);
}

bool MapDocument::Cancel(std::uint64_t mergeToken)
{
    if (mergeToken == 0 || m_undo.empty() || m_undo.back().mergeToken != mergeToken || !m_redo.empty())
    {
        return false;
    }
    Step step = std::move(m_undo.back());
    m_undo.pop_back();
    for (auto it = step.changes.rbegin(); it != step.changes.rend(); ++it)
    {
        Replay(m_json, *it, false);
    }
    m_position = step.from;
    ++m_revision;
    return true;
}

bool MapDocument::ApplyAsLoaded(const std::vector<DocEdit>& edits)
{
    if (!m_undo.empty() || !m_redo.empty() || Dirty())
    {
        return false; // only for a document as it was opened
    }
    DocJson json = m_json;
    for (const DocEdit& edit : edits)
    {
        try
        {
            if (!Make(json, edit))
            {
                return false;
            }
        }
        catch (const DocJson::exception&)
        {
            return false;
        }
    }
    m_json = std::move(json);
    ++m_revision;
    return true;
}

bool MapDocument::Apply(const std::string& label, const std::vector<DocEdit>& edits, std::uint64_t mergeToken)
{
    // Replacing the last step: take it back first, and put it back if the new edits fail.
    std::optional<Step> replaced;
    if (mergeToken != 0 && !m_undo.empty() && m_undo.back().mergeToken == mergeToken && m_redo.empty())
    {
        replaced = std::move(m_undo.back());
        m_undo.pop_back();
        for (auto it = replaced->changes.rbegin(); it != replaced->changes.rend(); ++it)
        {
            Replay(m_json, *it, false);
        }
        m_position = replaced->from;
    }
    const auto restore = [&]
    {
        if (!replaced)
        {
            return;
        }
        for (const DocChange& change : replaced->changes)
        {
            Replay(m_json, change, true);
        }
        m_position = replaced->to;
        m_undo.push_back(std::move(*replaced));
    };

    Step step;
    step.mergeToken = mergeToken;
    step.label = label;
    for (const DocEdit& edit : edits)
    {
        std::optional<DocChange> change;
        try
        {
            change = Make(m_json, edit);
        }
        catch (const DocJson::exception&)
        {
            change.reset();
        }
        if (!change)
        {
            for (auto it = step.changes.rbegin(); it != step.changes.rend(); ++it)
            {
                Replay(m_json, *it, false);
            }
            restore();
            return false;
        }
        if (change->before || change->after)
        {
            step.changes.push_back(std::move(*change));
        }
    }
    if (step.changes.empty())
    {
        if (replaced)
        { // dragged back to where it started: no step at all
            ++m_revision;
            return true;
        }
        return false;
    }
    step.from = m_position;
    m_position = m_nextPosition++;
    step.to = m_position;
    m_undo.push_back(std::move(step));
    if (m_undo.size() > MAX_UNDO)
    {
        m_undo.erase(m_undo.begin());
    }
    m_redo.clear();
    ++m_revision;
    return true;
}

bool MapDocument::Set(const std::string& label, const DocPointer& path, DocJson value)
{
    return Apply(label, {DocEdit::Set(path, std::move(value))});
}

bool MapDocument::Insert(const std::string& label, const DocPointer& path, DocJson value)
{
    return Apply(label, {DocEdit::Insert(path, std::move(value))});
}

bool MapDocument::Remove(const std::string& label, const DocPointer& path)
{
    return Apply(label, {DocEdit::Remove(path)});
}

bool MapDocument::Undo()
{
    if (m_undo.empty())
    {
        return false;
    }
    Step step = std::move(m_undo.back());
    m_undo.pop_back();
    for (auto it = step.changes.rbegin(); it != step.changes.rend(); ++it)
    {
        Replay(m_json, *it, false);
    }
    m_position = step.from;
    m_redo.push_back(std::move(step));
    ++m_revision;
    return true;
}

bool MapDocument::Redo()
{
    if (m_redo.empty())
    {
        return false;
    }
    Step step = std::move(m_redo.back());
    m_redo.pop_back();
    for (const DocChange& change : step.changes)
    {
        Replay(m_json, change, true);
    }
    m_position = step.to;
    m_undo.push_back(std::move(step));
    ++m_revision;
    return true;
}

const DocJson& MapDocument::Entities() const
{
    static const DocJson EMPTY = DocJson::array();
    const auto it = m_json.find("entities");
    return it != m_json.end() && it->is_array() ? *it : EMPTY;
}

std::optional<std::size_t> MapDocument::FindEntity(const std::string& id) const
{
    const DocJson& list = Entities();
    for (std::size_t i = 0; i < list.size(); ++i)
    {
        if (list[i].is_object())
        {
            const auto it = list[i].find("id");
            if (it != list[i].end() && it->is_string() && it->get_ref<const std::string&>() == id)
            {
                return i;
            }
        }
    }
    return std::nullopt;
}

DocPointer MapDocument::EntityPath(std::size_t index)
{
    return DocPointer("/entities") / index;
}

} // namespace tg::edit
