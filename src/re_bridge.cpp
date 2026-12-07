// mgs2coop_re.asi: read-only reverse-engineering bridge for MGS2 Master Collection (buildid 21578573).
// Serves analysis queries over loopback TCP using coop-anything's coopbridge server. Every method
// here only reads the game's memory; none calls game code or writes to it, so they run on the
// transport thread (onMainThread=false). Decrypted code never leaves the process except as the
// answer to one query (a disassembly listing, a list of xrefs).
//
// Methods:
//   re.info                         module base, sections, index state
//   re.read     {rva|addr, size}    hex bytes (guarded read)
//   re.func     {rva}               function bounds from the exception table
//   re.disasm   {rva, count?|func?} instructions (rva, bytes, text, target rva)
//   re.xrefs    {rva, kind?}        instructions that reference rva (kind: call|jmp|mem|any)
//   re.find     {pattern, section?, max?}  byte pattern search ("48 8B ?? 05")
//   re.ptrs     {value, section?, max?}    8-byte little-endian occurrences of an absolute address

#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <Zydis/Zydis.h>
#include <coopbridge/server.h>

namespace botio {
std::string init(coopbridge::Server& s, unsigned char* base,
                 const std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>>& secs);
}

namespace {

constexpr DWORD kExpectedTimeDateStamp = 0x696EFC83;
constexpr DWORD kExpectedSizeOfImage = 0x018A5000;

using coopbridge::json::Value;

HMODULE g_self = nullptr;
unsigned char* g_base = nullptr;
struct Section { std::string name; uint32_t rva, size; };
std::vector<Section> g_sections;

enum : uint8_t { kCall = 1, kJmp = 2, kMem = 4 };
struct Ref { uint32_t target, from; uint8_t kind; };
std::vector<Ref> g_refs;               // sorted by target once g_index_ready
std::atomic<bool> g_index_ready{false};
std::atomic<uint32_t> g_index_funcs{0};
uint64_t g_index_ms = 0;

coopbridge::Server* g_server = nullptr;
coopbridge::Adapter g_adapter;          // no standard game methods yet
FILE* g_log = nullptr;

void log(const char* fmt, ...) {
    if (!g_log) return;
    va_list ap; va_start(ap, fmt); std::vfprintf(g_log, fmt, ap); va_end(ap);
    std::fputc('\n', g_log); std::fflush(g_log);
}

const Section* section(const char* name) {
    for (auto& s : g_sections) if (s.name == name) return &s;
    return nullptr;
}

bool read_mem(uintptr_t addr, void* out, size_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), out, n, &got) && got == n;
}

uint32_t to_rva(uint64_t addr) { return static_cast<uint32_t>(addr - reinterpret_cast<uint64_t>(g_base)); }

std::string hex(const unsigned char* p, size_t n) {
    static const char* d = "0123456789ABCDEF";
    std::string s; s.reserve(n * 3);
    for (size_t i = 0; i < n; ++i) { if (i) s += ' '; s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}

uint32_t param_rva(const Value& p) {
    const Value& r = p.get("rva");
    if (r.isString()) return static_cast<uint32_t>(std::stoull(r.str(), nullptr, 16));
    if (r.isNumber()) return static_cast<uint32_t>(r.asNumber());
    const Value& a = p.get("addr");
    if (a.isString()) return to_rva(std::stoull(a.str(), nullptr, 16));
    throw coopbridge::Error(-32602, "need rva (hex string or number) or addr (hex string)");
}

std::string rva_hex(uint32_t rva) { char b[16]; std::snprintf(b, sizeof b, "%08X", rva); return b; }

PRUNTIME_FUNCTION func_for(uint32_t rva) {
    DWORD64 image = 0;
    return RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(g_base) + rva, &image, nullptr);
}

