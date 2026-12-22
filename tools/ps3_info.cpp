// ps3-info <elf|prx> [--relocs] [--nid NAME]   : print the structure of a plain PS3 executable.
//        ps3-info nid <name>...                 : print the NID of function names.
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>

#include "ps3rec/elf.hpp"
#include "ps3rec/nid.hpp"

using namespace ps3rec;

static const char* segment_type_name(uint32_t t)
{
    switch (t)
    {
    case PT_LOAD: return "LOAD";
    case PT_TLS: return "TLS";
    case PT_PROCESS_PARAM: return "PROCESS_PARAM";
    case PT_PRX_PARAM: return "PRX_PARAM";
    case PT_PRX_RELOC: return "PRX_RELOC";
    default: return "?";
    }
}

int main(int argc, char** argv)
{
    if (argc >= 3 && !std::strcmp(argv[1], "nid"))
    {
        for (int i = 2; i < argc; i++)
            std::printf("0x%08x %s\n", nid_of(argv[i]), argv[i]);
        return 0;
    }
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: ps3-info <elf|prx> [--relocs]\n       ps3-info nid <name>...\n");
        return 2;
    }
    bool show_relocs = argc > 2 && !std::strcmp(argv[2], "--relocs");
    Module m;
    std::string err;
    if (!m.parse(argv[1], err))
    {
        std::fprintf(stderr, "ps3-info: %s: %s\n", argv[1], err.c_str());
        return 1;
    }
    NidDb db;
    if (!db.load_default())
        std::fprintf(stderr, "ps3-info: warning: config/nids.txt not found, NIDs are not named\n");

    std::printf("module        %s (%s)\n", m.name.c_str(), m.is_prx() ? "PRX" : "ET_EXEC");
    std::printf("file          %zu bytes, fnv1a64 %016llx\n", m.file.size(), (unsigned long long)m.file_hash);
    std::printf("entry         0x%llx\n", (unsigned long long)m.entry);
    if (m.is_prx())
        std::printf("module info   '%s' version %u.%u attributes 0x%04x toc 0x%x\n", m.module_name.c_str(), m.module_version[0],
                    m.module_version[1], m.module_attributes, m.info_toc);
    if (m.process_param.present)
        std::printf("process param sdk 0x%08x prio %d stack 0x%x malloc page 0x%x ppc_seg %u version 0x%x\n", m.process_param.sdk_version,
                    m.process_param.primary_prio, m.process_param.primary_stacksize, m.process_param.malloc_pagesize,
                    m.process_param.ppc_seg, m.process_param.version);
    if (m.tls_memsz)
        std::printf("tls           vaddr 0x%x filesz 0x%x memsz 0x%x\n", m.tls_vaddr, m.tls_filesz, m.tls_memsz);
    std::printf("libent        0x%x..0x%x   libstub 0x%x..0x%x\n", m.exports_start, m.exports_end, m.imports_start, m.imports_end);
    std::printf("extent        0x%x bytes (link end 0x%x)\n", m.extent(), m.link_end);

    std::printf("\nsegments:\n");
    for (size_t i = 0; i < m.phdrs.size(); i++)
    {
        const Phdr& h = m.phdrs[i];
        std::printf("  [%zu] %-13s flags 0x%08x off 0x%08llx vaddr 0x%08llx paddr 0x%08llx filesz 0x%08llx memsz 0x%08llx align 0x%llx\n", i,
                    segment_type_name(h.type), h.flags, (unsigned long long)h.offset, (unsigned long long)h.vaddr,
                    (unsigned long long)h.paddr, (unsigned long long)h.filesz, (unsigned long long)h.memsz, (unsigned long long)h.align);
    }

    std::printf("\nexports (%zu):\n", m.exports.size());
    for (const Export& e : m.exports)
        std::printf("  %-28s %s 0x%08x at 0x%08x %s\n", e.library.empty() ? "<module management>" : e.library.c_str(), e.is_var ? "var " : "func",
                    e.nid, e.addr, db.name(e.nid).c_str());

    size_t unresolved = 0;
    std::map<std::string, std::vector<const Import*>> by_lib;
    for (const Import& i : m.imports)
        by_lib[i.library].push_back(&i);
    std::printf("\nimports (%zu in %zu libraries):\n", m.imports.size(), by_lib.size());
    for (auto& [lib, list] : by_lib)
    {
        std::printf("  library %s (%zu)\n", lib.c_str(), list.size());
        for (const Import* i : list)
        {
            const std::string& nm = db.name(i->nid);
            unresolved += nm.empty();
            std::printf("    %s 0x%08x slot 0x%08x stub 0x%08x %s\n", i->is_var ? "var " : "func", i->nid, i->slot, i->stub,
                        nm.empty() ? "??" : nm.c_str());
        }
    }
    std::printf("\nunnamed import NIDs: %zu\n", unresolved);

    std::map<uint32_t, size_t> by_type;
    for (const Reloc& r : m.relocs)
        by_type[r.type]++;
    std::printf("relocations: %zu", m.relocs.size());
    for (auto& [t, n] : by_type)
        std::printf("  type %u: %zu", t, n);
    std::printf("\n");
    if (m.is_prx() || true)
    {
        Image img = m.build_image(m.is_prx() ? 0x01000000 : m.extent() ? uint32_t(m.vaddr_to_offset(0) >= 0 ? 0 : 0x10000) : 0);
        std::printf("image at 0x%08x: %u bytes, %u relocations applied, %zu errors\n", img.base, img.size, img.reloc_applied, img.errors.size());
        for (auto& e : img.errors)
            std::printf("  error: %s\n", e.c_str());
    }
    if (show_relocs)
        for (const Reloc& r : m.relocs)
            std::printf("  reloc 0x%08x type %2u data 0x%llx (seg %u <- %u)\n", r.addr, r.type, (unsigned long long)r.data, r.index_addr, r.index_value);
    return 0;
}
