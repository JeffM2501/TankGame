// The browser's side of client/Browser.h's data files: models and map
// textures, downloaded when needed into the page's file system.
//
// In a package (tools/package.py web) the page has a table of them, in
// Module.files: { "data/models/x.glb": { url, size, hash } }, where size and
// hash are those of the desktop's file, which the package made smaller. A
// development build has no table, and the server has the files as they are.

#include "client/Browser.h"
#include "core/DataFiles.h"

#include <emscripten.h>

// clang-format off

EM_JS(void, DataFilesInit, (), {
    const table = Module["files"];
    const jobs = new Map(); // path -> the download under way
    const data = Module["dataFiles"] = {
        entry(path) {
            if (table) {
                return table[path.slice(1)];
            }
            const ours = (path.startsWith("/data/models/") && path.endsWith(".glb")) ||
                         (path.startsWith("/data/textures/") && path.endsWith(".png"));
            return ours ? { url: path.slice(1) } : undefined;
        },
        here: (path) => FS.analyzePath(path).exists,
        // Settles once the file is there or has failed, and never throws.
        get(path, priority) {
            const entry = data.entry(path);
            if (!entry || data.here(path)) {
                return Promise.resolve();
            }
            if (!jobs.has(path)) {
                const load = async () => {
                    const reply = await fetch(entry.url, { priority });
                    if (!reply.ok) {
                        throw new Error("HTTP " + reply.status);
                    }
                    const bytes = new Uint8Array(await reply.arrayBuffer());
                    FS.mkdirTree(path.slice(0, path.lastIndexOf("/")));
                    FS.writeFile(path, bytes, { canOwn: true });
                };
                // Once more after a moment, as connections do break.
                const again = () => new Promise((done) => setTimeout(done, 1000)).then(load);
                jobs.set(path, load().catch(again)
                    .catch((why) => console.warn("can't download " + path + ": " + why.message))
                    .finally(() => jobs.delete(path)));
            }
            return jobs.get(path);
        },
        busy: (path) => jobs.has(path),
        // The rest, a few at a time, while the player is in the menu.
        async getAll() {
            const paths = Object.keys(table || {}).map((name) => "/" + name);
            const worker = async () => {
                while (paths.length > 0) {
                    await data.get(paths.shift(), "low");
                }
            };
            await Promise.all([worker(), worker(), worker(), worker()]);
        },
    };
});

EM_JS(bool, DataFileKnown, (const char* path), {
    return Module["dataFiles"].entry(UTF8ToString(path)) !== undefined;
});

EM_JS(void, DataFileStart, (const char* path), {
    Module["dataFiles"].get(UTF8ToString(path), "high");
});

EM_JS(bool, DataFileBusy, (const char* path), {
    return Module["dataFiles"].busy(UTF8ToString(path));
});

EM_ASYNC_JS(void, DataFileWait, (const char* path), {
    await Module["dataFiles"].get(UTF8ToString(path), "high");
});

EM_JS(void, DataFilesGetAll, (), {
    if (!(navigator.connection && navigator.connection.saveData)) {
        Module["dataFiles"].getAll();
    }
});

EM_JS(bool, DataFileStandsFor, (const char* path, double size, const char* hash), {
    const entry = Module["dataFiles"].entry(UTF8ToString(path));
    return !!entry && entry.size === size && entry.hash === UTF8ToString(hash);
});
EM_JS_DEPS(datafiles, "$FS,$UTF8ToString");

// clang-format on

namespace tg::client::browser
{

void UseDataFiles()
{
    DataFilesInit();
    SetDataFileSource({[](const std::filesystem::path& file)
                       {
                           return DataFileKnown(file.c_str());
                       },
                       [](const std::filesystem::path& file)
                       {
                           DataFileWait(file.c_str());
                       }});
}

void StartDataFile(const std::filesystem::path& file)
{
    DataFileStart(file.c_str());
}

bool DataFileComing(const std::filesystem::path& file)
{
    return DataFileBusy(file.c_str());
}

void StartRestOfDataFiles()
{
    DataFilesGetAll();
}

bool StandsFor(const std::filesystem::path& file, std::uint64_t size, const ContentHash& hash)
{
    return DataFileStandsFor(file.c_str(), static_cast<double>(size), hash.ToHex().c_str());
}

} // namespace tg::client::browser
