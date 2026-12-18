/* leakfix.c - plugs the engine's two big memory leaks of a world rebuild (load from the main menu, new game,
 * continent travel). Measured with native/allocprobe.c + native/animprobe.c: ~45 MB per rebuild, which made the
 * 32-bit game run out of address space (std::bad_alloc) after ~17 rebuilds.
 *
 * 1. The animation cache (object at [0x6CA490], built per world, freed when the last skinned model goes) keeps
 *    its .ska files in a hash_map by file name. Its lookup (hash_map::find 0x422D80, called at 0x4C050F) never
 *    finds StandardWorld.ska - the world-map banner animation every army and NPC standard asks for: the loader
 *    lowercases the name in place before it is stored, so the map holds "standardworld.ska", while the units' data
 *    asks for "StandardWorld.ska" (every other animation name is lowercase in the data already). So the file was
 *    read again for each of ~750 banners, and each new copy replaced the last one in the map. Only the one in the
 *    map is freed with the cache: ~749 animations + their file buffers (~33 MB) were lost per rebuild.
 *    The call is redirected to a case-insensitive search of the map's element list (pak names are
 *    case-insensitive anyway; a few hundred entries, a few microseconds per lookup); the original lookup still
 *    runs when the search finds nothing.
 * 2. HeightMap::Load (0x473370, called only at 0x528EA6) allocates a column table and one column per x without
 *    freeing the previous ones (3001 columns, 12 MB per rebuild). The call is wrapped to free them first.
 *
 * 3. Not a leak, a crash at Exit (2026-11-10, the user's game; also a known vanilla bug): Esc -> Exit tears the world
 *    down and destroys the 3D sound system, clearing its pointer [0x6CA4B4] to 0 (0x4C528E). A 3D sound still
 *    marked as playing that is stopped or destroyed after that (Sound3D stop 0x4C5410, destructor 0x4C5440) hands
 *    its channel back to that system (0x4C53A0, thiscall on [0x6CA4B4]) - with this = 0 it read [0+0x34] and the
 *    game died at 0x4C53AB (access violation; the process hung on the error box). Timing-dependent, not
 *    reproducible on demand. Both calls (0x4C542B, 0x4C548C) go through a check: no sound system -> nothing to
 *    hand back (the caller still clears the sound's playing flags).
 *
 * 4. Not a leak, a FREEZE in battle (2026-12-17, found by the AI bench's Swap stress test - three times, each with
 *    the hero swapped into the middle of the wolf packs; captured with native/threadpeek.exe): the battle's attack
 *    planner (0x504400: where each unit of an attacking group would stand around a target unit) first puts units on
 *    free hexes next to the target - that pass stops when it places nobody - then puts the rest, one per pass, on
 *    free hexes next to those already planned. The second pass (0x504640 .. its back edge 0x5046EF: "units left ->
 *    scan again") has no such exit: when no planned hex has a free neighbour left (a target boxed in a crowd, too few
 *    free hexes for a big group) it rescans the same plan forever. The game hangs - and in exclusive fullscreen its
 *    frozen window keeps every click on the PC. The back edge now goes through a check: units left AND some planned
 *    hex still has a free neighbour (the planner's own count 0x500C80 - exactly the test its next pass makes) ->
 *    another pass; otherwise on past the loop, as when every unit is placed. Units that did not fit get no spot (they
 *    could not stand there); the code after the loop only uses the units placed and puts the group back on its own
 *    hexes at the end, as before. Each such stop is logged to leakfix_events.log (next to the DLL).
 *
 * Every patched call is checked byte for byte first; the DLL pins itself, because Lua unloads C libraries when the
 * game replaces its Lua state and the patched calls must keep pointing at live code.
 *
 * Both games (2026-12-03): the addresses are a table with a column per game (as engine.dll's); the column whose
 * call sites hold the expected calls is used. The sequel (Valkyrie) has the same three problems - measured there
 * without the fix: ~60 MB lost per world rebuild. Its column was found with tools/exe_match.py, each call target
 * checked; its delete stub is the one jumping through its own MSVCR80 operator delete import.
 * Build: C:\MinGW\bin\gcc -shared -O2 -Wall -static-libgcc -o leakfix.dll leakfix.c
 * Lua: package.loadlib("ModFramework/leakfix.dll", "leakfix_start")() -> leakfix_status.txt (next to the DLL)
 */
