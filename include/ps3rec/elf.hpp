// Loader of plain PS3 executables: ELF64 big-endian PPC64, ET_EXEC (EBOOT.elf) and PRX (e_type 0xFFA4).
// Only plain files are read. All addresses stored in `Module` are link addresses (the addresses the file was linked at: a PRX
// is linked at 0); `Module::build_image(base)` places and relocates it.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ps3rec
{
constexpr uint32_t PT_LOAD = 1;
constexpr uint32_t PT_TLS = 7;
constexpr uint32_t PT_PROCESS_PARAM = 0x60000001;
constexpr uint32_t PT_PRX_PARAM = 0x60000002;
constexpr uint32_t PT_PRX_RELOC = 0x700000a4;
constexpr uint16_t ET_EXEC = 2;
constexpr uint16_t ET_PRX = 0xFFA4;

struct Phdr
{
    uint32_t type = 0, flags = 0;
    uint64_t offset = 0, vaddr = 0, paddr = 0, filesz = 0, memsz = 0, align = 0;
};

struct ProcessParam
{
    bool present = false;
    uint32_t size = 0, magic = 0, version = 0, sdk_version = 0;
    int32_t primary_prio = 0;
    uint32_t primary_stacksize = 0, malloc_pagesize = 0, ppc_seg = 0;
};

// One entry of a libent (export) or libstub (import) table.
struct LibraryEntry
{
    uint32_t table_addr = 0; // link address of the entry itself
    uint8_t size = 0;
    uint16_t version = 0, attributes = 0, num_func = 0, num_var = 0, num_tlsvar = 0;
    uint32_t name_addr = 0, nids = 0, addrs = 0, vnids = 0, vstubs = 0, unk4 = 0, unk5 = 0;
    std::string name; // empty for the PRX management entry
    bool management = false;
};

struct Export
{
    std::string library; // empty: module management export (start/stop/prologue/epilogue/exit)
    uint32_t nid = 0;
    uint32_t addr = 0;   // link address of the function descriptor (OPD) or variable
    bool is_var = false;
};

struct Import
{
    std::string library;
    uint32_t nid = 0;
    uint32_t slot = 0;   // link address of the 4-byte slot the loader fills with a descriptor address
    uint32_t stub = 0;   // content of the slot in the file: link address of the import call stub code (function) or of the
                         // fixup chain of the variable
    uint32_t refs = 0;   // link address of the fixup chain (see Module::import_refs): a variable's slot content; for a function
                         // only in a library whose attributes carry 0x2000 (second NID array); 0 = none
    bool is_var = false;
};

// One fixup of an import: the loader writes the address of the variable (the OPD address of a function) plus `addend` into the
// field at `addr` (a R_PPC64_ADDR32 / ADDR16_LO / ADDR16_HA field of code or data). A function has such fixups where the program
// takes the address of an imported function.
struct ImportRef
{
    uint32_t addr = 0;   // link address of the patched field
    uint32_t type = 0;   // R_PPC64_* number (1, 4, 5, 6, 57)
    uint32_t addend = 0;
};

struct Reloc
{
    uint32_t addr = 0;   // link address of the patched location
    uint32_t type = 0;   // R_PPC64_* number
    uint64_t data = 0;   // link-space value
    uint8_t index_addr = 0, index_value = 0;
};

// Memory image of a module placed at `base`.
struct Image
{
    uint32_t base = 0;
    uint32_t size = 0;                 // page (64 KiB) rounded extent starting at base
    std::vector<uint8_t> mem;          // `size` bytes, big endian, relocated
    uint32_t reloc_applied = 0;
    std::vector<std::string> errors;   // unknown relocation types etc.
};

class Module
{
public:
    std::string name;     // file stem, e.g. "SYMPHONIA"
    std::string path;
    uint16_t type = 0;    // ET_EXEC / ET_PRX
    uint64_t entry = 0;   // e_entry (the address of an OPD for ET_EXEC)
    std::vector<uint8_t> file;
    std::vector<Phdr> phdrs;
    ProcessParam process_param;
    uint32_t tls_vaddr = 0, tls_filesz = 0, tls_memsz = 0;
    // PRX module info (sys_prx_module_info) or the exec's prx-param ranges
    std::string module_name;           // name inside the module info (PRX only)
    uint16_t module_attributes = 0;
    uint8_t module_version[2] = {};
    uint32_t info_toc = 0;
    uint32_t exports_start = 0, exports_end = 0, imports_start = 0, imports_end = 0;
    std::vector<LibraryEntry> export_libs, import_libs;
    std::vector<Export> exports;
    std::vector<Import> imports;
    std::vector<Reloc> relocs;         // PRX only
    uint32_t link_end = 0;             // end of the last PT_LOAD memsz (link address)
    uint64_t file_hash = 0;            // FNV-1a 64 of the whole file

    bool is_prx() const { return type == ET_PRX; }
    // Parse a plain file. Returns false with a message in `err`.
    bool parse(const std::string& file_path, std::string& err);
    bool parse_bytes(std::vector<uint8_t> bytes, const std::string& nm, std::string& err);

    // The address range occupied when loaded at `base`: [base, base + extent()).
    uint32_t extent() const;
    // Place segments at base + vaddr (ET_EXEC: base must be 0; vaddr are absolute) and apply the PRX relocations.
    Image build_image(uint32_t base) const;

    // The fixup chain of an import (records {type, addr, addend} up to a zero type in the file data). These references are not in
    // the PRX relocation segment: lv2 patches them when it binds the import.
    std::vector<ImportRef> import_refs(const Import& im) const;
    // Patches every reference of the import `im` in `img` so that it designates `target` (variable address or function OPD
    // address). Returns false (and appends to img.errors) on an unknown fixup type or a reference outside the image.
    bool patch_import(Image& img, const Import& im, uint32_t target) const;

    // Link address -> file offset or -1 when the address is not backed by file data.
    int64_t vaddr_to_offset(uint32_t vaddr) const;
    // Big-endian reads on the file data by link address (0 when not mapped).
    bool read32(uint32_t vaddr, uint32_t& out) const;
    bool read_cstr(uint32_t vaddr, std::string& out) const;
    // The OPD of the module's start function if any (PRX: management export 0xbc9a0086; EXEC: e_entry).
    uint32_t entry_opd() const;
};

uint64_t fnv1a64(const uint8_t* data, size_t size);
bool read_file(const std::string& path, std::vector<uint8_t>& out);
} // namespace ps3rec
