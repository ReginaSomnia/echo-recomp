#include "pad_pictures.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "pad_style.h"
#include "rt.h"
#include "ue4ss_mini.h"
#include "ue5_layout.h"

// The game's package holds picture sets for PS5, PS4 and Xbox-style pads, but on Switch it only loads its own and
// says the set can't change. So this loads the wanted set, adds it to the list the engine looks pictures up in,
// allows the change and switches. When the bottom button confirms, hle_nn_hid.c hands it to the game as the Switch's
// A (the right one), so the pictures of those 2 buttons trade places in the set and the hints show what to press.
//
// It all goes through the game's own reflection (CommonInput and KismetSystemLibrary), on the game thread, at the
// start of a ProcessEvent call, which is where the Lua layer runs its code too.

#define UOBJ_INDEX_OFF 0x0cull // UObjectBase::InternalIndex
#define UOBJ_ITEM_SIZE 0x18ull // FUObjectItem
#define RF_CLASS_DEFAULT_OBJECT 0x10u
#define RF_DESTROYED 0x40018000u // RF_BeginDestroyed, RF_FinishDestroyed, RF_MirroredGarbage
#define FSTRUCTPROP_STRUCT_OFF 0x70ull

#define CHECK_EVERY_NS 2000000000ull
#define RETRY_AFTER_NS 1000000000ull

enum { KIND_NONE, KIND_SUBSYSTEM, KIND_SETTINGS, KIND_KISMET, KIND_SET, KIND_COUNT };

static const char *const kKindClass[KIND_COUNT] = {
    NULL, "CommonInputSubsystem", "CommonInputPlatformSettings", "KismetSystemLibrary", "CommonInputBaseControllerData",
};

// Folder and asset of each style's set under /Game/UI/Foundation/Platform/Input. The Switch's own is always loaded.
static const char *const kSetAsset[][2] = {
    {NULL, NULL},
    {"Dev_PS5", "CommonInput_Gamepad_PS5"},
    {"Dev_PS4", "CommonInput_Gamepad_PS4"},
    {"Dev_Windows", "CommonInput_Gamepad_Windows"},
};

typedef struct {
    uint64_t subsystem, settings, kismet;
    uint64_t sets[8];
    int set_count;
} GameObjects;

volatile int g_pad_pictures_due;

// Written on the game thread, read by the input poll
static uint64_t g_not_before_ns;
static int g_watching;

// Game thread only
static PadStyle g_shown_style = PAD_STYLE_NINTENDO;
static bool g_shown_swap;
static uint64_t g_shown_name, g_subsystem;
static bool g_listed[4];
static int g_right_at[4] = {-1, -1, -1, -1};
static const char *g_problem;

static uint64_t rd64(uint64_t addr) { return *(const uint64_t *)(uintptr_t)addr; }
static int32_t rd32(uint64_t addr) { return *(const int32_t *)(uintptr_t)addr; }
static uint8_t rd8(uint64_t addr) { return *(const uint8_t *)(uintptr_t)addr; }

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static bool fail(const char *problem) {
    if (problem != g_problem) LOG("[pad] pictures: %s\n", problem);
    g_problem = problem;
    return false;
}

static uint64_t call_guest(Cpu *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2) {
    Cpu saved = *c;
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->pc = fn;
    rt_dispatch(c);
    uint64_t ret = c->x[0];
    *c = saved;
    return ret;
}

static uint64_t object_at(int32_t index) {
    uint64_t chunks = rd64(UE5_GUOBJECTARRAY + 0x10ull);
    if (!ue5_ptr_ok(chunks) || index < 0 || index >= rd32(UE5_GUOBJECTARRAY + 0x24ull)) return 0;
    uint64_t chunk = rd64(chunks + (uint64_t)((uint32_t)index >> 16) * 8ull);
    if (!ue5_ptr_ok(chunk)) return 0;
    uint64_t obj = rd64(chunk + (uint64_t)((uint32_t)index & 0xffffu) * UOBJ_ITEM_SIZE);
    if (!ue5_ptr_ok(obj) || ((uint32_t)rd32(obj + UOBJ_FLAGS_OFF) & RF_DESTROYED)) return 0;
    return obj;
}

static bool object_alive(uint64_t obj) {
    return ue5_ptr_ok(obj) && object_at(rd32(obj + UOBJ_INDEX_OFF)) == obj;
}

