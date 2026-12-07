// mgs2coop_probe.asi: first runtime probe for MGS2 Master Collection (Steam app 2131640).
// Loaded by Ultimate ASI Loader. It only observes and logs:
//   1. the in-memory exe identity (refuses any build other than buildid 21578573's exe),
//   2. when the SteamStub wrapper has decrypted .text (entropy of the first 64 KiB),
//   3. a short live disassembly at the start of .text (checks the Zydis path),
//   4. a safetyhook inline hook on kernel32!Sleep that only counts calls (checks safetyhook).
// No game memory is written. Log file: <asi name>.log next to the .asi.

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include <Zydis/Zydis.h>
#include <safetyhook.hpp>

namespace {

constexpr DWORD kExpectedTimeDateStamp = 0x696EFC83; // METAL GEAR SOLID2.exe, buildid 21578573
constexpr DWORD kExpectedSizeOfImage = 0x018A5000;

HMODULE g_self = nullptr;
FILE* g_log = nullptr;
SafetyHookInline g_sleep_hook;
std::atomic<unsigned long long> g_sleep_calls{0};

void log(const char* fmt, ...) {
    if (!g_log) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(g_log, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(g_log, fmt, ap);
    va_end(ap);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

void WINAPI hooked_sleep(DWORD ms) {
    g_sleep_calls.fetch_add(1, std::memory_order_relaxed);
    g_sleep_hook.call<void>(ms);
}

double entropy(const unsigned char* p, size_t n) {
    size_t counts[256] = {};
    for (size_t i = 0; i < n; ++i) counts[p[i]]++;
    double h = 0.0;
    for (size_t c : counts) {
        if (!c) continue;
        double q = static_cast<double>(c) / static_cast<double>(n);
        h -= q * std::log2(q);
    }
    return h;
}

DWORD WINAPI worker(LPVOID) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_self, path, MAX_PATH);
    std::wstring log_path(path);
    log_path = log_path.substr(0, log_path.find_last_of(L'.')) + L".log";
    g_log = _wfopen(log_path.c_str(), L"w");
    if (!g_log) return 1;

    wchar_t exe_path[MAX_PATH];
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    log("mgs2coop_probe loaded, pid %lu", GetCurrentProcessId());
    log("process image: %ls", exe_path);

    auto* base = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    log("exe base %p, TimeDateStamp 0x%08lX, SizeOfImage 0x%08lX", base, nt->FileHeader.TimeDateStamp,
        nt->OptionalHeader.SizeOfImage);
    if (nt->FileHeader.TimeDateStamp != kExpectedTimeDateStamp ||
        nt->OptionalHeader.SizeOfImage != kExpectedSizeOfImage) {
        log("unknown build (expected TimeDateStamp 0x%08lX, SizeOfImage 0x%08lX); probe stops here",
            kExpectedTimeDateStamp, kExpectedSizeOfImage);
        return 0;
    }

    const unsigned char* text = nullptr;
    size_t text_size = 0;
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (std::memcmp(sec->Name, ".text", 6) == 0) {
            text = base + sec->VirtualAddress;
            text_size = sec->Misc.VirtualSize;
        }
    }
    if (!text) {
        log("no .text section found; probe stops here");
        return 0;
    }
    log(".text at %p, size 0x%zX", text, text_size);

    // 2. Watch for the wrapper's decryption: poll every 50 ms for up to 120 s.
    const size_t sample = text_size < 0x10000 ? text_size : 0x10000;
    double last = -1.0;
    bool decrypted = false;
    for (int i = 0; i < 2400; ++i) {
        double h = entropy(text, sample);
        if (std::fabs(h - last) > 0.01) {
            log(".text[0:0x%zX] entropy %.3f (t=%d ms)", sample, h, i * 50);
            last = h;
        }
        if (h < 7.5) {
            decrypted = true;
            break;
        }
        Sleep(50);
    }
    if (!decrypted) {
        log(".text still looks encrypted after 120 s; probe stops here");
        return 0;
    }

    // 3. Live disassembly of the first instructions of .text (Zydis).
    ZyanUSize offset = 0;
    for (int n = 0; n < 12 && offset < sample; ++n) {
        ZydisDisassembledInstruction ins;
        auto addr = reinterpret_cast<ZyanU64>(text + offset);
        if (!ZYAN_SUCCESS(ZydisDisassembleIntel(ZYDIS_MACHINE_MODE_LONG_64, addr, text + offset, sample - offset, &ins))) {
            log("  +0x%06zX  (decode failed)", static_cast<size_t>(addr - reinterpret_cast<ZyanU64>(base)));
            break;
        }
        log("  RVA 0x%06llX  %s", static_cast<unsigned long long>(addr - reinterpret_cast<ZyanU64>(base)), ins.text);
        offset += ins.info.length;
    }

    // 4. safetyhook: count kernel32!Sleep calls for 10 seconds, then unhook.
    auto* sleep_fn = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "Sleep");
    g_sleep_hook = safetyhook::create_inline(sleep_fn, &hooked_sleep);
    log("Sleep hook %s (target %p)", g_sleep_hook ? "installed" : "FAILED", sleep_fn);
    if (g_sleep_hook) {
        for (int s = 1; s <= 10; ++s) {
            Sleep(1000);
            log("Sleep calls so far: %llu", g_sleep_calls.load());
        }
        g_sleep_hook.reset();
        log("Sleep hook removed");
    }

    log("probe done");
    std::fclose(g_log);
    g_log = nullptr;
    return 0;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = instance;
        DisableThreadLibraryCalls(instance);
        // No file I/O under the loader lock: all work happens on our own thread.
        HANDLE t = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
