#include "ps3rec/codegen.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>

#include "ps3rec/spu_gen.hpp"
#include <sstream>

#include "emit.hpp"

#if defined(_WIN32)
#include <direct.h>
#else
#include <sys/stat.h>
#endif

namespace ps3rec
{
namespace
{
bool make_dirs(const std::string& path)
{
    std::string cur;
    for (size_t i = 0; i <= path.size(); i++)
    {
        if (i == path.size() || path[i] == '/' || path[i] == '\\')
        {
            if (!cur.empty() && cur != "." && cur.back() != ':')
            {
#if defined(_WIN32)
                _mkdir(cur.c_str());
#else
                mkdir(cur.c_str(), 0777);
#endif
            }
        }
        if (i < path.size())
            cur += path[i];
    }
    return true;
}

bool write_text(const std::string& path, const std::string& text)
{
    std::ofstream o(path, std::ios::binary);
    if (!o)
        return false;
    o << text;
    return bool(o);
}

std::string hex8(uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "%08X", v);
    return b;
}

std::string func_name(const std::string& mod, uint32_t a) { return "f_" + mod + "_" + hex8(a); }

std::string to_upper_ident(const std::string& s)
{
    std::string r;
    for (char ch : s)
        r += (std::isalnum(static_cast<unsigned char>(ch)) ? ch : '_');
    return r;
}
} // namespace

bool Layout::load(const std::string& path, std::string& err)
{
    std::ifstream in(path);
    if (!in)
    {
        err = "cannot read " + path;
        return false;
    }
    std::string line, section;
    auto trim = [](std::string s) {
        size_t a = s.find_first_not_of(" \t\r");
        size_t b = s.find_last_not_of(" \t\r");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    while (std::getline(in, line))
    {
        size_t h = line.find('#');
        if (h != std::string::npos)
            line.resize(h);
        line = trim(line);
        if (line.empty())
            continue;
        if (line[0] == '[')
        {
            section = line.substr(1, line.find(']') - 1);
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos)
        {
            err = "bad line in " + path + ": " + line;
            return false;
        }
        std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        auto num = [&](const std::string& s) { return uint32_t(std::strtoul(s.c_str(), nullptr, 0)); };
        if (section == "layout")
        {
            if (k == "first_base") first_base = num(v);
            else if (k == "align") align = num(v);
            else if (k == "gap") gap = num(v);
            else if (k == "order")
            {
                order.clear();
                std::string cur;
                for (char ch : v)
                {
                    if (ch == '"' || ch == '[' || ch == ']' || ch == ' ')
                        continue;
                    if (ch == ',')
                    {
                        if (!cur.empty()) order.push_back(cur);
                        cur.clear();
                    }
                    else
                        cur += ch;
                }
                if (!cur.empty()) order.push_back(cur);
            }
            else
            {
                err = "unknown key in [layout]: " + k;
                return false;
            }
        }
        else if (section == "bases")
            bases[k] = num(v);
        else
        {
            err = "key outside a known section: " + k;
            return false;
        }
    }
    return true;
}

#if defined(_WIN32)
#include <windows.h>
static std::vector<std::string> scan_prx(const std::string& dir)
{
    std::vector<std::string> out;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "/*.prx").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return out;
    do
        out.push_back(fd.cFileName);
    while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}
