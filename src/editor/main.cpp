// Editor placeholder. The integrated map/model/node-graph editor arrives in
// Phase 10; for now this validates JSON data files given on the command line.

#include "core/Json.h"
#include "core/Log.h"
#include "core/Version.h"

int main(int argc, char** argv)
{
    tg::log::init("editor");
    TG_INFO("{} editor {} (placeholder)", tg::kGameName, tg::kVersionString);

    int failures = 0;
    for (int i = 1; i < argc; ++i) {
        std::string error;
        if (tg::loadJsonFile(argv[i], &error))
            TG_INFO("ok: {}", argv[i]);
        else {
            TG_ERROR("{}", error);
            ++failures;
        }
    }
    return failures == 0 ? 0 : 1;
}