static int class_kind(uint64_t cls) {
    char name[128];
    for (int depth = 0; depth < 32 && ue5_ptr_ok(cls); depth++) {
        if (ue4ss_get_object_name(cls, name, sizeof(name))) {
            for (int kind = KIND_NONE + 1; kind < KIND_COUNT; kind++) {
                if (strcmp(name, kKindClass[kind]) == 0) return kind;
            }
        }
        cls = rd64(cls + USTR_SUPER_OFF);
    }
    return KIND_NONE;
}

// One pass over the game's objects for the few this needs. The kind of each class is worked out once per pass.
static void find_objects(GameObjects *out) {
    enum { CACHE = 2048 };
    static uint64_t classes[CACHE];
    static uint8_t kinds[CACHE];
    memset(classes, 0, sizeof(classes));
    memset(out, 0, sizeof(*out));
    int32_t count = rd32(UE5_GUOBJECTARRAY + 0x24ull);
    for (int32_t i = 0; i < count; i++) {
        uint64_t obj = object_at(i);
        if (!obj) continue;
        uint64_t cls = rd64(obj + UOBJ_CLASS_OFF);
        if (!ue5_ptr_ok(cls)) continue;
        uint32_t slot = (uint32_t)((cls >> 4) * 0x9e3779b1u) & (CACHE - 1u);
        if (classes[slot] != cls) {
            classes[slot] = cls;
            kinds[slot] = (uint8_t)class_kind(cls);
        }
        if (kinds[slot] == KIND_NONE) continue;
        bool is_default = (rd32(obj + UOBJ_FLAGS_OFF) & RF_CLASS_DEFAULT_OBJECT) != 0;
        if (kinds[slot] == KIND_SUBSYSTEM && !is_default && !out->subsystem) out->subsystem = obj;
        if (kinds[slot] == KIND_SETTINGS && !is_default && !out->settings) out->settings = obj;
        if (kinds[slot] == KIND_KISMET && is_default && !out->kismet) out->kismet = obj;
        if (kinds[slot] == KIND_SET && is_default && out->set_count < 8) out->sets[out->set_count++] = obj;
    }
}

static uint64_t find_member(uint64_t obj, const char *name) {
    uint64_t prop = ue4ss_find_property(rd64(obj + UOBJ_CLASS_OFF), name);
    return prop ? obj + (uint64_t)rd32(prop + FPROP_OFFSET_OFF) : 0;
}

// The set whose pictures answer to this name ("PS5", "Switch", ...), if it's loaded.
static uint64_t find_set(const GameObjects *g, const char *set_name) {
    char name[64];
    for (int i = 0; i < g->set_count; i++) {
        uint64_t member = find_member(g->sets[i], "GamepadName");
        if (member && ue4ss_get_fname_at(member, name, sizeof(name)) && strcmp(name, set_name) == 0) return g->sets[i];
    }
    return 0;
}

// Calls a function of obj through ProcessEvent, with at most 1 argument. in and out are the raw bytes of the
// argument and of the return value, and their sizes have to be the ones the function declares.
static bool call_function(Cpu *c, uint64_t obj, const char *name, const void *in, size_t in_size, void *out,
                          size_t out_cap, size_t *out_size) {
    uint64_t func = ue4ss_find_function(rd64(obj + UOBJ_CLASS_OFF), name);
    if (!func) return false;
    uint64_t parms[32] = {0};
    size_t parms_size = *(const uint16_t *)(uintptr_t)(func + UFUNC_PARMSSIZE_OFF);
    if (parms_size > sizeof(parms)) return false;

    uint64_t in_prop = 0, out_prop = 0;
    uint64_t prop = rd64(func + USTR_CHILDPROPS_OFF);
    for (int n = 0; n < 16 && ue5_ptr_ok(prop); n++) {
        uint64_t flags = rd64(prop + FPROP_FLAGS_OFF);
        if ((flags & CPF_PARM) && (flags & CPF_RETURNPARM)) out_prop = prop;
        if ((flags & CPF_PARM) && !(flags & CPF_RETURNPARM) && !in_prop) in_prop = prop;
        prop = rd64(prop + FFIELD_NEXT_OFF);
    }
    if ((in && !in_prop) || (out && !out_prop)) return false;

    size_t out_off = 0, size = 0;
    if (in) {
        size_t off = (size_t)rd32(in_prop + FPROP_OFFSET_OFF);
        if ((size_t)rd32(in_prop + FPROP_ELEMSIZE_OFF) != in_size || off + in_size > parms_size) return false;
        memcpy((uint8_t *)parms + off, in, in_size);
    }
    if (out) {
        out_off = (size_t)rd32(out_prop + FPROP_OFFSET_OFF);
        size = (size_t)rd32(out_prop + FPROP_ELEMSIZE_OFF);
        if (size > out_cap || out_off + size > parms_size) return false;
    }
    call_guest(c, UE5_PROCESSEVENT, obj, func, (uint64_t)(uintptr_t)parms);
    if (out) {
        memcpy(out, (const uint8_t *)parms + out_off, size);
        *out_size = size;
    }
    return true;
}

