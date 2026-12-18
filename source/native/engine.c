/*
 * engine.dll - a real Lua extension for AttT, built on the Lua 5.1 API that is
 * compiled INTO ATThrone.exe (statically linked, not exported).
 *
 *   local Engine = package.loadlib("ModFramework/engine.dll", "engine_open")()
 *   -- nil if this exe's code cannot be recognised (another game build)
 *
 * Mods should not use it directly: ModAPI.Battle wraps it (attaches it to the
 * battle, falls back to nil on other builds).
 *
 * ---------------------------------------------------------------- binding
 * Nothing is taken on trust; everything is FOUND in the running exe and
 * checked (2026-10-26, engine 3):
 *   1. The unit methods are registered from a table of 16-byte entries
 *      (name at +4, C++ function at +0xC). The table is found from the string
 *      "GetHeight" and the code that stores its address.
 *   2. GetHeight's code reads the global Lua state (mov eax, ds:[G]) and calls
 *      lua_pushnumber - both are read out of that code.
 *   3. The rest of lapi.c is compiled next to lua_pushnumber, in source order.
 *      Each function is located by its distance from lua_pushnumber and its
 *      first bytes are compared (call targets ignored).
 *   4. The unit class pointer (vtable) and the field offsets are confirmed
 *      against a live unit with Engine.Attach(unit, health, maxHealth), using
 *      the values the game's own BattleInfo() reports.
 * Any failure means "unavailable" - nothing is called.
 *
 * ---------------------------------------------------------------- safety
 * Only narrow functions with validated arguments are exposed. Every unit
 * handle is re-checked on every call (class pointer, health range, troop and
 * side readable); engine methods are only ever called with arguments built
 * here. The raw readers (Engine.Debug) are read-only and research-only.
 *
 * Build (32-bit, like the game):  gcc -shared -O2 -Wall -static-libgcc -o engine.dll engine.c
 */
#define _WIN32_WINNT 0x0501
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct lua_State lua_State;
typedef float lua_Number;                       /* the game's custom number type */
typedef int (*lua_CFunction)(lua_State *L);

#define LUA_TNUMBER 3
#define LUA_TUSERDATA 7

static int         (*lua_gettop)(lua_State *L);
static void        (*lua_settop)(lua_State *L, int idx);
static int         (*lua_type)(lua_State *L, int idx);
static lua_Number  (*lua_tonumber)(lua_State *L, int idx);
static const char *(*lua_tolstring)(lua_State *L, int idx, size_t *len);
static void       *(*lua_touserdata)(lua_State *L, int idx);
static void        (*lua_pushnumber)(lua_State *L, lua_Number n);
static void        (*lua_pushlstring)(lua_State *L, const char *s, size_t len);
static void        (*lua_pushstring)(lua_State *L, const char *s);
static void        (*lua_pushcclosure)(lua_State *L, lua_CFunction fn, int n);
static void        (*lua_pushboolean)(lua_State *L, int b);
static void        (*lua_getfield)(lua_State *L, int idx, const char *k);
static void        (*lua_createtable)(lua_State *L, int narr, int nrec);
static void        (*lua_setfield)(lua_State *L, int idx, const char *k);
static void        (*lua_rawseti)(lua_State *L, int idx, int n);

/* Each API function: distance from lua_pushnumber and expected first bytes (0x100 = any byte,
   used for call targets), per game build - the compilers laid lapi.c out differently.
   AttT: measured in the Steam exe 1.1.128.0 (lua_pushnumber at 0x4030A0).
   Valkyrie (the sequel): found by disassembly, 2026-11-14 (lua_pushnumber at 0x402EC0); its
   functions have other code, but the same stack arguments. */
#define ANY 0x100
#define NAPI 15
static const char *const API_NAME[NAPI] = {
    "lua_gettop",
    "lua_settop",
    "lua_type",
    "lua_tonumber",
    "lua_tolstring",
    "lua_touserdata",
    "lua_pushnumber",
    "lua_pushlstring",
    "lua_pushstring",
    "lua_pushcclosure",
    "lua_pushboolean",
    "lua_getfield",
    "lua_createtable",
    "lua_setfield",
    "lua_rawseti",
};
static void **const API_SLOT[NAPI] = {
    (void **)&lua_gettop,
    (void **)&lua_settop,
    (void **)&lua_type,
    (void **)&lua_tonumber,
    (void **)&lua_tolstring,
    (void **)&lua_touserdata,
    (void **)&lua_pushnumber,
    (void **)&lua_pushlstring,
    (void **)&lua_pushstring,
    (void **)&lua_pushcclosure,
    (void **)&lua_pushboolean,
    (void **)&lua_getfield,
    (void **)&lua_createtable,
    (void **)&lua_setfield,
    (void **)&lua_rawseti,
};
typedef struct { long delta; short sig[12]; } ApiAt;
static const struct { const char *build; ApiAt at[NAPI]; } API_BUILDS[] = {
    { "Ascension to the Throne", {
        { 0x402A60 - 0x4030A0, { 0x8B,0x4C,0x24,0x04,0x8B,0x41,0x08,0x2B,0x41,0x0C,0xC1,0xF8 } },  /* lua_gettop */
        { 0x402A70 - 0x4030A0, { 0x8B,0x4C,0x24,0x08,0x85,0xC9,0x8B,0x44,0x24,0x04,0x7C,ANY  } },  /* lua_settop */
        { 0x402C20 - 0x4030A0, { 0x8B,0x4C,0x24,0x08,0x8B,0x54,0x24,0x04,0xE8,ANY, ANY, ANY  } },  /* lua_type */
        { 0x402DE0 - 0x4030A0, { 0x8B,0x4C,0x24,0x08,0x8B,0x54,0x24,0x04,0x83,0xEC,0x0C,0x56 } },  /* lua_tonumber */
        { 0x402ED0 - 0x4030A0, { 0x53,0x55,0x8B,0x6C,0x24,0x10,0x56,0x57,0x8B,0x7C,0x24,0x14 } },  /* lua_tolstring */
        { 0x402FD0 - 0x4030A0, { 0x8B,0x4C,0x24,0x08,0x8B,0x54,0x24,0x04,0xE8,ANY, ANY, ANY  } },  /* lua_touserdata */
        { 0, { 0x8B,0x44,0x24,0x04,0xD9,0x44,0x24,0x08,0x8B,0x48,0x08,0xD9 } },  /* lua_pushnumber */
        { 0x4030E0 - 0x4030A0, { 0x53,0x8B,0x5C,0x24,0x08,0x8B,0x43,0x10,0x8B,0x48,0x44,0x3B } },  /* lua_pushlstring */
        { 0x403120 - 0x4030A0, { 0x51,0x53,0x55,0x8B,0x6C,0x24,0x14,0x85,0xED,0x56,0x57,0x75 } },  /* lua_pushstring */
        { 0x4031F0 - 0x4030A0, { 0x53,0x8B,0x5C,0x24,0x08,0x8B,0x43,0x10,0x8B,0x48,0x44,0x3B } },  /* lua_pushcclosure */
        { 0x403280 - 0x4030A0, { 0x8B,0x44,0x24,0x04,0x8B,0x48,0x08,0x33,0xD2,0x39,0x54,0x24 } },  /* lua_pushboolean */
        { 0x403300 - 0x4030A0, { 0x55,0x8B,0xEC,0x83,0xE4,0xF8,0x8B,0x4D,0x0C,0x83,0xEC,0x0C } },  /* lua_getfield */
        { 0x4033D0 - 0x4030A0, { 0x53,0x8B,0x5C,0x24,0x08,0x8B,0x43,0x10,0x8B,0x48,0x44,0x3B } },  /* lua_createtable */
        { 0x4034F0 - 0x4030A0, { 0x55,0x8B,0xEC,0x83,0xE4,0xF8,0x8B,0x4D,0x0C,0x83,0xEC,0x0C } },  /* lua_setfield */
        { 0x403610 - 0x4030A0, { 0x55,0x8B,0xEC,0x83,0xE4,0xF8,0x83,0xEC,0x0C,0x8B,0x4D,0x0C } },  /* lua_rawseti */
    } },
    { "Ascension to the Throne: Valkyrie", {
        { 0x402870 - 0x402EC0, { 0x8B,0x4C,0x24,0x04,0x8B,0x41,0x08,0x2B,0x41,0x0C,0xC1,0xF8 } },  /* lua_gettop */
        { 0x402880 - 0x402EC0, { 0x8B,0x4C,0x24,0x08,0x85,0xC9,0x8B,0x44,0x24,0x04,0x7C,ANY } },  /* lua_settop */
        { 0x402A30 - 0x402EC0, { 0x8B,0x4C,0x24,0x08,0x8B,0x54,0x24,0x04,0xE8,ANY, ANY, ANY } },  /* lua_type */
        { 0x402BF0 - 0x402EC0, { 0x8B,0x4C,0x24,0x08,0x8B,0x54,0x24,0x04,0x83,0xEC,0x0C,0x56 } },  /* lua_tonumber */
        { 0x402CE0 - 0x402EC0, { 0x51,0x53,0x8B,0x5C,0x24,0x10,0x56,0x57,0x8B,0x7C,0x24,0x14 } },  /* lua_tolstring */
        { 0x402DF0 - 0x402EC0, { 0x8B,0x4C,0x24,0x08,0x8B,0x54,0x24,0x04,0xE8,ANY, ANY, ANY } },  /* lua_touserdata */
        { 0, { 0x8B,0x44,0x24,0x04,0xD9,0x44,0x24,0x08,0x8B,0x48,0x08,0xD9 } },  /* lua_pushnumber */
        { 0x402F00 - 0x402EC0, { 0x56,0x8B,0x74,0x24,0x08,0x8B,0x46,0x10,0x8B,0x48,0x44,0x3B } },  /* lua_pushlstring */
        { 0x402F40 - 0x402EC0, { 0x51,0x53,0x55,0x8B,0x6C,0x24,0x14,0x85,0xED,0x56,0x57,0x75 } },  /* lua_pushstring */
        { 0x403010 - 0x402EC0, { 0x53,0x55,0x56,0x8B,0x74,0x24,0x10,0x8B,0x46,0x10,0x8B,0x48 } },  /* lua_pushcclosure */
        { 0x4030B0 - 0x402EC0, { 0x8B,0x44,0x24,0x04,0x8B,0x48,0x08,0x33,0xD2,0x39,0x54,0x24 } },  /* lua_pushboolean */
        { 0x403130 - 0x402EC0, { 0x55,0x8B,0xEC,0x83,0xE4,0xF8,0x8B,0x4D,0x0C,0x83,0xEC,0x0C } },  /* lua_getfield */
        { 0x403200 - 0x402EC0, { 0x56,0x8B,0x74,0x24,0x08,0x8B,0x46,0x10,0x8B,0x48,0x44,0x3B } },  /* lua_createtable */
        { 0x403320 - 0x402EC0, { 0x55,0x8B,0xEC,0x83,0xE4,0xF8,0x8B,0x4D,0x0C,0x83,0xEC,0x0C } },  /* lua_setfield */
        { 0x403400 - 0x402EC0, { 0x55,0x8B,0xEC,0x83,0xE4,0xF8,0x83,0xEC,0x0C,0x8B,0x4D,0x0C } },  /* lua_rawseti */
    } },
};
static const char *api_build = "";

/* Unit (TacticCreature) layout, confirmed by Attach. */
#define U_NAME       0x00C
#define U_MAX_HEALTH 0x1E0
#define U_HEALTH     0x1EC
#define U_BAR_SHOWN  0x3BC                       /* byte: 1 = health bar drawn */
#define U_TROOP      0x2C8
#define T_SIDE       0x094                       /* 0 = player, 1 = enemy */

typedef int  (__attribute__((thiscall)) *method_fn)(void *self, void *ci);
typedef struct { DWORD unknown[3]; int nargs; int base; DWORD pad[4]; } CallInfo;

static DWORD text_lo, text_hi, data_lo, data_hi; /* exe code / everything else */
static DWORD method_table;                       /* first entry of the unit methods */
static lua_State **global_state;
static DWORD unit_vtable;                        /* learned by Attach */
static int api_state = -1;                       /* -1 unchecked, 0 bad, 1 good */
static char api_error[128] = "";

/* ---------------------------------------------------------------- memory */

static int readable(const void *p, size_t n)
{
    MEMORY_BASIC_INFORMATION mbi;
    const DWORD ok = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                     PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

    if (p == NULL || VirtualQuery(p, &mbi, sizeof(mbi)) == 0)
        return 0;
    if (mbi.State != MEM_COMMIT || !(mbi.Protect & ok) || (mbi.Protect & PAGE_GUARD))
        return 0;
    return (const char *)p + n <= (const char *)mbi.BaseAddress + mbi.RegionSize;
}

static int is_code(DWORD a) { return a >= text_lo && a < text_hi; }

static int match(DWORD a, const short *sig, int n)
{
    int i;

    if (!readable((void *)a, n))
        return 0;
    for (i = 0; i < n; i++)
        if (sig[i] != ANY && ((unsigned char *)a)[i] != sig[i])
            return 0;
    return 1;
}

/* ------------------------------------------------ game-specific addresses (engine 22)
   Every address the engine patches or reads, one column per game build (the build bind_api
   recognised by its Lua API layout). 0 = not found in that game: the code at the site is never
   matched (address 0 is not readable), so the feature that needs it stays off there. The
   original game's values are from the Steam exe 1.1.128.0; the sequel's are filled in as each
   feature is ported (tools/exe_match.py, then a check of the code at the site). */
typedef struct {
    DWORD grid_cols;         /* hex grid: column count C */
    DWORD grid_rows;         /* hex grid: row count R */
    DWORD grid_stride;       /* hex grid: 2C + 1 */
    DWORD grid_table;        /* hex grid: table of 16-byte entries */
    DWORD area_obj;          /* the hovered troop's area display */
    DWORD move_obj;          /* the acting troop's movement area display */
    DWORD move_vt;           /* movement area: vtable */
    DWORD move_mesh_vt;      /* movement area: mesh vtable */
    DWORD area_vt;           /* hover area: vtable */
    DWORD area_mesh_vt;      /* hover area: mesh vtable */
    DWORD ctrl_vt;           /* battle controller: vtable */
    DWORD grid_fill;         /* code: area fill reads the grid table */
    DWORD grid_tx;           /* code: tile x store */
    DWORD grid_tz;           /* code: tile z store */
    DWORD grid_ton;          /* code: tile shown store */
    DWORD grid_idx;          /* code: hex index from row/col */
    DWORD grid_rows_code;    /* code: reads the row count */
    DWORD ctrl_cursor;       /* code: controller cursor point +0xA0/+0xA8 */
    DWORD area_code;         /* code: reads the hover area display */
    DWORD area_fx;           /* code: area effect fields */
    DWORD teleport_fx;       /* code: controller +0x2A0 (Teleport effect) */
    DWORD area_refill;       /* code: the movement area refill */
    DWORD spell_vt;          /* spell object: vtable */
    DWORD spell_vt_slot;     /* spell object vtable slot +0x68 (CanTargetUnit) */
    DWORD can_target_fn;     /* CanTargetUnit */
    DWORD spell_armed;       /* code: controller +0x1C0 armed spell */
    DWORD spell_type4;       /* code: spell Type 4 test */
    DWORD spell_store;       /* code: spell point store */
    DWORD place_at_hex;      /* put a unit on hex N (thiscall, ret 4) */
    DWORD place_occupy;      /* code: hex occupant store */
    DWORD defeat_site;       /* the call of Defeat in the turn update */
    DWORD defeat_fn;         /* Defeat(scene, picture) */
    DWORD won_fn;            /* EndBattleWon (thiscall, ret 8) */
    DWORD pending_set_a;     /* end of the blow setter 0x511E10 (ret 8 + int3) */
    DWORD pending_set_b;     /* epilogue of the Lua SetSubHealth setter 0x512A10 */
    DWORD reg_ptr;           /* spell class registry pointer */
    DWORD reg_get;           /* spell class registry getter */
    DWORD reg_vtable;        /* spell class registry vtable */
    DWORD map_index;         /* std::map<string, factory>::operator[] */
    DWORD reg_ctor_lo;       /* registry constructor: scan start */
    DWORD reg_ctor_hi;       /* registry constructor: scan end */
    DWORD list_vtable;       /* action list vtable */
    DWORD clip_vtable;       /* clip vtable */
    DWORD list_ctor;         /* code: action list constructor stores its vtable */
    DWORD action_play;       /* start an action */
    DWORD crit_key;          /* code: GetCritKeyCast reads the action */
    DWORD clip_ctor;         /* code: clip constructor stores its vtable */
    DWORD tie_site;          /* turn order comparator: equal-speed branch */
    DWORD tie_true;          /* comparator: return true */
    DWORD tie_false;         /* comparator: return false */
    DWORD tie_cmp;           /* comparator: compare the layout numbers */
    DWORD ai_site;           /* enemy turn: je to 'nothing' */
    DWORD ai_done;           /* enemy turn: the 'nothing' target */
    DWORD walk_site;         /* walk towards: the chosen hex */
    DWORD walk_back;         /* walk towards: after the replaced code */
    DWORD fn_next;           /* controller: next troop */
    DWORD fn_wait;           /* controller: WAIT */
    DWORD fn_walk;           /* controller: walk towards troop N */
    DWORD fn_area;           /* troop: move area */
    DWORD ai_answer_code;    /* code: the 'shoot' compare before ai_site */
    DWORD ai_shoot_push;     /* code: push "shoot" */
    DWORD str_eq_import;     /* import slot: std::string operator== */
    DWORD shoot_text;        /* the text "shoot" */
    DWORD ai_fly;            /* code: the camera flight timer */
    DWORD ai_again;          /* code: the call of the enemy turn again */
    DWORD enemy_turn_fn;     /* the enemy turn */
    DWORD area_end;          /* code: ret 8 of the move area function */
    DWORD status_obj;        /* the status line object pointer */
    DWORD status_set;        /* status line: set text */
    DWORD str_ctor;          /* import slot: std::string(const char *) */
    DWORD str_dtor;          /* import slot: ~std::string */
    DWORD status_call;       /* code: the engine's own status call */
    DWORD status_ctor_call;  /* code: its string constructor call */
    DWORD status_dtor_call;  /* code: its string destructor call */
    DWORD ctl_cursor_x;      /* controller: cursor ground point x */
    DWORD ctl_cursor_z;      /* controller: cursor ground point z */
    DWORD ctl_state;         /* controller: state (12 = the opening camera flight) */
    DWORD ctl_teleport_fx;   /* controller: the Teleport area effect */
    DWORD ctl_armed;         /* controller: the armed spell */
    DWORD ctl_round1;        /* controller: 1 in the first round */
    DWORD ctl_queue;         /* controller: current queue entry {troop, waited} */
    DWORD ctl_fly_speed;     /* controller: camera flight turn speed */
    DWORD ctl_fly_time;      /* controller: camera flight timer (ms) */
    DWORD ctl_size;          /* controller: bytes read */
    DWORD won_arg_a;         /* controller: EndBattleWon's 1st argument */
    DWORD won_arg_b;         /* controller: EndBattleWon's 2nd argument */
    DWORD scene_ctrl;        /* the Lua battle scene object: its controller */
    DWORD menu_site;         /* the controller update's state switch: mov eax, [esi + ctl_state] */
    DWORD menu_fn;           /* the battle screen opens its game menu (thiscall, no arguments) */
    DWORD menu_input_code;   /* the key handler reading the input list (checks ctl_input) */
    DWORD ctl_input;         /* controller: the input object (+0x660 key events, +0x664 count) */
    DWORD ctl_screen;        /* controller: the battle screen (+0x110 its state: 0 battle, 4 menu) */
    DWORD timer_tick;        /* the frame timer's tick (thiscall, frame ms at +0x14, returned in st0) */
    DWORD bink_open_slot;    /* import slot: binkw32 _BinkOpen@8 (videos; 0 = the game has no Bink) */
    DWORD shot_code;         /* the key handler's shot on a click (player's turn) */
    DWORD shot_aim;          /* aimer ([ctl + ctl_aimer]): (troop, unit) - turn towards it */
    DWORD shot_face;         /* controller: (troop, unit, player, 0) */
    DWORD shot_note;         /* controller: (troop, target troop, 1, std::string, 0) */
    DWORD shot_fire;         /* aimer: (troop, unit) - the shot itself */
    DWORD shot_text;         /* the empty text the click passes to shot_note */
    DWORD shot_done;         /* code: hovered = 0, state = 4 after the click's shot */
} Sites;