#define _WIN32_WINNT 0x0600
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const char *game;
    DWORD find_call;      /* call hash_map::find in the animation cache */
    DWORD find_fn;
    DWORD hm_call;        /* call HeightMap::Load in the continent loader */
    DWORD hm_load;
    DWORD snd_stop_call;  /* Sound3D stop -> hand the channel back to the 3D sound system */
    DWORD snd_dtor_call;  /* the same from Sound3D's destructor */
    DWORD snd_release;    /* thiscall on the sound system, 3 stack arguments, ret 0xC */
    DWORD delete_thunk;   /* jmp [delete_import] = the exe's own operator delete (MSVCR80 ??3@YAXPAX@Z) */
    DWORD delete_import;
    DWORD place_back;     /* attack planner, 2nd pass: its back edge cmp [esi+0xFC],0 / ja place_top (13 bytes) */
    DWORD place_top;      /* that pass's start: xor edi,edi / cmp [esi+0x130],edi */
    DWORD place_free;     /* thiscall: free hexes next to a hex that are not in the plan (1 stack argument, ret 4) */
} LeakSites;

static const LeakSites BUILDS[] = {
    { "Ascension to the Throne", 0x4C050F, 0x422D80, 0x528EA6, 0x473370, 0x4C542B, 0x4C548C, 0x4C53A0,
      0x5E3E9C, 0x6073A8, 0x5046EF, 0x504640, 0x500C80 },
    { "Ascension to the Throne: Valkyrie", 0x5F7F2F, 0x5A0170, 0x661026, 0x5AA7B0, 0x5FCD0B, 0x5FCD6C, 0x5FCC80,
      0x71DA5C, 0x74159C, 0x63BFBF, 0x63BF10, 0x638570 },
};
static LeakSites B;                        /* the running game's column (zero = unknown build) */
#define FIND_CALL B.find_call
#define FIND_FN B.find_fn
#define HM_CALL B.hm_call
#define HM_LOAD B.hm_load
#define SND_STOP_CALL B.snd_stop_call
#define SND_DTOR_CALL B.snd_dtor_call
#define SND_RELEASE B.snd_release
#define DELETE_THUNK B.delete_thunk

typedef DWORD *(__fastcall *FindFn)(void *map, void *edx, DWORD *out, const BYTE *key);
typedef int (__fastcall *HmLoadFn)(void *self, void *edx, void *a1, void *a2);
typedef void (__cdecl *DeleteFn)(void *p);
typedef void (__fastcall *SndReleaseFn)(void *system, void *edx, void *a, DWORD b, DWORD c);

static DeleteFn real_delete;
static int find_ok, hm_ok, snd_ok, place_ok, started;
static unsigned long found_by_search, heightmaps_freed, sounds_skipped, plans_stopped;

/* MSVC 8 std::string: text inline at +4 while capacity (+0x18) < 16, else a pointer there; size at +0x14 */
static const char *str_text(const BYTE *s) { return *(const DWORD *)(s + 0x18) >= 16 ? *(const char * const *)(s + 4) : (const char *)(s + 4); }
static DWORD str_size(const BYTE *s) { return *(const DWORD *)(s + 0x14); }

/* map = the cache's hash_map; its list head is at +8: nodes {next, prev, pair<string, Animation*>} */
static DWORD *__fastcall find_fix(void *map, void *edx, DWORD *out, const BYTE *key)
{
    BYTE *head = *(BYTE **)((BYTE *)map + 8);
    DWORD n = str_size(key);
    const char *k = str_text(key);
    BYTE *node;
    int guard = 0;

    if (head != NULL)
        for (node = *(BYTE **)head; node != head && node != NULL && guard < 100000; node = *(BYTE **)node, guard++)
            if (str_size(node + 8) == n && _strnicmp(str_text(node + 8), k, n) == 0) {
                *out = (DWORD)node;
                found_by_search++;
                return out;
            }
    return ((FindFn)FIND_FN)(map, edx, out, key);
}

/* HeightMap: +4 column table, +8 columns, columns of u16 heights; all made with operator new */
static int __fastcall hm_load_fix(void *self, void *edx, void *a1, void *a2)
{
    DWORD *hm = (DWORD *)self;
    void **table = (void **)hm[1];
    DWORD i;

    if (table != NULL && real_delete != NULL) {
        for (i = 0; i < hm[2]; i++)
            real_delete(table[i]);
        real_delete(table);
        hm[1] = 0;
        heightmaps_freed++;
    }
    return ((HmLoadFn)HM_LOAD)(self, edx, a1, a2);
}

