#pragma once

// A map (or prefab) file open in the editor. The file is kept as JSON in its
// own key order, unknown fields and all, so saving writes back exactly what
// was loaded plus the edits. Every edit is a list of changes at JSON pointers;
// each one is recorded so it can be undone and redone.

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tg::edit {

using DocJson = nlohmann::ordered_json;
using DocPointer = DocJson::json_pointer;

// An edit to make: set a value (a missing key is added), insert into an
// array at an index ("-" for the end) or remove an array element or key.
struct DocEdit {
    enum class Kind { Set, Insert, Remove };
    Kind kind = Kind::Set;
    DocPointer path;
    DocJson value;

    static DocEdit set(DocPointer path, DocJson value) { return {Kind::Set, std::move(path), std::move(value)}; }
    static DocEdit insert(DocPointer path, DocJson value) { return {Kind::Insert, std::move(path), std::move(value)}; }
    static DocEdit remove(DocPointer path) { return {Kind::Remove, std::move(path), nullptr}; }
};

// An edit as made: the value at `path` went from `before` to `after`. No
// `before` was an insert; no `after` a removal.
struct DocChange {
    DocPointer path;
    std::optional<DocJson> before;
    std::optional<DocJson> after;
};

class MapDocument {
public:
    inline static constexpr std::size_t kMaxUndo = 500;

    // A new, empty map.
    static MapDocument blank();
    // Text as read from a file. Comments are allowed (and dropped on saving).
    static std::optional<MapDocument> fromText(const std::string& text, std::string* error);
    static std::optional<MapDocument> load(const std::filesystem::path& file, std::string* error);

    // The file as it is saved: two-space indents and a final newline.
    [[nodiscard]] std::string text() const;
    // Writes the file and marks the document saved.
    bool save(const std::filesystem::path& file, std::string* error);

    [[nodiscard]] const DocJson& json() const { return m_json; }
    [[nodiscard]] const std::filesystem::path& path() const { return m_path; }
    void setPath(std::filesystem::path path) { m_path = std::move(path); }

    // Makes edits, in order, as one undoable step called `label`. Edits that
    // change nothing are dropped. Returns false, changing nothing, if nothing
    // is left or an edit does not fit the document (a missing parent, an
    // index out of range, removing what is not there).
    bool apply(const std::string& label, const std::vector<DocEdit>& edits);
    // The same, but if the last step was made with the same non-zero token
    // (and nothing was undone since), this replaces it: a drag stays one step
    // however often it updates. The edits are made from the state before it.
    bool apply(const std::string& label, const std::vector<DocEdit>& edits, std::uint64_t mergeToken);
    // Undoes the last step if it was made with this token (a cancelled drag).
    bool cancel(std::uint64_t mergeToken);
    // Shorthands for one change.
    bool set(const std::string& label, const DocPointer& path, DocJson value);
    bool insert(const std::string& label, const DocPointer& path, DocJson value);
    bool remove(const std::string& label, const DocPointer& path);

    // Makes edits as part of the file as loaded: no undo step, and the
    // document stays saved (the edits are written with the next save). For
    // what the editor fills in on opening, such as a graph's node positions.
    bool applyAsLoaded(const std::vector<DocEdit>& edits);

    bool undo();
    bool redo();
    [[nodiscard]] bool canUndo() const { return !m_undo.empty(); }
    [[nodiscard]] bool canRedo() const { return !m_redo.empty(); }
    [[nodiscard]] std::string undoLabel() const { return m_undo.empty() ? std::string() : m_undo.back().label; }
    [[nodiscard]] std::string redoLabel() const { return m_redo.empty() ? std::string() : m_redo.back().label; }

    // Changed since it was loaded or last saved (undoing back to there clears it).
    [[nodiscard]] bool dirty() const { return m_savedAt != m_position; }
    // Goes up with every change, undo and redo.
    [[nodiscard]] std::uint64_t revision() const { return m_revision; }

    // The "entities" list, or an empty array if there is none.
    [[nodiscard]] const DocJson& entities() const;
    [[nodiscard]] std::size_t entityCount() const { return entities().size(); }
    // The index of the entity with this "id", if any.
    [[nodiscard]] std::optional<std::size_t> findEntity(const std::string& id) const;
    static DocPointer entityPath(std::size_t index);

private:
    struct Step {
        std::string label;
        std::vector<DocChange> changes;
        std::uint64_t from = 0, to = 0; // m_position before and after
        std::uint64_t mergeToken = 0;
    };

    // Makes one edit and returns what it did (with no `before` and no `after`
    // if it changed nothing), or nullopt if it does not fit.
    static std::optional<DocChange> make(DocJson& json, const DocEdit& edit);
    // Puts a change's `to` side in place of its `from` side.
    static void replay(DocJson& json, const DocChange& change, bool forward);

    DocJson m_json;
    std::filesystem::path m_path;
    std::vector<Step> m_undo;
    std::vector<Step> m_redo;
    std::uint64_t m_position = 0; // which edit state the document is in
    std::uint64_t m_nextPosition = 1;
    std::uint64_t m_savedAt = 0;
    std::uint64_t m_revision = 0;
    bool m_crlf = false; // the file had Windows line endings: saving keeps them
};

} // namespace tg::edit