static const Sites SITES[] = {
    {   /* Ascension to the Throne */
        .grid_cols = 0x6CA8BC,
        .grid_rows = 0x6CA8C0,
        .grid_stride = 0x6CA8C4,
        .grid_table = 0x6CA8C8,
        .area_obj = 0x6CA8F4,
        .move_obj = 0x6CA8F0,
        .move_vt = 0x61479C,
        .move_mesh_vt = 0x6147A4,
        .area_vt = 0x6148A8,
        .area_mesh_vt = 0x61483C,
        .ctrl_vt = 0x6139C0,
        .grid_fill = 0x4FD949,
        .grid_tx = 0x4FD97E,
        .grid_tz = 0x4FD989,
        .grid_ton = 0x4FD98E,
        .grid_idx = 0x4FCADC,
        .grid_rows_code = 0x4FCAD2,
        .ctrl_cursor = 0x51017C,
        .area_code = 0x511797,
        .area_fx = 0x523215,
        .teleport_fx = 0x50F215,
        .area_refill = 0x508415,
        .spell_vt = 0x61D37C,
        .spell_vt_slot = 0x61D3E4,
        .can_target_fn = 0x573400,
        .spell_armed = 0x5104CE,
        .spell_type4 = 0x5733D6,
        .spell_store = 0x5733E2,
        .place_at_hex = 0x511B30,
        .place_occupy = 0x511B84,
        .defeat_site = 0x50BA2D,
        .defeat_fn = 0x519990,
        .won_fn = 0x51CEB0,
        .pending_set_a = 0x511E34,
        .pending_set_b = 0x512A8E,
        .reg_ptr = 0x6CA52C,
        .reg_get = 0x4C73E0,
        .reg_vtable = 0x61D724,
        .map_index = 0x5542E0,
        .reg_ctor_lo = 0x5754F0,
        .reg_ctor_hi = 0x575A10,
        .list_vtable = 0x611CE8,
        .clip_vtable = 0x60863C,
        .list_ctor = 0x4CB9BB,
        .action_play = 0x4CAFE0,
        .crit_key = 0x513658,
        .clip_ctor = 0x42B2FE,
        .tie_site = 0x508876,
        .tie_true = 0x508886,
        .tie_false = 0x50888C,
        .tie_cmp = 0x50887C,
        .ai_site = 0x510BAF,
        .ai_done = 0x510C5B,
        .walk_site = 0x50C349,
        .walk_back = 0x50C34F,
        .fn_next = 0x50B9A0,
        .fn_wait = 0x50C280,
        .fn_walk = 0x50C2D0,
        .fn_area = 0x51D6D0,
        .ai_answer_code = 0x510BA4,
        .ai_shoot_push = 0x510B9E,
        .str_eq_import = 0x6071E4,
        .shoot_text = 0x613204,
        .ai_fly = 0x5112DA,
        .ai_again = 0x5114B2,
        .enemy_turn_fn = 0x510690,
        .area_end = 0x51D9F2,
        .status_obj = 0x6CA8DC,
        .status_set = 0x4AF480,
        .str_ctor = 0x607324,
        .str_dtor = 0x607330,
        .status_call = 0x51144F,
        .status_ctor_call = 0x511440,
        .status_dtor_call = 0x511471,
        .ctl_cursor_x = 0x0A0,
        .ctl_cursor_z = 0x0A8,
        .ctl_state = 0x098,
        .ctl_teleport_fx = 0x2A0,
        .ctl_armed = 0x1C0,
        .ctl_round1 = 0x1C4,
        .ctl_queue = 0x27C,
        .ctl_fly_speed = 0x280,
        .ctl_fly_time = 0x284,
        .ctl_size = 0x2A4,
        .won_arg_a = 0x160,
        .won_arg_b = 0x188,
        .scene_ctrl = 0x0BC,
        .menu_site = 0x5112C4, .menu_fn = 0x519CE0, .menu_input_code = 0x50EF65,
        .ctl_input = 0x06C, .ctl_screen = 0x048,
        .timer_tick = 0x4E4220,
        .bink_open_slot = 0x607734,
        .shot_code = 0x50F0B0, .shot_aim = 0x503D20, .shot_face = 0x50E2D0, .shot_note = 0x508BA0,
        .shot_fire = 0x504D70, .shot_text = 0x60FA8B, .shot_done = 0x50F7D6,
    },
    {   /* Ascension to the Throne: Valkyrie - tools/port_engine_sites.py, 2026-12-03 */
        .grid_cols = 0x880034, .grid_rows = 0x880038, .grid_stride = 0x88003C, .grid_table = 0x880040,
        .area_obj = 0x88006C, .move_obj = 0x880068, .move_vt = 0x74EAAC, .move_mesh_vt = 0x74EAB4,
        .area_vt = 0x74EBB8, .area_mesh_vt = 0x74EB4C, .ctrl_vt = 0x74DBEC,
        .grid_fill = 0x635259, .grid_tx = 0x63528E, .grid_tz = 0x635299, .grid_ton = 0x63529E,
        .grid_idx = 0x6344AC, .grid_rows_code = 0x6344A2, .ctrl_cursor = 0x647BFC, .area_code = 0x649227,
        .area_fx = 0x65B3F5, .teleport_fx = 0x646C95, .area_refill = 0x63FDA5,
        .spell_vt = 0x757684, .spell_vt_slot = 0x7576EC, .can_target_fn = 0x6AAD20, .spell_armed = 0x647F51,
        .spell_type4 = 0x6AACF6, .spell_store = 0x6AAD02,
        .place_at_hex = 0x6495C0, .place_occupy = 0x649614,
        .defeat_site = 0x64331D, .defeat_fn = 0x651550, .won_fn = 0x654DF0,
        .pending_set_a = 0x6498C4, .pending_set_b = 0x64A51E,
        .reg_ptr = 0x87FCA4, .reg_get = 0x5FECA0, .reg_vtable = 0x757A54, .map_index = 0x5F64F0,
        .reg_ctor_lo = 0x6ACE30, .reg_ctor_hi = 0x6AD350,
        .list_vtable = 0x74BF18, .clip_vtable = 0x7425D4, .list_ctor = 0x6032EB, .action_play = 0x602910,
        .crit_key = 0x64B0F8, .clip_ctor = 0x56271E,
        .tie_site = 0x640176, .tie_true = 0x640186, .tie_false = 0x64018C, .tie_cmp = 0x64017C,
        .ai_site = 0x64863F, .ai_done = 0x6486EB, .walk_site = 0x643C59, .walk_back = 0x643C5F,
        .fn_next = 0x643290, .fn_wait = 0x643B90, .fn_walk = 0x643BE0, .fn_area = 0x6556C0,
        .ai_answer_code = 0x648634, .ai_shoot_push = 0x64862E, .str_eq_import = 0x741394, .shoot_text = 0x74D434,
        .ai_fly = 0x648D6A, .ai_again = 0x648F42, .enemy_turn_fn = 0x648120, .area_end = 0x6559E2,
        .status_obj = 0x880054, .status_set = 0x5E7490, .str_ctor = 0x741380, .str_dtor = 0x741374,
        .status_call = 0x648EDF, .status_ctor_call = 0x648ED0, .status_dtor_call = 0x648F01,
        /* the controller: every field from +0x98 on is 4 bytes later than in the original */
        .ctl_cursor_x = 0x0A4, .ctl_cursor_z = 0x0AC, .ctl_state = 0x09C, .ctl_teleport_fx = 0x2A4,
        .ctl_armed = 0x1C4, .ctl_round1 = 0x1C8, .ctl_queue = 0x280, .ctl_fly_speed = 0x284,
        .ctl_fly_time = 0x288, .ctl_size = 0x2A8, .won_arg_a = 0x164, .won_arg_b = 0x18C,
        .scene_ctrl = 0x0BC,                  /* the Lua scene object (checked at run time) */
        .menu_site = 0x648D54, .menu_fn = 0x6518A0, .menu_input_code = 0x6469E5,
        .ctl_input = 0x070, .ctl_screen = 0x048,
        .timer_tick = 0x61BFB0,
    },
};
static Sites S;                       /* the running game's column (zero until bind_api) */
/* targets the hand-written thunks jump to (assembly reads plain variables) */
DWORD g_defeat_fn, g_won_fn, g_can_target_fn, g_tie_true, g_tie_false, g_tie_cmp, g_ai_done, g_walk_back,
      g_won_arg_a, g_won_arg_b, g_ctl_state, g_menu_back;

static void use_sites(size_t game)
{
    if (game < sizeof(SITES) / sizeof(SITES[0]))
        S = SITES[game];
    else
        memset(&S, 0, sizeof S);
    g_defeat_fn = S.defeat_fn; g_won_fn = S.won_fn; g_can_target_fn = S.can_target_fn;
    g_tie_true = S.tie_true; g_tie_false = S.tie_false; g_tie_cmp = S.tie_cmp;
    g_ai_done = S.ai_done; g_walk_back = S.walk_back;
    g_won_arg_a = S.won_arg_a; g_won_arg_b = S.won_arg_b;
    g_ctl_state = S.ctl_state; g_menu_back = S.menu_site ? S.menu_site + 6 : 0;
}

/* the DWORD at at + off is value (an address the code refers to) */
static int refers(DWORD at, int off, DWORD value)
{
    return value != 0 && readable((void *)(at + off), 4) && *(const DWORD *)(at + off) == value;
}

/* the rel32 call (E8) or jump (0F 8x) at `at` goes to target */
static int calls(DWORD at, DWORD target)
{
    const unsigned char *p = (const unsigned char *)at;
    if (target == 0 || !readable(p, 6))
        return 0;
    if (p[0] == 0xE8 || p[0] == 0xE9)
        return at + 5 + *(const LONG *)(p + 1) == target;
    if (p[0] == 0x0F && (p[1] & 0xF0) == 0x80)
        return at + 6 + *(const LONG *)(p + 2) == target;
    return 0;
}

static int fail(const char *why)
{
    snprintf(api_error, sizeof(api_error), "%s", why);
    return api_state = 0;
}

/* ---------------------------------------------------------------- binding */

static int find_image(void)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt;
    IMAGE_SECTION_HEADER *s;
    int i;

    if (base == NULL || ((IMAGE_DOS_HEADER *)base)->e_magic != IMAGE_DOS_SIGNATURE)
        return 0;
    nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    s = IMAGE_FIRST_SECTION(nt);
    data_lo = (DWORD)base;
    data_hi = (DWORD)base + nt->OptionalHeader.SizeOfImage;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, s++)
        if (s->Characteristics & IMAGE_SCN_CNT_CODE) {
            text_lo = (DWORD)base + s->VirtualAddress;
            text_hi = text_lo + s->Misc.VirtualSize;
        }
    return text_lo != 0;
}

/* The address of a NUL-terminated string in the exe's non-code part. */
static DWORD find_string(const char *str)
{
    size_t n = strlen(str) + 1;
    DWORD a;

    for (a = text_hi; a + n < data_hi; a++)
        if (readable((void *)a, n) && memcmp((void *)a, str, n) == 0 && ((char *)a)[-1] == '\0')
            return a;
    return 0;
}

/* Code that does  mov dword ptr [X], imm32  with imm32 == value -> X. */
static DWORD find_store_of(DWORD value)
{
    DWORD a;

    for (a = text_lo; a + 10 < text_hi; a++) {
        BYTE *p = (BYTE *)a;
        if (p[0] == 0xC7 && p[1] == 0x05 && *(DWORD *)(p + 6) == value)
            return *(DWORD *)(p + 2);
    }
    return 0;
}

static int bind_api(void)
{
    DWORD str, slot, gh, a, pushnumber = 0;
    size_t i, b;

    if (api_state >= 0)
        return api_state;
    if (!find_image())
        return fail("exe image not found");

    /* 1. GetHeight's registration entry -> the method table */
    if ((str = find_string("GetHeight")) == 0)
        return fail("string GetHeight not found");
    if ((slot = find_store_of(str)) == 0 || !readable((void *)(slot + 8), 4))
        return fail("GetHeight registration not found");
    method_table = slot - 4;                     /* entry: +4 name, +0xC function */
    while (readable((void *)(method_table - 16), 16)) {
        const char *n = *(const char **)(method_table - 16 + 4);
        if (n == NULL || !readable(n, 2) || n[0] < 'A' || n[0] > 'Z')
            break;
        method_table -= 16;
    }
    gh = *(DWORD *)(slot + 8);
    if (!is_code(gh))
        return fail("GetHeight function not in code");

    /* 2. inside GetHeight: mov eax, ds:[G]; push ecx; fstp [esp]; push eax; call pushnumber */
    for (a = gh; a < gh + 0x80; a++) {
        BYTE *p = (BYTE *)a;
        if (p[0] == 0xA1 && p[5] == 0x51 && p[6] == 0xD9 && p[7] == 0x1C && p[8] == 0x24 &&
            p[9] == 0x50 && p[10] == 0xE8) {
            global_state = *(lua_State ***)(p + 1);
            pushnumber = a + 15 + *(long *)(p + 11);
            break;
        }
    }
    if (pushnumber == 0 || !is_code(pushnumber) || !readable(global_state, 4))
        return fail("lua_pushnumber not found in GetHeight");

    /* 3. the rest of lapi.c around it, laid out as one of the known builds */
    for (b = 0; b < sizeof(API_BUILDS) / sizeof(API_BUILDS[0]); b++) {
        for (i = 0; i < NAPI; i++) {
            DWORD f = pushnumber + API_BUILDS[b].at[i].delta;
            if (!is_code(f) || !match(f, API_BUILDS[b].at[i].sig, 12))
                break;
        }
        if (i == NAPI) {
            for (i = 0; i < NAPI; i++)
                *API_SLOT[i] = (void *)(pushnumber + API_BUILDS[b].at[i].delta);
            api_build = API_BUILDS[b].build;
            use_sites(b);
            return api_state = 1;
        }
        if (b == 0)
            snprintf(api_error, sizeof(api_error), "%s does not match", API_NAME[i]);
    }
    return api_state = 0;
}

/* ---------------------------------------------------------------- helpers */

/* Handles travel as hex strings: Lua numbers are 32-bit floats here. */
static DWORD arg_handle(lua_State *L, int idx)
{
    const char *s;

    if (lua_type(L, idx) == LUA_TUSERDATA) {
        DWORD *block = (DWORD *)lua_touserdata(L, idx);
        return (block != NULL && readable(block, 4)) ? *block : 0;
    }
    s = lua_tolstring(L, idx, NULL);
    return s != NULL ? (DWORD)strtoul(s, NULL, 16) : 0;
}

static void push_handle(lua_State *L, DWORD a)
{
    char buf[16];

    snprintf(buf, sizeof(buf), "%08lX", (unsigned long)a);
    lua_pushstring(L, buf);
}

static int arg_number(lua_State *L, int idx, lua_Number *out)
{
    if (lua_type(L, idx) != LUA_TNUMBER)
        return 0;
    *out = lua_tonumber(L, idx);
    return 1;
}

static DWORD find_method(const char *name)
{
    DWORD e;

    for (e = method_table; readable((void *)e, 16); e += 16) {
        const char *n = *(const char **)(e + 4);
        DWORD fn = *(DWORD *)(e + 12);
        if (n == NULL || !readable(n, 1))
            break;
        if (strcmp(n, name) == 0)
            return is_code(fn) ? fn : 0;
    }
    return 0;
}

/* A live unit: our class, sane health, readable troop with a 0/1 side. */
static int side_of(DWORD u)
{
    DWORD troop;
    int side, max, hp;

    if (unit_vtable == 0 || !readable((void *)u, 0x400) || *(DWORD *)u != unit_vtable)
        return -1;
    max = *(int *)(u + U_MAX_HEALTH);
    hp = *(int *)(u + U_HEALTH);
    if (max <= 0 || max > 1000000 || hp < 0 || hp > max)
        return -1;
    troop = *(DWORD *)(u + U_TROOP);
    if (!readable((void *)troop, T_SIDE + 4))
        return -1;
    side = *(int *)(troop + T_SIDE);
    return (side == 0 || side == 1) ? side : -1;
}

static int valid_unit(DWORD u) { return side_of(u) >= 0; }

/* Call a unit method with numbers we supply; returns how many results it
   left on the stack (the caller must restore the stack). */
static int call_method(lua_State *L, DWORD u, const char *name, const lua_Number *args, int n)
{
    DWORD fn = find_method(name);
    CallInfo ci;
    int i;

    if (fn == 0 || *global_state != L)
        return -1;
    memset(&ci, 0, sizeof(ci));
    ci.base = lua_gettop(L);                     /* 'self' slot; args follow */
    for (i = 0; i < n; i++)
        lua_pushnumber(L, args[i]);
    ci.nargs = n;
    return ((method_fn)fn)((void *)u, &ci);
}

/* Position of a unit via its own GetPos (returns a table {x, y, z}). */
static int unit_pos3(lua_State *L, DWORD u, lua_Number *x, lua_Number *z, lua_Number *y)
{
    int top = lua_gettop(L), ok = 0;

    if (call_method(L, u, "GetPos", NULL, 0) >= 1) {
        lua_getfield(L, -1, "x");
        *x = lua_tonumber(L, -1);
        lua_getfield(L, -2, "z");
        *z = lua_tonumber(L, -1);
        if (y) {
            lua_getfield(L, -3, "y");
            *y = lua_tonumber(L, -1);
        }
        ok = 1;
    }
    lua_settop(L, top);
    return ok;
}

static int unit_pos(lua_State *L, DWORD u, lua_Number *x, lua_Number *z)
{
    return unit_pos3(L, u, x, z, NULL);
}

/* The highest address the process can use: 2 GB normally, 4 GB when the exe is large-address-aware
   (64-bit Windows) - a fixed 2 GB limit would miss units allocated above it. */
static DWORD top_address(void)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (DWORD)si.lpMaximumApplicationAddress;
}

/* All living units in memory (by class pointer, then validated; health > 0). */
static int collect_units(DWORD *out, int max)
{
    MEMORY_BASIC_INFORMATION mbi;
    char *p = (char *)0x10000;
    int n = 0;
    DWORD top = top_address();

    while ((DWORD)p < top && (DWORD)p >= 0x10000 && VirtualQuery(p, &mbi, sizeof(mbi)) != 0) {
        char *start = (char *)mbi.BaseAddress, *end = start + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && mbi.Protect == PAGE_READWRITE) {
            DWORD *q;
            for (q = (DWORD *)start; (char *)(q + 1) <= end && n < max; q++)
                if (*q == unit_vtable && valid_unit((DWORD)q) && *(int *)((DWORD)q + U_HEALTH) > 0)
                    out[n++] = (DWORD)q;      /* dead units stay in memory as corpses */
        }
        p = end;
    }
    return n;
}

/* --------------------------------------------------------- the functions */

static int e_version(lua_State *L)
{
    lua_pushstring(L, "engine 34");
    return 1;
}

/* Engine.Attach(unit, health, maxHealth) -> true | nil, reason
   unit = a TacticCreature userdata the game gave Lua (e.g. the current troop's
   unit); health/maxHealth = what its BattleInfo() reports. Learns the class
   pointer and confirms the field offsets. Needed once per process. */
static int e_attach(lua_State *L)
{
    DWORD *block, u, vt, troop;
    lua_Number hp, max;
    int side;

    if (lua_type(L, 1) != LUA_TUSERDATA || !arg_number(L, 2, &hp) || !arg_number(L, 3, &max)) {
        lua_pushboolean(L, 0); lua_pushstring(L, "usage: Attach(unit userdata, health, maxHealth)");
        return 2;
    }
    block = (DWORD *)lua_touserdata(L, 1);
    if (block == NULL || !readable(block, 4) || !readable((void *)(u = *block), 0x400)) {
        lua_pushboolean(L, 0); lua_pushstring(L, "unit object not readable");
        return 2;
    }
    vt = *(DWORD *)u;
    if (vt < text_hi || vt >= data_hi) {
        lua_pushboolean(L, 0); lua_pushstring(L, "unit class pointer not in the exe");
        return 2;
    }
    if (*(int *)(u + U_HEALTH) != (int)hp || *(int *)(u + U_MAX_HEALTH) != (int)max) {
        lua_pushboolean(L, 0); lua_pushstring(L, "health fields do not match BattleInfo");
        return 2;
    }
    troop = *(DWORD *)(u + U_TROOP);
    side = readable((void *)troop, T_SIDE + 4) ? *(int *)(troop + T_SIDE) : -1;
    if (side != 0 && side != 1) {
        lua_pushboolean(L, 0); lua_pushstring(L, "troop side not found");
        return 2;
    }
    if (find_method("GetPos") == 0 || find_method("SubHealth") == 0 ||
        find_method("SetSubHealth") == 0 || find_method("PlayDefense") == 0) {
        lua_pushboolean(L, 0); lua_pushstring(L, "unit methods not found");
        return 2;
    }
    unit_vtable = vt;
    lua_pushboolean(L, 1);
    return 1;
}

/* Engine.Units([side]) -> list of unit handles; side 0 = player, 1 = enemy */
static int e_units(lua_State *L)
{
    static DWORD found[512];
    lua_Number want = -1;
    int n, i, k = 0;

    if (unit_vtable == 0)
        return 0;
    arg_number(L, 1, &want);
    n = collect_units(found, 512);
    lua_createtable(L, n, 0);
    for (i = 0; i < n; i++)
        if (want < 0 || side_of(found[i]) == (int)want) {
            push_handle(L, found[i]);
            lua_rawseti(L, -2, ++k);
        }
    return 1;
}

