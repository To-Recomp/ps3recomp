#include "ps3rec/elf.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ps3rec
{
namespace
{
uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }
void put16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }
void put32(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); }
void put64(uint8_t* p, uint64_t v) { put32(p, uint32_t(v >> 32)); put32(p + 4, uint32_t(v)); }

constexpr uint32_t kMgmtFlag = 0x8000;
constexpr uint32_t kLibraryFlag = 0x1;
constexpr uint32_t kRefsFlag = 0x2000;
} // namespace

uint64_t fnv1a64(const uint8_t* data, size_t size)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < size; i++)
    {
        h ^= data[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

bool read_file(const std::string& path, std::vector<uint8_t>& out)
{
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    out.resize(size_t(n));
    size_t got = n ? std::fread(out.data(), 1, size_t(n), f) : 0;
    std::fclose(f);
    return got == size_t(n);
}

int64_t Module::vaddr_to_offset(uint32_t vaddr) const
{
    for (const Phdr& p : phdrs)
        if (p.type == PT_LOAD && vaddr >= p.vaddr && vaddr < p.vaddr + p.filesz)
            return int64_t(p.offset + (vaddr - p.vaddr));
    return -1;
}

bool Module::read32(uint32_t vaddr, uint32_t& out) const
{
    int64_t off = vaddr_to_offset(vaddr);
    if (off < 0 || size_t(off) + 4 > file.size())
        return false;
    out = be32(&file[size_t(off)]);
    return true;
}

bool Module::read_cstr(uint32_t vaddr, std::string& out) const
{
    int64_t off = vaddr_to_offset(vaddr);
    if (off < 0)
        return false;
    out.clear();
    for (size_t i = size_t(off); i < file.size() && file[i]; i++)
        out.push_back(char(file[i]));
    return true;
}

static bool parse_library_table(const Module& m, uint32_t start, uint32_t end, bool imports, std::vector<LibraryEntry>& libs,
                                std::string& err)
{
    for (uint32_t addr = start; addr < end;)
    {
        int64_t off = m.vaddr_to_offset(addr);
        if (off < 0 || size_t(off) + 0x1c > m.file.size())
        {
            err = "library table entry outside the file at link address 0x" + std::to_string(addr);
            return false;
        }
        const uint8_t* p = &m.file[size_t(off)];
        LibraryEntry e;
        e.table_addr = addr;
        e.size = p[0];
        e.version = be16(p + 2);
        e.attributes = be16(p + 4);
        e.num_func = be16(p + 6);
        e.num_var = be16(p + 8);
        e.num_tlsvar = be16(p + 10);
        e.name_addr = be32(p + 16);
        e.nids = be32(p + 20);
        e.addrs = be32(p + 24);
        uint32_t entry_size = e.size ? e.size : 0x2c;
        if (entry_size >= 0x2c && size_t(off) + 0x2c <= m.file.size())
        {
            e.vnids = be32(p + 28);
            e.vstubs = be32(p + 32);
            e.unk4 = be32(p + 36);
            e.unk5 = be32(p + 40);
        }
        else if (entry_size >= 0x24)
        {
            e.vnids = be32(p + 28);
            e.vstubs = be32(p + 32);
        }
        e.management = !imports && !(e.attributes & kLibraryFlag) && (e.attributes & kMgmtFlag);
        if (e.name_addr)
            m.read_cstr(e.name_addr, e.name);
        if (e.num_tlsvar)
        {
            err = "library '" + e.name + "' has TLS variables (not supported)";
            return false;
        }
        libs.push_back(e);
        addr += entry_size;
    }
    return true;
}

static bool collect_exports(Module& m, std::string& err)
{
    for (const LibraryEntry& e : m.export_libs)
    {
        if (!e.management && !(e.attributes & kLibraryFlag))
            continue; // neither flag: skipped by the loader
        for (unsigned i = 0; i < unsigned(e.num_func) + e.num_var; i++)
        {
            Export x;
            x.library = e.management ? std::string() : e.name;
            x.is_var = i >= e.num_func;
            // variables follow the functions in the same NID / address arrays
            bool ok = m.read32(e.nids + 4 * i, x.nid) && m.read32(e.addrs + 4 * i, x.addr);
            if (!ok)
            {
                err = "export table of '" + e.name + "' is outside the file";
                return false;
            }
            m.exports.push_back(x);
        }
    }
    return true;
}

static bool collect_imports(Module& m, std::string& err)
{
    for (const LibraryEntry& e : m.import_libs)
    {
        for (unsigned i = 0; i < e.num_func; i++)
        {
            Import x;
            x.library = e.name;
            x.slot = e.addrs + 4 * i;
            if (!m.read32(e.nids + 4 * i, x.nid) || !m.read32(x.slot, x.stub))
            {
                err = "import table of '" + e.name + "' is outside the file";
                return false;
            }
            if (e.attributes & kRefsFlag)
                m.read32(e.nids + 4 * (e.num_func + i), x.refs);
            m.imports.push_back(x);
        }
        for (unsigned i = 0; i < e.num_var; i++)
        {
            Import x;
            x.library = e.name;
            x.is_var = true;
            x.slot = e.vstubs + 4 * i;
            if (!m.read32(e.vnids + 4 * i, x.nid))
            {
                err = "variable import table of '" + e.name + "' is outside the file";
                return false;
            }
            m.read32(x.slot, x.stub);
            x.refs = x.stub;
            m.imports.push_back(x);
        }
    }
    return true;
}

bool Module::parse(const std::string& file_path, std::string& err)
{
    std::vector<uint8_t> bytes;
    if (!read_file(file_path, bytes))
    {
        err = "cannot read " + file_path;
        return false;
    }
    std::string stem = file_path;
    size_t slash = stem.find_last_of("/\\");
    if (slash != std::string::npos)
        stem = stem.substr(slash + 1);
    size_t dot = stem.find_last_of('.');
    if (dot != std::string::npos)
        stem = stem.substr(0, dot);
    path = file_path;
    return parse_bytes(std::move(bytes), stem, err);
}

bool Module::parse_bytes(std::vector<uint8_t> bytes, const std::string& nm, std::string& err)
{
    file = std::move(bytes);
    name = nm;
    if (file.size() < 64 || std::memcmp(file.data(), "\x7f" "ELF", 4) != 0)
    {
        err = "not an ELF file (is it a SELF/SPRX? only plain ELF/PRX is read)";
        return false;
    }
    if (file[4] != 2 || file[5] != 2)
    {
        err = "not a 64-bit big-endian ELF";
        return false;
    }
    type = be16(&file[16]);
    uint16_t machine = be16(&file[18]);
    if (machine != 21)
    {
        err = "e_machine is not PowerPC64";
        return false;
    }
    if (type != ET_EXEC && type != ET_PRX)
    {
        err = "unsupported e_type 0x" + std::to_string(type);
        return false;
    }
    entry = be64(&file[24]);
    uint64_t phoff = be64(&file[32]);
    uint16_t phentsize = be16(&file[54]);
    uint16_t phnum = be16(&file[56]);
    if (phentsize != 56 || phoff + uint64_t(phnum) * 56 > file.size())
    {
        err = "bad program header table";
        return false;
    }
    file_hash = fnv1a64(file.data(), file.size());
    for (unsigned i = 0; i < phnum; i++)
    {
        const uint8_t* p = &file[phoff + i * 56];
        Phdr h;
        h.type = be32(p);
        h.flags = be32(p + 4);
        h.offset = be64(p + 8);
        h.vaddr = be64(p + 16);
        h.paddr = be64(p + 24);
        h.filesz = be64(p + 32);
        h.memsz = be64(p + 40);
        h.align = be64(p + 48);
        if (h.filesz && (h.offset + h.filesz > file.size()))
        {
            err = "segment " + std::to_string(i) + " exceeds the file";
            return false;
        }
        phdrs.push_back(h);
        if (h.type == PT_LOAD && h.vaddr + h.memsz > 0xFFFFFFFFull)
        {
            err = "segment above 4 GiB";
            return false;
        }
        if (h.type == PT_LOAD)
            link_end = std::max<uint32_t>(link_end, uint32_t(h.vaddr + h.memsz));
    }

    for (const Phdr& h : phdrs)
    {
        if (h.type == PT_TLS)
        {
            tls_vaddr = uint32_t(h.vaddr);
            tls_filesz = uint32_t(h.filesz);
            tls_memsz = uint32_t(h.memsz);
        }
        else if (h.type == PT_PROCESS_PARAM && h.filesz >= 28)
        {
            const uint8_t* p = &file[h.offset];
            process_param.present = true;
            process_param.size = be32(p);
            process_param.magic = be32(p + 4);
            process_param.version = be32(p + 8);
            process_param.sdk_version = be32(p + 12);
            process_param.primary_prio = int32_t(be32(p + 16));
            process_param.primary_stacksize = be32(p + 20);
            process_param.malloc_pagesize = be32(p + 24);
            if (h.filesz >= 32)
                process_param.ppc_seg = be32(p + 28);
            if (process_param.magic != 0x13bcc5f6)
            {
                err = "bad sys_process_param magic";
                return false;
            }
        }
        else if (h.type == PT_PRX_PARAM && h.filesz >= 0x20 && type == ET_EXEC)
        {
            const uint8_t* p = &file[h.offset];
            if (be32(p + 4) != 0x1b434cec)
            {
                err = "bad sys_prx_param magic";
                return false;
            }
            exports_start = be32(p + 16);
            exports_end = be32(p + 20);
            imports_start = be32(p + 24);
            imports_end = be32(p + 28);
        }
    }

    if (type == ET_PRX)
    {
        if (phdrs.empty() || phdrs[0].type != PT_LOAD || !phdrs[0].paddr)
        {
            err = "PRX without module info";
            return false;
        }
        // p_paddr of the first segment is the FILE offset of sys_prx_module_info
        const uint64_t mi_off = phdrs[0].paddr;
        if (mi_off + 0x34 > file.size())
        {
            err = "module info outside the file";
            return false;
        }
        const uint8_t* p = &file[mi_off];
        module_attributes = be16(p);
        module_version[0] = p[2];
        module_version[1] = p[3];
        char nm_buf[29] = {};
        std::memcpy(nm_buf, p + 4, 28);
        module_name = nm_buf;
        info_toc = be32(p + 32);
        exports_start = be32(p + 36);
        exports_end = be32(p + 40);
        imports_start = be32(p + 44);
        imports_end = be32(p + 48);
    }

    if (exports_end > exports_start && !parse_library_table(*this, exports_start, exports_end, false, export_libs, err))
        return false;
    if (imports_end > imports_start && !parse_library_table(*this, imports_start, imports_end, true, import_libs, err))
        return false;
    if (!collect_exports(*this, err) || !collect_imports(*this, err))
        return false;

    for (const Phdr& h : phdrs)
    {
        if (h.type != PT_PRX_RELOC)
            continue;
        std::vector<uint32_t> seg_vaddr;
        for (const Phdr& s : phdrs)
            if (s.type == PT_LOAD)
                seg_vaddr.push_back(uint32_t(s.vaddr));
        for (uint64_t i = 0; i + 24 <= h.filesz; i += 24)
        {
            const uint8_t* p = &file[h.offset + i];
            Reloc r;
            uint64_t offset = be64(p);
            r.index_value = p[10];
            r.index_addr = p[11];
            r.type = be32(p + 12);
            uint64_t ptr = be64(p + 16);
            if (r.index_addr >= seg_vaddr.size() || (r.index_value != 0xFF && r.index_value >= seg_vaddr.size()))
            {
                err = "relocation refers to a missing segment";
                return false;
            }
            r.addr = uint32_t(seg_vaddr[r.index_addr] + offset);
            r.data = (r.index_value == 0xFF ? 0 : seg_vaddr[r.index_value]) + ptr;
            relocs.push_back(r);
        }
    }
    return true;
}

uint32_t Module::extent() const
{
    uint32_t origin = 0;
    if (type == ET_EXEC)
    {
        uint64_t lo = ~0ull;
        for (const Phdr& h : phdrs)
            if (h.type == PT_LOAD && h.memsz)
                lo = std::min<uint64_t>(lo, h.vaddr);
        origin = lo == ~0ull ? 0 : uint32_t(lo & ~0xFFFFull);
    }
    return (link_end - origin + 0xFFFF) & ~0xFFFFu;
}

Image Module::build_image(uint32_t base) const
{
    Image img;
    uint32_t origin = 0;
    if (type == ET_EXEC)
    {
        uint64_t lo = ~0ull;
        for (const Phdr& h : phdrs)
            if (h.type == PT_LOAD && h.memsz)
                lo = std::min<uint64_t>(lo, h.vaddr);
        origin = lo == ~0ull ? 0 : uint32_t(lo & ~0xFFFFull);
        if (base != origin)
        {
            img.errors.push_back("an ET_EXEC is not relocatable: base must be its link address");
            base = origin;
        }
    }
    img.base = base;
    img.size = extent();
    img.mem.assign(img.size, 0);
    const uint32_t bias = type == ET_EXEC ? 0 : base;
    for (const Phdr& h : phdrs)
    {
        if (h.type != PT_LOAD || !h.memsz)
            continue;
        size_t dst = size_t(bias + h.vaddr - base);
        std::memcpy(&img.mem[dst], &file[h.offset], h.filesz);
    }
    auto at = [&](uint32_t link_addr) { return &img.mem[size_t(bias + link_addr - base)]; };
    const uint32_t size = img.size;
    auto inside = [&](uint32_t link_addr, uint32_t n) { return uint64_t(bias) + link_addr >= base && uint64_t(bias) + link_addr + n <= uint64_t(base) + size; };
    for (const Reloc& r : relocs)
    {
        if (!inside(r.addr, 4))
        {
            img.errors.push_back("relocation outside the image");
            continue;
        }
        const uint64_t value = r.data + bias; // absolute value of the target
        const uint64_t where = uint64_t(r.addr) + bias;
        uint8_t* p = at(r.addr);
        switch (r.type)
        {
        case 1: put32(p, uint32_t(value)); break;                                   // R_PPC64_ADDR32
        case 4: put16(p, uint16_t(value)); break;                                   // ADDR16_LO
        case 5: put16(p, uint16_t(value >> 16)); break;                             // ADDR16_HI
        case 6: put16(p, uint16_t((value >> 16) + ((value & 0x8000) ? 1 : 0))); break; // ADDR16_HA
        case 10:                                                                    // REL24
            put32(p, (be32(p) & ~0x03FFFFFCu) | ((uint32_t(value - where)) & 0x03FFFFFCu));
            break;
        case 11:                                                                    // REL14
            put32(p, (be32(p) & ~0xFFFCu) | (uint32_t(value - where) & 0xFFFCu));
            break;
        case 38: put64(p, value); break;                                            // ADDR64
        case 44: put64(p, value - where); break;                                    // REL64
        case 57: put16(p, uint16_t((be16(p) & 3) | (uint16_t(value) & 0xFFFC))); break; // ADDR16_LO_DS
        default:
            img.errors.push_back("unknown relocation type " + std::to_string(r.type));
            continue;
        }
        img.reloc_applied++;
    }
    return img;
}

std::vector<ImportRef> Module::import_refs(const Import& im) const
{
    std::vector<ImportRef> out;
    if (!im.refs)
        return out;
    for (uint32_t a = im.refs;; a += 12)
    {
        ImportRef r;
        if (!read32(a, r.type) || r.type == 0 || !read32(a + 4, r.addr) || !read32(a + 8, r.addend))
            break;
        out.push_back(r);
    }
    return out;
}

bool Module::patch_import(Image& img, const Import& im, uint32_t target) const
{
    const uint32_t bias = type == ET_EXEC ? 0 : img.base;
    bool ok = true;
    for (const ImportRef& r : import_refs(im))
    {
        const uint64_t at = uint64_t(bias) + r.addr;
        if (at < img.base || at + (r.type == 1 ? 4 : 2) > uint64_t(img.base) + img.size)
        {
            img.errors.push_back("import reference outside the image");
            ok = false;
            continue;
        }
        uint8_t* p = &img.mem[size_t(at - img.base)];
        const uint32_t value = target + r.addend;
        switch (r.type)
        {
        case 1: put32(p, value); break;
        case 4: put16(p, uint16_t(value)); break;
        case 5: put16(p, uint16_t(value >> 16)); break;
        case 6: put16(p, uint16_t((value >> 16) + ((value & 0x8000) ? 1 : 0))); break;
        case 57: put16(p, uint16_t((be16(p) & 3) | (value & 0xFFFC))); break;
        default:
            img.errors.push_back("unknown import reference type " + std::to_string(r.type));
            ok = false;
        }
    }
    return ok;
}

uint32_t Module::entry_opd() const
{
    if (type == ET_EXEC)
        return uint32_t(entry);
    for (const Export& e : exports)
        if (e.library.empty() && e.nid == 0xbc9a0086u)
            return e.addr;
    return 0;
}
} // namespace ps3rec
