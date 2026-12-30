// Prints the content hash (core/Hash.h) of each file named, one per line.
// tools/package.py web runs it in Node, to note the hashes of the models it
// makes smaller.

#include "core/Hash.h"

#include <cstdio>

int main(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i)
    {
        const auto hash = tg::HashFile(argv[i]);
        if (!hash)
        {
            std::fprintf(stderr, "filehash: cannot read %s\n", argv[i]);
            return 1;
        }
        std::printf("%s\n", hash->ToHex().c_str());
    }
    return 0;
}