static bool array_append(Cpu *c, uint64_t array, const void *element, size_t size) {
    uint64_t data = rd64(array);
    int32_t num = rd32(array + 8ull), max = rd32(array + 12ull);
    if (num < 0 || num > 64 || (num > 0 && !ue5_data_ptr_ok(data))) return false;
    if (num >= max) {
        int32_t new_max = num + 4;
        uint64_t grown = call_guest(c, UE5_FMEMORY_MALLOC, (uint64_t)new_max * size, 16ull, 0);
        if (!ue5_data_ptr_ok(grown)) return false;
        memset((void *)(uintptr_t)grown, 0, (size_t)new_max * size);
        if (num > 0) memcpy((void *)(uintptr_t)grown, (const void *)(uintptr_t)data, (size_t)num * size);
        *(uint64_t *)(uintptr_t)array = grown;
        *(int32_t *)(uintptr_t)(array + 12ull) = new_max;
        if (ue5_data_ptr_ok(data)) call_guest(c, UE5_FMEMORY_FREE, data, 0, 0);
        data = grown;
    }
    memcpy((void *)(uintptr_t)(data + (uint64_t)num * size), element, size);
    *(int32_t *)(uintptr_t)(array + 8ull) = num + 1;
    return true;
}

// Loads the set's class and adds it to the settings' list. The engine fills its own list of classes again the next
// time it looks a picture up, because the 2 lists then differ in length.
static bool load_set(Cpu *c, const GameObjects *g, PadStyle style) {
    char path[192];
    uint16_t wide[192];
    int len = snprintf(path, sizeof(path), "/Game/UI/Foundation/Platform/Input/%s/%s.%s_C", kSetAsset[style][0],
                       kSetAsset[style][1], kSetAsset[style][1]);
    if (len <= 0 || len >= (int)sizeof(path)) return false;
    for (int i = 0; i <= len; i++) wide[i] = (uint8_t)path[i];
    struct {
        uint64_t data;
        int32_t num, max;
    } path_string = {(uint64_t)(uintptr_t)wide, len + 1, len + 1};

    uint8_t soft_path[64], soft_ref[64];
    size_t path_size = 0, ref_size = 0, class_size = 0;
    uint64_t loaded = 0;
    if (!call_function(c, g->kismet, "MakeSoftClassPath", &path_string, sizeof(path_string), soft_path,
                       sizeof(soft_path), &path_size) ||
        !call_function(c, g->kismet, "Conv_SoftClassPathToSoftClassRef", soft_path, path_size, soft_ref,
                       sizeof(soft_ref), &ref_size) ||
        !call_function(c, g->kismet, "LoadClassAsset_Blocking", soft_ref, ref_size, &loaded, sizeof(loaded),
                       &class_size) ||
        !ue5_ptr_ok(loaded)) {
        return false;
    }

    uint64_t list_prop = ue4ss_find_property(rd64(g->settings + UOBJ_CLASS_OFF), "ControllerData");
    uint64_t entry_prop = list_prop ? ue5_array_inner(list_prop) : 0;
    if (!entry_prop || (size_t)rd32(entry_prop + FPROP_ELEMSIZE_OFF) != ref_size) return false;
    return array_append(c, g->settings + (uint64_t)rd32(list_prop + FPROP_OFFSET_OFF), soft_ref, ref_size);
}