void build_index() {
    auto t0 = GetTickCount64();
    const Section* pd = section(".pdata");
    const Section* tx = section(".text");
    if (!pd || !tx) { log("index: no .pdata/.text"); return; }
    auto* rf = reinterpret_cast<RUNTIME_FUNCTION*>(g_base + pd->rva);
    size_t n = pd->size / sizeof(RUNTIME_FUNCTION);
    ZydisDecoder dec;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    std::vector<Ref> refs; refs.reserve(4'000'000);
    uint32_t funcs = 0;
    for (size_t i = 0; i < n; ++i) {
        uint32_t b = rf[i].BeginAddress, e = rf[i].EndAddress;
        if (!b || e <= b || b < tx->rva || e > tx->rva + tx->size) continue;
        ++funcs;
        uint32_t off = b;
        while (off < e) {
            ZydisDecodedInstruction ins;
            ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, g_base + off, e - off, &ins, ops))) { ++off; continue; }
            uint64_t ip = reinterpret_cast<uint64_t>(g_base) + off;
            for (unsigned k = 0; k < ins.operand_count_visible; ++k) {
                const auto& op = ops[k];
                bool rel_branch = op.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && op.imm.is_relative;
                bool rip_mem = op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.mem.base == ZYDIS_REGISTER_RIP;
                if (!rel_branch && !rip_mem) continue;
                ZyanU64 tgt = 0;
                if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &op, ip, &tgt))) continue;
                if (tgt < reinterpret_cast<uint64_t>(g_base) || tgt >= reinterpret_cast<uint64_t>(g_base) + kExpectedSizeOfImage) continue;
                uint8_t kind = rip_mem ? kMem : (ins.mnemonic == ZYDIS_MNEMONIC_CALL ? kCall : kJmp);
                refs.push_back({to_rva(tgt), off, kind});
            }
            off += ins.length;
        }
        g_index_funcs.store(funcs, std::memory_order_relaxed);
    }
    std::sort(refs.begin(), refs.end(), [](const Ref& a, const Ref& b) { return a.target < b.target || (a.target == b.target && a.from < b.from); });
    g_refs = std::move(refs);
    g_index_ms = GetTickCount64() - t0;
    g_index_ready.store(true);
    log("index: %u functions, %zu refs, %llu ms", funcs, g_refs.size(), static_cast<unsigned long long>(g_index_ms));
    if (g_server) g_server->PushEvent("re.index_ready");
}

Value disasm(uint32_t rva, int count, bool whole_func) {
    uint32_t end = rva + 0x1000;
    if (whole_func) {
        auto* f = func_for(rva);
        if (!f) throw coopbridge::Error(-32000, "no function entry covers this rva");
        rva = f->BeginAddress; end = f->EndAddress; count = 100000;
    }
    std::vector<unsigned char> buf(end - rva);
    if (!read_mem(reinterpret_cast<uintptr_t>(g_base) + rva, buf.data(), buf.size())) throw coopbridge::Error(-32000, "unreadable");
    ZydisDecoder dec; ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZydisFormatter fmt; ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
    Value out = Value::array();
    size_t off = 0;
    for (int i = 0; i < count && off < buf.size(); ++i) {
        ZydisDecodedInstruction ins; ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        uint64_t ip = reinterpret_cast<uint64_t>(g_base) + rva + off;
        Value row = Value::object();
        row.set("rva", rva_hex(rva + static_cast<uint32_t>(off)));
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, buf.data() + off, buf.size() - off, &ins, ops))) {
            row.set("bytes", hex(buf.data() + off, 1)); row.set("text", "(bad)"); out.push(row); ++off; continue;
        }
        char text[256];
        ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible, text, sizeof text, ip, nullptr);
        row.set("bytes", hex(buf.data() + off, ins.length));
        row.set("text", text);
        for (unsigned k = 0; k < ins.operand_count_visible; ++k) {
            const auto& op = ops[k];
            if ((op.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && op.imm.is_relative) ||
                (op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.mem.base == ZYDIS_REGISTER_RIP)) {
                ZyanU64 tgt;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &op, ip, &tgt))) row.set("target", rva_hex(to_rva(tgt)));
            }
        }
        out.push(row);
        off += ins.length;
    }
    return out;
}