/* a sound handed back after the 3D sound system was destroyed: nothing to hand it back to */
static void __fastcall snd_release_fix(void *system, void *edx, void *a, DWORD b, DWORD c)
{
    if (system == NULL) {
        sounds_skipped++;
        return;
    }
    ((SndReleaseFn)SND_RELEASE)(system, edx, a, b, c);
}

/* a file next to this DLL (ModFramework/ in an installed game) */
static void beside_dll(char *out, const char *name);

/* 4. the attack planner's second pass: another pass only while it can still place a unit */
typedef int (__fastcall *PlaceFreeFn)(void *planner, void *edx, DWORD hex);
DWORD leakfix_place_next;                   /* where the thunk goes on: the pass's start, or past the loop */

static void plan_stopped_log(DWORD left, DWORD planned)
{
    char path[MAX_PATH];
    SYSTEMTIME t;
    FILE *f;
    if (plans_stopped > 50)                 /* a few lines are proof enough */
        return;
    beside_dll(path, "leakfix_events.log");
    f = fopen(path, "a");
    if (!f)
        return;
    GetLocalTime(&t);
    fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d  battle: an attack plan had no free hex left for %lu unit(s) "
               "(%lu planned) - the game would have frozen here\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
            t.wSecond, (unsigned long)left, (unsigned long)planned);
    fclose(f);
}

void __cdecl leakfix_place_check(BYTE *planner)
{
    DWORD left = *(DWORD *)(planner + 0xFC);        /* units still without a spot */
    DWORD n = *(DWORD *)(planner + 0x130);          /* hexes planned so far */
    DWORD *plan = *(DWORD **)(planner + 0x12C);
    DWORD i;

    leakfix_place_next = B.place_back + 13;         /* past the loop (xor ebp, ebp) */
    if (left == 0)
        return;
    for (i = 0; i < n; i++)
        if (((PlaceFreeFn)B.place_free)(planner, NULL, plan[i]) > 0) {
            leakfix_place_next = B.place_top;       /* the next pass can place one more */
            return;
        }
    plans_stopped++;
    plan_stopped_log(left, n);
}

void place_thunk(void);
__asm__(
    ".text\n"
    ".globl _place_thunk\n"
    "_place_thunk:\n"                       /* esi = the planner, as everywhere in the loop */
    "    pushal\n"
    "    pushl %esi\n"
    "    call _leakfix_place_check\n"
    "    addl $4, %esp\n"
    "    popal\n"                           /* the code at both targets sets its own flags first */
    "    jmp *_leakfix_place_next\n");

static int patch_place(void)
{
    static const BYTE back_want[9] = { 0x83, 0xBE, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x87 };
    static const BYTE top_want[8] = { 0x33, 0xFF, 0x39, 0xBE, 0x30, 0x01, 0x00, 0x00 };
    static const BYTE plan_want[6] = { 0x8B, 0x96, 0x2C, 0x01, 0x00, 0x00 };
    BYTE *back = (BYTE *)B.place_back, *top = (BYTE *)B.place_top;
    DWORD old;
    int i;

    if (B.place_back == 0 || IsBadReadPtr(back, 15) || IsBadReadPtr(top, 0x27))
        return 0;
    if (back[0] == 0xE9 && (DWORD)(back + 5) + *(LONG *)(back + 1) == (DWORD)&place_thunk)
        return 1;
    /* the back edge to the pass's start, the pass (its plan list and its call of the count), and what follows */
    if (memcmp(back, back_want, 9) != 0 || (DWORD)(back + 13) + *(LONG *)(back + 9) != B.place_top ||
        back[13] != 0x33 || back[14] != 0xED ||
        memcmp(top, top_want, 8) != 0 || memcmp(top + 0x10, plan_want, 6) != 0 ||
        top[0x22] != 0xE8 || (DWORD)(top + 0x27) + *(LONG *)(top + 0x23) != B.place_free)
        return 0;
    if (!VirtualProtect(back, 13, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    back[0] = 0xE9;
    *(LONG *)(back + 1) = (LONG)((BYTE *)&place_thunk - (back + 5));
    for (i = 5; i < 13; i++)
        back[i] = 0x90;
    VirtualProtect(back, 13, old, &old);
    FlushInstructionCache(GetCurrentProcess(), back, 13);
    return 1;
}

static int patch_call(DWORD site, DWORD expect, void *to)
{
    BYTE *p = (BYTE *)site;
    DWORD old;

    if (IsBadReadPtr(p, 5) || p[0] != 0xE8 || *(DWORD *)(p + 1) != expect - (site + 5))
        return 0;
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    *(DWORD *)(p + 1) = (DWORD)to - (site + 5);
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    return 1;
}

static int already(DWORD site, void *to)
{
    BYTE *p = (BYTE *)site;
    return !IsBadReadPtr(p, 5) && p[0] == 0xE8 && *(DWORD *)(p + 1) == (DWORD)to - (site + 5);
}

/* a file next to this DLL (ModFramework/ in an installed game) */
static void beside_dll(char *out, const char *name)
{
    HMODULE self = NULL;
    char *slash;
    out[0] = 0;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)&beside_dll, &self);
    GetModuleFileNameA(self, out, MAX_PATH);
    slash = strrchr(out, '\\');
    if (slash != NULL)
        slash[1] = 0;
    else
        out[0] = 0;
    strcat(out, name);
}