/* Engine.UnitsNear(x, z, radius[, side]) -> list of handles, nearest first */
static int e_units_near(lua_State *L)
{
    static DWORD found[512];
    static float dist[512];
    lua_Number x, z, r, want = -1;
    int n, i, j, k = 0;

    if (unit_vtable == 0 || !arg_number(L, 1, &x) || !arg_number(L, 2, &z) || !arg_number(L, 3, &r))
        return 0;
    arg_number(L, 4, &want);
    n = collect_units(found, 512);
    for (i = 0; i < n; i++) {                   /* keep the ones in range */
        lua_Number ux, uz;
        if ((want >= 0 && side_of(found[i]) != (int)want) || !unit_pos(L, found[i], &ux, &uz))
            continue;
        dist[k] = (float)sqrt((ux - x) * (ux - x) + (uz - z) * (uz - z));
        if (dist[k] <= r)
            found[k++] = found[i];
    }
    for (i = 1; i < k; i++)                     /* nearest first */
        for (j = i; j > 0 && dist[j] < dist[j - 1]; j--) {
            float d = dist[j]; DWORD f = found[j];
            dist[j] = dist[j - 1]; found[j] = found[j - 1];
            dist[j - 1] = d; found[j - 1] = f;
        }
    lua_createtable(L, k, 0);
    for (i = 0; i < k; i++) {
        push_handle(L, found[i]);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

/* Engine.UnitName(u) -> "uPeter". The name is an MSVC std::string: 16 bytes of
 * text or a pointer, then size (+0x10) and capacity (+0x14); capacity >= 16 means
 * the text lives behind the pointer (seen with "uModHarbourGuard", 16 chars). */
static int e_unit_name(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    DWORD size, cap;
    const char *text;

    if (!valid_unit(u))
        return 0;
    size = *(DWORD *)(u + U_NAME + 0x10);
    cap = *(DWORD *)(u + U_NAME + 0x14);
    if (size > 255 || cap < size)
        return 0;
    text = cap >= 16 ? *(const char **)(u + U_NAME) : (const char *)(u + U_NAME);
    if (!readable(text, size + 1))
        return 0;
    lua_pushlstring(L, text, size);
    return 1;
}

/* Engine.UnitHealth(u) -> health, maxHealth */
static int e_unit_health(lua_State *L)
{
    DWORD u = arg_handle(L, 1);

    if (!valid_unit(u))
        return 0;
    lua_pushnumber(L, (lua_Number)*(int *)(u + U_HEALTH));
    lua_pushnumber(L, (lua_Number)*(int *)(u + U_MAX_HEALTH));
    return 2;
}

/* Engine.UnitSide(u) -> 0 player, 1 enemy */
static int e_unit_side(lua_State *L)
{
    int side = side_of(arg_handle(L, 1));

    if (side < 0)
        return 0;
    lua_pushnumber(L, (lua_Number)side);
    return 1;
}

/* Engine.UnitStats(u) -> the table the unit's own BattleInfo() returns
   (Health, TabHealth, Armor, Damage, Speed, MagicResist, ...). */
static int e_unit_stats(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    int top, n;

    if (!valid_unit(u))
        return 0;
    top = lua_gettop(L);
    n = call_method(L, u, "BattleInfo", NULL, 0);
    if (n < 1 || lua_gettop(L) < top + 1) {
        lua_settop(L, top);
        return 0;
    }
    lua_settop(L, top + 1);                     /* keep just the table */
    return 1;
}

/* Engine.UnitPosition(u) -> x, z, y (engine 21: y = the unit's height, from the same GetPos table) */
static int e_unit_position(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number x, z, y = 0;

    if (!valid_unit(u) || !unit_pos3(L, u, &x, &z, &y))
        return 0;
    lua_pushnumber(L, x);
    lua_pushnumber(L, z);
    lua_pushnumber(L, y);
    return 3;
}

/* Engine.DamageUnit(u, amount[, fromX, fromZ]) -> damage dealt
   Instant health loss (with an optional reaction; its floating number shows 0).
   For a normal-looking hit use Engine.HitUnit.
   amount is clamped to 0..current health. */
static int e_damage_unit(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number amount, args[3];
    int hp, top = lua_gettop(L), dmg;

    if (!valid_unit(u) || !arg_number(L, 2, &amount))
        return 0;
    hp = *(int *)(u + U_HEALTH);
    dmg = (int)amount;
    if (dmg < 0) dmg = 0;
    if (dmg > hp) dmg = hp;
    args[0] = (lua_Number)dmg;
    call_method(L, u, "SetSubHealth", args, 1);
    lua_settop(L, top);
    if (arg_number(L, 3, &args[0]) && arg_number(L, 4, &args[1])) {
        args[2] = 5;                             /* frames before the reaction */
        call_method(L, u, "PlayDefense", args, 3);
        lua_settop(L, top);
    }
    args[0] = (lua_Number)dmg;
    call_method(L, u, "SubHealth", args, 1);
    lua_settop(L, top);
    lua_pushnumber(L, (lua_Number)dmg);
    return 1;
}

/* engine 20: Engine.HealUnit(u, amount) -> health restored. Adds health with the unit's own
   AddHealth method, clamped to what it is missing (a dead unit is never healed). */
static int e_heal_unit(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number amount, args[1];
    int hp, max, top = lua_gettop(L), n;

    if (!valid_unit(u) || !arg_number(L, 2, &amount))
        return 0;
    hp = *(int *)(u + U_HEALTH);
    max = *(int *)(u + U_MAX_HEALTH);
    n = (int)amount;
    if (hp <= 0 || n <= 0) n = 0;
    if (n > max - hp) n = max - hp;
    if (n > 0) {
        args[0] = (lua_Number)n;
        call_method(L, u, "AddHealth", args, 1);
        lua_settop(L, top);
    }
    lua_pushnumber(L, (lua_Number)n);
    return 1;
}

/* engine 20: Engine.ReduceHealth(u, amount) -> health taken. Lowers the unit's maximum health by
   amount (at least 1 stays) and its health by the same amount, never below 1 (a living unit is never
   killed this way; a dead one is left alone). The engine's SetHealth (0x513FA0, through the unit's own
   SubHealth) clamps to the new maximum and redraws the health bar from it. */
static int e_reduce_health(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number amount, args[1];
    int hp, max, n, newMax, newHp, top = lua_gettop(L);

    if (!valid_unit(u) || !arg_number(L, 2, &amount))
        return 0;
    hp = *(int *)(u + U_HEALTH);
    max = *(int *)(u + U_MAX_HEALTH);
    n = (int)amount;
    if (hp <= 0 || n <= 0) {
        lua_pushnumber(L, 0);
        return 1;
    }
    newMax = max - n;
    if (newMax < 1) newMax = 1;
    newHp = hp - n;
    if (newHp < 1) newHp = 1;
    if (newHp > newMax) newHp = newMax;
    *(int *)(u + U_MAX_HEALTH) = newMax;
    args[0] = (lua_Number)(hp - newHp);
    call_method(L, u, "SubHealth", args, 1);
    lua_settop(L, top);
    lua_pushnumber(L, (lua_Number)(hp - newHp));
    return 1;
}

/* engine 25: Engine.RaiseHealth(u, amount) -> health given. The mirror of ReduceHealth: raises the
   unit's maximum health by amount, then its health by the same amount with the unit's own AddHealth
   (whose SetHealth clamps to the new maximum and redraws the health bar from it). A dead unit is left
   alone. (The Difficulty mod's "weakened" debuff gives its health back this way when it is purified.) */
static int e_raise_health(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number amount, args[1];
    int hp, max, n, top = lua_gettop(L);

    if (!valid_unit(u) || !arg_number(L, 2, &amount))
        return 0;
    hp = *(int *)(u + U_HEALTH);
    max = *(int *)(u + U_MAX_HEALTH);
    n = (int)amount;
    if (hp <= 0 || n <= 0 || n > 1000000) {
        lua_pushnumber(L, 0);
        return 1;
    }
    *(int *)(u + U_MAX_HEALTH) = max + n;
    args[0] = (lua_Number)n;
    call_method(L, u, "AddHealth", args, 1);
    lua_settop(L, top);
    lua_pushnumber(L, (lua_Number)(*(int *)(u + U_HEALTH) - hp));
    return 1;
}

/* Engine.HitUnit(u, amount, fromX, fromZ[, delayFrames]) -> damage
   A proper hit, as the game's spells do it: the unit turns to the attacker
   and plays its defence reaction (PlayDefense), the floating number is set
   (SetSubHealth) and THE ENGINE applies that damage itself when the reaction
   lands (~0.5 s later; verified 2026-10-26 - calling SubHealth on top of it
   would deal it twice). amount is clamped to 0..current health; a unit
   brought to 0 dies when the engine next checks (end of the action/turn). */
static int e_hit_unit(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number amount, args[3], delay = 5;
    int hp, top = lua_gettop(L), dmg;

    if (!valid_unit(u) || !arg_number(L, 2, &amount) || !arg_number(L, 3, &args[0]) || !arg_number(L, 4, &args[1]))
        return 0;
    arg_number(L, 5, &delay);
    if (delay < 0) delay = 0;
    if (delay > 300) delay = 300;
    hp = *(int *)(u + U_HEALTH);
    dmg = (int)amount;
    if (dmg < 0) dmg = 0;
    if (dmg > hp) dmg = hp;
    /* engine 15: the damage first, then the reaction - the vanilla spells' order. The reaction picks
       the death animation from health minus the pending damage, and with a short delay it starts at
       once: set the other way round, a killing hit played the defence animation and left the unit at
       0 health, frozen and untargetable instead of dying (Volley, user 2026-11-15). */
    {
        lua_Number from[2];
        from[0] = args[0]; from[1] = args[1];
        args[0] = (lua_Number)dmg;
        call_method(L, u, "SetSubHealth", args, 1);
        lua_settop(L, top);
        args[0] = from[0]; args[1] = from[1];
    }
    args[2] = delay;
    call_method(L, u, "PlayDefense", args, 3);
    lua_settop(L, top);
    lua_pushnumber(L, (lua_Number)dmg);
    return 1;
}
/* Engine.PreviewDamage(u, amount) -> amount shown
   The orange "damage to come" part of the unit's health bar, as the game's
   spells show it while aiming (the unit's own SetHealthBar: it only stores the
   number at +0x1E4; the engine draws it). 0 clears it. Clamped to 0..health. */
static int e_preview_damage(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number amount, args[1];
    int hp, top = lua_gettop(L), n;

    if (!valid_unit(u) || !arg_number(L, 2, &amount))
        return 0;
    hp = *(int *)(u + U_HEALTH);
    n = (int)amount;
    if (n < 0) n = 0;
    if (n > hp) n = hp;
    args[0] = (lua_Number)n;
    call_method(L, u, "SetHealthBar", args, 1);
    lua_settop(L, top);
    lua_pushnumber(L, (lua_Number)n);
    return 1;
}
/* The engine draws a unit's health bar while this byte is 1 - it sets it for
   the troop under the cursor. Anything but 0/1 there means the layout is not
   the one we know, so nothing is read or written. */
static unsigned char *bar_flag(DWORD u)
{
    unsigned char *p;

    if (!valid_unit(u))
        return NULL;
    p = (unsigned char *)(u + U_BAR_SHOWN);
    if (!readable(p, 1) || *p > 1)
        return NULL;
    return p;
}

/* Engine.HealthBarShown(u) -> true/false (nothing if not a unit) */
static int e_health_bar_shown(lua_State *L)
{
    unsigned char *p = bar_flag(arg_handle(L, 1));

    if (p == NULL)
        return 0;
    lua_pushboolean(L, *p);
    return 1;
}

/* Engine.ShowHealthBar(u, on) -> true if set; on = 1 shows, 0 hides. Shows or
   hides a unit's health bar (and with it the PreviewDamage part), as hovering
   its troop does. */
static int e_show_health_bar(lua_State *L)
{
    unsigned char *p = bar_flag(arg_handle(L, 1));
    lua_Number on;

    if (p == NULL || !arg_number(L, 2, &on))
        return 0;
    *p = on != 0;
    lua_pushboolean(L, 1);
    return 1;
}
/* ---------------------------------------------------- Engine.Debug (read) */

static int d_read_u32(lua_State *L)
{
    lua_Number off = 0;
    DWORD *p;

    arg_number(L, 2, &off);
    p = (DWORD *)(arg_handle(L, 1) + (DWORD)off);
    if (!readable(p, 4))
        return 0;
    push_handle(L, *p);
    return 1;
}

static int d_read_int(lua_State *L)
{
    lua_Number off = 0;
    int *p;

    arg_number(L, 2, &off);
    p = (int *)(arg_handle(L, 1) + (DWORD)off);
    if (!readable(p, 4))
        return 0;
    lua_pushnumber(L, (lua_Number)*p);
    return 1;
}

static int d_read_float(lua_State *L)
{
    lua_Number off = 0;
    float *p;

    arg_number(L, 2, &off);
    p = (float *)(arg_handle(L, 1) + (DWORD)off);
    if (!readable(p, 4))
        return 0;
    lua_pushnumber(L, *p);
    return 1;
}

static int d_read_string(lua_State *L)
{
    lua_Number off = 0;
    const char *p;
    int n = 0;

    arg_number(L, 2, &off);
    p = (const char *)(arg_handle(L, 1) + (DWORD)off);
    while (n < 256 && readable(p + n, 1) && p[n] >= 0x20 && p[n] < 0x7F)
        n++;
    if (n == 0 || n == 256 || !readable(p + n, 1) || p[n] != '\0')
        return 0;
    lua_pushlstring(L, p, n);
    return 1;
}

/* Engine.Debug.Handle(userdata) -> the C++ object behind an engine userdata */
static int d_handle(lua_State *L)
{
    DWORD u = arg_handle(L, 1);

    if (u == 0)
        return 0;
    push_handle(L, u);
    return 1;
}

static int d_find_dword(lua_State *L)
{
    DWORD value = arg_handle(L, 1);
    lua_Number maxn = 64;
    MEMORY_BASIC_INFORMATION mbi;
    char *p = (char *)0x10000;
    int found = 0;
    DWORD top = top_address();

    arg_number(L, 2, &maxn);
    lua_createtable(L, 0, 0);
    while ((DWORD)p < top && (DWORD)p >= 0x10000 && VirtualQuery(p, &mbi, sizeof(mbi)) != 0) {
        char *start = (char *)mbi.BaseAddress, *end = start + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE))
            && !(mbi.Protect & PAGE_GUARD)) {
            DWORD *q;
            for (q = (DWORD *)start; (char *)(q + 1) <= end; q++)
                if (*q == value) {
                    push_handle(L, (DWORD)q);
                    lua_rawseti(L, -2, ++found);
                    if (found >= (int)maxn)
                        return 1;
                }
        }
        p = end;
    }
    return 1;
}

/* ---------------------------------------------------------------- losable battles
 * The hero's death ends a battle in the per-turn battle update (0x50B9A0): when the hero
 * is no longer alive it calls Defeat(scene, "scrYouAreDead.tga") at 0x50BA2D - Lua
 * TacticLevel:EndBattle(), the "You are Dead!" scene, game over. The battle-won path
 * (0x5118FA) runs the same preparation and then calls
 *   EndBattleWon(scene, controller + 0x160, controller + 0x188)   0x51CEB0, thiscall, ret 8
 * (Lua TacticLevel:EndBattle(), the TacticalEndVictory scene, back to the world).
 * Engine.LosableBattle(true) points the call at 0x50BA2D at defeat_thunk: while armed, a
 * hero death takes the battle-won path instead (esi = the controller in both places) and
 * disarms itself; otherwise the thunk jumps straight to Defeat. Companion deaths
 * (Eneya/Rafael/Frederic, 0x51CAC0) still lose the game.
 * The update can call Defeat again in the same battle (seen when several enemies struck an
 * already dead hero in one turn): the second call would run vanilla Defeat on a battle that
 * already ended - Lua EndBattle twice, then a crash (0x50CD4F). So while the last armed battle
 * has ended through the thunk (engine_lost, cleared by Engine.LosableDone() once the world is
 * back) a Defeat call on a scene whose state (ecx + 0x110: 2 lost, 3 won - set by Defeat
 * 0x519ABB / EndBattleWon 0x51CFE2) says "ended" is dropped. */
/* ------------------------------------------- the battle grid and the cursor (engine 8)
   Found 2026-11-01 (exe disassembly + live reads):
   - Hex grid: columns -C..C, rows -R..R; [0x6CA8BC] = C, [0x6CA8C0] = R,
     [0x6CA8C4] = 2C + 1, [0x6CA8C8] = table of 16-byte entries (float x, float z, ...);
     index = (R - row) * (2C + 1) + C + col (code at 0x4FCAD2).
   - The battle controller (vtable 0x6139C0, at +0xBC of the Lua battle scene object)
     intersects the mouse ray with the ground every frame: x at +0xA0, z at +0xA8
     (0x51017C). The point is not snapped to a hex.
   - [0x6CA8F0] draws the acting troop's movement area (green), [0x6CA8F4] the hovered
     troop's area (and Teleport's range); same layout:
     +0x40 effect, +0x64 array of 1600 hex tiles, +0x70 tiles used, +0x74 troop shown,
     +0x78 / +0x7C the red (enemy) / green (friend) effects. A tile: +0x58 x, +0x60 z,
     +0x64 byte shown (0x4FD920 fills it like this from a troop's area). The controller's
     +0x2A0 holds the Teleport effect.
   Every site is compared with the code before anything is read or written. */
#define GRID_COLS    S.grid_cols
#define GRID_ROWS    S.grid_rows
#define GRID_STRIDE  S.grid_stride
#define GRID_TABLE   S.grid_table
#define AREA_OBJ     S.area_obj
#define MOVE_OBJ     S.move_obj
#define MOVE_VT      S.move_vt
#define MOVE_MESH_VT S.move_mesh_vt
#define AREA_VT      S.area_vt
#define AREA_MESH_VT S.area_mesh_vt
#define AREA_TILES   1600
#define CTRL_VT      S.ctrl_vt
#define SCENE_CTRL   S.scene_ctrl

static int grid_state = -1;           /* -1 unchecked, 0 bad, 1 good */

static int grid_code_ok(void)
{
    static const short fill[] = { 0x8B, 0x15, ANY, ANY, ANY, ANY };            /* 0x4FD949 */
    static const short tx[] = { 0xF3, 0x0F, 0x11, 0x42, 0x58 };                     /* 0x4FD97E */
    static const short tz[] = { 0xF3, 0x0F, 0x11, 0x42, 0x60 };                     /* 0x4FD989 */
    static const short ton[] = { 0x88, 0x5A, 0x64 };                                /* 0x4FD98E */
    static const short idx[] = { 0x0F, 0xAF, 0x0D, ANY, ANY, ANY, ANY,
                                 0x03, 0x0D, ANY, ANY, ANY, ANY };              /* 0x4FCADC */
    static const short rows[] = { 0x8B, 0x0D, ANY, ANY, ANY, ANY };             /* 0x4FCAD2 */
    static const short cz[] = { 0x8D, 0xAE, ANY, ANY, ANY, ANY, 0x55,
                                0x8D, 0x9E, ANY, ANY, ANY, ANY };               /* 0x51017C */
    static const short area[] = { 0x8B, 0x0D, ANY, ANY, ANY, ANY, 0x53, 0xE8 }; /* 0x511797 */
    static const short fx[] = { 0x8B, 0x4E, 0x78, 0x89, 0x46, 0x74, 0x83, 0xC0, 0x60,
                                0x89, 0x4E, 0x40 };                                 /* 0x523215 */
    static const short tp[] = { 0x8B, 0x86, ANY, ANY, ANY, ANY };               /* 0x50F215 */

    if (grid_state < 0)
        grid_state = match(S.grid_fill, fill, 6) && refers(S.grid_fill, 2, S.grid_table) &&
                     match(S.grid_tx, tx, 5) && match(S.grid_tz, tz, 5) && match(S.grid_ton, ton, 3) &&
                     match(S.grid_idx, idx, 13) && refers(S.grid_idx, 3, S.grid_stride) &&
                     refers(S.grid_idx, 9, S.grid_cols) &&
                     match(S.grid_rows_code, rows, 6) && refers(S.grid_rows_code, 2, S.grid_rows) &&
                     match(S.ctrl_cursor, cz, 13) && refers(S.ctrl_cursor, 2, S.ctl_cursor_z) &&
                     refers(S.ctrl_cursor, 9, S.ctl_cursor_x) && match(S.area_code, area, 8) &&
                     refers(S.area_code, 2, S.area_obj) && match(S.area_fx, fx, 12) &&
                     match(S.teleport_fx, tp, 6) && refers(S.teleport_fx, 2, S.ctl_teleport_fx);
    return grid_state;
}

/* number of hexes, and the table of their centres - 0 / NULL outside a battle */
static int grid_count(const float **table)
{
    int c, r, s;

    if (!grid_code_ok())
        return 0;
    c = *(int *)GRID_COLS;
    r = *(int *)GRID_ROWS;
    s = *(int *)GRID_STRIDE;
    if (c < 1 || c > 100 || r < 1 || r > 100 || s != 2 * c + 1 || s * (2 * r + 1) > AREA_TILES)
        return 0;
    *table = *(const float **)GRID_TABLE;
    if (!readable(*table, (size_t)s * (2 * r + 1) * 16))
        return 0;
    return s * (2 * r + 1);
}

/* Engine.HexCount() -> the number of hexes of the battle grid (nothing outside a battle).
   Hex indices are 0 .. count - 1. */
static int e_hex_count(lua_State *L)
{
    const float *t;
    int n = grid_count(&t);

    if (n == 0)
        return 0;
    lua_pushnumber(L, (lua_Number)n);
    return 1;
}

/* Engine.HexCenter(i) -> x, z of hex i */
static int e_hex_center(lua_State *L)
{
    const float *t;
    int n = grid_count(&t);
    lua_Number i;

    if (n == 0 || !arg_number(L, 1, &i) || i < 0 || (int)i >= n)
        return 0;
    lua_pushnumber(L, t[(int)i * 4]);
    lua_pushnumber(L, t[(int)i * 4 + 1]);
    return 2;
}

/* Engine.HexesNear(x, z, r) -> table { i, i, ... } of the hexes whose centre is within r,
   nearest first. Engine.HexesNear(x, z, 0) -> the one hex containing the point. */