std::vector<int> parse_pattern(const std::string& s) {
    std::vector<int> p;
    for (size_t i = 0; i < s.size();) {
        if (s[i] == ' ') { ++i; continue; }
        if (s[i] == '?') { p.push_back(-1); while (i < s.size() && s[i] == '?') ++i; continue; }
        p.push_back(static_cast<int>(std::stoul(s.substr(i, 2), nullptr, 16))); i += 2;
    }
    return p;
}

void register_methods(coopbridge::Server& s) {
    s.Register("re.info", [](const Value&) {
        Value v = Value::object();
        char b[32]; std::snprintf(b, sizeof b, "%p", g_base);
        v.set("base", b);
        Value secs = Value::array();
        for (auto& sec : g_sections) { Value o = Value::object(); o.set("name", sec.name); o.set("rva", rva_hex(sec.rva)); o.set("size", static_cast<double>(sec.size)); secs.push(o); }
        v.set("sections", secs);
        v.set("index_ready", g_index_ready.load());
        v.set("index_funcs", static_cast<double>(g_index_funcs.load()));
        v.set("index_refs", g_index_ready.load() ? static_cast<double>(g_refs.size()) : 0.0);
        v.set("index_ms", static_cast<double>(g_index_ms));
        return v;
    }, false);

    s.Register("re.read", [](const Value& p) {
        uint32_t rva = param_rva(p);
        size_t n = static_cast<size_t>(p.get("size").asNumber(16));
        if (n > 65536) throw coopbridge::Error(-32602, "size > 65536");
        std::vector<unsigned char> buf(n);
        if (!read_mem(reinterpret_cast<uintptr_t>(g_base) + rva, buf.data(), n)) throw coopbridge::Error(-32000, "unreadable");
        Value v = Value::object(); v.set("rva", rva_hex(rva)); v.set("hex", hex(buf.data(), n)); return v;
    }, false);

    s.Register("re.readabs", [](const Value& p) {   // absolute address (heap objects)
        uint64_t a = std::stoull(p.get("addr").asString("0"), nullptr, 16);
        size_t n = static_cast<size_t>(p.get("size").asNumber(16));
        if (n > 65536) throw coopbridge::Error(-32602, "size > 65536");
        std::vector<unsigned char> buf(n);
        if (!read_mem(static_cast<uintptr_t>(a), buf.data(), n)) throw coopbridge::Error(-32000, "unreadable");
        Value v = Value::object(); v.set("hex", hex(buf.data(), n)); return v;
    }, false);

    s.Register("re.func", [](const Value& p) {
        auto* f = func_for(param_rva(p));
        if (!f) throw coopbridge::Error(-32000, "no function entry covers this rva");
        Value v = Value::object(); v.set("start", rva_hex(f->BeginAddress)); v.set("end", rva_hex(f->EndAddress)); return v;
    }, false);

    s.Register("re.disasm", [](const Value& p) {
        return disasm(param_rva(p), static_cast<int>(p.get("count").asNumber(32)), p.get("func").asBool(false));
    }, false);

    s.Register("re.xrefs", [](const Value& p) {
        if (!g_index_ready.load()) throw coopbridge::Error(-32001, "index not ready");
        uint32_t rva = param_rva(p);
        std::string k = p.get("kind").asString("any");
        uint8_t mask = k == "call" ? kCall : k == "jmp" ? kJmp : k == "mem" ? kMem : (kCall | kJmp | kMem);
        size_t max = static_cast<size_t>(p.get("max").asNumber(500));
        auto it = std::lower_bound(g_refs.begin(), g_refs.end(), rva, [](const Ref& r, uint32_t t) { return r.target < t; });
        Value out = Value::array();
        for (; it != g_refs.end() && it->target == rva && out.items().size() < max; ++it) {
            if (!(it->kind & mask)) continue;
            Value o = Value::object();
            o.set("from", rva_hex(it->from));
            o.set("kind", it->kind == kCall ? "call" : it->kind == kJmp ? "jmp" : "mem");
            auto* f = func_for(it->from);
            if (f) o.set("func", rva_hex(f->BeginAddress));
            out.push(o);
        }
        return out;
    }, false);

    s.Register("re.find", [](const Value& p) {
        auto pat = parse_pattern(p.get("pattern").asString());
        if (pat.empty()) throw coopbridge::Error(-32602, "empty pattern");
        const Section* sec = section(p.get("section").asString(".text").c_str());
        if (!sec) throw coopbridge::Error(-32602, "unknown section");
        size_t max = static_cast<size_t>(p.get("max").asNumber(100));
        const unsigned char* d = g_base + sec->rva;
        Value out = Value::array();
        for (size_t i = 0; i + pat.size() <= sec->size && out.items().size() < max; ++i) {
            size_t j = 0;
            while (j < pat.size() && (pat[j] < 0 || d[i + j] == pat[j])) ++j;
            if (j == pat.size()) out.push(rva_hex(sec->rva + static_cast<uint32_t>(i)));
        }
        return out;
    }, false);

    s.Register("re.ptrs", [](const Value& p) {
        uint64_t val = std::stoull(p.get("value").asString("0"), nullptr, 16);
        const Section* sec = section(p.get("section").asString(".data").c_str());
        if (!sec) throw coopbridge::Error(-32602, "unknown section");
        size_t max = static_cast<size_t>(p.get("max").asNumber(100));
        Value out = Value::array();
        for (size_t i = 0; i + 8 <= sec->size && out.items().size() < max; i += 8) {
            uint64_t v; std::memcpy(&v, g_base + sec->rva + i, 8);
            if (v == val) out.push(rva_hex(sec->rva + static_cast<uint32_t>(i)));
        }
        return out;
    }, false);
}