static void write_status(void)
{
    char path[MAX_PATH];
    FILE *f;
    beside_dll(path, "leakfix_status.txt");
    f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "game: %s\n", B.game ? B.game : "unknown build");
    fprintf(f, "animation cache lookup: %s\nheightmap: %s\n", find_ok ? "fixed" : "NOT patched (unknown game build)",
            hm_ok ? "fixed" : (real_delete ? "NOT patched (unknown game build)" : "NOT patched (no MSVCR80 delete)"));
    fprintf(f, "3D sounds after the sound system's shutdown: %s\n", snd_ok ? "guarded" : "NOT patched (unknown game build)");
    fprintf(f, "battle freeze in the attack planner: %s\n", place_ok ? "fixed" : "NOT patched (unknown game build)");
    fprintf(f, "found by the search: %lu, heightmaps freed: %lu, late sounds skipped: %lu, attack plans stopped: %lu\n",
            found_by_search, heightmaps_freed, sounds_skipped, plans_stopped);
    fclose(f);
}

/* the column whose call sites hold the expected calls (or already our patched ones) */
static int calls_to(DWORD site, DWORD target)
{
    BYTE *p = (BYTE *)site;
    return target != 0 && !IsBadReadPtr(p, 5) && p[0] == 0xE8 && *(DWORD *)(p + 1) == target - (site + 5);
}
static void pick_build(void)
{
    size_t i;
    for (i = 0; i < sizeof(BUILDS) / sizeof(BUILDS[0]); i++) {
        const LeakSites *c = &BUILDS[i];
        if ((calls_to(c->find_call, c->find_fn) || calls_to(c->find_call, (DWORD)find_fix)) &&
            (calls_to(c->hm_call, c->hm_load) || calls_to(c->hm_call, (DWORD)hm_load_fix))) {
            B = *c;
            return;
        }
    }
    memset(&B, 0, sizeof B);
}

__declspec(dllexport) int leakfix_start(void *L)
{
    HMODULE self, crt;

    (void)L;
    if (!started) {
        started = 1;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           (LPCSTR)leakfix_start, &self);
        pick_build();
        crt = GetModuleHandleA("MSVCR80.dll");
        /* free through the exe's own import, so the columns go back exactly the way the engine frees memory */
        if (B.delete_thunk != 0 && !IsBadReadPtr((void *)B.delete_thunk, 6) &&
            ((BYTE *)B.delete_thunk)[0] == 0xFF && ((BYTE *)B.delete_thunk)[1] == 0x25 &&
            *(DWORD *)(B.delete_thunk + 2) == B.delete_import &&
            crt != NULL && !IsBadReadPtr((void *)B.delete_import, 4) && *(void **)B.delete_import != NULL)
            real_delete = (DeleteFn)DELETE_THUNK;
        find_ok = B.find_call != 0 &&
                  (already(FIND_CALL, (void *)find_fix) || patch_call(FIND_CALL, FIND_FN, (void *)find_fix));
        hm_ok = real_delete != NULL &&
                (already(HM_CALL, (void *)hm_load_fix) || patch_call(HM_CALL, HM_LOAD, (void *)hm_load_fix));
        snd_ok = B.snd_release != 0 && (already(SND_STOP_CALL, (void *)snd_release_fix) ||
                  patch_call(SND_STOP_CALL, SND_RELEASE, (void *)snd_release_fix)) &&
                 (already(SND_DTOR_CALL, (void *)snd_release_fix) ||
                  patch_call(SND_DTOR_CALL, SND_RELEASE, (void *)snd_release_fix));
        place_ok = patch_place();
    }
    write_status();
    return 0;
}