static int e_hexes_near(lua_State *L)
{
    static int idx[AREA_TILES];
    static float dist[AREA_TILES];
    const float *t;
    int n = grid_count(&t), k = 0, i, j;
    lua_Number x, z, r;

    if (n == 0 || !arg_number(L, 1, &x) || !arg_number(L, 2, &z) || !arg_number(L, 3, &r) || r < 0)
        return 0;
    for (i = 0; i < n; i++) {
        float dx = t[i * 4] - x, dz = t[i * 4 + 1] - z, d = dx * dx + dz * dz;
        if (r == 0) {                                  /* the nearest centre = the hex hit */
            if (k == 0 || d < dist[0]) { idx[0] = i; dist[0] = d; k = 1; }
            continue;
        }
        if (d > r * r)
            continue;
        for (j = k; j > 0 && dist[j - 1] > d; j--) {   /* insertion by distance */
            idx[j] = idx[j - 1];
            dist[j] = dist[j - 1];
        }
        idx[j] = i;
        dist[j] = d;
        k++;
    }
    lua_createtable(L, k, 0);
    for (i = 0; i < k; i++) {
        lua_pushnumber(L, (lua_Number)idx[i]);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static DWORD battle_ctrl(lua_State *L, int idx)
{
    DWORD scene = arg_handle(L, idx), c;

    if (!grid_code_ok() || scene == 0 || !readable((void *)(scene + SCENE_CTRL), 4))
        return 0;
    c = *(DWORD *)(scene + SCENE_CTRL);
    if (!readable((void *)c, S.ctl_size) || *(DWORD *)c != CTRL_VT)
        return 0;
    return c;
}

/* Engine.BattleCursor(scene) -> x, z: where the mouse ray meets the ground this frame.
   scene = GUIScene.TacticLevel.scene. */
static int e_battle_cursor(lua_State *L)
{
    DWORD c = battle_ctrl(L, 1);

    if (c == 0)
        return 0;
    lua_pushnumber(L, *(float *)(c + S.ctl_cursor_x));
    lua_pushnumber(L, *(float *)(c + S.ctl_cursor_z));
    return 2;
}

/* The two area displays: [0x6CA8F0] draws the acting troop's movement area (green) and
   is drawn in every cursor mode; [0x6CA8F4] (the hovered troop's area) is neither updated
   nor drawn while a spell is armed, so the mod's hexes go into the first one. */
static DWORD area_obj(DWORD global, DWORD vt, DWORD mesh_vt)
{
    DWORD a = *(DWORD *)global, tiles;

    if (!readable((void *)a, 0x80) || *(DWORD *)a != vt || *(DWORD *)(a + 4) != mesh_vt)
        return 0;
    tiles = *(DWORD *)(a + 0x64);
    if (!readable((void *)tiles, AREA_TILES * 4))
        return 0;
    return a;
}

/* puts tile k of display a on hex h; 0 if the tile is not writable */
static int put_tile(DWORD a, int k, const float *t, int h)
{
    DWORD tile = ((DWORD *)*(DWORD *)(a + 0x64))[k];
    MEMORY_BASIC_INFORMATION mbi;

    if (!readable((void *)tile, 0x68) || VirtualQuery((void *)tile, &mbi, sizeof(mbi)) == 0 ||
        !(mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)))
        return 0;
    *(float *)(tile + 0x58) = t[h * 4];
    *(float *)(tile + 0x60) = t[h * 4 + 1];
    *(unsigned char *)(tile + 0x64) = 1;           /* "moved": the tile rebuilds itself */
    return 1;
}

/* Engine.ShowHexes(scene, style, i, i, ...) -> number shown. Draws the given hexes in place
   of the acting troop's green movement area: style 0 = red (an enemy's area), 1 = green,
   2 = Teleport's; the hovered troop's area is hidden meanwhile. Engine.ShowHexes(scene, -1)
   puts the troop's own movement area and the hover display back (as the engine draws them). The engine itself redraws the area when the next troop acts. */
static int e_show_hexes(lua_State *L)
{
    static const short refill[] = { 0x8B, 0x46, 0x64, 0x8B, 0x0D, ANY, ANY, ANY, ANY,
                                    0x83, 0xC0, 0x60, 0x50, 0x83, 0xC1, 0x04, 0xE8 };  /* 0x508415 */
    const float *t;
    int n = grid_count(&t), top = lua_gettop(L), k = 0, i;
    DWORD c = battle_ctrl(L, 1), move, hover, fx;
    lua_Number style;

    if (n == 0 || c == 0 || !arg_number(L, 2, &style) || style < -1 || style > 2 || !match(S.area_refill, refill, 17) ||
        !refers(S.area_refill, 5, S.move_obj))
        return 0;
    move = area_obj(MOVE_OBJ, MOVE_VT, MOVE_MESH_VT);
    hover = area_obj(AREA_OBJ, AREA_VT, AREA_MESH_VT);
    if (move == 0 || hover == 0)
        return 0;
    fx = style == 0 ? *(DWORD *)(hover + 0x78) : style == 2 ? *(DWORD *)(c + S.ctl_teleport_fx) : *(DWORD *)(hover + 0x7C);
    if (fx == 0 || !readable((void *)fx, 4))
        return 0;
    if (style < 0) {                               /* the current troop's own area */
        DWORD troop = *(DWORD *)(c + 0x64);
        const unsigned char *flags;
        int size;
        if (!readable((void *)troop, 0x6C))
            return 0;
        flags = *(const unsigned char **)(troop + 0x64);
        size = *(int *)(troop + 0x68);
        if (size < 0 || size > n || (size > 0 && !readable(flags, size)))
            return 0;
        for (i = 0; i < size && k < AREA_TILES; i++)
            if (flags[i] && put_tile(move, k, t, i))
                k++;
    } else {
        for (i = 3; i <= top && k < AREA_TILES; i++) {
            lua_Number h;
            if (!arg_number(L, i, &h) || h < 0 || (int)h >= n)
                continue;
            if (!put_tile(move, k, t, (int)h))
                break;
            k++;
        }
    }
    /* while the mod's hexes are up, the hovered troop's area (drawn over them in the same
       colours) is switched off with its own "shown" flag (+0x5C = its mesh's +0x58) */
    if (*(unsigned char *)(hover + 0x5C) <= 1)
        *(unsigned char *)(hover + 0x5C) = style < 0;
    *(DWORD *)(move + 0x40) = fx;
    *(int *)(move + 0x70) = k;
    lua_pushnumber(L, (lua_Number)k);
    return 1;
}

/* ------------------------------------- ground spells may be clicked on a unit (engine 8)
   The spell object's CanTargetUnit (vtable 0x61D37C slot +0x68 = 0x573400) refuses every
   unit for Type 4 (a point on the ground), so the player had to find bare ground. The per-frame
   cursor code (0x510282) asks it for the unit under the cursor; a yes gives the "valid target"
   cursor (state 4, the same as a valid ground point) and the click casts. The replacement says
   yes for Type 4 and stores the unit's position (unit +0x64 x, +0x6C z - the live position, as
   in the hero object) as the spell's point (+0x6C/+0x74, which the cast 0x5737A0 turns into
   SpellGroundInfo). Every other Type goes to the original. */
#define SPELL_VT_SLOT  S.spell_vt_slot
#define CAN_TARGET_FN  S.can_target_fn

#define C_TROOP_RULE  0x064                    /* controller: the acting troop */
#define T_UNITS_RULE  0x058                    /* troop: its units (array, count) */
#define T_UNITN_RULE  0x05C
#define U_HEX_RULE    0x2BC                    /* unit: its hex */
int rule_on = 0;                     /* a targeting rule is set (Engine.TargetRule, engine 28) */
__attribute__((used)) int rule_allows(DWORD spell, DWORD unit);
__attribute__((used)) int rule_unit(DWORD spell, DWORD unit);
void unit_ground_thunk(void);
__asm__(
    ".text\n"
    ".globl _unit_ground_thunk\n"
    "_unit_ground_thunk:\n"
    "    cmpl $4, 0x64(%ecx)\n"
    "    jne 1f\n"
    "    movl 4(%esp), %eax\n"            /* the unit */
    "    testl %eax, %eax\n"
    "    jz 2f\n"
    "    cmpl $0, _rule_on\n"             /* a targeting rule: the unit must pass it too */
    "    je 4f\n"
    "    pushl %ecx\n"
    "    pushl %eax\n"
    "    pushl %ecx\n"
    "    call _rule_allows\n"
    "    addl $8, %esp\n"
    "    popl %ecx\n"
    "    testl %eax, %eax\n"
    "    jz 2f\n"
    "    movl 4(%esp), %eax\n"
    "4:  movl %eax, 0x68(%ecx)\n"
    "    movl 0x64(%eax), %edx\n"
    "    movl %edx, 0x6C(%ecx)\n"
    "    movl $0, 0x70(%ecx)\n"
    "    movl 0x6C(%eax), %edx\n"
    "    movl %edx, 0x74(%ecx)\n"
    "    movl $1, %eax\n"
    "    ret $4\n"
    "2:  xorl %eax, %eax\n"
    "    ret $4\n"
    "1:  cmpl $0, _rule_on\n"
    "    je 3f\n"
    "    pushl 4(%esp)\n"                 /* the unit */
    "    pushl %ecx\n"                    /* the spell */
    "    call _rule_unit\n"
    "    addl $8, %esp\n"
    "    ret $4\n"
    "3:  jmp *_g_can_target_fn\n"
    ".globl _point_rule_thunk\n"          /* CanTargetPoint (slot +0x6C): the ground point too */
    "_point_rule_thunk:\n"
    "    cmpl $0, _rule_on\n"
    "    je 5f\n"
    "    pushl 4(%esp)\n"                 /* the point {x, y, z} */
    "    pushl %ecx\n"
    "    call _rule_point\n"
    "    addl $8, %esp\n"
    "    ret $4\n"
    "5:  jmp *_g_can_point_fn\n");

static int unit_ground_patched = 0;

/* ------------------------------------- targeting rules for one armed spell (engine 28)
   Engine.TargetRule(scene, maxHexes, flags) makes the spell the acting troop arms next (until it
   is cast or put down, or the turn passes) refuse targets: farther than maxHexes hex steps from
   the nearest unit of the acting troop (0 = any distance), and by flags: 1 = only the acting
   troop's own units, 2 = only enemies, 4 = only allies. The cursor then shows the refusal (red X)
   as for any target the spell cannot take, and a click does nothing. Both questions the engine
   asks the armed spell go through here: CanTargetUnit (slot +0x68, the hook above) and
   CanTargetPoint (slot +0x6C = 0x5733C0, a ground point {x, y, z}: the hex under it). The enemy
   AI asks CanTargetUnit too - the rule only applies while its troop acts and its spell is armed.
   Hex steps: the battle grid's columns are 7.25 apart and every other column is shifted half a
   row (flat-topped hexes), so in "doubled" coordinates (column, 2 x row + shift) the distance is
   |dc| + max(0, (|dh| - |dc|) / 2). */
typedef int (__attribute__((thiscall)) *target_fn)(void *self, DWORD arg);
DWORD g_can_point_fn = 0;
static DWORD rule_ctl = 0, rule_troop = 0, rule_spell = 0;
static int rule_max = 0, rule_flags = 0, rule_refused = 0;

/* hex i -> doubled coordinates (column, 2 x row + shift); 0 when the grid is not readable */
static int hex_coord(int i, int *col, int *dh)
{
    const float *t;
    int n = grid_count(&t), cols, rows, w, c, r, odd;
    float dzRow, shift;

    if (n == 0 || i < 0 || i >= n)
        return 0;
    cols = *(int *)GRID_COLS;
    rows = *(int *)GRID_ROWS;
    w = 2 * cols + 1;
    c = i % w - cols;
    r = rows - i / w;
    /* which way rows run and which way odd columns are shifted, from the grid itself */
    dzRow = t[((rows - 1) * w + cols) * 4 + 1] - t[(rows * w + cols) * 4 + 1];      /* row 1 - row 0 */
    shift = t[(rows * w + cols + 1) * 4 + 1] - t[(rows * w + cols) * 4 + 1];        /* column 1 - column 0 */
    odd = (c % 2 != 0) ? ((shift > 0) == (dzRow > 0) ? 1 : -1) : 0;
    *col = c;
    *dh = 2 * r + odd;
    return 1;
}

static int hex_steps(int a, int b)
{
    int ca, ha, cb, hb, dc, dh;

    if (!hex_coord(a, &ca, &ha) || !hex_coord(b, &cb, &hb))
        return 100000;
    dc = ca > cb ? ca - cb : cb - ca;
    dh = ha > hb ? ha - hb : hb - ha;
    return dc + (dh > dc ? (dh - dc) / 2 : 0);
}

/* the rule's spell is the armed one of the rule's troop now (adopted the first time it is asked) */
static int rule_active(DWORD spell)
{
    DWORD armed;

    if (!rule_on || !readable((void *)rule_ctl, S.ctl_size) || *(DWORD *)rule_ctl != CTRL_VT)
        return 0;
    if (*(DWORD *)(rule_ctl + C_TROOP_RULE) != rule_troop) {       /* the turn has passed */
        rule_on = 0;
        return 0;
    }
    armed = *(DWORD *)(rule_ctl + S.ctl_armed);
    if (armed != spell)
        return 0;
    if (rule_spell == 0)
        rule_spell = spell;
    else if (rule_spell != spell) {                                  /* another spell armed since */
        rule_on = 0;
        return 0;
    }
    return 1;
}

/* the nearest hex steps from the acting troop's units to hex h */
static int troop_steps(int h)
{
    DWORD *arr = *(DWORD **)(rule_troop + T_UNITS_RULE);
    int n = *(int *)(rule_troop + T_UNITN_RULE), i, best = 100000, d;

    if (n <= 0 || n > 100 || !readable(arr, (size_t)n * 4))
        return best;
    for (i = 0; i < n; i++)
        if (valid_unit(arr[i]) && *(int *)(arr[i] + U_HEALTH) > 0) {
            d = hex_steps(*(int *)(arr[i] + U_HEX_RULE), h);
            if (d < best)
                best = d;
        }
    return best;
}

/* the rule allows unit u (the spell's own answer aside) */
__attribute__((used)) int rule_allows(DWORD spell, DWORD u)
{
    int side;

    if (!rule_active(spell))
        return 1;
    side = side_of(u);
    if (side < 0)                        /* not a unit (the engine asks with 0 too): its own answer */
        return 1;
    if (rule_flags & 8) {                /* a free hex only: no unit is one */
        rule_refused++;
        return 0;
    }
    if (((rule_flags & 1) && *(DWORD *)(u + U_TROOP) != rule_troop) ||
        ((rule_flags & 2) && side != 1) || ((rule_flags & 4) && side != 0) ||
        (rule_max > 0 && troop_steps(*(int *)(u + U_HEX_RULE)) > rule_max)) {
        rule_refused++;
        return 0;
    }
    return 1;
}

/* CanTargetUnit with the rule: the spell's own answer, then the rule */
__attribute__((used)) int rule_unit(DWORD spell, DWORD u)
{
    if ((((target_fn)CAN_TARGET_FN)((void *)spell, u) & 0xFF) == 0)    /* it answers in AL */
        return 0;
    return rule_allows(spell, u);
}

/* CanTargetPoint with the rule: the hex under the point must be in reach (unit flags do not apply) */
__attribute__((used)) int rule_point(DWORD spell, DWORD p)
{
    const float *t, *pt = (const float *)p;
    int n, i, best = -1;
    float bd = 0;

    if ((((target_fn)g_can_point_fn)((void *)spell, p) & 0xFF) == 0)
        return 0;
    if (!rule_active(spell) || (rule_max <= 0 && !(rule_flags & 8)) || !readable(pt, 12))
        return 1;
    n = grid_count(&t);
    for (i = 0; i < n; i++) {
        float dx = t[i * 4] - pt[0], dz = t[i * 4 + 1] - pt[2], d = dx * dx + dz * dz;
        if (best < 0 || d < bd) { best = i; bd = d; }
    }
    if (best < 0 || (rule_max > 0 && troop_steps(best) > rule_max) ||
        ((rule_flags & 8) && ((const unsigned char *)t)[best * 16 + 9] != 1)) {   /* 8: a free hex only */
        rule_refused++;
        return 0;
    }
    return 1;
}

void point_rule_thunk(void);
static int point_rule_patched = 0;

/* both spell slots point at our hooks (CanTargetUnit is shared with GroundSpellsOnUnits) */
static int patch_rules(void)
{
    static const short orig[] = { 0x56, 0x8B, 0xF1, 0x6A, 0x00, 0x68, ANY, ANY, ANY, ANY };
    static const short point[] = { 0x56, 0x8B, 0xF1, 0x6A, 0x00, 0x68, ANY, ANY, ANY, ANY, 0x8D, 0x4E, 0x78, 0xE8 };  /* 0x5733C0 */
    DWORD *slot = (DWORD *)SPELL_VT_SLOT, *pslot = slot + 1, old;
    HMODULE self;

    if (!unit_ground_patched) {
        if (!readable(slot, 8) || *slot != CAN_TARGET_FN || !match(CAN_TARGET_FN, orig, 10) ||
            !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                (LPCSTR)&patch_rules, &self) ||
            !VirtualProtect(slot, 4, PAGE_READWRITE, &old))
            return 0;
        *slot = (DWORD)&unit_ground_thunk;
        VirtualProtect(slot, 4, old, &old);
        unit_ground_patched = 1;
    }
    if (!point_rule_patched) {
        if (!readable(pslot, 4) || !is_code(*pslot) || !match(*pslot, point, 14) ||
            !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                (LPCSTR)&patch_rules, &self) ||
            !VirtualProtect(pslot, 4, PAGE_READWRITE, &old))
            return 0;
        g_can_point_fn = *pslot;
        *pslot = (DWORD)&point_rule_thunk;
        VirtualProtect(pslot, 4, old, &old);
        point_rule_patched = 1;
    }
    return 1;
}

/* Engine.TargetRule(scene, maxHexes, flags) -> true; Engine.TargetRule(scene) clears it.
   Engine.TargetRule() -> targets refused so far (for tests). */
static int e_target_rule(lua_State *L)
{
    DWORD c;
    lua_Number mx = 0, fl = 0;

    if (lua_gettop(L) == 0) {
        lua_pushnumber(L, (lua_Number)rule_refused);
        return 1;
    }
    c = battle_ctrl(L, 1);
    if (c == 0 || !patch_rules())
        return 0;
    if (lua_gettop(L) < 2) {
        rule_on = 0;
        lua_pushboolean(L, 1);
        return 1;
    }
    arg_number(L, 2, &mx);
    arg_number(L, 3, &fl);
    rule_ctl = c;
    rule_troop = *(DWORD *)(c + C_TROOP_RULE);
    rule_spell = 0;
    rule_max = mx > 0 ? (int)mx : 0;
    rule_flags = (int)fl;
    rule_on = rule_troop != 0;
    lua_pushboolean(L, rule_on);
    return 1;
}

/* ---------------------------------------------------------------- a twin arrow (engine 31)
 * Why an archer never has two arrows in the air: the engine builds ONE Arrow object per shooting unit
 * (0x512EC0: new 0x2DC bytes, Arrow constructor 0x42E440 from the unit's ranged clip, registered with
 * the scene's draw list) and keeps it at unit +0x3D0; at the release frame of the shot (0x516B34) it calls
 * 0x512940(unit), which launches that one arrow: arrow->0x42DEE0(target) (thiscall, ret 4; "in flight"
 * flag +0x2C0) and arrow->0x42D9A0() for its flight time. A second shot of the same unit re-aims it.
 * Twin arrow: the launch call goes through twin_launch; for a shooter registered with Engine.TwinArrow it
 * launches a SECOND Arrow of that unit at the twin target, built once by the engine's own builder (the
 * unit's own arrow is kept alive and put back) and cached for the battle. Arrows are reference counted
 * (+4), Arrow vtable 0x608B5C.
 * engine 34: the twin arrow can carry its damage (a number after its candidate in Engine.TwinArrow): at the
 * launch the target gets it as pending damage (the spell path: factors, guards, ward and shield, as a mod's
 * hit) and its reaction - PlayDefense 0x513360 (thiscall: from x, from z, delay in steps; it starts the
 * defence or death animation so that its key frame, where the engine applies pending damage, falls `delay`
 * steps later) - with the twin arrow's own flight time (0x42D9A0, steps). So both targets take their damage
 * as their arrows land (until then the mod dealt it on its next look, a second or more later - user,
 * 2026-12-17). The shooter's own target is hit the same way: 0x512940 stores that arrow's flight time at
 * +0x3CC and the shooter's update (state 12) calls the target's reaction when the arrow's in-flight flag
 * +0x2C0 clears. A target busy with another reaction (state +0x394 not 0) is left to the mod. */
#define TWIN_SITE   0x516B34                /* call 0x512940 */
#define TWIN_LAUNCH 0x512940
#define TWIN_MAKE   0x512EC0
#define ARROW_AIM   0x42DEE0
#define ARROW_TIME  0x42D9A0                /* arrow -> its flight in unit steps (33.3 ms) */
#define PLAY_DEFENSE 0x513360               /* unit->PlayDefense(from x, from z, delay steps), ret 0xC */
#define ARROW_VT    0x608B5C
#define U_ARROW     0x3D0
#define U_STATE     0x394                   /* 0 = standing idle */
#define TW_PENDING  0x3DC                   /* = U_PENDING (the shields' section) */
typedef void (__attribute__((thiscall)) *unit0_fn)(void *unit);
typedef void (__attribute__((thiscall)) *aim_fn)(void *arrow, DWORD target);
typedef int (__attribute__((thiscall)) *arrow_time_fn)(void *arrow);
typedef void (__attribute__((thiscall)) *defense_fn)(void *unit, float x, float z, int delay);
void __cdecl shield_absorb_how(DWORD u, int spell);
static DWORD twin_shooter = 0, twin_cand[8], twin_last = 0;
static int twin_dmg[8];                     /* per candidate: the damage its arrow deals (0 = the mod deals it) */
static int twin_dealt = -1;                 /* the last twin arrow's damage dealt here (-1 = left to the mod) */
static int twin_ncand = 0, twin_patched = 0, twin_arrows = 0, twin_keep = 0;
static DWORD tcache_unit[32], tcache_arrow[32];
static int tcache_n = 0;

static DWORD twin_arrow_of(DWORD unit)
{
    DWORD own, made;
    int i;

    for (i = 0; i < tcache_n; i++)
        if (tcache_unit[i] == unit)
            return tcache_arrow[i];
    if (tcache_n >= 32 || !readable((void *)(unit + U_ARROW), 4))
        return 0;
    own = *(DWORD *)(unit + U_ARROW);
    if (own == 0 || !readable((void *)own, 0x2DC) || *(DWORD *)own != ARROW_VT)
        return 0;
    *(int *)(own + 4) += 1;                  /* the builder releases the unit's arrow: keep it alive */
    ((unit0_fn)TWIN_MAKE)((void *)unit);
    made = *(DWORD *)(unit + U_ARROW);
    if (made == own || made == 0 || !readable((void *)made, 0x2DC) || *(DWORD *)made != ARROW_VT) {
        *(DWORD *)(unit + U_ARROW) = own;
        return 0;
    }
    *(int *)(made + 4) += 1;                 /* ours now, for the battle */
    *(DWORD *)(unit + U_ARROW) = own;        /* the archer keeps his own arrow */
    tcache_unit[tcache_n] = unit;
    tcache_arrow[tcache_n] = made;
    tcache_n++;
    return made;
}

/* the twin target for a shot of `shooter` at `aim`: the first candidate that is not the shot's own target and
   still stands - the first twin_keep candidates (the player's own picks) as they come, the rest first from
   ANOTHER troop than the target's (the shot may kill more of that troop), then any. 0 = none. */
static int twin_choose_i(DWORD shooter, DWORD aim)
{
    DWORD mtroop, c;
    int i, pass;

    mtroop = valid_unit(aim) ? *(DWORD *)(aim + U_TROOP) : 0;
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < twin_ncand; i++) {
            c = twin_cand[i];
            if (c != aim && valid_unit(c) && *(int *)(c + U_HEALTH) > 0 && side_of(c) != side_of(shooter) &&
                (pass == 1 || i < twin_keep || mtroop == 0 || *(DWORD *)(c + U_TROOP) != mtroop))
                return i;
        }
    return -1;
}

static DWORD twin_choose(DWORD shooter, DWORD aim)
{
    int i = twin_choose_i(shooter, aim);

    return i >= 0 ? twin_cand[i] : 0;
}

/* the twin arrow's damage on its target, landing with the arrow (engine 34) -> the damage after the
   target's factors, ward and shield, or -1 when the target is busy (the mod deals it then) */
static int twin_hit(DWORD shooter, DWORD t, DWORD arrow, int dmg)
{
    int hp, steps;
    float sx, sz;

    if (dmg <= 0 || !valid_unit(t) || *(int *)(t + U_STATE) != 0)
        return -1;
    hp = *(int *)(t + U_HEALTH);
    if (hp <= 0)
        return -1;
    if (dmg > hp)
        dmg = hp;
    *(unsigned char *)(t + 0x3E0) = 0;              /* not a critical (what the setters write) */
    *(int *)(t + TW_PENDING) = dmg;
    shield_absorb_how(t, 1);                        /* as a spell hit: what ModAPI.Battle.Hit gets */
    steps = ((arrow_time_fn)ARROW_TIME)((void *)arrow);
    if (steps < 0) steps = 0;
    if (steps > 300) steps = 300;
    sx = *(float *)(shooter + 0x64);                /* the shooter's position: the target turns to it */
    sz = *(float *)(shooter + 0x6C);
    ((defense_fn)PLAY_DEFENSE)((void *)t, sx, sz, steps);
    return *(int *)(t + TW_PENDING);
}

__attribute__((used)) void twin_launch(DWORD unit)
{
    DWORD t, arrow;
    int k, dmg;

    ((unit0_fn)TWIN_LAUNCH)((void *)unit);
    if (twin_shooter == 0 || unit != twin_shooter)
        return;
    k = twin_choose_i(unit, *(DWORD *)(unit + 0x3C4));     /* unit +0x3C4 = the shot's own target */
    t = k >= 0 ? twin_cand[k] : 0;
    dmg = k >= 0 ? twin_dmg[k] : 0;
    twin_shooter = 0;
    twin_ncand = 0;
    if (t == 0)
        return;
    arrow = twin_arrow_of(unit);
    if (arrow == 0)
        return;
    ((aim_fn)ARROW_AIM)((void *)arrow, t);
    twin_last = t;
    twin_arrows++;
    twin_dealt = twin_hit(unit, t, arrow, dmg);
}

void twin_thunk(void);
__asm__(
    ".text\n"
    ".globl _twin_thunk\n"
    "_twin_thunk:\n"
    "    pushl %ecx\n"                    /* the unit */
    "    call _twin_launch\n"
    "    addl $4, %esp\n"
    "    ret\n");

static int patch_twin(void)
{
    static const short site[] = { 0x8B, 0xCE, 0xE8 };                              /* 0x516B32 */
    static const short make[] = { 0x6A, 0xFF, 0x68, ANY, ANY, ANY, ANY, 0x64, 0xA1 }; /* 0x512EC0 */
    static const short aim[] = { 0x83, 0xEC, 0x18, 0x53, 0x8B, 0xD9 };              /* 0x42DEE0 */
    static const short fly[] = { 0x83, 0xEC, 0x0C, 0xD9, 0x81, 0x74, 0x02, 0x00, 0x00,
                                 0xD8, 0xB1, 0x70, 0x02, 0x00, 0x00 };              /* 0x42D9A0 */
    static const short def[] = { 0x83, 0xEC, 0x0C, 0x53, 0x56, 0x57, 0x8B, 0xF1, 0xE8 }; /* 0x513360 */
    unsigned char *p = (unsigned char *)TWIN_SITE;
    DWORD old;
    HMODULE self;

    if (twin_patched)
        return 1;
    if (S.ctl_state != 0x098 || !match(TWIN_SITE - 2, site, 3) || !calls(TWIN_SITE, TWIN_LAUNCH) ||
        !match(TWIN_MAKE, make, 9) || !match(ARROW_AIM, aim, 6) || !match(ARROW_TIME, fly, 15) ||
        !match(PLAY_DEFENSE, def, 9) ||
        !readable((void *)ARROW_VT, 4) ||
        !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCSTR)&patch_twin, &self) ||
        !VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    *(LONG *)(p + 1) = (LONG)((unsigned char *)&twin_thunk - (p + 5));
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    twin_patched = 1;
    return 1;
}

/* Engine.TwinArrow(shooter[, keep], t1[, d1], t2[, d2], ...) -> true: the shooter's next released arrow comes
   with a second real arrow at the first of t1..t8 that is not that shot's own target (and still stands - an
   enemy of it): the first `keep` candidates (the player's own picks) in their order, then a unit of another
   troop than the target's before one of the target's own troop (engine 32 - the shot may kill more of that
   troop). A number after a candidate (engine 34) = the damage its arrow deals as it lands (see twin_hit);
   without one the arrow is only the arrow and the mod deals the damage.
   Engine.TwinArrow(false): a new battle (forget the cached arrows). Engine.TwinArrow() -> twin arrows
   launched so far, the last one's target, and the damage the engine gave that arrow (nothing when it was
   left to the mod). */
static int e_twin_arrow(lua_State *L)
{
    DWORD a;
    int i, n = lua_gettop(L);

    if (n == 0) {
        lua_pushnumber(L, (lua_Number)twin_arrows);
        if (twin_last == 0)
            return 1;
        push_handle(L, twin_last);
        if (twin_dealt < 0)
            return 2;
        lua_pushnumber(L, (lua_Number)twin_dealt);
        return 3;
    }
    if (lua_type(L, 1) == 1) {               /* LUA_TBOOLEAN: a new battle */
        tcache_n = 0;
        twin_shooter = 0;
        twin_ncand = 0;
        twin_last = 0;
        twin_dealt = -1;
        lua_pushboolean(L, 1);
        return 1;
    }
    a = arg_handle(L, 1);
    if (!valid_unit(a) || !patch_twin())
        return 0;
    twin_ncand = 0;
    twin_keep = 0;
    i = 2;
    if (n >= 2 && lua_type(L, 2) == LUA_TNUMBER) {     /* how many leading candidates the player picked */
        lua_Number k = 0;
        arg_number(L, 2, &k);
        twin_keep = k > 0 ? (int)k : 0;
        i = 3;
    }
    for (; i <= n && twin_ncand < 8; i++) {
        DWORD t;
        if (lua_type(L, i) == LUA_TNUMBER)   /* a damage whose candidate was not a unit */
            continue;
        t = arg_handle(L, i);
        if (!valid_unit(t))
            continue;
        twin_cand[twin_ncand] = t;
        twin_dmg[twin_ncand] = 0;
        if (i < n && lua_type(L, i + 1) == LUA_TNUMBER) {
            lua_Number d = lua_tonumber(L, i + 1);
            twin_dmg[twin_ncand] = d > 0 && d < 10000000 ? (int)d : 0;
            i++;
        }
        twin_ncand++;
    }
    twin_shooter = twin_ncand > 0 ? a : 0;
    lua_pushboolean(L, twin_shooter != 0);
    return 1;
}

/* Engine.TwinPick(aim) -> the unit the registered twin arrow would fly at if the shot hit `aim` (the same choice
   twin_launch makes, twin_choose), or nothing when no twin arrow is registered or no candidate fits (engine 33:
   a mod can show the second arrow's damage before the click) */
static int e_twin_pick(lua_State *L)
{
    DWORD t;

    if (twin_shooter == 0 || !valid_unit(twin_shooter))
        return 0;
    t = twin_choose(twin_shooter, arg_handle(L, 1));
    if (t == 0)
        return 0;
    push_handle(L, t);
    return 1;
}

/* Engine.HoveredUnit(scene) -> the unit under the battle cursor (controller +0x268, the cursor's own
   pick: the unit whose card or health bar the player sees), or nothing (engine 29) */
static int e_hovered_unit(lua_State *L)
{
    DWORD c = battle_ctrl(L, 1), u;

    if (c == 0 || S.ctl_state != 0x098)
        return 0;
    u = *(DWORD *)(c + 0x268);
    if (u == 0 || !valid_unit(u))
        return 0;
    push_handle(L, u);
    return 1;
}

/* Engine.UnitState(u) -> its state (+0x394: 0 = standing idle, others = walking, attacking, reacting...)
   and its pending damage (+0x3DC, applied when its reaction plays). A hit given to a unit that is not
   idle (still playing a reaction) is taken but its reaction never plays: the damage stays pending
   (engine 29) */
static int e_unit_state(lua_State *L)
{
    DWORD u = arg_handle(L, 1);

    if (!valid_unit(u))
        return 0;
    lua_pushnumber(L, (lua_Number)*(int *)(u + 0x394));
    lua_pushnumber(L, (lua_Number)*(int *)(u + 0x3DC));
    return 2;
}