// The engine keeps the loaded classes of the settings' list in a 2nd list, which it only fills the first time it
// looks a picture up, and again whenever the 2 differ in length. Until then nothing holds a set loaded here, and the
// garbage collector takes it within seconds, with the swapped names. So this fills that list the way the engine does.
static bool hold_sets(Cpu *c, const GameObjects *g, bool *changed) {
    uint64_t settings_class = rd64(g->settings + UOBJ_CLASS_OFF);
    uint64_t list_prop = ue4ss_find_property(settings_class, "ControllerData");
    uint64_t held_prop = ue4ss_find_property(settings_class, "ControllerDataClasses");
    uint64_t entry_prop = list_prop ? ue5_array_inner(list_prop) : 0;
    uint64_t held_entry_prop = held_prop ? ue5_array_inner(held_prop) : 0;
    if (!entry_prop || !held_entry_prop || rd32(held_entry_prop + FPROP_ELEMSIZE_OFF) != 8) return false;

    uint64_t list = g->settings + (uint64_t)rd32(list_prop + FPROP_OFFSET_OFF);
    uint64_t held = g->settings + (uint64_t)rd32(held_prop + FPROP_OFFSET_OFF);
    int32_t num = rd32(list + 8ull), size = rd32(entry_prop + FPROP_ELEMSIZE_OFF);
    if (num == rd32(held + 8ull)) return true;
    if (num < 0 || num > 64 || size <= 0 || !ue5_data_ptr_ok(rd64(list))) return false;

    *(int32_t *)(uintptr_t)(held + 8ull) = 0;
    for (int32_t i = 0; i < num; i++) {
        uint64_t loaded = 0;
        size_t class_size = 0;
        const void *entry = (const void *)(uintptr_t)(rd64(list) + (uint64_t)i * (uint64_t)size);
        if (!call_function(c, g->kismet, "LoadClassAsset_Blocking", entry, (size_t)size, &loaded, sizeof(loaded),
                           &class_size)) {
            return false;
        }
        if (ue5_ptr_ok(loaded) && !array_append(c, held, &loaded, sizeof(loaded))) return false;
    }
    *changed = true;
    return true;
}

// Makes the right and bottom buttons' pictures of a set trade places, or puts them back. A picture is found by the
// key's name in its entry, so the 2 names are what gets swapped. Which state the set is in is read from the set:
// the right button's entry isn't where it was the first time.
static bool swap_pictures(uint64_t set, PadStyle style, bool want) {
    uint64_t list_prop = ue4ss_find_property(rd64(set + UOBJ_CLASS_OFF), "InputBrushDataMap");
    uint64_t entry_prop = list_prop ? ue5_array_inner(list_prop) : 0;
    uint64_t key_prop = entry_prop ? ue4ss_find_property(rd64(entry_prop + FSTRUCTPROP_STRUCT_OFF), "Key") : 0;
    uint64_t name_prop = key_prop ? ue4ss_find_property(rd64(key_prop + FSTRUCTPROP_STRUCT_OFF), "KeyName") : 0;
    if (!name_prop) return false;

    uint64_t list = set + (uint64_t)rd32(list_prop + FPROP_OFFSET_OFF);
    uint64_t data = rd64(list);
    int32_t num = rd32(list + 8ull), stride = rd32(entry_prop + FPROP_ELEMSIZE_OFF);
    uint64_t name_off = (uint64_t)(rd32(key_prop + FPROP_OFFSET_OFF) + rd32(name_prop + FPROP_OFFSET_OFF));
    if (!ue5_data_ptr_ok(data) || num <= 0 || num > 512 || stride <= 0) return false;

    int right = -1, bottom = -1;
    char name[64];
    for (int i = 0; i < num; i++) {
        if (!ue4ss_get_fname_at(data + (uint64_t)i * (uint64_t)stride + name_off, name, sizeof(name))) continue;
        if (strcmp(name, "Gamepad_FaceButton_Right") == 0) right = i;
        if (strcmp(name, "Gamepad_FaceButton_Bottom") == 0) bottom = i;
    }
    if (right < 0 || bottom < 0) return false;
    if (g_right_at[style] < 0) g_right_at[style] = right;
    if ((right != g_right_at[style]) != want) {
        uint64_t *right_name = (uint64_t *)(uintptr_t)(data + (uint64_t)right * (uint64_t)stride + name_off);
        uint64_t *bottom_name = (uint64_t *)(uintptr_t)(data + (uint64_t)bottom * (uint64_t)stride + name_off);
        uint64_t held = *right_name;
        *right_name = *bottom_name;
        *bottom_name = held;
    }
    return true;
}

static bool still_shown(Cpu *c) {
    uint64_t name = 0;
    size_t size = 0;
    return object_alive(g_subsystem) &&
           call_function(c, g_subsystem, "GetCurrentGamepadName", NULL, 0, &name, sizeof(name), &size) &&
           size == sizeof(name) && name == g_shown_name;
}

