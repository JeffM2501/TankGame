// SPIR-V file -> WGSL on stdout, with Taint. (Its own spv2wgsl reads stdin in
// text mode, which mangles SPIR-V on Windows.)
#include <taint.h>

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char** argv)
{
    FILE* file = argc == 2 ? fopen(argv[1], "rb") : NULL;
    if (!file)
    {
        fprintf(stderr, "usage: spv2wgsl_file FILE.spv\n");
        return 2;
    }
    fseek(file, 0, SEEK_END);
    const size_t size = (size_t)ftell(file);
    rewind(file);
    uint32_t* code = malloc(size);
    if (!code || fread(code, 1, size, file) != size)
    {
        return 2;
    }
    fclose(file);
    TaintOptions* options = taint_options_create();
    taint_options_set_bool(options, TAINT_OPT_WGSL_ALLOW_NON_UNIFORM_DERIVATIVES, true);
    TaintModule* module = taint_spirv_to_wgsl(size / 4, code, options);
    const char* diagnostics = module ? taint_module_get_diagnostics(module, NULL) : "out of memory";
    const char* wgsl = module ? taint_module_get_wgsl(module, NULL) : NULL;
    if (diagnostics)
    {
        fprintf(stderr, "%s\n", diagnostics);
    }
    if (wgsl)
    {
        puts(wgsl);
    }
    return wgsl ? 0 : 1;
}
