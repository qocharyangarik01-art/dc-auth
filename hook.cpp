#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <pthread.h>
#include <unistd.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>

// ---- config ----
constexpr useconds_t  TICK_US      = 4000;            // 4ms tick
constexpr int         RELOAD_TICKS = 250;             // перечитать cfg раз в ~1с
constexpr const char* TARGET_IMAGE = "UnityFramework";
constexpr const char* CFG_FILE     = "tiffany.cfg";
constexpr const char* LOG_FILE     = "tiffany.log";

static bool g_writes = false;                         // записи выключены
static std::vector<uintptr_t> g_chain, g_watch, g_woff;
static std::vector<float> g_wval;

static std::string path(const char* n) {
    const char* h = getenv("HOME");
    return std::string(h ? h : "/tmp") + "/Documents/" + n;
}

static void say(const char* fmt, ...) {
    FILE* f = fopen(path(LOG_FILE).c_str(), "a");
    if (!f) return;
    va_list a; va_start(a, fmt);
    vfprintf(f, fmt, a);
    va_end(a);
    fclose(f);
}

static uintptr_t base_of(const char* name) {
    for (uint32_t i = 0; i < _dyld_image_count(); i++) {
        const char* p = _dyld_get_image_name(i);
        if (p && strstr(p, name)) return (uintptr_t)_dyld_get_image_header(i);
    }
    return 0;
}

static bool rd(uintptr_t addr, void* out, size_t n) {
    vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), (vm_address_t)addr, n,
                             (vm_address_t)out, &got) == KERN_SUCCESS && got == n;
}

static bool wr(uintptr_t addr, float v) {
    return vm_write(mach_task_self(), (vm_address_t)addr,
                    (vm_offset_t)&v, sizeof v) == KERN_SUCCESS;
}

static std::vector<uintptr_t> nums(const char* s) {
    std::vector<uintptr_t> r;
    char* b = strdup(s);
    for (char* t = strtok(b, ","); t; t = strtok(nullptr, ","))
        r.push_back((uintptr_t)strtoull(t, nullptr, 0));
    free(b);
    return r;
}

static void load() {
    g_writes = false;
    g_chain.clear(); g_watch.clear(); g_woff.clear(); g_wval.clear();
    FILE* f = fopen(path(CFG_FILE).c_str(), "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char* eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = 0;
        const char* k = line;
        const char* v = eq + 1;
        if (!strcmp(k, "writes")) g_writes = atoi(v) != 0;
        else if (!strcmp(k, "chain")) g_chain = nums(v);
        else if (!strcmp(k, "watch")) g_watch = nums(v);
        else if (!strcmp(k, "write")) {
            unsigned long o = 0; float x = 0;
            if (sscanf(v, "%lx:%f", &o, &x) == 2) {
                g_woff.push_back(o);
                g_wval.push_back(x);
            }
        }
    }
    fclose(f);
}

static uintptr_t player(uintptr_t base) {
    if (g_chain.empty()) return 0;
    uintptr_t p = 0;
    if (!rd(base + g_chain[0], &p, sizeof p) || !p) return 0;
    for (size_t i = 1; i < g_chain.size(); i++)
        if (!rd(p + g_chain[i], &p, sizeof p) || !p) return 0;
    return p;
}

static void* worker(void*) {
    uintptr_t base = 0;
    while (!(base = base_of(TARGET_IMAGE))) usleep(100000);
    say("tiffany: loaded\n");
    load();

    std::vector<uint32_t> last;
    int tick = 0;
    while (true) {
        if (++tick >= RELOAD_TICKS) { tick = 0; load(); }
        if (last.size() != g_watch.size()) last.assign(g_watch.size(), 0xDEADBEEF);

        uintptr_t p = player(base);
        if (p) {
            for (size_t i = 0; i < g_watch.size(); i++) {
                uint32_t raw = 0;
                if (!rd(p + g_watch[i], &raw, sizeof raw) || raw == last[i]) continue;
                last[i] = raw;
                float fv; memcpy(&fv, &raw, sizeof fv);
                say("+0x%lx int=%u float=%f\n", (unsigned long)g_watch[i], raw, fv);
            }
            if (g_writes)
                for (size_t i = 0; i < g_woff.size(); i++) wr(p + g_woff[i], g_wval[i]);
        }
        usleep(TICK_US);
    }
    return nullptr;
}

__attribute__((constructor))
static void init() {
    pthread_t t;
    pthread_create(&t, nullptr, worker, nullptr);
    pthread_detach(t);
}
