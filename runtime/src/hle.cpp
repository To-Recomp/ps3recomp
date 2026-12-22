#include "ps3rt/hle.hpp"

#include <algorithm>
#include <fstream>

#include "ps3rt/host.hpp"
#include "ps3rt/nid.hpp"
#include "ps3rt/runtime.hpp"

namespace ps3rt {

Dispatch::Dispatch() { pages_ = new PPCFunc**[65536](); }
Dispatch::~Dispatch() {
  for (size_t i = 0; i < 65536; ++i) delete[] pages_[i];
  delete[] pages_;
}
void Dispatch::set(ea_t ea, PPCFunc* fn) {
  static std::mutex m;
  std::lock_guard<std::mutex> lk(m);
  PPCFunc**& page = pages_[ea >> 16];
  if (!page) page = new PPCFunc*[16384]();
  page[(ea & 0xFFFF) >> 2] = fn;
}

void hle_abort_thunk(PPCContext& ctx, uint8_t*) {
  const HleEntry* e = reinterpret_cast<const HleEntry*>(ctx.user[3]);
  if (!e) fatal("hle_abort_thunk reached without an entry (lr=0x%llx)", static_cast<unsigned long long>(ctx.lr));
  fatal("unimplemented library function %s::%s (NID 0x%08x) called from lr=0x%llx, r3=0x%llx r4=0x%llx r5=0x%llx: %s",
        e->library.c_str(), e->name.empty() ? "<unknown name>" : e->name.c_str(), e->nid, static_cast<unsigned long long>(ctx.lr),
        static_cast<unsigned long long>(ctx.r[3].u64), static_cast<unsigned long long>(ctx.r[4].u64),
        static_cast<unsigned long long>(ctx.r[5].u64), e->abort_reason.empty() ? "no implementation" : e->abort_reason.c_str());
}

HleEntry* Hle::make_entry(const std::string& library, u32 nid) {
  // m_ held by the caller
  auto e = std::make_unique<HleEntry>();
  e->library = library;
  e->nid = nid;
  const u32 idx = next_desc_++;
  e->desc_ea = kDescBase + idx * 8;
  e->entry_ea = kEntryBase + (next_entry_++) * 4;
  if (idx * 8 >= kDescSize || (e->entry_ea - kEntryBase) >= kEntrySize) fatal("HLE descriptor area exhausted");
  mem_.w32(e->desc_ea, e->entry_ea);
  mem_.w32(e->desc_ea + 4, 0);
  HleEntry* p = e.get();
  by_entry_[p->entry_ea] = p;
  by_nid_[nid] = std::move(e);
  return p;
}

void Hle::add(const char* library, const char* name, PPCFunc* fn) {
  const u32 nid = nid_of(name);
  std::lock_guard<std::mutex> lk(m_);
  HleEntry* e;
  auto it = by_nid_.find(nid);
  if (it != by_nid_.end()) {
    e = it->second.get();
  } else {
    e = make_entry(library, nid);
  }
  e->library = library;
  e->name = name;
  e->fn = fn;
  e->abort_reason.clear();
  names_[nid] = name;
  dispatch_.set(e->entry_ea, fn);
}

void Hle::add_abort(const char* library, const char* name, const char* reason) {
  const u32 nid = nid_of(name);
  std::lock_guard<std::mutex> lk(m_);
  if (by_nid_.count(nid) && by_nid_[nid]->fn && by_nid_[nid]->abort_reason.empty()) return;  // a real implementation wins
  HleEntry* e = by_nid_.count(nid) ? by_nid_[nid].get() : make_entry(library, nid);
  e->library = library;
  e->name = name;
  e->fn = &hle_abort_thunk;
  e->abort_reason = reason;
  names_[nid] = name;
  dispatch_.set(e->entry_ea, &hle_abort_thunk);
}

void Hle::add_nid(const char* library, u32 nid, PPCFunc* fn) {
  std::lock_guard<std::mutex> lk(m_);
  HleEntry* e = by_nid_.count(nid) ? by_nid_[nid].get() : make_entry(library, nid);
  e->library = library;
  e->fn = fn;
  e->abort_reason.clear();
  dispatch_.set(e->entry_ea, fn);
}

ea_t Hle::add_variable(const char* library, const char* name, u32 size) {
  const u32 nid = nid_of(name);
  std::lock_guard<std::mutex> lk(m_);
  const ea_t ea = vars_.alloc(size, 16);
  if (!ea) fatal("HLE variable area exhausted");
  mem_.fill(ea, 0, size);
  HleEntry* e = by_nid_.count(nid) ? by_nid_[nid].get() : make_entry(library, nid);
  e->library = library;
  e->name = name;
  e->is_variable = true;
  e->var_ea = ea;
  names_[nid] = name;
  return ea;
}

ea_t Hle::resolve_function(const std::string& library, u32 nid) {
  std::lock_guard<std::mutex> lk(m_);
  auto it = by_nid_.find(nid);
  if (it != by_nid_.end()) {
    if (it->second->is_variable) fatal("import %s NID 0x%08x is a function but HLE registered a variable", library.c_str(), nid);
    return it->second->desc_ea;
  }
  HleEntry* e = make_entry(library, nid);
  auto nm = names_.find(nid);
  if (nm != names_.end()) e->name = nm->second;
  e->fn = &hle_abort_thunk;
  e->abort_reason = "not implemented";
  dispatch_.set(e->entry_ea, &hle_abort_thunk);
  unresolved_.push_back(e);
  return e->desc_ea;
}

ea_t Hle::resolve_variable(const std::string& library, u32 nid) {
  std::lock_guard<std::mutex> lk(m_);
  auto it = by_nid_.find(nid);
  if (it != by_nid_.end() && it->second->is_variable) return it->second->var_ea;
  // An unknown data import: give it a zeroed 256 byte block so the guest does not crash at once; it is reported.
  const ea_t ea = vars_.alloc(256, 16);
  if (!ea) fatal("HLE variable area exhausted");
  mem_.fill(ea, 0, 256);
  HleEntry* e = it != by_nid_.end() ? it->second.get() : make_entry(library, nid);
  e->is_variable = true;
  e->var_ea = ea;
  auto nm = names_.find(nid);
  if (nm != names_.end()) e->name = nm->second;
  e->abort_reason = "variable not implemented (zero filled)";
  unresolved_.push_back(e);
  log(LogLevel::Warn, "import of unknown variable %s NID 0x%08x %s: zero filled block at 0x%08x", library.c_str(), nid, e->name.c_str(), ea);
  return ea;
}

HleEntry* Hle::by_entry(ea_t entry_ea) {
  std::lock_guard<std::mutex> lk(m_);
  auto it = by_entry_.find(entry_ea);
  return it == by_entry_.end() ? nullptr : it->second;
}

HleEntry* Hle::by_nid(u32 nid) {
  std::lock_guard<std::mutex> lk(m_);
  auto it = by_nid_.find(nid);
  return it == by_nid_.end() ? nullptr : it->second.get();
}

std::string Hle::name_of(u32 nid) const {
  std::lock_guard<std::mutex> lk(m_);
  auto it = names_.find(nid);
  return it == names_.end() ? std::string() : it->second;
}

void Hle::add_name(const std::string& name) {
  std::lock_guard<std::mutex> lk(m_);
  names_[nid_of(name)] = name;
}

void Hle::load_names(const std::string& path) {
  std::ifstream f(path);
  std::string line;
  while (std::getline(f, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    // "name" or "0xNID name"
    const size_t sp = line.find(' ');
    add_name(sp == std::string::npos ? line : line.substr(sp + 1));
  }
}

size_t Hle::registered_count() const {
  std::lock_guard<std::mutex> lk(m_);
  return by_nid_.size();
}

std::vector<const HleEntry*> Hle::call_stats() const {
  std::lock_guard<std::mutex> lk(m_);
  std::vector<const HleEntry*> v;
  for (auto& kv : by_nid_)
    if (kv.second->calls.load() != 0) v.push_back(kv.second.get());
  std::sort(v.begin(), v.end(), [](const HleEntry* a, const HleEntry* b) { return a->calls.load() > b->calls.load(); });
  return v;
}

std::vector<const HleEntry*> Hle::unresolved() const {
  std::lock_guard<std::mutex> lk(m_);
  return std::vector<const HleEntry*>(unresolved_.begin(), unresolved_.end());
}

}  // namespace ps3rt