/* Engine.HexSteps(a, b) -> hex steps between hexes a and b on the battle grid (engine 29) */
static int e_hex_steps(lua_State *L)
{
    lua_Number a, b;

    if (!arg_number(L, 1, &a) || !arg_number(L, 2, &b))
        return 0;
    lua_pushnumber(L, (lua_Number)hex_steps((int)a, (int)b));
    return 1;
}

/* Engine.MayShoot(scene) -> the acting troop shoots, may shoot now (no enemy next to it), a spell is armed
   (engine 34: a click casts it, no shot) */
static int e_may_shoot(lua_State *L)
{
    DWORD c = battle_ctrl(L, 1), troop;

    if (c == 0 || S.ctl_state != 0x098)
        return 0;
    troop = *(DWORD *)(c + C_TROOP_RULE);
    if (troop == 0 || !readable((void *)troop, 0x4C))
        return 0;
    lua_pushboolean(L, *(unsigned char *)(troop + 0x48) != 0);
    lua_pushboolean(L, *(unsigned char *)(c + 0x1C8) != 0);
    /* engine 34: a spell is armed (a click casts it). The spell mode flag +0x158 (set with the spell object at
       0x509E44, cleared at a cast 0x50F5CB / a cancel 0x5084A1) - not +0x1C0, which a cancel deletes but
       leaves set (so it is not 0 on a turn with no spell armed). */
    lua_pushboolean(L, *(unsigned char *)(c + 0x158) != 0);
    return 3;
}

/* Engine.GroundSpellsOnUnits() -> 1 when installed (once per process; the DLL is pinned) */
static int e_ground_spells_on_units(lua_State *L)
{
    static const short orig[] = { 0x56, 0x8B, 0xF1, 0x6A, 0x00, 0x68, ANY, ANY, ANY, ANY };
    DWORD *slot = (DWORD *)SPELL_VT_SLOT, old;
    HMODULE self;

    if (!unit_ground_patched && readable(slot, 4) && *slot == CAN_TARGET_FN &&
        match(CAN_TARGET_FN, orig, 10) && match(S.ctrl_cursor, (const short[]){ 0x8D, 0xAE }, 2) && refers(S.ctrl_cursor, 2, S.ctl_cursor_z) &&
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           (LPCSTR)&e_ground_spells_on_units, &self) &&
        VirtualProtect(slot, 4, PAGE_READWRITE, &old)) {
        *slot = (DWORD)&unit_ground_thunk;
        VirtualProtect(slot, 4, old, &old);
        unit_ground_patched = 1;
    }
    lua_pushnumber(L, (lua_Number)unit_ground_patched);
    return 1;
}

/* Engine.GroundSpellPoint(scene) -> x, z where the armed ground spell (Type 4) would land if
   the player clicked now, or nothing when no ground spell is armed. The controller keeps the
   armed spell at +0x1C0 (0x5104CE); the spell object (vtable 0x61D37C) stores the point it
   accepted at +0x6C/+0x74 - the ground under the cursor every frame (0x5733C0), or with
   GroundSpellsOnUnits the hovered unit's position. */
static int e_ground_spell_point(lua_State *L)
{
    static const short armed[] = { 0x8B, 0x8E, ANY, ANY, ANY, ANY };          /* 0x5104CE */
    static const short type4[] = { 0x83, 0x7E, 0x64, 0x04 };                      /* 0x5733D6 */
    static const short store[] = { 0x89, 0x4E, 0x6C };                            /* 0x5733E2 */
    DWORD c = battle_ctrl(L, 1), sp;

    if (c == 0 || !match(S.spell_armed, armed, 6) || !refers(S.spell_armed, 2, S.ctl_armed) || !match(S.spell_type4, type4, 4) ||
        !match(S.spell_store, store, 3))
        return 0;
    sp = *(DWORD *)(c + S.ctl_armed);
    if (sp == 0 || !readable((void *)sp, 0x7C) || *(DWORD *)sp != S.spell_vt || *(int *)(sp + 0x64) != 4)
        return 0;
    lua_pushnumber(L, *(float *)(sp + 0x6C));
    lua_pushnumber(L, *(float *)(sp + 0x74));
    return 2;
}

/* --------------------------------------------------------- swapping two units (engine 8)
   0x511B30 = the engine's own "put this unit on hex N" (thiscall, ret 4; Teleport's move ends
   in it): if the unit's hex (unit +0x2BC) still names it as occupant (hex entry +0xC), that hex
   is emptied (+0x9 = 1 free); then unit +0x2BC = N, hex N's occupant = the unit, +0x9 = 0, and
   the unit's position is set to the hex centre (0x4AC940). Teleport's animated move (0x511BA0 ->
   0x514650) picks the nearest FREE hex when the destination is taken, so a swap uses this one:
   B onto A's hex first (A's hex now names B, so moving A does not empty it), then A onto B's. */
typedef void (__attribute__((thiscall)) *place_fn)(void *unit, int hex);
#define PLACE_AT_HEX S.place_at_hex
#define U_HEX        0x2BC

/* Engine.SwapUnits(a, b) -> true when the two units have traded hexes */
static int e_swap_units(lua_State *L)
{
    static const short place[] = { 0xA1, ANY, ANY, ANY, ANY, 0x56, 0x8B, 0xB1, 0xBC, 0x02, 0x00, 0x00,
                                   0xC1, 0xE6, 0x04, 0x33, 0xD2, 0x39, 0x4C, 0x06, 0x0C };
    static const short occupy[] = { 0x89, 0x48, 0x0C };                           /* 0x511B84 */
    DWORD a = arg_handle(L, 1), b = arg_handle(L, 2);
    const float *t;
    const DWORD *grid;
    int n = grid_count(&t), ha, hb;

    if (n == 0 || a == b || !valid_unit(a) || !valid_unit(b) ||
        !match(PLACE_AT_HEX, place, 21) || !refers(PLACE_AT_HEX, 1, S.grid_table) ||
        !match(S.place_occupy, occupy, 3))
        return 0;
    ha = *(int *)(a + U_HEX);
    hb = *(int *)(b + U_HEX);
    grid = (const DWORD *)t;                       /* same 16-byte entries; occupant at +0xC */
    if (ha < 0 || ha >= n || hb < 0 || hb >= n || ha == hb ||
        grid[ha * 4 + 3] != a || grid[hb * 4 + 3] != b)
        return 0;
    ((place_fn)PLACE_AT_HEX)((void *)b, ha);
    ((place_fn)PLACE_AT_HEX)((void *)a, hb);
    lua_pushboolean(L, 1);
    return 1;
}

#define DEFEAT_SITE S.defeat_site
#define DEFEAT_FN   S.defeat_fn
#define WON_FN      S.won_fn

int engine_losable = 0;               /* armed: the next hero death ends the battle as won */
int engine_lost = 0;                  /* the last armed battle ended through the thunk */
void defeat_thunk(void);
__asm__(
    ".text\n"
    ".globl _defeat_thunk\n"
    "_defeat_thunk:\n"
    "    cmpl $0, _engine_losable\n"
    "    jne 1f\n"
    "    cmpl $0, _engine_lost\n"         /* not armed: the battle the thunk ended, again? */
    "    je 2f\n"
    "    cmpl $2, 0x110(%ecx)\n"
    "    jl 2f\n"
    "    ret $4\n"                        /* already over: drop the call (and its argument) */
    "2:  jmp *_g_defeat_fn\n"             /* otherwise Defeat as before */
    "1:  movl $0, _engine_losable\n"
    "    movl $1, _engine_lost\n"
    "    popl %eax\n"                     /* return address */
    "    addl $4, %esp\n"                 /* Defeat's one argument (the picture name) */
    "    movl _g_won_arg_b, %edx\n"         /* esi + controller offsets (per game) */
    "    addl %esi, %edx\n"
    "    pushl %edx\n"
    "    movl _g_won_arg_a, %edx\n"
    "    addl %esi, %edx\n"
    "    pushl %edx\n"
    "    pushl %eax\n"
    "    jmp *_g_won_fn\n");               /* EndBattleWon pops both arguments */

static int defeat_patched = 0;

static int patch_defeat(void)
{
    unsigned char *site = (unsigned char *)DEFEAT_SITE;
    HMODULE self;
    DWORD old;
    LONG rel;

    if (defeat_patched)
        return 1;
    if (!readable(site, 5) || site[0] != 0xE8 ||
        (DWORD)(site + 5) + *(LONG *)(site + 1) != DEFEAT_FN)
        return 0;
    if (WON_FN == 0 || g_won_arg_a == 0 || g_won_arg_b == 0 || !readable((void *)WON_FN, 2) || ((unsigned char *)WON_FN)[0] != 0x6A || ((unsigned char *)WON_FN)[1] != 0xFF)
        return 0;
    /* the patched call must never point into an unloaded DLL (Lua unloads C libraries
       when the game replaces its state) */
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCSTR)&patch_defeat, &self))
        return 0;
    rel = (LONG)((unsigned char *)&defeat_thunk - (site + 5));
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    *(LONG *)(site + 1) = rel;
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    defeat_patched = 1;
    return 1;
}

/* Engine.LosableBattle(1) arms the next hero death (installs the patch the first time),
   Engine.LosableBattle(0) disarms. Returns 1 when armed, 0 when not (or the code at the
   call site is not what this exe build should have - then nothing is changed). */
static int e_losable_battle(lua_State *L)
{
    lua_Number on = 0;

    if (lua_gettop(L) >= 1 && lua_type(L, 1) == LUA_TNUMBER)
        on = lua_tonumber(L, 1);
    if (on != 0 && patch_defeat()) {
        engine_losable = 1;
        engine_lost = 0;
    } else {
        engine_losable = 0;
    }
    lua_pushnumber(L, (lua_Number)engine_losable);
    return 1;
}

/* Engine.LostBattle() -> 1 if the last armed battle ended with the hero's death, else 0 */
static int e_lost_battle(lua_State *L)
{
    lua_pushnumber(L, (lua_Number)engine_lost);
    return 1;
}

/* Engine.LosableDone() - the battle is over and the world is back: forget the lost battle
   (from now on every Defeat call is a real one again) */
static int e_losable_done(lua_State *L)
{
    engine_lost = 0;
    lua_pushnumber(L, 1);
    return 1;
}

/* ---------------------------------------------------------------- shields (engine 9/10)
 * Every hit - blow, arrow, spell, poison - is stored on the unit as PENDING damage (+0x3DC) by
 * one of two setters, and applied later when the unit's reaction plays:
 *   0x511E10 (thiscall, ret 8) - the engine's own blows (called at 0x4FB9A5 with the result of
 *            the Lua CalcAndRetAttack; a negative result = a critical);
 *   0x512A10 - the Lua method SetSubHealth (spells, ModAPI.Battle.Hit).
 * Both clamp it to the unit's health. The reaction then takes one of two paths (PlayDefense
 * 0x513360: a delayed one through state 5 / 0x516CAC, or at once at 0x51347E when the delay is
 * shorter than the hit animation's lead) - engine 9 hooked only the delayed one, so spells
 * (SetSubHealth + PlayDefense) went past the shield. engine 10 hooks both SETTERS instead: the
 * moment the amount is known, the unit's damage factor (Curse of Frailty) multiplies it and its
 * shield takes what it can, so the animation, the number and the health lost all agree.
 * Healing (negative pending) is left alone. A pending hit replaced by a later one has still used
 * the shield (rare). */
#define PENDING_SET_A S.pending_set_a          /* ret 8 + int3 padding at the end of 0x511E10 */
#define PENDING_SET_B S.pending_set_b          /* pop edi/esi, xor eax, pop ebx, ret 4 of 0x512A10 */
#define U_PENDING    0x3DC
#define MAX_SHIELDS  128

/* engine 13: two more factors per unit for item effects (tiered_items.lua), multiplied with
   factor so no mod overwrites another's: guard = every hit, spell_guard = only hits set through
   the Lua SetSubHealth path (spells, ModAPI.Battle.Hit) - the engine's own blows never go there. */
/* engine 16: a spell ward per unit (the Amulet of Warding): a spell hit, after every factor, is cut by
   ward_pct of it but by at least ward_min points (never below 0) - a factor alone cannot promise a minimum. */
static struct { DWORD unit; int amount; float factor, guard, spell_guard, ward_pct; int ward_min;
                int shown; } shields[MAX_SHIELDS];   /* factors 0 = 1; shown = the preview the pass last wrote (engine 34) */
static int shield_absorbed = 0;                  /* absorbed since Engine.ShieldAbsorbed() */
static int shield_patched = 0;

/* engine 10: a unit's entry may also carry a damage factor (Curse of Frailty): the hit is
   multiplied first (at most the unit's health), then the shield takes what it can. */
static float factor_of(float f) { return f > 0 ? f : 1.0f; }

void __cdecl shield_absorb_how(DWORD u, int spell)
{
    int i, pending, a, hp;
    float f;

    if (!readable((void *)(u + U_PENDING), 4))
        return;
    pending = *(int *)(u + U_PENDING);
    if (pending <= 0)
        return;
    for (i = 0; i < MAX_SHIELDS; i++) {
        if (shields[i].unit != u)
            continue;
        f = factor_of(shields[i].factor) * factor_of(shields[i].guard) *
            (spell ? factor_of(shields[i].spell_guard) : 1.0f);
        if (f != 1.0f) {
            pending = (int)ceilf((float)pending * f);
            hp = *(int *)(u + U_HEALTH);
            if (pending > hp) pending = hp;
            if (pending < 0) pending = 0;
            *(int *)(u + U_PENDING) = pending;
        }
        if (spell && pending > 0 && (shields[i].ward_pct > 0 || shields[i].ward_min > 0)) {
            int cut = (int)floorf((float)pending * shields[i].ward_pct + 0.5f);
            if (cut < shields[i].ward_min) cut = shields[i].ward_min;
            pending = cut >= pending ? 0 : pending - cut;
            *(int *)(u + U_PENDING) = pending;
        }
        if (shields[i].amount > 0) {
            a = shields[i].amount < pending ? shields[i].amount : pending;
            *(int *)(u + U_PENDING) = pending - a;
            shields[i].amount -= a;
            shield_absorbed += a;
        }
        return;
    }
}

void __cdecl shield_absorb(DWORD u) { shield_absorb_how(u, 0); }
void __cdecl shield_absorb_spell(DWORD u) { shield_absorb_how(u, 1); }

/* the unit's entry, made if needed (-1 when the table is full) */
static int shield_slot(DWORD u)
{
    int i, free_slot = -1;

    for (i = 0; i < MAX_SHIELDS; i++) {
        if (shields[i].unit == u)
            return i;
        if (free_slot < 0 && shields[i].unit == 0)
            free_slot = i;
    }
    if (free_slot >= 0) {
        shields[free_slot].unit = u;
        shields[free_slot].amount = 0;
        shields[free_slot].factor = 0;
        shields[free_slot].guard = 0;
        shields[free_slot].spell_guard = 0;
        shields[free_slot].ward_pct = 0;
        shields[free_slot].ward_min = 0;
        shields[free_slot].shown = 0;
    }
    return free_slot;
}

/* an entry with no shield and no factor is free again */
static void shield_tidy(int i)
{
    if (shields[i].amount <= 0 && factor_of(shields[i].factor) == 1.0f && factor_of(shields[i].guard) == 1.0f &&
        factor_of(shields[i].spell_guard) == 1.0f && shields[i].ward_pct <= 0 && shields[i].ward_min <= 0)
        shields[i].unit = 0;
}

/* engine 11: the last blow the engine dealt (0x511E10 = the engine's own blows only, never a
   spell or ModAPI.Battle.Hit): its target, the amount set and whether it was a critical (the
   setter's 2nd argument, also kept at unit +0x3E0). Engine.LastBlow() reads it, so a mod can see
   "a blow landed" with one call instead of watching damage calculations (CLEAVE). */
static volatile DWORD blow_serial = 0, blow_unit = 0;
static volatile int blow_amount = 0, blow_critical = 0;

void __cdecl blow_record(DWORD u)
{
    if (!readable((void *)(u + U_PENDING), 8))
        return;
    blow_unit = u;
    blow_amount = *(int *)(u + U_PENDING);
    blow_critical = *(unsigned char *)(u + 0x3E0) != 0;
    blow_serial++;
}

void pending_thunk_a(void);
void pending_thunk_b(void);
__asm__(
    ".text\n"
    ".globl _pending_thunk_a\n"
    "_pending_thunk_a:\n"                 /* ecx = the unit (thiscall, unchanged) */
    "    pushal\n"
    "    pushl %ecx\n"
    "    call _blow_record\n"
    "    call _shield_absorb\n"
    "    addl $4, %esp\n"
    "    popal\n"
    "    ret $8\n"
    ".globl _pending_thunk_b\n"
    "_pending_thunk_b:\n"                 /* esi = the unit until the epilogue below */
    "    pushal\n"
    "    pushl %esi\n"
    "    call _shield_absorb_spell\n"
    "    addl $4, %esp\n"
    "    popal\n"
    "    popl %edi\n"                     /* the epilogue the jump replaced */
    "    popl %esi\n"
    "    xorl %eax, %eax\n"
    "    popl %ebx\n"
    "    ret $4\n");

static int write_jump(unsigned char *site, void *to, int len)
{
    DWORD old;
    int i;

    if (!VirtualProtect(site, len, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    site[0] = 0xE9;
    *(LONG *)(site + 1) = (LONG)((unsigned char *)to - (site + 5));
    for (i = 5; i < len; i++)
        site[i] = 0x90;
    VirtualProtect(site, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, len);
    return 1;
}

static int patch_shield(void)
{
    static const unsigned char want_a[5] = { 0xC2, 0x08, 0x00, 0xCC, 0xCC };
    static const unsigned char want_b[8] = { 0x5F, 0x5E, 0x33, 0xC0, 0x5B, 0xC2, 0x04, 0x00 };
    unsigned char *a = (unsigned char *)PENDING_SET_A, *b = (unsigned char *)PENDING_SET_B;
    HMODULE self;

    if (shield_patched)
        return 1;
    /* each site checked, with the instruction that stores the pending damage before it */
    if (!readable(a - 0x0E, 0x0E + 5) || memcmp(a, want_a, 5) != 0 ||
        a[-0x0E] != 0x89 || a[-0x0D] != 0x91 || a[-0x0C] != 0xDC || a[-0x0B] != 0x03)
        return 0;
    if (!readable(b - 0x14, 0x14 + 8) || memcmp(b, want_b, 8) != 0 ||
        b[-0x14] != 0x89 || b[-0x13] != 0x86 || b[-0x12] != 0xDC || b[-0x11] != 0x03)
        return 0;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCSTR)&patch_shield, &self))
        return 0;
    if (!write_jump(a, (void *)&pending_thunk_a, 5) || !write_jump(b, (void *)&pending_thunk_b, 8))
        return 0;
    shield_patched = 1;
    return 1;
}

/* Engine.SetShield(u, amount) -> amount kept (nothing if not a unit or the code at the
   patch site is not this build's). The next hits on u lose up to amount between them.
   0 removes the shield. */
static int e_set_shield(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number amount;
    int i, n;

    if (!valid_unit(u) || !arg_number(L, 2, &amount) || !patch_shield())
        return 0;
    n = (int)amount;
    if (n < 0) n = 0;
    if (n > 1000000) n = 1000000;
    i = shield_slot(u);
    if (i < 0)
        return 0;
    shields[i].amount = n;
    shield_tidy(i);
    lua_pushnumber(L, (lua_Number)n);
    return 1;
}

/* Engine.SetDamageFactor(u, f) -> f kept: every later hit on u is multiplied by f (0.01..10,
   at most the unit's health), before its shield. 1 removes it. */
static int e_set_damage_factor(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number f;
    int i;

    if (!valid_unit(u) || !arg_number(L, 2, &f) || !patch_shield())
        return 0;
    if (f < 0.01f) f = 0.01f;
    if (f > 10.0f) f = 10.0f;
    i = shield_slot(u);
    if (i < 0)
        return 0;
    shields[i].factor = (float)f;
    shield_tidy(i);
    lua_pushnumber(L, f);
    return 1;
}

/* engine 13: Engine.SetGuard(u, all, spells) -> true: item factors on every later hit on u (all)
   and on spell hits only (spells), each 0.01..10, multiplied with SetDamageFactor's; 1 = none. */
static int e_set_guard(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number all, spells;
    int i;

    if (!valid_unit(u) || !arg_number(L, 2, &all) || !arg_number(L, 3, &spells) || !patch_shield())
        return 0;
    if (all < 0.01f) all = 0.01f;
    if (all > 10.0f) all = 10.0f;
    if (spells < 0.01f) spells = 0.01f;
    if (spells > 10.0f) spells = 10.0f;
    i = shield_slot(u);
    if (i < 0)
        return 0;
    shields[i].guard = (float)all;
    shields[i].spell_guard = (float)spells;
    shield_tidy(i);
    lua_pushboolean(L, 1);
    return 1;
}

/* engine 16: Engine.SetSpellWard(u, pct, min) -> true: every later SPELL hit on u (the Lua SetSubHealth
   path: spells and ModAPI.Battle.Hit), after all factors, is cut by pct (0..0.95) of it, but by at least
   min points (0..100000); 0, 0 removes it. */
static int e_set_spell_ward(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    lua_Number pct, mn;
    int i;

    if (!valid_unit(u) || !arg_number(L, 2, &pct) || !arg_number(L, 3, &mn) || !patch_shield())
        return 0;
    if (pct < 0) pct = 0;
    if (pct > 0.95f) pct = 0.95f;
    if (mn < 0) mn = 0;
    if (mn > 100000) mn = 100000;
    i = shield_slot(u);
    if (i < 0)
        return 0;
    shields[i].ward_pct = (float)pct;
    shields[i].ward_min = (int)mn;
    shield_tidy(i);
    lua_pushboolean(L, 1);
    return 1;
}

/* Engine.Shield(u) -> what is left of u's shield (0 if none) */
static int e_shield(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    int i;

    if (u == 0)
        return 0;
    for (i = 0; i < MAX_SHIELDS; i++)
        if (shields[i].unit == u) {
            lua_pushnumber(L, (lua_Number)(shields[i].amount > 0 ? shields[i].amount : 0));
            return 1;
        }   /* (an entry may hold only a damage factor) */
    lua_pushnumber(L, 0);
    return 1;
}

/* Engine.ClearShields() - a new battle: every shield goes */
static int e_clear_shields(lua_State *L)
{
    memset(shields, 0, sizeof(shields));
    shield_absorbed = 0;
    lua_pushnumber(L, 1);
    return 1;
}

/* Engine.LastBlow() -> serial, unit, amount, critical (serial 0 = no blow yet). The serial
   grows with every blow the engine deals; the first call puts the hook in place. */
static int e_last_blow(lua_State *L)
{
    if (!patch_shield())
        return 0;
    lua_pushnumber(L, (lua_Number)(blow_serial & 0xFFFFF));   /* small: Lua numbers are floats */
    if (blow_unit == 0)
        return 1;
    push_handle(L, blow_unit);
    lua_pushnumber(L, (lua_Number)blow_amount);
    lua_pushboolean(L, blow_critical);
    return 4;
}

/* Engine.ShieldAbsorbed() -> damage the shields took since the last call */
static int e_shield_absorbed(lua_State *L)
{
    lua_pushnumber(L, (lua_Number)shield_absorbed);
    shield_absorbed = 0;
    return 1;
}

/* ------------------------------------------------- spell classes (engine 12)
   The battle makes the C++ object of an armed spell through a registry: 0x575400 (thiscall,
   arg std::string name) looks name.substr(0, 5) up in a std::map<string, factory> at registry
   +4. The registry's constructor 0x5754B0 fills it, one block per vanilla prefix:
   push <"spW03">, ..., call 0x5542E0 (map::operator[], thiscall, arg string*, returns the value
   slot), ..., mov dword [eax], <factory>. A prefix not in the map gets the instant-spell factory
   0x574ED0 - so a mod spell slot (spX15_ModSpell, ...) never lasts: no BeginUnitMain turns, no
   QnTurn countdown, no Delete. Poison, Hermes, Armor ... share the lasting factory 0x574FF0.
   The registry is [0x6CA52C], made on demand by 0x4C73E0 (no arguments, returns it) and freed
   when the battle ends (0x50ABAC), so an added prefix has to be added in every battle. */
#define REG_PTR      S.reg_ptr
#define REG_GET      S.reg_get
#define REG_VTABLE   S.reg_vtable
#define MAP_INDEX    S.map_index
#define REG_CTOR_LO  S.reg_ctor_lo
#define REG_CTOR_HI  S.reg_ctor_hi