#else
#include <dirent.h>
static std::vector<std::string> scan_prx(const std::string& dir)
{
    std::vector<std::string> out;
    if (DIR* d = opendir(dir.c_str()))
    {
        while (dirent* e = readdir(d))
        {
            std::string n = e->d_name;
            if (n.size() > 4 && n.substr(n.size() - 4) == ".prx")
                out.push_back(n);
        }
        closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}
#endif

bool generate(const GenOptions& opt, GenReport& report, std::string& err)
{
    NidDb nids;
    if (!opt.nids_path.empty() ? !nids.load(opt.nids_path) : !nids.load_default())
        std::fprintf(stderr, "ps3-gen: warning: NID names not available (config/nids.txt), imports stay unnamed\n");

    Layout layout;
    {
        std::string lp = opt.layout_path;
#ifdef PS3REC_CONFIG_DIR
        if (lp.empty())
            lp = std::string(PS3REC_CONFIG_DIR) + "/modules.toml";
#endif
        std::string e;
        if (!lp.empty() && !layout.load(lp, e))
            std::fprintf(stderr, "ps3-gen: warning: %s (default layout used)\n", e.c_str());
    }

    // 1. parse every module
    std::vector<LoadedModule> mods;
    auto add_module = [&](const std::string& rel) -> bool {
        mods.emplace_back();
        LoadedModule& lm = mods.back();
        lm.rel_path = rel;
        std::string e;
        if (!lm.mod.parse(opt.game_dir + "/" + rel, e))
        {
            err = rel + ": " + e;
            return false;
        }
        return true;
    };
    if (!add_module("USRDIR/EBOOT.elf"))
        return false;
    for (const std::string& n : scan_prx(opt.game_dir + "/USRDIR/MODULE"))
        if (!add_module("USRDIR/MODULE/" + n))
            return false;

    // 2. placement
    {
        std::vector<LoadedModule*> prx;
        for (auto& lm : mods)
        {
            if (!lm.mod.is_prx())
            {
                lm.base = 0x10000;
                {
                    uint64_t lo = ~0ull;
                    for (const Phdr& h : lm.mod.phdrs)
                        if (h.type == PT_LOAD && h.memsz)
                            lo = std::min<uint64_t>(lo, h.vaddr);
                    lm.base = uint32_t(lo & ~0xFFFFull);
                }
            }
            else
                prx.push_back(&lm);
        }
        std::stable_sort(prx.begin(), prx.end(), [&](LoadedModule* a, LoadedModule* b) {
            auto rank = [&](const std::string& n) {
                auto it = std::find(layout.order.begin(), layout.order.end(), n);
                return it == layout.order.end() ? layout.order.size() : size_t(it - layout.order.begin());
            };
            size_t ra = rank(a->mod.name), rb = rank(b->mod.name);
            return ra != rb ? ra < rb : a->mod.name < b->mod.name;
        });
        uint32_t next = layout.first_base;
        for (LoadedModule* lm : prx)
        {
            auto it = layout.bases.find(lm->mod.name);
            lm->base = it != layout.bases.end() ? it->second : next;
            uint32_t ext = lm->mod.extent();
            uint32_t end = lm->base + ext + layout.gap;
            end = (end + layout.align - 1) & ~(layout.align - 1);
            next = std::max(next, end);
        }
        // overlap check
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        for (auto& lm : mods)
            ranges.emplace_back(lm.base, lm.base + lm.mod.extent());
        std::sort(ranges.begin(), ranges.end());
        for (size_t i = 1; i < ranges.size(); i++)
            if (ranges[i].first < ranges[i - 1].second)
            {
                err = "module address ranges overlap (check config/modules.toml)";
                return false;
            }
    }

    // 3. images, variable imports, analysis
    for (auto& lm : mods)
    {
        lm.image = lm.mod.build_image(lm.base);
        if (!lm.image.errors.empty())
        {
            err = lm.mod.name + ": " + lm.image.errors[0];
            return false;
        }
    }
    // Imported variables (libc tables, ...) and imported functions whose address the program takes are patched into the code and
    // data that reference them by the loader when it binds the import, not by the PRX relocations. The translated code embeds
    // those immediates, so patch before translating. An import that no game module exports is bound by the run-time to an HLE
    // block or descriptor; the code references to it cannot be translated (reported as a warning).
    {
        // (nid, is_var) -> library -> absolute address of the variable / function descriptor
        std::map<std::pair<uint32_t, bool>, std::map<std::string, uint32_t>> exported;
        for (auto& lm : mods)
            for (const Export& e : lm.mod.exports)
                if (!e.library.empty())
                    exported[{ e.nid, e.is_var }][e.library] = (lm.mod.is_prx() ? lm.base : 0) + e.addr;
        for (auto& lm : mods)
            for (const Import& im : lm.mod.imports)
            {
                if (!im.refs)
                    continue;
                auto it = exported.find({ im.nid, im.is_var });
                if (it == exported.end())
                {
                    for (const ImportRef& r : lm.mod.import_refs(im))
                        if (r.type != 1)
                            report.unresolved_import_code_refs[{ im.library, im.nid }]++;
                    continue;
                }
                auto lib = it->second.find(im.library);
                const uint32_t addr = lib != it->second.end() ? lib->second : it->second.begin()->second;
                if (!lm.mod.patch_import(lm.image, im, addr))
                {
                    err = lm.mod.name + ": " + lm.image.errors.back();
                    return false;
                }
            }
    }
    for (auto& lm : mods)
        lm.analysis = analyse(lm.mod, lm.image);

    // 4. linkage report: which imports are exported by a game module, which have SDK names
    std::map<std::pair<std::string, uint32_t>, std::string> game_exports;
    for (auto& lm : mods)
        for (const Export& e : lm.mod.exports)
            game_exports[{ e.library, e.nid }] = lm.mod.name;
    for (auto& lm : mods)
        for (const Import& im : lm.mod.imports)
        {
            ImportUse& u = report.imports[{ im.library, im.nid }];
            u.library = im.library;
            u.nid = im.nid;
            u.name = nids.name(im.nid);
            u.named = !u.name.empty();
            u.modules.insert(lm.mod.name);
            u.resolved_in_game = game_exports.count({ im.library, im.nid }) != 0;
        }

    if (opt.analyse_only)
    {
        for (auto& lm : mods)
        {
            ModuleReport mr;
            mr.name = lm.mod.name;
            mr.base = lm.base;
            mr.size = lm.mod.extent();
            mr.stats = lm.analysis.stats;
            mr.functions = lm.analysis.stats.functions;
            mr.instructions = lm.analysis.stats.instructions;
            mr.jump_tables_resolved = lm.analysis.stats.jump_tables_resolved;
            mr.jump_tables_unresolved = lm.analysis.stats.jump_tables_unresolved;
            mr.indirect_tail_calls = lm.analysis.stats.indirect_tail_calls;
            mr.indirect_calls = lm.analysis.stats.indirect_calls;
            for (const Import& im : lm.mod.imports)
            {
                mr.imports++;
                mr.imports_named += !nids.name(im.nid).empty();
            }
            report.modules.push_back(mr);
        }
        return true;
    }

    // 5. emit
    make_dirs(opt.out_dir);
    std::string modules_cpp = "// generated by ps3-gen\n#include <ps3rt/abi.hpp>\n\n";
    std::string cmake = "# generated by ps3-gen: add_subdirectory() this folder; it defines the library `ps3game_generated`\n";
    cmake += "cmake_minimum_required(VERSION 3.20)\nadd_library(ps3game_generated STATIC\n    modules.cpp\n";
    std::vector<std::string> desc_names;
    std::string desc_decls;

    for (auto& lm : mods)
    {
        if (!opt.only.empty() && std::find(opt.only.begin(), opt.only.end(), lm.mod.name) == opt.only.end())
            continue;
        const Module& m = lm.mod;
        const Analysis& A = lm.analysis;
        const std::string mname = to_upper_ident(m.name);
        ModuleReport mr;
        mr.name = m.name;
        mr.base = lm.base;
        mr.size = m.extent();
        mr.stats = A.stats;
        mr.functions = A.stats.functions;
        mr.jump_tables_resolved = A.stats.jump_tables_resolved;
        mr.jump_tables_unresolved = A.stats.jump_tables_unresolved;
        mr.indirect_tail_calls = A.stats.indirect_tail_calls;
        mr.indirect_calls = A.stats.indirect_calls;
        for (const Import& im : m.imports)
        {
            mr.imports++;
            mr.imports_named += !nids.name(im.nid).empty();
        }

        // header with all declarations
        std::string header = "// generated by ps3-gen: " + m.name + "\n#pragma once\n#include <ps3rt/abi.hpp>\n\n";
        for (auto& [e, f] : A.functions)
            header += "PPC_EXTERN_FUNC(" + func_name(mname, e) + ");\n";
        write_text(opt.out_dir + "/" + mname + ".h", header);
        mr.generated_bytes += header.size();

        auto name_of = [&](uint32_t a) -> std::string { return A.functions.count(a) ? func_name(mname, a) : std::string(); };

        // function bodies, split into files
        std::string chunk;
        size_t in_chunk = 0, file_index = 0;
        auto flush = [&]() {
            if (chunk.empty())
                return;
            std::string path = mname + "_" + std::to_string(file_index) + ".cpp";
            std::string text = "// generated by ps3-gen: " + m.name + "\n#include \"" + mname + ".h\"\n#include <cmath>\n\n" + chunk;
            write_text(opt.out_dir + "/" + path, text);
            cmake += "    " + path + "\n";
            mr.generated_bytes += text.size();
            mr.files++;
            file_index++;
            chunk.clear();
            in_chunk = 0;
        };
        for (auto& [e, f] : A.functions)
        {
            ppu::FunctionSpec spec;
            spec.name = func_name(mname, e);
            spec.base = e;
            spec.comments = opt.comments;
            spec.func_name = name_of;
            for (uint32_t a = e; a < f.end; a += 4)
            {
                const uint8_t* p = &lm.image.mem[a - lm.image.base];
                spec.words.push_back(uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]);
            }
            for (auto& [addr, jt] : A.jump_tables)
                if (addr >= e && addr < f.end)
                {
                    spec.jump_tables[addr] = jt.targets;
                    if (jt.table >= e && jt.table < f.end)
                        spec.data.emplace_back(jt.table, jt.table + 4 * jt.count);
                }
            if (A.functions.count(f.end))
                spec.fallthrough = func_name(mname, f.end);
            ppu::FunctionStats st;
            ppu::emit_function(spec, chunk, &st);
            chunk += "\n";
            mr.instructions += st.insns;
            mr.unimplemented_insns += st.unimplemented;
            for (auto& [k, v] : st.unimplemented_what)
                mr.unimplemented_what[k] += v;
            for (auto& n : st.notes)
                if (mr.notes.size() < 20)
                    mr.notes.push_back(n);
            if (++in_chunk >= opt.functions_per_file)
                flush();
        }
        flush();

        // module table
        std::string tbl = "// generated by ps3-gen: " + m.name + "\n#include \"" + mname + ".h\"\n\n";
        tbl += "static const PS3FuncMapping kFuncs[] = {\n";
        for (auto& [e, f] : A.functions)
            tbl += "    { 0x" + hex8(e) + ", " + func_name(mname, e) + " },\n";
        tbl += "};\n\n";
        uint32_t entry = 0, entry_opd = m.entry_opd() ? m.entry_opd() + (m.is_prx() ? lm.base : 0) : 0;
        if (entry_opd)
        {
            const uint8_t* p = &lm.image.mem[entry_opd - lm.image.base];
            entry = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
        }
        char buf[512];
        std::snprintf(buf, sizeof buf,
                      "extern const PS3ModuleDesc ps3gen_desc_%s = { \"%s\", \"%s\", %s, 0x%XU, 0x%XU, 0x%XU, 0x%XU, %lluULL, 0x%llXULL, kFuncs, sizeof(kFuncs) / sizeof(kFuncs[0]), 0x%XU };\n",
                      mname.c_str(), m.name.c_str(), lm.rel_path.c_str(), m.is_prx() ? "PS3_MODULE_PRX" : "PS3_MODULE_EXEC", lm.base,
                      m.extent(), entry, A.toc, (unsigned long long)m.file.size(), (unsigned long long)m.file_hash, entry_opd);
        tbl += buf;
        write_text(opt.out_dir + "/" + mname + "_table.cpp", tbl);
        cmake += "    " + mname + "_table.cpp\n";
        mr.generated_bytes += tbl.size();
        desc_decls += "extern const PS3ModuleDesc ps3gen_desc_" + mname + ";\n";
        desc_names.push_back("&ps3gen_desc_" + mname);
        report.modules.push_back(mr);
    }
    // SPU images embedded in the modules: translated blocks, registered by a static initialiser of modules.cpp
    std::vector<SpuBlockSource> spu_blocks;
    for (auto& lm : mods)
    {
        std::vector<SpuBlockSource> found = find_spu_blocks(lm.mod.file.data(), lm.mod.file.size());
        spu_blocks.insert(spu_blocks.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
    }
    const std::vector<std::string> spu_files = write_spu_sources(opt.out_dir, spu_blocks);
    for (size_t i = 0; i < spu_files.size(); ++i)
    {
        cmake += "    " + spu_files[i] + ".cpp\n";
        desc_decls += "void ps3gen_spu_reg_" + std::to_string(i) + "();\n";
    }
    if (!spu_files.empty())
    {
        desc_decls += "static const bool ps3gen_spu_registered = (";
        for (size_t i = 0; i < spu_files.size(); ++i)
            desc_decls += "ps3gen_spu_reg_" + std::to_string(i) + "(), ";
        desc_decls += "true);\n";
    }

    modules_cpp += desc_decls + "\nextern \"C\" {\nconst PS3ModuleDesc* const ps3gen_modules[] = { ";
    for (auto& n : desc_names)
        modules_cpp += n + ", ";
    modules_cpp += "nullptr };\nconst size_t ps3gen_module_count = " + std::to_string(desc_names.size()) + ";\n}\n";
    write_text(opt.out_dir + "/modules.cpp", modules_cpp);
    cmake += ")\ntarget_include_directories(ps3game_generated PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})\n";
    cmake += "if(TARGET ps3rt_abi)\n  target_link_libraries(ps3game_generated PUBLIC ps3rt_abi)\nendif()\n";
    cmake += "if(NOT MSVC)\n  target_compile_options(ps3game_generated PRIVATE -O1 -w)\nelse()\n  target_compile_options(ps3game_generated PRIVATE /bigobj /w)\nendif()\n";
    if (!spu_files.empty())
    {
        cmake += "target_link_libraries(ps3game_generated PUBLIC ps3rt_spu)\n";
        // SPU code is the hot path (video and audio decoding, geometry): -O3 for the lane loops, SSSE3 so that shufb inlines, AVX2 (PS3RT_SPU_AVX2)
        // because a movie decoder needs it to keep up with real time on a 2015 processor; no FMA, which would change float results
        cmake += "if(NOT MSVC)\n  set(PS3RT_SPU_BLOCK_OPTIONS -O3 -frounding-math)\n";
        cmake += "  if(CMAKE_SYSTEM_PROCESSOR MATCHES \"x86_64|AMD64\")\n    list(APPEND PS3RT_SPU_BLOCK_OPTIONS -mssse3)\n    option(PS3RT_SPU_AVX2 \"Compile the translated SPU code for AVX2 processors (Haswell, 2013, and later)\" ON)\n"
                "    if(PS3RT_SPU_AVX2)\n      list(APPEND PS3RT_SPU_BLOCK_OPTIONS -mavx2 -mbmi -mbmi2 -mlzcnt -mpopcnt -ffp-contract=off)\n    endif()\n  endif()\n";
        cmake += "  set_source_files_properties(";
        for (const std::string& f : spu_files)
            cmake += f + ".cpp ";
        cmake += "PROPERTIES COMPILE_OPTIONS \"${PS3RT_SPU_BLOCK_OPTIONS}\")\nendif()\n";
    }
    write_text(opt.out_dir + "/CMakeLists.txt", cmake);

    // layout used, for the record
    std::string lay = "# placement used by this translation (the run-time maps the modules at these addresses)\n[bases]\n";
    for (auto& lm : mods)
    {
        char b[96];
        std::snprintf(b, sizeof b, "%s = 0x%08X\n", lm.mod.name.c_str(), lm.base);
        lay += b;
    }
    write_text(opt.out_dir + "/layout.toml", lay);
    return true;
}

std::string format_report(const GenReport& r)
{
    std::ostringstream o;
    char b[512];
    size_t tf = 0, ti = 0, tb = 0, tu = 0;
    o << "module            base      size      functions instructions  tables(res/unres) indir.tail  unimpl   generated\n";
    for (const ModuleReport& m : r.modules)
    {
        std::snprintf(b, sizeof b, "%-16s 0x%08X 0x%07X %9zu %12zu  %9zu/%-6zu %10zu %7zu %10zu\n", m.name.c_str(), m.base, m.size, m.functions,
                      m.instructions, m.jump_tables_resolved, m.jump_tables_unresolved, m.indirect_tail_calls, m.unimplemented_insns,
                      m.generated_bytes);
        o << b;
        tf += m.functions; ti += m.instructions; tb += m.generated_bytes; tu += m.unimplemented_insns;
    }
    std::snprintf(b, sizeof b, "total: %zu functions, %zu instructions, %zu bytes generated, %zu untranslated instructions\n", tf, ti, tb, tu);
    o << b;
    std::map<std::string, size_t> what;
    for (const ModuleReport& m : r.modules)
        for (auto& [k, v] : m.unimplemented_what)
            what[k] += v;
    for (auto& [k, v] : what)
        o << "  untranslated: " << k << " x" << v << "\n";
    for (const ModuleReport& m : r.modules)
        for (auto& n : m.notes)
            o << "  " << m.name << ": " << n << "\n";
    return o.str();
}
} // namespace ps3rec
