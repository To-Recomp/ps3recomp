// ps3-gen <PS3_GAME dir> <out dir> [options]: translate a plain PS3 game to C++ for the run-time.
//   --module NAME      translate only this module (repeatable); all modules are always analysed for linkage
//   --analyse-only     print the analysis, write nothing
//   --no-comments      do not keep the per-instruction disassembly comments
//   --imports          list the imports that no SDK name or game module explains, and the SPU/GPU-relevant ones
//   --nids FILE --layout FILE   override config/nids.txt and config/modules.toml
#include <cstdio>
#include <cstring>
#include <string>

#include "ps3rec/codegen.hpp"

using namespace ps3rec;

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: ps3-gen <PS3_GAME dir> <out dir> [--module NAME]... [--analyse-only] [--no-comments] [--imports] [--nids F] [--layout F]\n");
        return 2;
    }
    GenOptions opt;
    opt.game_dir = argv[1];
    opt.out_dir = argv[2];
    bool imports = false;
    for (int i = 3; i < argc; i++)
    {
        std::string a = argv[i];
        if (a == "--module" && i + 1 < argc) opt.only.push_back(argv[++i]);
        else if (a == "--analyse-only") opt.analyse_only = true;
        else if (a == "--no-comments") opt.comments = false;
        else if (a == "--imports") imports = true;
        else if (a == "--nids" && i + 1 < argc) opt.nids_path = argv[++i];
        else if (a == "--layout" && i + 1 < argc) opt.layout_path = argv[++i];
        else
        {
            std::fprintf(stderr, "ps3-gen: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    GenReport rep;
    std::string err;
    if (!generate(opt, rep, err))
    {
        std::fprintf(stderr, "ps3-gen: %s\n", err.c_str());
        return 1;
    }
    std::fputs(format_report(rep).c_str(), stdout);
    for (auto& [key, n] : rep.unresolved_import_code_refs)
        std::printf("warning: import %s 0x%08x is not exported by a game module: %u code references stay unpatched\n", key.first.c_str(),
                    key.second, n);
    if (imports || opt.analyse_only)
    {
        size_t total = 0, named = 0, in_game = 0, unresolved = 0;
        std::string unresolved_list, gpu_spu;
        for (auto& [key, u] : rep.imports)
        {
            total++;
            named += u.named;
            in_game += u.resolved_in_game;
            if (!u.named && !u.resolved_in_game)
            {
                unresolved++;
                char b[160];
                std::snprintf(b, sizeof b, "  unresolved: %s 0x%08x (used by", u.library.c_str(), u.nid);
                unresolved_list += b;
                for (auto& m : u.modules)
                    unresolved_list += " " + m;
                unresolved_list += ")\n";
            }
            const std::string& n = u.name;
            if (n.rfind("cellSpurs", 0) == 0 || n.rfind("sys_spu", 0) == 0 || n.rfind("cellGcm", 0) == 0 || n.rfind("cellSpu", 0) == 0 || n.rfind("sys_raw_spu", 0) == 0 ||
                u.library.rfind("cellGcm", 0) == 0 || u.library.rfind("cellSpurs", 0) == 0)
            {
                gpu_spu += "  " + u.library + "::" + (n.empty() ? "<unnamed>" : n) + " (";
                for (auto& m : u.modules)
                    gpu_spu += " " + m;
                gpu_spu += " )\n";
            }
        }
        std::printf("\nimports: %zu distinct (library, NID): %zu with an SDK name, %zu exported by a game module, %zu unresolved\n", total, named, in_game, unresolved);
        std::fputs(unresolved_list.c_str(), stdout);
        std::printf("\nSPU / GPU relevant imports:\n%s", gpu_spu.c_str());

    }
    return 0;
}