typedef struct {                /* MSVC 8 std::string (as in resources.c) */
    DWORD alval;
    union { char buf[16]; const char *ptr; } bx;
    DWORD size;
    DWORD res;
} MsString;

typedef DWORD (*reg_get_fn)(void);
typedef DWORD *(__attribute__((thiscall)) *map_index_fn)(void *map, const MsString *key);

/* the factory the registry's constructor files a vanilla prefix ("spW03") under, or 0 */
static DWORD class_factory(const char *like)
{
    DWORD a, b;

    if (REG_CTOR_LO == 0 || REG_CTOR_HI <= REG_CTOR_LO || !readable((void *)REG_CTOR_LO, REG_CTOR_HI - REG_CTOR_LO))
        return 0;
    for (a = REG_CTOR_LO; a + 0x40 < REG_CTOR_HI; a++) {
        const unsigned char *p = (const unsigned char *)a;
        const char *s;

        if (p[0] != 0x68)
            continue;
        s = (const char *)*(const DWORD *)(p + 1);
        if (!readable(s, 6) || memcmp(s, like, 5) != 0 || s[5] != 0)
            continue;
        for (b = a + 5; b < a + 0x30; b++) {
            const unsigned char *q = (const unsigned char *)b;
            DWORD f;

            if (q[0] != 0xE8 || b + 5 + *(const int *)(q + 1) != MAP_INDEX)
                continue;
            for (q += 5; q < (const unsigned char *)b + 20; q++)
                if (q[0] == 0xC7 && q[1] == 0x00) {
                    f = *(const DWORD *)(q + 2);
                    return is_code(f) ? f : 0;
                }
            return 0;
        }
    }
    return 0;
}

/* Engine.SpellClass(name, like) -> true: in this battle a spell whose name starts with the
   5 letters of name is made like the vanilla spell starting with like ("spW03" = Poison:
   lasting, BeginUnitMain every turn, QnTurn, Delete). Only during a battle. */
static int e_spell_class(lua_State *L)
{
    static const short getter[] = { 0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x6A, 0xFF, 0x68, ANY, ANY, ANY, ANY,
                                    0x50, 0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00, 0xA1, ANY, ANY, ANY, ANY };
    static const short index[] = { 0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x6A, 0xFF, 0x68, ANY, ANY, ANY, ANY,
                                   0x50, 0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00, 0x83, 0xEC, 0x28 };
    const char *name = lua_tolstring(L, 1, NULL), *like = lua_tolstring(L, 2, NULL);
    DWORD factory, reg, *slot;
    MsString key;

    if (name == NULL || like == NULL || strlen(name) < 5 || strlen(like) < 5 ||
        !match(REG_GET, getter, sizeof(getter) / sizeof(getter[0])) || !refers(REG_GET, 22, REG_PTR) ||
        !match(MAP_INDEX, index, sizeof(index) / sizeof(index[0])))
        return 0;
    factory = class_factory(like);
    if (factory == 0)
        return 0;
    reg = ((reg_get_fn)REG_GET)();
    if (reg == 0 || !readable((void *)reg, 0x14) || *(DWORD *)reg != REG_VTABLE)
        return 0;
    memset(&key, 0, sizeof(key));
    memcpy(key.bx.buf, name, 5);
    key.size = 5;
    key.res = 15;
    slot = ((map_index_fn)MAP_INDEX)((void *)(reg + 4), &key);
    if (slot == NULL || !readable(slot, 4))
        return 0;
    *slot = factory;
    lua_pushboolean(L, 1);
    return 1;
}

/* ---------------------------------------------------------------- action clips
 * A battle unit keeps one ACTION LIST per action, built from its Lua Animation table when the
 * battle starts (0x5156AA.., constructor 0x4CB990): wait +0x228, run +0x22C, attack +0x234,
 * ranged +0x238, defence +0x23C, death +0x240, cast +0x244; +0x224 = the action playing now,
 * +0x220 = the clip playing now. An action list (vtable 0x611CE8): +8 = &unit+0x220, +0xC = the
 * clip queued for the next start, +0x14/+0x18 = vector of {clip, cumulative weight}. A clip
 * (vtable 0x60863C): std::string file name at +8 (text or pointer +0xC, capacity +0x20).
 * Starting an action (0x4CAFE0) plays the queued clip, THEN picks the next one from the list -
 * so queueing a clip changes exactly the next start. GetCritKeyCast (0x513640) reads the key
 * frame of the playing action's queued clip. */
#define LIST_VTABLE  S.list_vtable
#define CLIP_VTABLE  S.clip_vtable
#define U_CLIP_NOW   0x220

static const struct { const char *name; DWORD off; } ACTIONS[] = {
    { "wait", 0x228 }, { "run", 0x22C }, { "attack", 0x234 }, { "ranged", 0x238 },
    { "defense", 0x23C }, { "death", 0x240 }, { "cast", 0x244 },
};

static int clips_code_ok(void)
{
    static const short ctor[] = { 0xC7, 0x06, ANY, ANY, ANY, ANY };                     /* list_ctor */
    static const short play[] = { 0x53, 0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x08, 0x8B, 0x4E, 0x0C }; /* 0x4CAFE0 */
    static const short key[] = { 0x8B, 0x81, 0x24, 0x02, 0x00, 0x00, 0x8B, 0x48, 0x0C }; /* 0x513658 */
    static const short clip[] = { 0xC7, 0x06, ANY, ANY, ANY, ANY };                     /* clip_ctor */
    static int ok = -1;

    if (ok < 0)
        ok = match(S.list_ctor, ctor, 6) && refers(S.list_ctor, 2, LIST_VTABLE) &&
             match(S.action_play, play, 10) && match(S.crit_key, key, 9) &&
             match(S.clip_ctor, clip, 6) && refers(S.clip_ctor, 2, CLIP_VTABLE);
    return ok;
}

/* the unit's action list `name` with its clips, or 0 when anything does not look as expected */
static DWORD action_list(DWORD u, const char *name, DWORD **clips, int *n)
{
    DWORD list, b, e;
    int i;

    if (!clips_code_ok() || !valid_unit(u) || name == NULL)
        return 0;
    for (i = 0; i < (int)(sizeof(ACTIONS) / sizeof(ACTIONS[0])); i++)
        if (strcmp(ACTIONS[i].name, name) == 0)
            break;
    if (i == (int)(sizeof(ACTIONS) / sizeof(ACTIONS[0])) || !readable((void *)(u + ACTIONS[i].off), 4))
        return 0;
    list = *(DWORD *)(u + ACTIONS[i].off);
    if (!readable((void *)list, 0x20) || *(DWORD *)list != LIST_VTABLE || *(DWORD *)(list + 8) != u + U_CLIP_NOW)
        return 0;
    b = *(DWORD *)(list + 0x14);
    e = *(DWORD *)(list + 0x18);
    if (e < b || (e - b) % 8 != 0 || (e - b) / 8 > 64 || (e > b && !readable((void *)b, e - b)))
        return 0;
    for (i = 0; i < (int)((e - b) / 8); i++) {
        DWORD c = ((DWORD *)b)[i * 2];
        if (!readable((void *)c, 0x24) || *(DWORD *)c != CLIP_VTABLE)
            return 0;
    }
    *clips = (DWORD *)b;
    *n = (e - b) / 8;
    return list;
}

/* Engine.ActionClips(u, action) -> list of the clips' file names (lower case), in list order */
static int e_action_clips(lua_State *L)
{
    DWORD *clips, list = 0;
    int n = 0, i;

    list = action_list(arg_handle(L, 1), lua_tolstring(L, 2, NULL), &clips, &n);
    if (list == 0)
        return 0;
    lua_createtable(L, n, 0);
    for (i = 0; i < n; i++) {
        DWORD c = clips[i * 2];
        unsigned cap = *(unsigned *)(c + 0x20);
        const char *text = cap >= 16 ? *(const char **)(c + 0xC) : (const char *)(c + 0xC);
        int k = 0;
        while (k < 128 && readable(text + k, 1) && text[k] != '\0')
            k++;
        lua_pushlstring(L, readable(text, 1) ? text : "", k < 128 ? k : 0);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

/* Engine.QueuedClip(u, action) -> the position (1..n) of the clip queued for the action's next start */
static int e_queued_clip(lua_State *L)
{
    DWORD *clips, list;
    int n = 0, i;

    list = action_list(arg_handle(L, 1), lua_tolstring(L, 2, NULL), &clips, &n);
    if (list == 0)
        return 0;
    for (i = 0; i < n; i++)
        if (clips[i * 2] == *(DWORD *)(list + 0xC)) {
            lua_pushnumber(L, i + 1);
            return 1;
        }
    return 0;
}

/* Engine.QueueClip(u, action, i) -> true: the action's next start plays clip i (1..n) of its own
   list; the engine picks normally again afterwards */
static int e_queue_clip(lua_State *L)
{
    DWORD *clips, list;
    int n = 0;
    lua_Number i;

    list = action_list(arg_handle(L, 1), lua_tolstring(L, 2, NULL), &clips, &n);
    if (list == 0 || !arg_number(L, 3, &i) || i < 1 || i > n)
        return 0;
    *(DWORD *)(list + 0xC) = clips[((int)i - 1) * 2];
    lua_pushboolean(L, 1);
    return 1;
}

/* --- turn order: enemies win speed ties (engine 18) ---------------------------------------
 * The battle orders its troops with the comparator 0x5087A0 (thiscall: ecx = a pointer to troop
 * A, the argument = troop B; true = A acts first): the troops' Speed (read from their Lua
 * BattleParams as whole numbers), and on equal speed the larger number at troop +0xA0 (their place
 * in the battle layout - player and enemy places interleave). Engine.EnemyFirstTies(1) makes a
 * tie between troops of DIFFERENT sides (troop +0x94: 0 player, 1 enemy) go to the enemy; ties
 * within one side keep the layout rule. The jump replaces "mov ebp, [ebp+0xA0]" at 0x508876 (the
 * equal-speed branch): esi = &troop A, ebp = troop B there. 0x508886 = return true, 0x50888C =
 * return false, 0x50887C = the original compare of the two layout numbers. */
#define TIE_SITE S.tie_site
int engine_enemy_first = 0;
void tie_thunk(void);
__asm__(
    ".text\n"
    ".globl _tie_thunk\n"
    "_tie_thunk:\n"
    "    cmpl $0, _engine_enemy_first\n"
    "    je 1f\n"
    "    movl (%esi), %eax\n"             /* troop A */
    "    movl 0x94(%eax), %eax\n"         /* A's side */
    "    cmpl 0x94(%ebp), %eax\n"
    "    je 1f\n"                         /* same side: the layout decides */
    "    cmpl $1, %eax\n"
    "    jne 2f\n"
    "    jmp *_g_tie_true\n"               /* A is the enemy: A first */
    "2:  jmp *_g_tie_false\n"              /* B is the enemy: B first */
    "1:  movl 0xA0(%ebp), %ebp\n"         /* the instruction the jump replaced */
    "    jmp *_g_tie_cmp\n");

static int tie_patched = 0;

static int patch_ties(void)
{
    static const unsigned char want[22] = { 0x8B, 0xAD, 0xA0, 0x00, 0x00, 0x00, 0x8B, 0x06, 0x3B, 0xA8,
        0xA0, 0x00, 0x00, 0x00, 0x7D, 0x06, 0x8D, 0x4C, 0x24, 0x10, 0xEB, 0x91 };
    unsigned char *site = (unsigned char *)TIE_SITE;
    HMODULE self;

    if (tie_patched)
        return 1;
    if (g_tie_true == 0 || g_tie_false == 0 || g_tie_cmp == 0 ||
        !readable(site, sizeof want) || memcmp(site, want, sizeof want) != 0)
        return 0;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCSTR)&patch_ties, &self))
        return 0;
    if (!write_jump(site, (void *)&tie_thunk, 6))
        return 0;
    tie_patched = 1;
    return 1;
}

/* Engine.EnemyFirstTies(1 | 0) -> true when set (installs the patch the first time); nothing when
   the code at the patch site is not this build's. Off by default; it stays as set for the whole
   process (the DLL is pinned), so a mod sets it again at every battle start. */
static int e_enemy_first_ties(lua_State *L)
{
    lua_Number on = 0;

    if (lua_gettop(L) >= 1 && lua_type(L, 1) == LUA_TNUMBER)
        on = lua_tonumber(L, 1);
    if (on == 0) {
        engine_enemy_first = 0;
        lua_pushboolean(L, 1);
        return 1;
    }
    if (!patch_ties())
        return 0;
    engine_enemy_first = 1;
    lua_pushboolean(L, 1);
    return 1;
}

/* ---------------------------------------------------------------- the game menu in enemy turns (engine 23)
 * Esc opens the battle's game menu only on the player's turn: the controller update 0x5111E0
 * switches on its state (+0x98) and only state 0 (the player's input) runs the key handler
 * 0x50EEF0, where key 1 (Esc) calls 0x519CE0 on the battle screen (controller +0x48). Enemy turns
 * live in the waiting states 1-10 (an attack or move animation playing, a troop walking), so Esc
 * did nothing there until the player's turn came - many seconds with several slow enemy troops.
 * 0x519CE0 makes the GameMenu scene and sets the screen state (+0x110) to 4; while it is 4 the
 * screen's update hands the frame to the menu and the battle stands still, and closing the menu
 * sets it back to 0 - so the battle simply resumes where it stopped. Load and Exit go through the
 * game's own battle teardown, as from the player's turn.
 * The jump replaces "mov eax, [esi + state]" at 0x5112C4 (the switch): in states 1-10, unless the
 * victory or defeat screen is up (screen state 3 / 2), an Esc press in this frame's key events (the input object at
 * controller +0x6C: +0x660 = 2-byte events {key, down}, +0x664 = their count) opens the menu.
 * Sequel: the input object is at +0x70; the rest is the same. */
int engine_turn_menu = 0;
int engine_shot_pending = 0;       /* a shot queued with Engine.CommitShot (run by shot_check) */
__attribute__((used)) void shot_check(DWORD c);
static int menus_opened = 0;       /* menus opened in enemy turns (for tests) */
typedef void (__attribute__((thiscall)) *menu_open_fn)(void *screen);

__attribute__((used)) void menu_check(DWORD c)
{
    DWORD state, screen, input, n, i;
    const unsigned char *ev;

    if (!readable((void *)c, S.ctl_size))
        return;
    state = *(DWORD *)(c + S.ctl_state);
    if (state < 1 || state > 10)
        return;
    screen = *(DWORD *)(c + S.ctl_screen);
    input = *(DWORD *)(c + S.ctl_input);
    /* the screen's state: 2 / 3 = the defeat / victory screen is up - no menu then. (4 = a menu was
       open: the game leaves it at 4 after Continue and the battle runs on; while a menu IS open the
       controller update does not run at all, so this code cannot open a second one) */
    if (!readable((void *)(screen + 0x110), 4) || *(DWORD *)(screen + 0x110) == 2 ||
        *(DWORD *)(screen + 0x110) == 3 || !readable((void *)(input + 0x660), 8))
        return;
    ev = *(const unsigned char **)(input + 0x660);
    n = *(DWORD *)(input + 0x664);
    if (n == 0 || n > 256 || !readable((void *)ev, n * 2))
        return;
    for (i = 0; i < n; i++)
        if (ev[i * 2] == 1 && ev[i * 2 + 1] == 1) {
            ((menu_open_fn)S.menu_fn)((void *)screen);
            menus_opened++;
            return;
        }
}

void menu_thunk(void);
__asm__(
    ".text\n"
    ".globl _menu_thunk\n"
    "_menu_thunk:\n"
    "    cmpl $0, _engine_turn_menu\n"
    "    je 1f\n"
    "    pushal\n"
    "    pushl %esi\n"                    /* the controller */
    "    call _menu_check\n"
    "    addl $4, %esp\n"
    "    popal\n"
    "1:  cmpl $0, _engine_shot_pending\n"
    "    je 2f\n"
    "    pushal\n"
    "    pushl %esi\n"                    /* the controller */
    "    call _shot_check\n"
    "    addl $4, %esp\n"
    "    popal\n"
    "2:  movl _g_ctl_state, %eax\n"       /* the instruction the jump replaced */
    "    movl (%esi,%eax), %eax\n"
    "    jmp *_g_menu_back\n");

static int menu_patched = 0;

static int patch_turn_menu(void)
{
    static const short sw[] = { 0x8B, 0x86, ANY, ANY, ANY, ANY, 0x83, 0xF8, 0x0D, 0x0F, 0x87 };
    static const short open[] = { 0x6A, 0xFF, 0x68, ANY, ANY, ANY, 0x00, 0x64, 0xA1, 0x00, 0x00, 0x00, 0x00 };
    static const short four[] = { 0xC7, 0x86, 0x10, 0x01, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00 };
    static const short in[] = { 0x8B, 0x46, ANY, 0x8B, 0xA8, 0x60, 0x06, 0x00, 0x00 };
    HMODULE self;

    if (menu_patched)
        return 1;
    if (S.menu_site == 0 || S.menu_fn == 0 || S.menu_input_code == 0 || g_menu_back == 0 ||
        !match(S.menu_site, sw, 11) || !refers(S.menu_site, 2, S.ctl_state) ||
        !match(S.menu_fn, open, 13) || !match(S.menu_fn + 0xB2, four, 10) ||
        !match(S.menu_input_code, in, 9) || *(const unsigned char *)(S.menu_input_code + 2) != S.ctl_input)
        return 0;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCSTR)&patch_turn_menu, &self))
        return 0;
    if (!write_jump((unsigned char *)S.menu_site, (void *)&menu_thunk, 6))
        return 0;
    menu_patched = 1;
    return 1;
}

/* ---------------------------------------------------------------- damage previews that hold (engine 34)
 * Every frame of the player's input (controller state 0) the controller update calls the scene's Lua Update
 * (0x51171D, the function the battle found when it began) and THEN the key handler 0x50EEF0 (0x511736),
 * which first clears the bars and previews of the troop the cursor was on last frame (0x51DA60: +0x3BC and
 * +0x1E4 of each of its units = 0) and then draws the hovered troop's again. So a preview a mod writes from
 * Lua on a unit of the hovered troop never reaches the screen (a Twin Shot mark on a unit of the troop the
 * player points at lost its bar - user, 2026-12-17). The call at 0x511736 now goes through keys_thunk, which
 * runs the key handler and then previews_after:
 *   - pins: units a mod wants to show with a fixed preview (Engine.PinPreviews), written after the engine's
 *     own drawing - except on the hovered unit, whose preview is the engine's (the shot or spell at it);
 *   - shields: an enemy unit with a shield shows only what gets past it (preview - shield, at least 0) - the
 *     game's previews, the spells' and the mods' alike (Stone's 1,000,000 showed a lethal bar - user,
 *     2026-12-17). A preview the pass wrote is not cut again until something else writes a new one. */
#define C_HOVER_UNIT 0x268
#define KEYS_SITE    0x511736                /* call 0x50EEF0 in the controller update's state 0 */
#define KEYS_FN      0x50EEF0
#define U_PREVIEW    0x1E4
#define MAX_PINS     16
DWORD g_keys_fn = 0;
static DWORD pin_unit[MAX_PINS];
static int pin_amount[MAX_PINS], pin_n = 0, keys_patched = 0;
static long previews_frames = 0, previews_cut = 0;

__attribute__((used)) void previews_after(DWORD c)
{
    DWORD hov = 0, u;
    int i, hp, p;

    previews_frames++;
    if (readable((void *)(c + C_HOVER_UNIT), 4))
        hov = *(DWORD *)(c + C_HOVER_UNIT);
    for (i = 0; i < pin_n; i++) {
        u = pin_unit[i];
        if (u == hov || side_of(u) != 1)
            continue;
        hp = *(int *)(u + U_HEALTH);
        if (hp <= 0)
            continue;
        *(unsigned char *)(u + U_BAR_SHOWN) = 1;
        *(int *)(u + U_PREVIEW) = pin_amount[i] > hp ? hp : pin_amount[i];
    }
    for (i = 0; i < MAX_SHIELDS; i++) {
        u = shields[i].unit;
        if (u == 0 || shields[i].amount <= 0 || side_of(u) != 1 || *(unsigned char *)(u + U_BAR_SHOWN) == 0)
            continue;
        p = *(int *)(u + U_PREVIEW);
        if (p <= 0 || p == shields[i].shown)
            continue;
        p = p > shields[i].amount ? p - shields[i].amount : 0;
        *(int *)(u + U_PREVIEW) = p;
        shields[i].shown = p;
        previews_cut++;
    }
}

void keys_thunk(void);
__asm__(
    ".text\n"
    ".globl _keys_thunk\n"
    "_keys_thunk:\n"
    "    pushl %ecx\n"                    /* the controller (the key handler takes no stack arguments) */
    "    movl _g_keys_fn, %eax\n"
    "    call *%eax\n"
    "    popl %ecx\n"
    "    pushal\n"
    "    pushl %ecx\n"
    "    call _previews_after\n"
    "    addl $4, %esp\n"
    "    popal\n"
    "    ret\n");

static int patch_keys(void)
{
    static const short site[] = { 0x8B, 0xCE, 0xE8 };                                     /* 0x511734 */
    static const short fn[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x6A, 0xFF, 0x68 };   /* 0x50EEF0 */
    static const short clr[] = { 0x8B, 0x8E, 0x10, 0x02, 0x00, 0x00, 0x3B, 0xCB, 0x74, 0x0B,
                                 0xE8 };                                                  /* 0x50EF50 */
    unsigned char *p = (unsigned char *)KEYS_SITE;
    DWORD old;
    HMODULE self;

    if (keys_patched)
        return 1;
    if (S.ctl_state != 0x098 || !match(KEYS_SITE - 2, site, 3) || !calls(KEYS_SITE, KEYS_FN) ||
        !match(KEYS_FN, fn, 9) || !match(0x50EF50, clr, 11) || !calls(0x50EF5A, 0x51DA60) ||
        !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCSTR)&patch_keys, &self) ||
        !VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    g_keys_fn = KEYS_FN;
    *(LONG *)(p + 1) = (LONG)((unsigned char *)&keys_thunk - (p + 5));
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    keys_patched = 1;
    return 1;
}

/* Engine.PinPreviews(u1, n1, u2, n2, ...) -> true: these enemy units show their health bars with these
   previews every frame of the player's input, drawn after the engine's own (installs the hook the first
   time; also turns the shield pass on). Engine.PinPreviews() -> true: no pins (the shield pass stays).
   Nothing when the code is not this game's. Engine.PinPreviews(false) -> frames passed, previews cut by
   shields (for tests). */
static int e_pin_previews(lua_State *L)
{
    int i, n = lua_gettop(L);

    if (n >= 1 && lua_type(L, 1) == 1) {     /* LUA_TBOOLEAN: the counters */
        lua_pushnumber(L, (lua_Number)previews_frames);
        lua_pushnumber(L, (lua_Number)previews_cut);
        return 2;
    }
    if (!patch_keys())
        return 0;
    pin_n = 0;
    for (i = 1; i + 1 <= n && pin_n < MAX_PINS; i += 2) {
        DWORD u;
        lua_Number a;
        if (lua_type(L, i) == LUA_TNUMBER || !arg_number(L, i + 1, &a))
            continue;
        u = arg_handle(L, i);
        if (side_of(u) < 0)
            continue;
        pin_unit[pin_n] = u;
        pin_amount[pin_n] = a > 0 && a < 10000000 ? (int)a : 0;
        pin_n++;
    }
    lua_pushboolean(L, 1);
    return 1;
}

/* Engine.EnemyTurnMenu(1 | 0) -> true, menus opened in enemy turns so far (installs the patch the first
   time); nothing when the code at the patch site is not this game's. It stays as set for the whole
   process (pinned DLL). */
static int e_enemy_turn_menu(lua_State *L)
{
    lua_Number on = 1;

    if (lua_gettop(L) >= 1 && lua_type(L, 1) == LUA_TNUMBER)
        on = lua_tonumber(L, 1);
    if (on == 0) {
        engine_turn_menu = 0;
        lua_pushboolean(L, 1);
        return 1;
    }
    if (!patch_turn_menu())
        return 0;
    engine_turn_menu = 1;
    lua_pushboolean(L, 1);
    lua_pushnumber(L, (lua_Number)menus_opened);
    return 2;
}