static bool apply(Cpu *c, PadStyle style, bool swap) {
    GameObjects g;
    find_objects(&g);
    // Not a problem to report: early in the boot the game hasn't made them yet
    if (!g.subsystem || !g.settings || !g.kismet) return false;

    // The Switch's own name comes from the settings: its set may not be loaded yet
    uint64_t set_name = find_member(g.settings, "DefaultGamepadName");
    if (style != PAD_STYLE_NINTENDO) {
        bool changed = false;
        if (!g_listed[style]) {
            if (!load_set(c, &g, style)) return fail("the game's picture set didn't load");
            g_listed[style] = changed = true;
        }
        if (!hold_sets(c, &g, &changed)) return fail("the game's picture sets didn't stay loaded");
        if (changed) find_objects(&g);
        uint64_t set = find_set(&g, pad_style_set_name(style));
        set_name = set ? find_member(set, "GamepadName") : 0;
        if (set && !swap_pictures(set, style, swap)) return fail("the picture set has no right and bottom buttons");
    }
    uint64_t can_change = ue4ss_find_property(rd64(g.settings + UOBJ_CLASS_OFF), "bCanChangeGamepadType");
    if (!set_name || !can_change) return fail("the game's picture set wasn't found");

    uint8_t mask = rd8(can_change + FBOOL_FIELDMASK_OFF);
    uint64_t flag = g.settings + (uint64_t)rd32(can_change + FPROP_OFFSET_OFF) + rd8(can_change + FBOOL_BYTEOFFSET_OFF);
    *(uint8_t *)(uintptr_t)flag |= mask ? mask : 1u;

    g_subsystem = g.subsystem;
    g_shown_name = rd64(set_name);
    if (!call_function(c, g.subsystem, "SetGamepadInputType", &g_shown_name, sizeof(g_shown_name), NULL, 0, NULL) ||
        !still_shown(c)) {
        return fail("the game didn't take the picture set");
    }
    return true;
}

static void update(Cpu *c) {
    PadStyle style;
    bool swap;
    pad_style_get_wanted(&style, &swap);
    uint64_t wait = CHECK_EVERY_NS;
    if (style == g_shown_style && swap == g_shown_swap) {
        if (style == PAD_STYLE_NINTENDO || still_shown(c)) {
            __atomic_store_n(&g_not_before_ns, now_ns() + wait, __ATOMIC_RELAXED);
            return;
        }
        // The game went back to its own set (or made a new input object), so it's shown again from the start
        g_shown_style = PAD_STYLE_NINTENDO;
        g_shown_swap = false;
        pad_style_set_applied(g_shown_style, g_shown_swap);
    }
    if (apply(c, style, swap)) {
        g_shown_style = style;
        g_shown_swap = swap;
        g_problem = NULL;
        pad_style_set_applied(style, swap);
        LOG("[pad] pictures: %s%s\n", pad_style_set_name(style), swap ? ", bottom button confirms" : "");
    } else {
        wait = RETRY_AFTER_NS;
    }
    __atomic_store_n(&g_watching, g_shown_style != PAD_STYLE_NINTENDO, __ATOMIC_RELAXED);
    __atomic_store_n(&g_not_before_ns, now_ns() + wait, __ATOMIC_RELAXED);
}

// The game thread is the one that builds widgets, which is how ue4ss_mini.c finds it too.
static bool on_game_thread(Cpu *c) {
    static pthread_t game_thread;
    static int known;
    if (!__atomic_load_n(&known, __ATOMIC_ACQUIRE)) {
        char name[64];
        if (!ue4ss_get_object_name(c->x[1], name, sizeof(name))) return false;
        if (strcmp(name, "ReceiveInit") != 0 && strcmp(name, "PreConstruct") != 0 && strcmp(name, "Construct") != 0 &&
            strcmp(name, "OnInitialized") != 0) {
            return false;
        }
        game_thread = pthread_self();
        __atomic_store_n(&known, 1, __ATOMIC_RELEASE);
    }
    return pthread_equal(pthread_self(), game_thread) != 0;
}

void pad_pictures_poll(uint64_t now) {
    bool waiting = now < __atomic_load_n(&g_not_before_ns, __ATOMIC_RELAXED);
    g_pad_pictures_due = !waiting && (!pad_style_is_applied() || __atomic_load_n(&g_watching, __ATOMIC_RELAXED));
}

void pad_pictures_on_process_event(Cpu *c) {
    // The calls this makes into the game come back through here
    static bool busy;
    if (!on_game_thread(c) || busy) return;
    busy = true;
    update(c);
    busy = false;
    g_pad_pictures_due = 0;
}