DWORD WINAPI worker(LPVOID) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_self, path, MAX_PATH);
    std::wstring dir(path); dir = dir.substr(0, dir.find_last_of(L"\\/"));
    g_log = _wfopen((dir + L"\\mgs2coop_re.log").c_str(), L"w");

    g_base = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(g_base + reinterpret_cast<IMAGE_DOS_HEADER*>(g_base)->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != kExpectedTimeDateStamp || nt->OptionalHeader.SizeOfImage != kExpectedSizeOfImage) {
        log("unknown build (TimeDateStamp 0x%08lX); bridge not started", nt->FileHeader.TimeDateStamp);
        return 0;
    }
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        char name[9] = {}; std::memcpy(name, sec->Name, 8);
        g_sections.push_back({name, sec->VirtualAddress, sec->Misc.VirtualSize});
    }

    static coopbridge::Server server;
    coopbridge::Options opt;
    opt.game = "mgs2-mc";
    opt.build = "re-bridge 0.1, exe 0x696EFC83";
    opt.tcpPort = 0;
    std::wstring ep = dir + L"\\mgs2coop_re_endpoint.json";
    opt.endpointFile = std::string(ep.begin(), ep.end());
    register_methods(server);
    g_server = &server;
    if (!server.Start(opt, g_adapter)) { log("bridge start failed: %s", server.lastError().c_str()); return 0; }
    for (auto& e : server.endpoints()) log("bridge listening: %s", e.c_str());
    build_index();
    std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>> secs;
    for (auto& sc : g_sections) secs.push_back({sc.name, {sc.rva, sc.size}});
    log("bot io: %s", botio::init(server, g_base, secs).c_str());
    return 0;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = instance;
        DisableThreadLibraryCalls(instance);
        HANDLE t = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