/* ---------------------------------------------------------------- a shot without the click (engine 27)
 * On the player's turn a left click on an enemy in the shooting cursor runs, in the key handler
 * 0x50EEF0 (at 0x50F0B0, only when the acting troop shoots - troop +0x48 - and may shoot now -
 * controller +0x1C8, set at the turn's start by 0x508120: false with an enemy next to it):
 *   aimer->0x503D20(troop, unit)                    aimer = [controller + 0xD8]
 *   controller->0x50E2D0(troop, unit, 1, 0)
 *   controller->0x508BA0(troop, unit's troop, 1, std::string "", 0)
 *   aimer->0x504D70(troop, unit)                    the arrows fly
 *   ([controller + 0x70])->vtable[0xE8]([controller + 0x1E4])
 *   controller +0xB0 (the hovered unit) = 0, state = 4
 * (the enemy's "shoot" answer runs the same calls). Engine.CommitShot queues the target; the
 * hook before the controller update's state switch (the one the enemy-turn menu uses) runs these
 * calls on the controller's next update - the same place in the frame as the click - and the
 * switch then goes on in state 4 as after a click. Range is the caller's business. */
typedef void (__attribute__((thiscall)) *two_fn)(void *self, DWORD a, DWORD b);
typedef void (__attribute__((thiscall)) *four_fn)(void *self, DWORD a, DWORD b, DWORD c, DWORD d);
typedef void (__attribute__((thiscall)) *note_fn)(void *self, DWORD troop, DWORD target, DWORD one,
                                                    MsString text, DWORD zero);
typedef void (__attribute__((thiscall)) *vcall1_fn)(void *self, DWORD a);
#define CTL_TROOP     0x064
#define CTL_CURSOR    0x070
#define CTL_HOVER     0x0B0
#define CTL_AIMER     0x0D8
#define CTL_MAYSHOOT  0x1C8
#define CTL_CURSOR_A  0x1E4
#define TROOP_SHOOTS  0x048

static DWORD shot_troop = 0, shot_unit = 0, shot_unit2 = 0;   /* unit2: a second volley (engine 31, test) */
static int shots_done = 0, shots_dropped = 0, shots_second = 0, shot_ok = -1;
static int twin_wait = 0, twin_frames = 0;
static DWORD twin_troop = 0, twin_serial = 0, twin_first = 0;

static int shot_code_ok(void)
{
    static const short head[] = { 0x8B, 0x96, 0xB0, 0x00, 0x00, 0x00, 0x8B, 0x8E, 0xD8, 0x00, 0x00, 0x00,
                                  0x52, 0x50, 0xE8 };                                   /* 0x50F0B0 */
    static const short cur[] = { 0x8B, 0x4E, 0x70, 0x8B, 0x01, 0x8B, 0x96, 0xE4, 0x01, 0x00, 0x00,
                                 0x8B, 0x80, 0xE8, 0x00, 0x00, 0x00, 0x52, 0xFF, 0xD0 }; /* 0x50F11D */
    static const short done[] = { 0x89, 0x9E, 0xB0, 0x00, 0x00, 0x00, 0xC7, 0x86, 0x98, 0x00, 0x00, 0x00,
                                  0x04, 0x00, 0x00, 0x00 };                             /* 0x50F7D6 */
    static const short gate[] = { 0x80, 0x78, 0x48, 0x00, 0x0F, 0x84, ANY, ANY, ANY, ANY,
                                  0x80, 0xBE, 0xC8, 0x01, 0x00, 0x00, 0x00 };           /* 0x50F074 */
    DWORD a = S.shot_code;

    if (shot_ok >= 0)
        return shot_ok;
    shot_ok = a != 0 && S.ctl_state == 0x098 &&
              match(a, head, 15) && calls(a + 0x0E, S.shot_aim) &&
              calls(a + 0x23, S.shot_face) && refers(a + 0x32, 1, S.shot_text) &&
              calls(a + 0x52, S.shot_note) && calls(a + 0x68, S.shot_fire) &&
              match(a + 0x6D, cur, 20) && match(S.shot_done, done, 16) &&
              match(a - 0x3C, gate, 17) &&
              readable((void *)S.shot_text, 1) && *(const char *)S.shot_text == 0;
    return shot_ok;
}

/* the acting troop may shoot target u right now (player's turn, not engaged, enemy, alive) */
static int shot_allowed(DWORD c, DWORD troop, DWORD u)
{
    int us;

    if (*(DWORD *)(c + S.ctl_state) != 0 || troop == 0 || *(DWORD *)(c + CTL_TROOP) != troop ||
        !readable((void *)troop, T_SIDE + 4) || *(unsigned char *)(troop + TROOP_SHOOTS) == 0 ||
        *(unsigned char *)(c + CTL_MAYSHOOT) == 0 || *(int *)(troop + T_SIDE) != 0)
        return 0;
    us = side_of(u);
    return us == 1 && *(int *)(u + U_HEALTH) > 0 && *(DWORD *)(u + U_TROOP) != troop;
}

__attribute__((used)) void shot_check(DWORD c)
{
    DWORD troop = shot_troop, u = shot_unit, aimer, cursor;
    MsString text;

    if (twin_wait) {
        twin_frames++;
        if (!readable((void *)c, S.ctl_size) || *(DWORD *)(c + CTL_TROOP) != twin_troop || twin_frames > 900) {
            twin_wait = 0;                    /* the turn moved on (or 900 updates): no second volley */
            engine_shot_pending = 0;
            shot_unit2 = 0;
            shots_dropped++;
            return;
        }
        /* the first volley has landed: its target's pending damage is applied (the hit is recorded
           at the release, the damage waits for the arrows) - or it is dead */
        if (twin_frames > 5 && (!valid_unit(twin_first) || *(int *)(twin_first + U_HEALTH) <= 0 ||
                                *(int *)(twin_first + 0x3DC) == 0)) {
            aimer = *(DWORD *)(c + CTL_AIMER);
            twin_wait = 0;
            engine_shot_pending = 0;
            if (readable((void *)aimer, 4) && side_of(shot_unit2) == 1 && *(int *)(shot_unit2 + U_HEALTH) > 0) {
                ((two_fn)S.shot_aim)((void *)aimer, twin_troop, shot_unit2);
                ((two_fn)S.shot_fire)((void *)aimer, twin_troop, shot_unit2);
                shots_second++;
            }
            shot_unit2 = 0;
        }
        return;
    }
    engine_shot_pending = 0;
    shot_troop = shot_unit = 0;
    if (!readable((void *)c, S.ctl_size) || !shot_allowed(c, troop, u)) {
        shots_dropped++;
        return;
    }
    aimer = *(DWORD *)(c + CTL_AIMER);
    cursor = *(DWORD *)(c + CTL_CURSOR);
    if (!readable((void *)aimer, 4) || !readable((void *)cursor, 4) ||
        !readable((void *)(*(DWORD *)cursor + 0xE8), 4) || !is_code(*(DWORD *)(*(DWORD *)cursor + 0xE8))) {
        shots_dropped++;
        return;
    }
    memset(&text, 0, sizeof text);                 /* empty: no text, capacity 15 (nothing to free) */
    text.res = 15;
    *(DWORD *)(c + CTL_HOVER) = u;
    ((two_fn)S.shot_aim)((void *)aimer, troop, u);
    ((four_fn)S.shot_face)((void *)c, troop, u, 1, 0);
    ((note_fn)S.shot_note)((void *)c, troop, *(DWORD *)(u + U_TROOP), 1, text, 0);
    ((two_fn)S.shot_fire)((void *)aimer, troop, u);
    /* a second volley at unit2: fired the moment the first one strikes (a second fire call at once
       replaces the first - measured: the first target took nothing) */
    if (shot_unit2 != 0) {
        twin_troop = troop;
        twin_first = u;
        twin_serial = blow_serial;
        twin_frames = 0;
        twin_wait = 1;
        engine_shot_pending = 1;              /* keeps shot_check running every controller update */
    }
    ((vcall1_fn)(*(DWORD *)(*(DWORD *)cursor + 0xE8)))((void *)cursor, *(DWORD *)(c + CTL_CURSOR_A));
    *(DWORD *)(c + CTL_HOVER) = 0;
    *(DWORD *)(c + S.ctl_state) = 4;
    shots_done++;
}

/* Engine.CommitShot(scene, unit) -> true when queued: the acting troop (the player's, a shooting troop
   that may shoot now) shoots enemy unit `unit` on the controller's next update, as if it had been
   clicked. Nothing when the code is not this game's or the shot is not allowed right now.
   Engine.CommitShot(scene) -> shots made, shots dropped (for tests). */
static int e_commit_shot(lua_State *L)
{
    DWORD c = battle_ctrl(L, 1), u, troop;

    if (lua_gettop(L) < 2) {
        lua_pushnumber(L, (lua_Number)shots_done);
        lua_pushnumber(L, (lua_Number)shots_dropped);
        lua_pushnumber(L, (lua_Number)shots_second);
        return 3;
    }
    u = arg_handle(L, 2);
    if (c == 0 || !shot_code_ok() || !patch_turn_menu())
        return 0;
    troop = *(DWORD *)(c + CTL_TROOP);
    if (!shot_allowed(c, troop, u))
        return 0;
    shot_troop = troop;
    shot_unit = u;
    shot_unit2 = lua_gettop(L) >= 3 ? arg_handle(L, 3) : 0;
    if (shot_unit2 != 0 && !patch_shield())   /* the blow counter tells when the first volley strikes */
        shot_unit2 = 0;
    engine_shot_pending = 1;
    lua_pushboolean(L, 1);
    return 1;
}

/* ---------------------------------------------------------------- fast forward while a key is held (engine 24)
 * All game time comes from one timer: its tick (0x4E4220, thiscall on [app + 0x7C] + 8: QueryPerformanceCounter ->
 * this frame's milliseconds at +0x14, a frame over 300 ms counts as 33.3, the time also returned in st0) is
 * called once per frame by the frame function (0x44A9C0, at 0x44A9D7), which hands that time to every update.
 * Game objects are fixed-step objects (Tick 0x424D90: time collects at +0x28, one Step per +0x24 = 33.3 ms),
 * so a bigger frame time runs MORE steps of the same size: units, animations, projectiles and the camera all
 * go faster together and nothing skips. The tick's first 7 bytes (sub esp, 8; push esi; push edi; mov esi,
 * ecx) become a jump to tick_thunk, which runs them from a trampoline and then, while fast forward is on, the
 * key is held and the game window is in front, multiplies the stored time (at most ff_max ms per frame).
 * The entry, not the frame function's call, is hooked: AttT-Fix replaces the whole frame function, and its
 * own one still asks this timer. Lua switches it on for battles (ModAPI.Battle.FastForward).
 * Measured: an enemy troop's action (controller state 6) 2,469 ms -> 829 ms at x3. Sound is not sped up. */
int engine_ff_on = 0;
static float ff_factor = 3.0f, ff_max = 150.0f;
static int ff_vk = VK_SHIFT;
static long ff_frames = 0;                 /* frames sped up (for tests) */
static long ff_ticks = 0;                  /* timer ticks seen (for tests) */
DWORD g_tick_tramp = 0;

__attribute__((used)) void ff_scale(DWORD timer)
{
    float *d = (float *)(timer + 0x14);
    HWND h;
    DWORD pid = 0;

    ff_ticks++;
    if (!engine_ff_on || ff_factor <= 1.0f || (ff_vk != 0 && !(GetAsyncKeyState(ff_vk) & 0x8000)))
        return;
    h = GetForegroundWindow();
    if (!h)
        return;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !readable(d, 4))
        return;
    if (*d > 0.0f && *d < ff_max) {
        float v = *d * ff_factor;
        *d = v > ff_max ? ff_max : v;
        ff_frames++;
    }
}

void tick_thunk(void);
__asm__(
    ".text\n"
    ".globl _tick_thunk\n"
    "_tick_thunk:\n"
    "    pushl %ecx\n"
    "    call *_g_tick_tramp\n"            /* the tick itself: thiscall, no arguments, result in st0 */
    "    popl %ecx\n"
    "    fstp %st(0)\n"
    "    pushl %ecx\n"
    "    pushl %ecx\n"
    "    call _ff_scale\n"
    "    addl $4, %esp\n"
    "    popl %ecx\n"
    "    flds 0x14(%ecx)\n"                /* the (scaled) frame time, as the tick returns it */
    "    ret\n");

static int ff_patched = 0;

static int patch_fast_forward(void)
{
    /* the tick: sub esp, 8; push esi; push edi; mov esi, ecx; lea edi, [esi + 0x18]; push edi; call [QPC] */
    static const short tick[] = { 0x83, 0xEC, 0x08, 0x56, 0x57, 0x8B, 0xF1, 0x8D, 0x7E, 0x18, 0x57, 0xFF, 0x15 };
    unsigned char *tramp;
    HMODULE self;

    if (ff_patched)
        return 1;
    if (S.timer_tick == 0 || !match(S.timer_tick, tick, 13))
        return 0;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCSTR)&patch_fast_forward, &self))
        return 0;
    tramp = (unsigned char *)VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp)
        return 0;
    memcpy(tramp, (void *)S.timer_tick, 7);                       /* the 7 bytes the jump replaces */
    tramp[7] = 0xE9;
    *(LONG *)(tramp + 8) = (LONG)((S.timer_tick + 7) - ((DWORD)tramp + 12));
    FlushInstructionCache(GetCurrentProcess(), tramp, 16);
    g_tick_tramp = (DWORD)tramp;
    if (!write_jump((unsigned char *)S.timer_tick, (void *)&tick_thunk, 7))
        return 0;
    ff_patched = 1;
    return 1;
}

/* Engine.FastForward(factor[, vk[, max ms]]) -> true, frames sped up so far, timer ticks seen. factor <= 1 switches it off
   (the patch stays). vk 0 = always on while the game window is in front (no key held - test runs).
   Nothing when the code is not this game's. */
static int e_fast_forward(lua_State *L)
{
    lua_Number f = 1;

    if (lua_gettop(L) >= 1 && lua_type(L, 1) == LUA_TNUMBER)
        f = lua_tonumber(L, 1);
    if (f <= 1) {
        engine_ff_on = 0;
        lua_pushboolean(L, 1);
        lua_pushnumber(L, (lua_Number)ff_frames);
        lua_pushnumber(L, (lua_Number)ff_ticks);
        return 3;
    }
    if (!patch_fast_forward())
        return 0;
    if (f > 8)
        f = 8;
    ff_factor = (float)f;
    if (lua_gettop(L) >= 2 && lua_type(L, 2) == LUA_TNUMBER) {
        int vk = (int)lua_tonumber(L, 2);
        if (vk >= 0 && vk < 256)
            ff_vk = vk;                    /* 0 = no key needed (test runs: the AI test bench) */
    }
    if (lua_gettop(L) >= 3 && lua_type(L, 3) == LUA_TNUMBER) {
        lua_Number m = lua_tonumber(L, 3);
        if (m >= 34 && m <= 300)
            ff_max = (float)m;
    }
    engine_ff_on = 1;
    lua_pushboolean(L, 1);
    lua_pushnumber(L, (lua_Number)ff_frames);
    lua_pushnumber(L, (lua_Number)ff_ticks);
    return 3;
}

/* ---------------------------------------------------------------- shorter videos (engine 26)
 * The game plays a video (Lua _PlayMovie, e.g. the portal travel's Cont1TownPortalTravel.bik) in a loop of its
 * own (0x4F7640): it opens the file with binkw32's BinkOpen (0x430F43 from the paks, 0x431020 from disk), counts
 * the frames it shows and stops when the count reaches the video's frame total, read from the Bink handle every
 * frame (0x430E00: [bink + 8]); Esc stops it too, but only after 20 frames. The import slot of BinkOpen now
 * points at bink_open_hook: while a cut is armed (Engine.CutNextMovie(ms), one video only) it lowers the
 * opened video's frame total to ms worth of its own frame rate ([bink + 0x14] / [bink + 0x18] frames a second),
 * so the game's loop ends there by itself. Nothing else is changed. The slot is replaced only when it holds
 * binkw32's own BinkOpen. The sequel plays .ogm videos (no Bink): off there. */
typedef void *(__stdcall *BinkOpenFn)(void *src, DWORD flags);
static BinkOpenFn bink_open_real = NULL;
static volatile LONG movie_cut_ms = 0;        /* armed: the next opened video lasts this long */
static long movies_cut = 0;                   /* (for tests) */
static long movie_frames_before = 0, movie_frames_after = 0;

static void *__stdcall bink_open_hook(void *src, DWORD flags)
{
    DWORD *b = (DWORD *)bink_open_real(src, flags);
    LONG ms = InterlockedExchange(&movie_cut_ms, 0);
    if (b && ms > 0 && readable(b, 0x1C)) {
        DWORD frames = b[2], rate = b[5], div = b[6];
        if (frames > 0 && frames < 1000000 && rate > 0 && div > 0) {
            unsigned long long want = ((unsigned long long)ms * rate + (unsigned long long)div * 1000 - 1)
                                      / ((unsigned long long)div * 1000);
            if (want < 1)
                want = 1;
            if (want < frames) {
                movie_frames_before = (long)frames;
                movie_frames_after = (long)want;
                b[2] = (DWORD)want;
                movies_cut++;
            }
        }
    }
    return b;
}

static int bink_patched = 0;

static int patch_bink_open(void)
{
    HMODULE bink, self;
    FARPROC real;
    DWORD *slot, old;

    if (bink_patched)
        return 1;
    if (S.bink_open_slot == 0)
        return 0;
    bink = GetModuleHandleA("binkw32.dll");
    real = bink ? GetProcAddress(bink, "_BinkOpen@8") : NULL;
    slot = (DWORD *)S.bink_open_slot;
    if (!real || !readable(slot, 4) || *slot != (DWORD)real)
        return 0;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCSTR)&patch_bink_open, &self))
        return 0;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old))
        return 0;
    bink_open_real = (BinkOpenFn)real;
    *slot = (DWORD)&bink_open_hook;
    VirtualProtect(slot, 4, old, &old);
    bink_patched = 1;
    return 1;
}

/* Engine.CutNextMovie(ms) -> true, videos cut so far, frames before, frames after (of the last cut) | nil
   ms > 0: the next video the game opens lasts at most ms (one video, then it disarms); 0: disarm. */
static int e_cut_next_movie(lua_State *L)
{
    lua_Number ms = 0;

    if (lua_gettop(L) >= 1 && lua_type(L, 1) == LUA_TNUMBER)
        ms = lua_tonumber(L, 1);
    if (!patch_bink_open())
        return 0;
    if (ms < 0)
        ms = 0;
    if (ms > 3600000)
        ms = 3600000;
    InterlockedExchange(&movie_cut_ms, (LONG)ms);
    lua_pushboolean(L, 1);
    lua_pushnumber(L, (lua_Number)movies_cut);
    lua_pushnumber(L, (lua_Number)movie_frames_before);
    lua_pushnumber(L, (lua_Number)movie_frames_after);
    return 4;
}

/* ---------------------------------------------------------------- enemy turn answers (engine 19)
 * The enemy turn (0x510690, controller in esi) asks Lua TacticAI.EnemyTurn and understands only
 * t = "magic" | "attack" | "shoot"; for any other word it jumps to 0x510C5B and does NOTHING (the
 * battle would stall). The jump at 0x510BAF (je, taken when t is not "shoot") now goes to
 * ai_thunk, which hands the answer to ai_answer():
 *   "wait": the player's WAIT (0x50C280: refused in round 1 and for a troop that already waited)
 *           after two visible pauses (the troop stands, then its wait is announced by Lua): the first "wait" parks the controller in state 12 (the opening
 *           camera flight: timer +0x284 in ms, turn speed +0x280 - set to 0 so the camera stays);
 *           when the timer runs out the engine asks the same troop again (0x5114B2), Lua answers
 *           "wait" again and the wait happens. A wait that is refused ends the turn instead.
 *   "move": walk to the hex set with Engine.AIMoveHex - the engine's own "walk towards" routine
 *           (0x50C2D0) with its chosen hex replaced (patch at 0x50C349); the hex must be one the
 *           troop can reach this turn (troop +0x64 flags, filled by 0x51D6D0(troop, 0, 0)).
 *   anything else: the turn ends (0x50B9A0, what w = 0 does) instead of stalling. */
#define AI_SITE      S.ai_site        /* je 0x510C5B */
#define AI_DONE      S.ai_done
#define WALK_SITE    S.walk_site        /* mov ecx, [esp+0x10]; test ecx, ecx */
#define WALK_BACK    S.walk_back        /* jne 0x50C362 */
#define FN_NEXT      S.fn_next        /* controller: next troop */
#define FN_WAIT      S.fn_wait        /* controller: WAIT */
#define FN_WALK      S.fn_walk        /* controller: walk towards troop N (ret 4) */
#define FN_AREA      S.fn_area        /* troop: move area (a, b) (ret 8) */
#define C_TROOP      0x064           /* controller: acting troop */
#define C_STATE      S.ctl_state
#define C_ROUND1     S.ctl_round1     /* 1 in the first round */
#define C_QUEUE_CUR  S.ctl_queue      /* current queue entry {troop, waited} */
#define C_FLY_SPEED  S.ctl_fly_speed
#define C_FLY_TIME   S.ctl_fly_time
#define T_SIDE       0x094
#define T_AREA       0x064           /* byte per hex: reachable this turn */
#define T_AREA_N     0x068
#define T_UNITS      0x058
#define T_UNIT_N     0x05C

typedef void (__attribute__((thiscall)) *ctl0_fn)(void *self);
typedef void (__attribute__((thiscall)) *ctl1_fn)(void *self, int a);
typedef void (__attribute__((thiscall)) *area_fn)(void *self, int a, int b);

int ai_move_hex = -1;                /* read by walk_thunk */
static DWORD ai_wait_troop = 0;      /* troop whose visible wait pause is running */
static int ai_wait_stage = 0;        /* 1 = standing (ai_wait_ms), 2 = announced (ai_announce_ms) */
static int ai_wait_ms = 3000;
static int ai_announce_ms = 1500;
static float ai_saved_speed = 0;
static int ai_patched = 0;
static int ai_state = -1;            /* -1 unchecked, 0 bad, 1 good */
static int ai_moves = 0, ai_waits = 0, ai_skips = 0;

void ai_thunk(void);
void walk_thunk(void);
void __attribute__((cdecl)) ai_answer(DWORD ctl, const unsigned char *str);
__asm__(
    ".text\n"
    ".globl _ai_thunk\n"
    "_ai_thunk:\n"
    "    leal 0x68(%esp), %eax\n"         /* the std::string t of 0x510690's frame */
    "    pushal\n"
    "    pushl %eax\n"
    "    pushl %esi\n"                    /* the controller */
    "    call _ai_answer\n"
    "    addl $8, %esp\n"
    "    popal\n"
    "    jmp *_g_ai_done\n"
    ".globl _walk_thunk\n"
    "_walk_thunk:\n"
    "    movl 0x10(%esp), %ecx\n"         /* the hex the engine chose */
    "    movl _ai_move_hex, %eax\n"
    "    cmpl $0, %eax\n"
    "    jle 1f\n"
    "    movl %eax, %ecx\n"
    "    movl $-1, _ai_move_hex\n"
    "1:  testl %ecx, %ecx\n"
    "    jmp *_g_walk_back\n");

static int ai_code_ok(void)
{
    static const short ans[] = { 0xFF, 0x15, ANY, ANY, ANY, ANY, 0x83, 0xC4, 0x08, 0x84, 0xC0,
                                 0x0F, 0x84, ANY, ANY, ANY, ANY };                  /* ai_answer_code */
    static const short shoot[] = { 0x68, ANY, ANY, ANY, ANY };                      /* ai_shoot_push */
    static const short walk[] = { 0x8B, 0x4C, 0x24, 0x10, 0x85, 0xC9, 0x75, 0x11 }; /* 0x50C349 */
    static const short walkfn[] = { 0x83, 0xEC, 0x08, 0x8B, 0x44, 0x24, 0x0C, 0x53 }; /* 0x50C2D0 */
    static const short waitfn[] = { 0x56, 0x8B, 0xF1, 0x83, 0xBE, ANY, ANY, ANY, ANY, 0x01 }; /* 0x50C280 */
    static const short areafn[] = { 0x6A, 0xFF, 0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x68, ANY, ANY, ANY, ANY }; /* fn_area */
    static const short next[] = { 0x6A, 0xFF, 0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x68, ANY, ANY, ANY, ANY }; /* fn_next */
    static const short fly[] = { 0xD9, 0x86, ANY, ANY, ANY, ANY };              /* 0x5112DA */
    static const short again[] = { 0xE8, ANY, ANY, ANY, ANY };                      /* ai_again */
    static const short areaend[] = { 0xC2, 0x08, 0x00 };                            /* 0x51D9F2 */

    if (ai_state < 0)
        ai_state = S.ai_answer_code + 11 == AI_SITE && match(S.ai_answer_code, ans, 17) &&
                   refers(S.ai_answer_code, 2, S.str_eq_import) && calls(AI_SITE, AI_DONE) &&
                   match(S.ai_shoot_push, shoot, 5) && refers(S.ai_shoot_push, 1, S.shoot_text) &&
                   readable((void *)S.shoot_text, 6) && memcmp((const void *)S.shoot_text, "shoot", 6) == 0 &&
                   match(WALK_SITE, walk, 8) && WALK_BACK == WALK_SITE + 6 &&
                   match(FN_WALK, walkfn, 8) && match(FN_WAIT, waitfn, 10) && refers(FN_WAIT, 5, C_ROUND1) &&
                   refers(FN_WAIT, 19, C_QUEUE_CUR) && match(FN_AREA, areafn, 13) &&
                   match(FN_NEXT, next, 13) && match(S.ai_fly, fly, 6) && refers(S.ai_fly, 2, C_FLY_TIME) && match(S.ai_again, again, 5) &&
                   calls(S.ai_again, S.enemy_turn_fn) && match(S.area_end, areaend, 3);
    return ai_state;
}

static int patch_ai(void)
{
    unsigned char *site = (unsigned char *)AI_SITE;
    HMODULE self;
    DWORD old;

    if (ai_patched)
        return 1;
    if (!ai_code_ok())
        return 0;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCSTR)&patch_ai, &self))
        return 0;
    if (!write_jump((unsigned char *)WALK_SITE, (void *)&walk_thunk, 6))
        return 0;
    if (!VirtualProtect(site, 6, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    *(LONG *)(site + 2) = (LONG)((unsigned char *)&ai_thunk - (site + 6));   /* je rel32 */
    VirtualProtect(site, 6, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 6);
    ai_patched = 1;
    return 1;
}

/* MSVC std::string: +4 text (or a pointer when capacity >= 16), +0x14 size, +0x18 capacity */
static int read_std_string(const unsigned char *s, char *out, int max)
{
    DWORD size, cap;
    const char *text;

    if (!readable(s, 0x1C))
        return 0;
    size = *(const DWORD *)(s + 0x14);
    cap = *(const DWORD *)(s + 0x18);
    if (size >= (DWORD)max)
        return 0;
    text = cap >= 16 ? *(const char *const *)(s + 4) : (const char *)(s + 4);
    if (!readable(text, size))
        return 0;
    memcpy(out, text, size);
    out[size] = 0;
    return 1;
}

static int can_wait(DWORD ctl)
{
    DWORD entry = *(DWORD *)(ctl + C_QUEUE_CUR);

    if (*(int *)(ctl + C_ROUND1) == 1 || entry == 0 || !readable((void *)entry, 8))
        return 0;
    return *(DWORD *)entry == *(DWORD *)(ctl + C_TROOP) && *(int *)(entry + 4) != 1;
}

static int troop_reach(DWORD troop, int hex)
{
    const unsigned char *flags = *(const unsigned char **)(troop + T_AREA);
    int n = *(int *)(troop + T_AREA_N);

    return hex > 0 && hex < n && readable(flags, (size_t)n) && flags[hex] != 0;
}

void __attribute__((cdecl)) ai_answer(DWORD ctl, const unsigned char *str)
{
    char t[16];
    DWORD troop = *(DWORD *)(ctl + C_TROOP);

    if (!read_std_string(str, t, sizeof t))
        t[0] = 0;
    if (strcmp(t, "wait") == 0 && troop != 0) {
        if (ai_wait_troop == troop && ai_wait_stage == 1 && ai_announce_ms > 0) {
            ai_wait_stage = 2;                        /* stood long enough: now it is announced */
            *(float *)(ctl + C_FLY_TIME) = (float)ai_announce_ms;
            *(int *)(ctl + C_STATE) = 12;
            return;
        }
        if (ai_wait_troop == troop) {                 /* the pause is over: wait now */
            ai_wait_troop = 0;
            ai_wait_stage = 0;
            *(float *)(ctl + C_FLY_SPEED) = ai_saved_speed;
            if (can_wait(ctl)) {
                ai_waits++;
                ((ctl0_fn)FN_WAIT)((void *)ctl);
                return;
            }
        } else if (can_wait(ctl)) {
            if (ai_wait_ms <= 0) {
                ai_waits++;
                ((ctl0_fn)FN_WAIT)((void *)ctl);
                return;
            }
            ai_wait_troop = troop;                    /* the visible pause first */
            ai_wait_stage = 1;
            ai_saved_speed = *(float *)(ctl + C_FLY_SPEED);
            *(float *)(ctl + C_FLY_SPEED) = 0;
            *(float *)(ctl + C_FLY_TIME) = (float)ai_wait_ms;
            *(int *)(ctl + C_STATE) = 12;
            return;
        }
    } else if (strcmp(t, "move") == 0 && troop != 0) {
        int hex = ai_move_hex;
        ((area_fn)FN_AREA)((void *)troop, 0, 0);    /* as vanilla does before it attacks */
        if (troop_reach(troop, hex)) {
            ai_moves++;
            ((ctl1_fn)FN_WALK)((void *)ctl, 0);       /* walk_thunk swaps in ai_move_hex */
            ai_move_hex = -1;
            return;
        }
    }
    ai_move_hex = -1;
    ai_skips++;
    ((ctl0_fn)FN_NEXT)((void *)ctl);                  /* never leave the battle stalled */
}

/* Engine.AIAnswers() -> true when the "wait" / "move" answers are installed (installs them). */
static int e_ai_answers(lua_State *L)
{
    if (!grid_code_ok() || !patch_ai())
        return 0;
    lua_pushboolean(L, 1);
    return 1;
}

/* Engine.AIWaitDelay(ms[, announceMs]) - an enemy WAIT: the troop stands ms (0 = no pause), then
   the wait is announced (Lua shows it when asked again) and held announceMs before the next troop. */
static int e_ai_wait_delay(lua_State *L)
{
    lua_Number ms, an = ai_announce_ms;

    if (!arg_number(L, 1, &ms) || ms < 0 || ms > 20000)
        return 0;
    if (lua_gettop(L) >= 2 && (!arg_number(L, 2, &an) || an < 0 || an > 20000))
        return 0;
    ai_wait_ms = (int)ms;
    ai_announce_ms = (int)an;
    lua_pushboolean(L, 1);
    return 1;
}

/* Engine.AIMoveHex(hex) - the hex the next "move" answer walks to. */
static int e_ai_move_hex(lua_State *L)
{
    lua_Number h;

    if (!arg_number(L, 1, &h))
        return 0;
    ai_move_hex = (int)h;
    lua_pushboolean(L, 1);
    return 1;
}

/* Engine.AIWaitPending(scene) -> 0 = no pause, 1 = the acting troop has stood (announce its wait
   now), 2 = announced; Lua must answer "wait" again for 1 and 2. */
static int e_ai_wait_pending(lua_State *L)
{
    DWORD c = battle_ctrl(L, 1);

    lua_pushnumber(L, (c != 0 && ai_wait_troop != 0 && ai_wait_troop == *(DWORD *)(c + C_TROOP)) ? ai_wait_stage : 0);
    return 1;
}

/* Engine.AICanWait(scene) -> true when the acting troop may wait (not round 1, not waited yet) */
static int e_ai_can_wait(lua_State *L)
{
    DWORD c = battle_ctrl(L, 1);

    lua_pushboolean(L, c != 0 && ai_code_ok() && can_wait(c));
    return 1;
}

/* Engine.AIReset() - forget a pause (a new battle); Engine.AIStats() -> moves, waits, skips */
static int e_ai_reset(lua_State *L)
{
    ai_wait_troop = 0;
    ai_wait_stage = 0;
    ai_move_hex = -1;
    lua_pushboolean(L, 1);
    return 1;
}

static int e_ai_stats(lua_State *L)
{
    lua_pushnumber(L, ai_moves);
    lua_pushnumber(L, ai_waits);
    lua_pushnumber(L, ai_skips);
    return 3;
}

/* Engine.ReachHexes(scene) -> { hex, ... } the acting troop can walk to this turn (its move area,
   rebuilt the way vanilla does before an attack). */
static int e_reach_hexes(lua_State *L)
{
    DWORD c = battle_ctrl(L, 1), troop;
    const unsigned char *flags;
    const float *t;
    int n, i, k = 0, total = grid_count(&t);

    if (c == 0 || !ai_code_ok() || total == 0)
        return 0;
    troop = *(DWORD *)(c + C_TROOP);
    if (troop == 0 || !readable((void *)troop, 0xA0))
        return 0;
    ((area_fn)FN_AREA)((void *)troop, 0, 0);
    flags = *(const unsigned char **)(troop + T_AREA);
    n = *(int *)(troop + T_AREA_N);
    if (n > total)
        n = total;
    if (n <= 0 || !readable(flags, (size_t)n))
        return 0;
    lua_createtable(L, 64, 0);
    for (i = 0; i < n; i++)
        if (flags[i]) {
            lua_pushnumber(L, (lua_Number)i);
            lua_rawseti(L, -2, ++k);
        }
    return 1;
}

/* Engine.ActingUnits(scene) -> { u, ... } the acting troop's units in the engine's own order (troop
   +0x58 array, +0x5C count): the first one leads - a troop's move area is built around it */
static int e_acting_units(lua_State *L)
{
    DWORD c = battle_ctrl(L, 1), troop, *arr;
    int n, i, k = 0;

    if (c == 0 || !ai_code_ok())
        return 0;
    troop = *(DWORD *)(c + C_TROOP);
    if (troop == 0 || !readable((void *)troop, 0xA0))
        return 0;
    arr = *(DWORD **)(troop + T_UNITS);
    n = *(int *)(troop + T_UNIT_N);
    if (n <= 0 || n > 100 || !readable(arr, (size_t)n * 4))
        return 0;
    lua_createtable(L, n, 0);
    for (i = 0; i < n; i++)
        if (valid_unit(arr[i])) {
            push_handle(L, arr[i]);
            lua_rawseti(L, -2, ++k);
        }
    return 1;
}

/* Engine.UnitHex(u) -> the hex a unit stands on */
static int e_unit_hex(lua_State *L)
{
    DWORD u = arg_handle(L, 1);

    if (!valid_unit(u))
        return 0;
    lua_pushnumber(L, (lua_Number)*(int *)(u + U_HEX));
    return 1;
}

/* the six neighbours of every hex, from the centres (columns 7.25 apart, rows 8.4, odd columns
   shifted half a row): 1 .. 6 entries, -1 = none. Rebuilt when the grid changes. */
static short hex_adj[AREA_TILES][6];
static const float *hex_adj_for = NULL;
static int hex_adj_n = 0;

static void build_adjacency(const float *t, int n)
{
    int s = *(int *)GRID_STRIDE, i, k, dc, dr;

    for (i = 0; i < n; i++) {
        int col = i % s, row = i / s;
        k = 0;
        for (dc = -1; dc <= 1; dc++)
            for (dr = -1; dr <= 1; dr++) {
                int c2 = col + dc, r2 = row + dr, j;
                float dx, dz;
                if ((dc == 0 && dr == 0) || c2 < 0 || c2 >= s || r2 < 0 || r2 * s >= n)
                    continue;
                j = r2 * s + c2;
                dx = t[j * 4] - t[i * 4];
                dz = t[j * 4 + 1] - t[i * 4 + 1];
                if (dx * dx + dz * dz < 100.0f && k < 6)
                    hex_adj[i][k++] = (short)j;
            }
        for (; k < 6; k++)
            hex_adj[i][k] = -1;
    }
    hex_adj_for = t;
    hex_adj_n = n;
}

/* Engine.HexFlood(max, through, h1, h2, ...) -> { [hex] = steps } for every hex within max steps
   of the start hexes, walking only over free hexes (through = 1: also over occupied ones).
   Start hexes count 0. Cheap: one breadth-first pass over the grid. */
static int e_hex_flood(lua_State *L)
{
    static short dist[AREA_TILES];
    static short queue[AREA_TILES];
    const float *t;
    const unsigned char *g;
    int n = grid_count(&t), top = lua_gettop(L), head = 0, tail = 0, i, k;
    lua_Number mx, through;

    if (n == 0 || !arg_number(L, 1, &mx) || !arg_number(L, 2, &through) || mx < 0)
        return 0;
    if (hex_adj_for != t || hex_adj_n != n)
        build_adjacency(t, n);
    g = (const unsigned char *)t;
    for (i = 0; i < n; i++)
        dist[i] = -1;
    for (k = 3; k <= top; k++) {
        lua_Number h;
        if (arg_number(L, k, &h) && h >= 0 && (int)h < n && dist[(int)h] < 0) {
            dist[(int)h] = 0;
            queue[tail++] = (short)h;
        }
    }
    while (head < tail) {
        int h = queue[head++];
        if (dist[h] >= (int)mx)
            continue;
        for (k = 0; k < 6; k++) {
            int j = hex_adj[h][k];
            if (j < 0 || dist[j] >= 0)
                continue;
            if (through == 0 && g[j * 16 + 9] != 1)   /* +0x9 = 1: free */
                continue;
            dist[j] = (short)(dist[h] + 1);
            queue[tail++] = (short)j;
        }
    }
    lua_createtable(L, 0, tail);
    for (i = 0; i < tail; i++) {
        lua_pushnumber(L, (lua_Number)dist[queue[i]]);
        lua_rawseti(L, -2, queue[i]);
    }
    return 1;
}

/* Engine.UnitTop(u) -> x, y, z, height: the unit's position (GetPos: x, y, z) and its GetHeight()
   (about 0.4 of the model's real height) - to place a marker over its head */
static int e_unit_top(lua_State *L)
{
    DWORD u = arg_handle(L, 1);
    int top = lua_gettop(L);
    lua_Number x = 0, y = 0, z = 0, h = 0;

    if (!valid_unit(u))
        return 0;
    if (call_method(L, u, "GetPos", NULL, 0) < 1) {
        lua_settop(L, top);
        return 0;
    }
    lua_getfield(L, -1, "x");
    x = lua_tonumber(L, -1);
    lua_getfield(L, -2, "y");
    y = lua_tonumber(L, -1);
    lua_getfield(L, -3, "z");
    z = lua_tonumber(L, -1);
    lua_settop(L, top);
    if (call_method(L, u, "GetHeight", NULL, 0) >= 1)
        h = lua_tonumber(L, -1);
    lua_settop(L, top);
    lua_pushnumber(L, x);
    lua_pushnumber(L, y);
    lua_pushnumber(L, z);
    lua_pushnumber(L, h);
    return 4;
}

/* Engine.StatusText(text) - the battle's status line top left ("TURN 2. Enemy's turn..."): the
   engine sets it with 0x4AF480 on the object at [0x6CA8DC] (thiscall: const std::string &, int) when
   a turn starts, so a text set during an enemy's wait pause stays until the next turn's. The string
   is made and freed with the C++ library's own std::string (the exe's imports at 0x607324 /
   0x607330, as the engine's code at 0x511440 / 0x511471 does). */
#define STATUS_OBJ   S.status_obj
#define STATUS_SET   S.status_set
#define STR_CTOR     S.str_ctor
#define STR_DTOR     S.str_dtor
typedef void (__attribute__((thiscall)) *str_ctor_fn)(void *self, const char *text);
typedef void (__attribute__((thiscall)) *str_dtor_fn)(void *self);
typedef void (__attribute__((thiscall)) *status_fn)(void *self, void *str, int flag);

static int e_status_text(lua_State *L)
{
    static const short call[] = { 0x8B, 0x0D, ANY, ANY, ANY, ANY, 0xC6, 0x84, 0x24, 0xE0, 0x03, 0x00, 0x00,
                                  0x07, 0xE8, ANY, ANY, ANY, ANY };                   /* status_call */
    static const short ctor[] = { 0xFF, 0x15, ANY, ANY, ANY, ANY };                 /* status_ctor_call */
    static const short dtor[] = { 0xFF, 0x15, ANY, ANY, ANY, ANY };                 /* status_dtor_call */
    static const short fn[] = { 0x56, 0x8B, 0xF1, 0x8B, 0x8E, 0x40, 0x02, 0x00, 0x00 }; /* 0x4AF480 */
    DWORD obj;
    void *c, *d;
    const char *text;
    size_t len;
    union { unsigned char bytes[32]; double align; } str;

    if (lua_gettop(L) < 1 || (text = lua_tolstring(L, 1, &len)) == NULL || len > 200)
        return 0;
    if (!match(S.status_call, call, 19) || !refers(S.status_call, 2, STATUS_OBJ) ||
        !calls(S.status_call + 14, STATUS_SET) ||
        !match(S.status_ctor_call, ctor, 6) || !refers(S.status_ctor_call, 2, STR_CTOR) ||
        !match(S.status_dtor_call, dtor, 6) || !refers(S.status_dtor_call, 2, STR_DTOR) ||
        !match(STATUS_SET, fn, 9) || !readable((void *)STATUS_OBJ, 4))
        return 0;
    obj = *(DWORD *)STATUS_OBJ;
    c = *(void **)STR_CTOR;
    d = *(void **)STR_DTOR;
    if (obj == 0 || !readable((void *)obj, 0x244) || c == NULL || d == NULL)
        return 0;
    memset(&str, 0, sizeof str);
    ((str_ctor_fn)c)((void *)str.bytes, text);
    ((status_fn)STATUS_SET)((void *)obj, (void *)str.bytes, 0);
    ((str_dtor_fn)d)((void *)str.bytes);
    lua_pushboolean(L, 1);
    return 1;
}

/* Engine.HexFree(i) -> true when no unit and no obstacle holds hex i */
static int e_hex_free(lua_State *L)
{
    const float *t;
    int n = grid_count(&t);
    lua_Number i;

    if (n == 0 || !arg_number(L, 1, &i) || i < 0 || (int)i >= n)
        return 0;
    lua_pushboolean(L, ((const unsigned char *)t)[(int)i * 16 + 9] == 1);
    return 1;
}

/* Engine.Debug.PlaceUnit(u, hex) - TEST ONLY: puts a unit on a FREE hex with the engine's own
   placement (0x511B30, as SwapUnits). For setting up test battles. */
static int d_place_unit(lua_State *L)
{
    static const short place[] = { 0xA1, ANY, ANY, ANY, ANY, 0x56, 0x8B, 0xB1, 0xBC, 0x02, 0x00, 0x00,
                                   0xC1, 0xE6, 0x04, 0x33, 0xD2, 0x39, 0x4C, 0x06, 0x0C };
    DWORD u = arg_handle(L, 1);
    const float *t;
    int n = grid_count(&t);
    lua_Number h;

    if (n == 0 || !valid_unit(u) || !arg_number(L, 2, &h) || h < 0 || (int)h >= n ||
        !match(PLACE_AT_HEX, place, 21) || !refers(PLACE_AT_HEX, 1, S.grid_table) ||
        ((const unsigned char *)t)[(int)h * 16 + 9] != 1)
        return 0;
    ((place_fn)PLACE_AT_HEX)((void *)u, (int)h);
    lua_pushboolean(L, 1);
    return 1;
}

typedef struct { const char *name; lua_CFunction fn; } Reg;

static const Reg FUNCS[] = {
    { "Version", e_version },
    { "Attach", e_attach },
    { "Units", e_units },
    { "UnitsNear", e_units_near },
    { "UnitName", e_unit_name },
    { "UnitHealth", e_unit_health },
    { "UnitSide", e_unit_side },
    { "UnitPosition", e_unit_position },
    { "UnitStats", e_unit_stats },
    { "DamageUnit", e_damage_unit },
    { "HealUnit", e_heal_unit },
    { "ReduceHealth", e_reduce_health },
    { "RaiseHealth", e_raise_health },
    { "HitUnit", e_hit_unit },
    { "PreviewDamage", e_preview_damage },
    { "HealthBarShown", e_health_bar_shown },
    { "ShowHealthBar", e_show_health_bar },
    { "LosableBattle", e_losable_battle },
    { "LostBattle", e_lost_battle },
    { "LosableDone", e_losable_done },
    { "HexCount", e_hex_count },
    { "HexCenter", e_hex_center },
    { "HexesNear", e_hexes_near },
    { "BattleCursor", e_battle_cursor },
    { "ShowHexes", e_show_hexes },
    { "GroundSpellsOnUnits", e_ground_spells_on_units },
    { "GroundSpellPoint", e_ground_spell_point },
    { "SwapUnits", e_swap_units },
    { "SetShield", e_set_shield },
    { "Shield", e_shield },
    { "ClearShields", e_clear_shields },
    { "ShieldAbsorbed", e_shield_absorbed },
    { "SetDamageFactor", e_set_damage_factor },
    { "SetGuard", e_set_guard },
    { "SetSpellWard", e_set_spell_ward },
    { "LastBlow", e_last_blow },
    { "SpellClass", e_spell_class },
    { "ActionClips", e_action_clips },
    { "QueuedClip", e_queued_clip },
    { "QueueClip", e_queue_clip },
    { "EnemyFirstTies", e_enemy_first_ties },
    { "EnemyTurnMenu", e_enemy_turn_menu },
    { "FastForward", e_fast_forward },
    { "CutNextMovie", e_cut_next_movie },
    { "AIAnswers", e_ai_answers },
    { "AIWaitDelay", e_ai_wait_delay },
    { "AIMoveHex", e_ai_move_hex },
    { "AIWaitPending", e_ai_wait_pending },
    { "AICanWait", e_ai_can_wait },
    { "AIReset", e_ai_reset },
    { "AIStats", e_ai_stats },
    { "ReachHexes", e_reach_hexes },
    { "UnitHex", e_unit_hex },
    { "ActingUnits", e_acting_units },
    { "HexFlood", e_hex_flood },
    { "HexFree", e_hex_free },
    { "UnitTop", e_unit_top },
    { "StatusText", e_status_text },
    { "CommitShot", e_commit_shot },
    { "TargetRule", e_target_rule },
    { "MayShoot", e_may_shoot },
    { "HoveredUnit", e_hovered_unit },
    { "HexSteps", e_hex_steps },
    { "UnitState", e_unit_state },
    { "TwinArrow", e_twin_arrow },
    { "TwinPick", e_twin_pick },
    { "PinPreviews", e_pin_previews },
    { "MoveUnit", d_place_unit },
};

static const Reg DEBUG_FUNCS[] = {
    { "ReadU32", d_read_u32 },
    { "ReadInt", d_read_int },
    { "ReadFloat", d_read_float },
    { "ReadString", d_read_string },
    { "Handle", d_handle },
    { "FindDword", d_find_dword },
    { "PlaceUnit", d_place_unit },
};

static void register_all(lua_State *L, const Reg *r, int n)
{
    int i;

    for (i = 0; i < n; i++) {
        lua_pushcclosure(L, r[i].fn, 0);
        lua_setfield(L, -2, r[i].name);
    }
}

/* Returns the Engine table, or nothing if this exe is not recognised. */
__declspec(dllexport) int engine_open(lua_State *L)
{
    if (!bind_api())
        return 0;
    lua_createtable(L, 0, 12);
    register_all(L, FUNCS, sizeof(FUNCS) / sizeof(FUNCS[0]));
    lua_createtable(L, 0, 6);
    register_all(L, DEBUG_FUNCS, sizeof(DEBUG_FUNCS) / sizeof(DEBUG_FUNCS[0]));
    lua_setfield(L, -2, "Debug");
    return 1;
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

/* Why engine_open returned nothing (a plain C string; for the log). Safe to
   call without the Lua API: returns nothing, writes the reason to a file. */
__declspec(dllexport) int engine_why(lua_State *L)
{
    FILE *f;

    char path[MAX_PATH];

    (void)L;
    bind_api();
    beside_dll(path, "engine_status.txt");
    f = fopen(path, "w");
    if (f != NULL) {
        fprintf(f, "%s\n", api_state == 1 ? "ok" : api_error);
        fclose(f);
    }
    return 0;
}
