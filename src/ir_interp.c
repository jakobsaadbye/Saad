//////////////////////////////////////////////////////////////////////////////////////////
//
// The interpreter of the IR, for eval (see docs/compile_time.md)
//
// It runs the IR that the backends get, so a function does the same while compiling as when the program runs. The
// memory of the interpreted program is the memory of the compiler: a pointer is a pointer of this process, laid out like
// the x64 target (8 byte pointers, little endian), so the value of an eval can be read as it is.
//
//   * A vreg holds 64 bits. An integer is kept sign extended from the width of its type, so a comparison or a
//     conversion only has to look at the width when it is unsigned.
//   * A slot is memory of its function's frame; a global is a copy of its data, with its relocations set to the
//     addresses of the copies.
//   * A function has an address of its own (a byte of memory), so a pointer to it can be stored and called.
//   * A C function is called directly: one of the C library, or of the library its extern block names, which is
//     loaded. The blocks of memory that malloc, realloc and mmap give are kept track of, so the value of an eval can be
//     copied out with what it points to (run_bake).
//
//////////////////////////////////////////////////////////////////////////////////////////

#include <setjmp.h>
#include <stdarg.h>
#include <math.h>
#include <dirent.h>
#ifdef _WIN32
// Not <windows.h>: it declares names of its own that the compiler has too, e.g TokenType
__declspec(dllimport) void *__stdcall GetModuleHandleA(const char *name);
__declspec(dllimport) void *__stdcall LoadLibraryA(const char *name);
__declspec(dllimport) void *__stdcall GetProcAddress(void *module, const char *name);
#else
#include <dlfcn.h>
#endif

IrModule *lower_run_thunk(Parser *parser, AstFunctionDefn *thunk, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, int *thunk_global_index, int *thrown_offset, int *run_data_allocator_global);

#define INTERP_MAX_DEPTH 2000
#define INTERP_EDITOR_STEPS 4000000000LL   // About 10 seconds

// The steps an eval may take before it fails, or 0 for no limit. The language server (saad index and complete) sets it,
// as an eval that doesn't end would hang the editor. A build runs its evals as long as they take, like a program, and
// is stopped like one
int64_t eval_step_limit = 0;

typedef struct Interp {
    IrModule  *module;
    uint8_t  **addresses;    // The address of each global
    int        addresses_capacity;
    int64_t    steps;
    int        depth;
    char       error[512];
    jmp_buf    on_error;
    IrFunction *current;     // For the error: the function that was running
    int         line;
    void       *thread_block; // The block of the @threadLocal globals: an eval is one thread, with one key

    // The blocks of memory the eval got from C (malloc, realloc, mmap, ...), by their address: what a pointer in the
    // value of the eval can point to. A hash table of 1 + the index of the block, linear probing
    IrArray(struct InterpBlock) blocks;
    uintptr_t  *block_keys;
    int        *block_index;
    int         block_capacity;

    // compiler.error, warning, info and hint of the eval are reported at it, or at the node of a tree they are given
    Parser     *parser;
    Ast        *at;
    Ast        *at_first;        // Where at was at first: compiler.reportAt(null) puts it back
    bool        reported_error;
    uint8_t    *stack;           // The frames of the calls, see interp_frame_allocate
    int64_t     stack_top;
    int64_t     stack_capacity;
    uint8_t   **node_addresses;  // The nodes of the tree that compiler.functionChecked is given, and what they are of
    Ast       **node_asts;
    int         node_count;
    int        *node_table;      // The index + 1 of each node, by its address: a hash table, linear probing
    int         node_table_size;

    struct InterpCode **codes;   // Of each function, by its global, once it is translated (interp_translate)
    int         codes_capacity;
    uintptr_t  *function_keys;   // The functions by their addresses (interp_function_add)
    int        *function_globals;
    int         function_capacity;
    int         function_count;
} Interp;

typedef struct InterpBlock {
    uint8_t *start;
    int64_t  size;
    bool     from_malloc;  // Given back with free when the eval is done; not memory of mmap or of a heap of Windows
} InterpBlock;

#ifdef __GNUC__
__attribute__((noreturn, format(printf, 2, 3)))
#endif
static void interp_fail(Interp *I, const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(I->error, sizeof(I->error), format, args);
    va_end(args);
    longjmp(I->on_error, 1);
}

// The value of an integer of the type, sign extended from its width
static int64_t interp_canonical(IrType type, int64_t value) {
    switch (type) {
    case IR_I8:  return (int8_t) value;
    case IR_I16: return (int16_t) value;
    case IR_I32: return (int32_t) value;
    default:     return value;
    }
}

// The bits of an integer of the type, zero extended from its width
static uint64_t interp_unsigned_bits(IrType type, int64_t value) {
    switch (type) {
    case IR_I8:  return (uint8_t) value;
    case IR_I16: return (uint16_t) value;
    case IR_I32: return (uint32_t) value;
    default:     return (uint64_t) value;
    }
}

static int interp_type_width(IrType type) { return ir_type_size(type) * 8; }

static double interp_get_float(IrType type, int64_t bits) {
    if (type == IR_F32) { float f; uint32_t b = (uint32_t) bits; memcpy(&f, &b, 4); return f; }
    double d; memcpy(&d, &bits, 8); return d;
}

static int64_t interp_make_float(IrType type, double value) {
    if (type == IR_F32) { float f = (float) value; uint32_t b; memcpy(&b, &f, 4); return b; }
    int64_t bits; memcpy(&bits, &value, 8); return bits;
}

//
// C functions
//

typedef struct InterpExtern {
    const char *name;
    void       *address;
} InterpExtern;

char *find_compiler_root(); // compiler.c

// The library of a binding of the standard library, e.g std/vendor/raylib/lib/raylib.dll: in the lib folder of a folder
// of std/vendor. Null when it isn't there, e.g a DLL of Windows. The compiler copies it next to the program it builds, and
// eval loads it from there
char *find_vendor_library(const char *library) {
    static char *vendor = NULL;
    if (!vendor) {
        char *std = join_path(find_compiler_root(), "std");
        vendor = join_path(std, "vendor");
        free(std);
    }
    DIR *d = opendir(vendor);
    if (d == NULL) return NULL;
    char *found = NULL;
    struct dirent *entry;
    while (!found && (entry = readdir(d)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s/lib/%s", vendor, entry->d_name, library);
        FILE *file = fopen(path, "rb");
        if (file) { fclose(file); found = strdup(path); }
    }
    closedir(d);
    return found;
}

// A C function of this process, or of the library of its extern block, e.g extern "raylib.dll" { ... }, which is
// loaded the first time: from where Windows looks for it, or else from std/vendor
static void *interp_find_c_function(const char *name, const char *library) {
#ifdef _WIN32
    const char *modules[] = { library, "msvcrt.dll", "ucrtbase.dll", "kernel32.dll", "user32.dll", NULL };
    for (int i = library ? 0 : 1; modules[i]; i++) {
        void *module = GetModuleHandleA(modules[i]);
        if (!module) module = LoadLibraryA(modules[i]);
        if (!module && i == 0) {
            char *vendored = find_vendor_library(library);
            if (vendored) module = LoadLibraryA(vendored);
            free(vendored);
        }
        if (module) {
            void *address = GetProcAddress(module, name);
            if (address) return address;
        }
    }
    return NULL;
#else
    void *address = dlsym(RTLD_DEFAULT, name);
    if (address || !library) return address;
    // The name of a library of Windows, e.g "raylib.dll", is libraylib.so here
    char base[256];
    snprintf(base, sizeof(base), "%s", library);
    size_t length = strlen(base);
    if (length > 4 && strcmp(base + length - 4, ".dll") == 0) base[length - 4] = 0;
    char names[4][300];
    snprintf(names[0], sizeof(names[0]), "%s", library);
    snprintf(names[1], sizeof(names[1]), "lib%s.so", base);
    snprintf(names[2], sizeof(names[2]), "%s.so", base);
    snprintf(names[3], sizeof(names[3]), "lib%s.dylib", base);
    for (int i = 0; i < 4; i++) {
        void *handle = dlopen(names[i], RTLD_NOW | RTLD_GLOBAL);
        if (handle && (address = dlsym(handle, name))) return address;
    }
    return NULL;
#endif
}

//
// The blocks of memory from C
//

static uintptr_t interp_block_hash(uintptr_t key) { return (key >> 4) * 0x9E3779B97F4A7C15ull; }

static void interp_block_rehash(Interp *I) {
    free(I->block_keys);
    free(I->block_index);
    I->block_capacity = I->block_capacity ? I->block_capacity * 2 : 1024;
    I->block_keys  = calloc(I->block_capacity, sizeof(uintptr_t));
    I->block_index = calloc(I->block_capacity, sizeof(int));
    uintptr_t mask = I->block_capacity - 1;
    for (int i = 0; i < I->blocks.count; i++) {
        uintptr_t key = (uintptr_t) I->blocks.items[i].start;
        uintptr_t at = interp_block_hash(key) & mask;
        while (I->block_keys[at]) at = (at + 1) & mask;
        I->block_keys[at] = key;
        I->block_index[at] = i;
    }
}

// The place of the block in the table, or -1
static int64_t interp_block_find(Interp *I, uintptr_t key) {
    if (I->block_capacity == 0) return -1;
    uintptr_t mask = I->block_capacity - 1;
    for (uintptr_t at = interp_block_hash(key) & mask; I->block_keys[at]; at = (at + 1) & mask) {
        if (I->block_keys[at] == key) return (int64_t) at;
    }
    return -1;
}

static void interp_block_remove(Interp *I, void *start) {
    int64_t found = interp_block_find(I, (uintptr_t) start);
    if (found < 0) return;
    uintptr_t mask = I->block_capacity - 1;
    uintptr_t i = (uintptr_t) found;

    // The last block takes the place of this one in the list
    int index = I->block_index[i];
    int last  = I->blocks.count - 1;
    if (index != last) {
        I->blocks.items[index] = I->blocks.items[last];
        int64_t moved = interp_block_find(I, (uintptr_t) I->blocks.items[index].start);
        if (moved >= 0) I->block_index[moved] = index;
    }
    I->blocks.count -= 1;

    // Out of the table: the keys after it that belong before it move back
    I->block_keys[i] = 0;
    uintptr_t j = i;
    for (;;) {
        j = (j + 1) & mask;
        if (!I->block_keys[j]) break;
        uintptr_t home = interp_block_hash(I->block_keys[j]) & mask;
        bool stays = (i <= j) ? (i < home && home <= j) : (i < home || home <= j);
        if (stays) continue;
        I->block_keys[i] = I->block_keys[j];
        I->block_index[i] = I->block_index[j];
        I->block_keys[j] = 0;
        i = j;
    }
}

static void interp_block_add_kind(Interp *I, void *start, int64_t size, bool from_malloc) {
    if (start == NULL) return;
    interp_block_remove(I, start);
    if ((I->blocks.count + 1) * 2 > I->block_capacity) {
        InterpBlock block = { start, size, from_malloc };
        ir_array_push(I->blocks, block);
        interp_block_rehash(I);
        return;
    }
    InterpBlock block = { start, size, from_malloc };
    ir_array_push(I->blocks, block);
    uintptr_t mask = I->block_capacity - 1;
    uintptr_t at = interp_block_hash((uintptr_t) start) & mask;
    while (I->block_keys[at]) at = (at + 1) & mask;
    I->block_keys[at] = (uintptr_t) start;
    I->block_index[at] = I->blocks.count - 1;
}

static void interp_block_add(Interp *I, void *start, int64_t size)        { interp_block_add_kind(I, start, size, true); }
static void interp_block_add_mapped(Interp *I, void *start, int64_t size) { interp_block_add_kind(I, start, size, false); }

// Keeps track of the memory that a C function gave or took back
static void interp_track_memory(Interp *I, const char *name, int64_t *args, int64_t result) {
    switch (name[0]) {
    case 'm':
        if (strcmp(name, "malloc") == 0) interp_block_add(I, (void *) result, args[0]);
        else if (strcmp(name, "mmap") == 0 && result != -1) interp_block_add_mapped(I, (void *) result, args[1]);
        else if (strcmp(name, "munmap") == 0) interp_block_remove(I, (void *) args[0]);
        break;
    case 'c':
        if (strcmp(name, "calloc") == 0) interp_block_add(I, (void *) result, args[0] * args[1]);
        break;
    case 'r':
        if (strcmp(name, "realloc") == 0 && result) { interp_block_remove(I, (void *) args[0]); interp_block_add(I, (void *) result, args[1]); }
        break;
    case 'f':
        if (strcmp(name, "free") == 0) interp_block_remove(I, (void *) args[0]);
        break;
    case 'a':
        if (strcmp(name, "aligned_alloc") == 0) interp_block_add(I, (void *) result, args[1]);
        break;
    case 'p':
        if (strcmp(name, "posix_memalign") == 0 && result == 0 && args[0]) interp_block_add(I, *(void **) args[0], args[2]);
        break;
    case 'V':
        if (strcmp(name, "VirtualAlloc") == 0) interp_block_add_mapped(I, (void *) result, args[1]);
        else if (strcmp(name, "VirtualFree") == 0) interp_block_remove(I, (void *) args[0]);
        break;
    case 'H':
        if (strcmp(name, "HeapAlloc") == 0) interp_block_add_mapped(I, (void *) result, args[2]);
        else if (strcmp(name, "HeapReAlloc") == 0 && result) { interp_block_remove(I, (void *) args[2]); interp_block_add_mapped(I, (void *) result, args[3]); }
        else if (strcmp(name, "HeapFree") == 0) interp_block_remove(I, (void *) args[2]);
        break;
    }
}


// int runtime_compare_strings(string *a, string *b): <0, 0 or >0, comparing the bytes as signed chars like C
static int64_t interp_compare_strings(const uint8_t *a, const uint8_t *b) {
    const signed char *data_a, *data_b;
    int64_t count_a, count_b;
    memcpy(&data_a, a, 8); memcpy(&count_a, a + 8, 8);
    memcpy(&data_b, b, 8); memcpy(&count_b, b + 8, 8);
    int64_t n = count_a < count_b ? count_a : count_b;
    for (int64_t i = 0; i < n; i++) {
        if (data_a[i] != data_b[i]) return data_a[i] < data_b[i] ? -1 : 1;
    }
    return count_a < count_b ? -1 : count_a > count_b ? 1 : 0;
}

#ifdef _WIN32
// Win64: an argument has a slot by its place. The first four are in rcx, rdx, r8 and r9, or in xmm0 to xmm3 for a float,
// and the rest are on the stack. A struct of 1, 2, 4 or 8 bytes is passed as an integer, a bigger one by a pointer to a
// copy, and a struct result of 1, 2, 4 or 8 bytes comes back in rax (the IR has a pointer to it as the first argument).
//
// C can't call a function whose types are only known now, so it is called as a variadic one with each slot after the
// first as a double with the bits of the argument: for a variadic call, the caller puts a double in both the integer and
// the float register of its slot (and on the stack), so the function finds an integer in rcx.. and a float in xmm0... The
// first slot is named, so it is an int64_t or a double by what the argument is
#define INTERP_WIN_SLOTS 16
typedef int64_t (*InterpWinIntI)(int64_t, ...);
typedef double  (*InterpWinFloatI)(int64_t, ...);
typedef int64_t (*InterpWinIntF)(double, ...);
typedef double  (*InterpWinFloatF)(double, ...);
static InterpWinIntI   as_win_int_i(void *p)   { InterpWinIntI f;   memcpy(&f, &p, sizeof(f)); return f; }
static InterpWinFloatI as_win_float_i(void *p) { InterpWinFloatI f; memcpy(&f, &p, sizeof(f)); return f; }
static InterpWinIntF   as_win_int_f(void *p)   { InterpWinIntF f;   memcpy(&f, &p, sizeof(f)); return f; }
static InterpWinFloatF as_win_float_f(void *p) { InterpWinFloatF f; memcpy(&f, &p, sizeof(f)); return f; }

static double interp_win_slot(int64_t bits) { double d; memcpy(&d, &bits, 8); return d; }

#define INTERP_WIN_REST(S) interp_win_slot(S[1]), interp_win_slot(S[2]), interp_win_slot(S[3]), interp_win_slot(S[4]), \
    interp_win_slot(S[5]), interp_win_slot(S[6]), interp_win_slot(S[7]), interp_win_slot(S[8]), interp_win_slot(S[9]), \
    interp_win_slot(S[10]), interp_win_slot(S[11]), interp_win_slot(S[12]), interp_win_slot(S[13]), interp_win_slot(S[14]), \
    interp_win_slot(S[15])

static int64_t interp_call_c_win64(Interp *I, IrGlobal *global, IrCall *call, int64_t *args, IrType *arg_types, void *address) {
    const char *name = global->name;
    AstFunctionDefn *defn = global->source_kind == IR_SOURCE_FUNCTION ? (AstFunctionDefn *) global->source : NULL;
    Type *return_type = defn && defn->return_types.count > 0 ? da_get_deref(defn->return_types, 0) : NULL;
    bool hidden_return = defn && defn->lowered_return_params.count == 1;
    int  return_size = return_type ? (int) return_type->size : 0;
    uint8_t *return_into = NULL;   // A struct of 1, 2, 4 or 8 bytes, which comes back in rax

    int64_t slots[INTERP_WIN_SLOTS] = {0};
    void   *copies[INTERP_WIN_SLOTS];  // Of the structs passed by a pointer, which the function may change
    int     count = 0, copy_count = 0;
    bool    first_float = false;
    for (int i = 0; i < call->arg_count; i++) {
        bool through_dots = call->arg_is_vararg && call->arg_is_vararg[i];
        if (i == 0 && hidden_return && (return_size == 1 || return_size == 2 || return_size == 4 || return_size == 8)) {
            return_into = (uint8_t *)(intptr_t) args[0];
            continue;
        }
        if (count == INTERP_WIN_SLOTS) interp_fail(I, "eval can't call the C function '%s', which takes more than %d arguments", name, INTERP_WIN_SLOTS);
        Type *type = NULL;
        if (defn && !through_dots && i < defn->lowered_params.count) type = ((AstIdentifier *) da_get_deref(defn->lowered_params, i))->type;
        if (type && type_is_aggregate(type) && !(i == 0 && hidden_return)) {
            int size = (int) type->size;
            if (size == 1 || size == 2 || size == 4 || size == 8) {
                int64_t value = 0;
                memcpy(&value, &args[i], size);
                slots[count++] = value;
            } else {
                void *copy = malloc(size);
                memcpy(copy, (void *)(intptr_t) args[i], size);
                copies[copy_count++] = copy;
                slots[count++] = (int64_t)(intptr_t) copy;
            }
            continue;
        }
        int64_t bits = args[i];
        if (ir_type_is_float(arg_types[i])) {
            if (arg_types[i] == IR_F32) {
                uint32_t low = (uint32_t) args[i];
                if (through_dots) {   // Made a double, like C does
                    float f; memcpy(&f, &low, 4);
                    double d = f; memcpy(&bits, &d, 8);
                } else {
                    bits = low;       // The float in the low bits
                }
            }
            if (count == 0) first_float = true;
        }
        slots[count++] = bits;
    }

    bool gives_float = !return_into && ir_type_is_float(call->return_type);
    int64_t result = 0;
    if (gives_float) {
        double d = first_float ? as_win_float_f(address)(interp_win_slot(slots[0]), INTERP_WIN_REST(slots))
                               : as_win_float_i(address)(slots[0], INTERP_WIN_REST(slots));
        memcpy(&result, &d, 8);
        if (call->return_type == IR_F32) result = (uint32_t) result;   // A float is in the low bits of xmm0
    } else {
        result = first_float ? as_win_int_f(address)(interp_win_slot(slots[0]), INTERP_WIN_REST(slots))
                             : as_win_int_i(address)(slots[0], INTERP_WIN_REST(slots));
    }
    for (int i = 0; i < copy_count; i++) free(copies[i]);

    if (return_into) {
        memcpy(return_into, &result, return_size);
        return 0;
    }
    interp_track_memory(I, name, args, result);
    return call->return_type == IR_VOID ? 0 : interp_canonical(call->return_type, result);
}
#endif

#ifndef _WIN32
// System V: an argument or result struct of up to 16 bytes goes in registers, each eightbyte in an integer register when
// it has an integer in it, else in a float register, and a bigger one on the stack. The IR passes it as Win64 does (an
// integer of 1, 2, 4 or 8 bytes, else a pointer to a copy), so the types of the C function say where it goes
#define INTERP_STACK_WORDS 32
typedef struct InterpStack { int64_t w[INTERP_STACK_WORDS]; } InterpStack;   // Bigger than 16 bytes, so on the stack, in order
typedef struct InterpII { int64_t a; int64_t b; } InterpII;
typedef struct InterpFF { double a; double b; } InterpFF;
typedef struct InterpIF { int64_t a; double b; } InterpIF;
typedef struct InterpFI { double a; int64_t b; } InterpFI;
#define INTERP_C_PARAMS int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double, double, double, double, InterpStack
typedef int64_t  (*InterpCInt)(INTERP_C_PARAMS);
typedef double   (*InterpCFloat)(INTERP_C_PARAMS);
typedef InterpII (*InterpCII)(INTERP_C_PARAMS);
typedef InterpFF (*InterpCFF)(INTERP_C_PARAMS);
typedef InterpIF (*InterpCIF)(INTERP_C_PARAMS);
typedef InterpFI (*InterpCFI)(INTERP_C_PARAMS);
typedef int64_t  (*InterpCVariadic)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, ...);
#define INTERP_C_AS(T) static T as_##T(void *p) { T f; memcpy(&f, &p, sizeof(f)); return f; }
INTERP_C_AS(InterpCInt) INTERP_C_AS(InterpCFloat) INTERP_C_AS(InterpCII) INTERP_C_AS(InterpCFF) INTERP_C_AS(InterpCIF) INTERP_C_AS(InterpCFI) INTERP_C_AS(InterpCVariadic)
#define INTERP_C_CALL(T, address, A) as_##T(address)((A).ints[0], (A).ints[1], (A).ints[2], (A).ints[3], (A).ints[4], (A).ints[5], \
    (A).floats[0], (A).floats[1], (A).floats[2], (A).floats[3], (A).floats[4], (A).floats[5], (A).floats[6], (A).floats[7], (A).stack)

enum { INTERP_EIGHTBYTE_INT = 1, INTERP_EIGHTBYTE_FLOAT = 2 };

// What is in each of the first two eightbytes of a value at offset
static void interp_classify(Type *type, int offset, uint8_t eightbytes[2]) {
    if (offset >= 16) return;
    switch (type->kind) {
    case TYPE_FLOAT: eightbytes[offset / 8] |= INTERP_EIGHTBYTE_FLOAT; return;
    case TYPE_STRUCT: {
        TypeStruct *s = (TypeStruct *) type;
        if (s->node->is_union) break;
        DynamicArray members = s->node->members->identifiers;
        for (int m = 0; m < members.count; m++) {
            AstIdentifier *member = da_get_deref(members, m);
            if (member->flags & IDENTIFIER_IS_CONSTANT) continue;
            interp_classify(member->type, offset + member->member_offset, eightbytes);
        }
        return;
    }
    case TYPE_ARRAY: {
        TypeArray *array = (TypeArray *) type;
        if (array->array_kind != ARRAY_FIXED) break;
        for (long long i = 0; i < array->capacity && offset + i * array->elem_type->size < 16; i++) {
            interp_classify(array->elem_type, offset + (int)(i * array->elem_type->size), eightbytes);
        }
        return;
    }
    default: break;
    }
    for (int at = offset; at < offset + type->size && at < 16; at = (at / 8 + 1) * 8) eightbytes[at / 8] |= INTERP_EIGHTBYTE_INT;
}

static bool interp_eightbyte_is_int(uint8_t eightbyte) { return (eightbyte & INTERP_EIGHTBYTE_INT) != 0; }

typedef struct InterpCArgs {
    int64_t     ints[6];
    double      floats[8];
    InterpStack stack;
    int         int_count, float_count, stack_count;
} InterpCArgs;

static void interp_c_stack(Interp *I, const char *name, InterpCArgs *A, int64_t word) {
    if (A->stack_count == INTERP_STACK_WORDS) interp_fail(I, "eval can't call '%s': its arguments take more than %d words of the stack", name, INTERP_STACK_WORDS);
    A->stack.w[A->stack_count++] = word;
}
static void interp_c_int(Interp *I, const char *name, InterpCArgs *A, int64_t value) {
    if (A->int_count < 6) A->ints[A->int_count++] = value;
    else interp_c_stack(I, name, A, value);
}
static void interp_c_float(Interp *I, const char *name, InterpCArgs *A, int64_t bits) {
    if (A->float_count < 8) memcpy(&A->floats[A->float_count++], &bits, 8);
    else interp_c_stack(I, name, A, bits);
}

// A struct argument of the C type type, whose bytes are at bytes
static void interp_c_struct(Interp *I, const char *name, InterpCArgs *A, Type *type, const uint8_t *bytes) {
    int words = (int)((type->size + 7) / 8);
    uint8_t eightbytes[2] = {0};
    int ints = 0, floats = 0;
    if (type->size <= 16) {
        interp_classify(type, 0, eightbytes);
        for (int w = 0; w < words; w++) { if (interp_eightbyte_is_int(eightbytes[w])) ints++; else floats++; }
    }
    bool in_registers = type->size <= 16 && A->int_count + ints <= 6 && A->float_count + floats <= 8;
    for (int w = 0; w < words; w++) {
        int64_t word = 0;
        int count = type->size - w * 8 < 8 ? (int)(type->size - w * 8) : 8;
        memcpy(&word, bytes + w * 8, count);
        if (!in_registers)                         interp_c_stack(I, name, A, word);
        else if (interp_eightbyte_is_int(eightbytes[w])) interp_c_int(I, name, A, word);
        else                                       interp_c_float(I, name, A, word);
    }
}

static int64_t interp_call_c_system_v(Interp *I, IrGlobal *global, IrCall *call, int64_t *args, IrType *arg_types, void *address) {
    const char *name = global->name;
    AstFunctionDefn *defn = global->source_kind == IR_SOURCE_FUNCTION ? (AstFunctionDefn *) global->source : NULL;
    Type *return_type = defn && defn->return_types.count > 0 ? da_get_deref(defn->return_types, 0) : NULL;
    bool hidden_return = defn && defn->lowered_return_params.count == 1;
    uint8_t *return_into = NULL;   // A struct of up to 16 bytes that comes back in registers, not through the pointer

    InterpCArgs A = {0};
    bool variadic = false;
    for (int i = 0; i < call->arg_count; i++) {
        bool through_dots = call->arg_is_vararg && call->arg_is_vararg[i];
        if (through_dots) variadic = true;
        if (i == 0 && hidden_return && return_type->size <= 16) { return_into = (uint8_t *)(intptr_t) args[0]; continue; }
        Type *type = NULL;
        if (defn && !through_dots && i < defn->lowered_params.count) type = ((AstIdentifier *) da_get_deref(defn->lowered_params, i))->type;
        if (type && type_is_aggregate(type) && !(i == 0 && hidden_return)) {
            int size = (int) type->size;
            bool as_integer = size == 1 || size == 2 || size == 4 || size == 8;
            interp_c_struct(I, name, &A, type, as_integer ? (const uint8_t *) &args[i] : (const uint8_t *)(intptr_t) args[i]);
            continue;
        }
        if (ir_type_is_float(arg_types[i])) {
            double d = 0;
            if (arg_types[i] == IR_F32 && through_dots) { float f; uint32_t bits = (uint32_t) args[i]; memcpy(&f, &bits, 4); d = f; } // Made a double, like C does
            else if (arg_types[i] == IR_F32) { uint64_t bits = (uint32_t) args[i]; memcpy(&d, &bits, 8); }   // The float in the low bits
            else memcpy(&d, &args[i], 8);
            int64_t bits; memcpy(&bits, &d, 8);
            interp_c_float(I, name, &A, bits);
        } else {
            interp_c_int(I, name, &A, args[i]);
        }
    }

    // A struct result
    if (return_type && type_is_aggregate(return_type) && return_type->size <= 16) {
        uint8_t eightbytes[2] = {0};
        interp_classify(return_type, 0, eightbytes);
        bool first_int = interp_eightbyte_is_int(eightbytes[0]), second_int = interp_eightbyte_is_int(eightbytes[1]);
        int64_t words[2];
        if (return_type->size <= 8) {
            if (first_int) words[0] = INTERP_C_CALL(InterpCInt, address, A);
            else { double d = INTERP_C_CALL(InterpCFloat, address, A); memcpy(&words[0], &d, 8); }
        } else if (first_int && second_int)  { InterpII r = INTERP_C_CALL(InterpCII, address, A); words[0] = r.a; words[1] = r.b; }
        else if (!first_int && !second_int)  { InterpFF r = INTERP_C_CALL(InterpCFF, address, A); memcpy(&words[0], &r.a, 8); memcpy(&words[1], &r.b, 8); }
        else if (first_int)                  { InterpIF r = INTERP_C_CALL(InterpCIF, address, A); words[0] = r.a; memcpy(&words[1], &r.b, 8); }
        else                                 { InterpFI r = INTERP_C_CALL(InterpCFI, address, A); memcpy(&words[0], &r.a, 8); words[1] = r.b; }
        if (return_into) { memcpy(return_into, words, return_type->size); return 0; }
        int64_t value = 0;
        memcpy(&value, words, return_type->size);
        return interp_canonical(call->return_type, value);
    }

    if (ir_type_is_float(call->return_type)) {
        double d = INTERP_C_CALL(InterpCFloat, address, A);
        int64_t bits; memcpy(&bits, &d, 8);
        return call->return_type == IR_F32 ? (int64_t)(uint32_t) bits : bits;   // A float is in the low bits of xmm0
    }
    int64_t result;
    if (variadic) {
        result = as_InterpCVariadic(address)(A.ints[0], A.ints[1], A.ints[2], A.ints[3], A.ints[4], A.ints[5], A.floats[0], A.floats[1], A.floats[2], A.floats[3], A.floats[4], A.floats[5], A.floats[6], A.floats[7], A.stack);
    } else {
        result = INTERP_C_CALL(InterpCInt, address, A);
    }
    interp_track_memory(I, name, args, result);
    return call->return_type == IR_VOID ? 0 : interp_canonical(call->return_type, result);
}
#endif

// Calls a C function with the arguments of their IR types, by the calling convention of the system: System V, or Win64
static int64_t interp_call_c_function(Interp *I, IrGlobal *global, IrCall *call, int64_t *args, IrType *arg_types) {
    const char *name = global->name;
    void *address = I->addresses[global->index];
    if (address == NULL) {
        if (global->library) interp_fail(I, "eval can't find the C function '%s' in the library '%s'", name, global->library);
        interp_fail(I, "eval can't find the C function '%s'", name);
    }
#ifndef _WIN32
    return interp_call_c_system_v(I, global, call, args, arg_types, address);
#else
    return interp_call_c_win64(I, global, call, args, arg_types, address);
#endif
}

//
// Functions of the program
//
// Each is translated the first time it is called into a compact form, InterpCode, which interp_run goes through. The
// operands of an operation are resolved to registers, its width is part of its code, and a constant operand is in it.
// The translation also makes the IR shorter to run (interp_translate):
//
//   * A slot whose address isn't taken, e.g a variable of a number, a bool or a pointer, is a register.
//   * A constant operand is an immediate. A sign extension, a multiplication by 1 or an addition of 0 is nothing, as a
//     register is kept sign extended. An operation whose value isn't used is left out.
//   * A comparison and the branch on it are one operation, and so is the check that a value fits its width.
//
// The steps are counted when it jumps (each the operations of the block it goes to), so a loop that doesn't end is caught
//

typedef enum InterpCallKind {
    CALL_FUNCTION,        // Of the program
    CALL_POINTER,         // Through a pointer: what it points to is found when it is called
    CALL_C,
    CALL_REPORT,          // compiler.reportInEval
    CALL_REPORT_AT,       // compiler.reportAt
    CALL_COMPARE_STRINGS,
    CALL_ASSERT,
    CALL_EXIT,
    CALL_ABORT,
    CALL_KEY_CREATE,      // pthread_key_create
    CALL_FLS_ALLOC,
    CALL_GET_SPECIFIC,    // pthread_getspecific, FlsGetValue
    CALL_SET_SPECIFIC,    // pthread_setspecific
    CALL_FLS_SET,
    CALL_TOO_MANY,        // More than 64 arguments
} InterpCallKind;

typedef struct InterpCode InterpCode;

typedef struct InterpCall {
    InterpCallKind kind;
    int         global;     // The function, for a direct call
    int         callee;     // The register of the pointer, for a call through one
    int         arg_count;
    int        *args;       // Registers, or -1 for a constant in values
    int64_t    *values;
    IrType     *types;
    IrCall     *call;
    InterpCode *code;       // Of the function, once it is translated
    uint8_t    *last;       // A call through a pointer: the last function it called, whose code is in code
} InterpCall;

// The operations, as an X macro, so the loop can have a label of each (interp_run):
//   * OP_DEAD is left out when the code is made compact.
//   * dst = [base + imm]: R of the register a (null checked), F of the frame, A no base (imm is the address), X of a + b
//     (null checked). [base + imm] = b stores the same way.
//   * Integers: _64 of i64 and pointers, _32 of i32, _N of i8 and i16 (type). I takes imm in place of b.
//   * The comparisons are in the order of IrCmp from IR_CMP_EQ.
//   * OP_GENERIC is the rest, by irop: division, shifts, floats and their conversions.
//   * A branch goes to target, or to target2 when its condition doesn't hold. OP_BRANGE: imm <= a <= imm2.
//   * OP_LOOP is a jump back, which counts the steps of an eval that runs too long. A branch back goes through one.
//   * _CK adds with the check that the sum fits its width (32 or 64 bits): it goes to target2 when it doesn't.
//   * OP_STREQ: if the strings at a and b (imm and imm2 when -1) are the same, the == of strings.
#define INTERP_OPCODES(X) \
    X(OP_DEAD) X(OP_CONST) X(OP_COPY) X(OP_FRAME) X(OP_FAIL_GLOBAL) X(OP_NO_END) \
    X(OP_LD8_R) X(OP_LD16_R) X(OP_LD32_R) X(OP_LD64_R) X(OP_LDF32_R) \
    X(OP_LD8_F) X(OP_LD16_F) X(OP_LD32_F) X(OP_LD64_F) X(OP_LDF32_F) \
    X(OP_LD8_A) X(OP_LD16_A) X(OP_LD32_A) X(OP_LD64_A) X(OP_LDF32_A) \
    X(OP_LD8_X) X(OP_LD16_X) X(OP_LD32_X) X(OP_LD64_X) X(OP_LDF32_X) \
    X(OP_ST8_R) X(OP_ST16_R) X(OP_ST32_R) X(OP_ST64_R) \
    X(OP_ST8_F) X(OP_ST16_F) X(OP_ST32_F) X(OP_ST64_F) \
    X(OP_ST8_A) X(OP_ST16_A) X(OP_ST32_A) X(OP_ST64_A) \
    X(OP_MEMCPY) X(OP_MEMSET) \
    X(OP_ADD_64) X(OP_ADD_32) X(OP_ADD_N) X(OP_ADDI_64) X(OP_ADDI_32) X(OP_ADDI_N) \
    X(OP_SUB_64) X(OP_SUB_32) X(OP_SUB_N) \
    X(OP_MUL_64) X(OP_MUL_32) X(OP_MUL_N) X(OP_MULI_64) X(OP_MULI_32) X(OP_MULI_N) \
    X(OP_AND) X(OP_ANDI) X(OP_OR) X(OP_ORI) X(OP_XOR) X(OP_XORI) \
    X(OP_ZEXT8) X(OP_ZEXT16) X(OP_ZEXT32) X(OP_TRUNC8) X(OP_TRUNC16) X(OP_TRUNC32) \
    X(OP_EQ) X(OP_NE) X(OP_SLT) X(OP_SLE) X(OP_SGT) X(OP_SGE) X(OP_ULT) X(OP_ULE) X(OP_UGT) X(OP_UGE) \
    X(OP_EQI) X(OP_NEI) X(OP_SLTI) X(OP_SLEI) X(OP_SGTI) X(OP_SGEI) X(OP_ULTI) X(OP_ULEI) X(OP_UGTI) X(OP_UGEI) \
    X(OP_GENERIC) X(OP_CALL) \
    X(OP_JMP) X(OP_BR) \
    X(OP_BEQ) X(OP_BNE) X(OP_BSLT) X(OP_BSLE) X(OP_BSGT) X(OP_BSGE) X(OP_BULT) X(OP_BULE) X(OP_BUGT) X(OP_BUGE) \
    X(OP_BEQI) X(OP_BNEI) X(OP_BSLTI) X(OP_BSLEI) X(OP_BSGTI) X(OP_BSGEI) X(OP_BULTI) X(OP_BULEI) X(OP_BUGTI) X(OP_BUGEI) \
    X(OP_BRANGE) X(OP_RET) \
    X(OP_LOOP) X(OP_ADDI_CK32) X(OP_ADD_CK32) X(OP_ADDI_CK64) X(OP_ADD_CK64) X(OP_STREQ)

typedef enum InterpOpCode {
#define INTERP_OPCODE_ENUM(name) name,
    INTERP_OPCODES(INTERP_OPCODE_ENUM)
#undef INTERP_OPCODE_ENUM
    OP_COUNT
} InterpOpCode;

typedef struct InterpOp {
    uint16_t    code;
    uint8_t     type;       // IrType of _N and OP_GENERIC
    uint8_t     src_type;   // OP_GENERIC: the type of a
    uint8_t     irop;       // OP_GENERIC: the IrOp
    uint8_t     cmp;        // OP_GENERIC: the IrCmp
    int32_t     dst, a, b;  // Registers, or -1
    int32_t     line;
    int32_t     target, target2;  // Of a branch: operations
    int32_t     steps, steps2;    // The operations of the blocks they start
    int64_t     imm, imm2;
    InterpCall *call;
} InterpOp;

struct InterpCode {
    IrFunction *func;
    InterpOp   *ops;
    int         op_count;
    int         frame_size;   // Bytes: the registers, then the slots from slot_base
    int         slot_base;
};

static int64_t interp_run(Interp *I, InterpCode *code, int64_t *args, int arg_count);
static InterpCode *interp_translate(Interp *I, IrFunction *func);

static InterpCode *interp_code_of(Interp *I, int global) {
    if (global >= I->codes_capacity) {
        int capacity = I->codes_capacity ? I->codes_capacity * 2 : 256;
        while (capacity <= global) capacity *= 2;
        I->codes = realloc(I->codes, capacity * sizeof(InterpCode *));
        memset(I->codes + I->codes_capacity, 0, (capacity - I->codes_capacity) * sizeof(InterpCode *));
        I->codes_capacity = capacity;
    }
    if (I->codes[global] == NULL) I->codes[global] = interp_translate(I, I->module->globals.items[global]->function);
    return I->codes[global];
}

static void interp_free_codes(Interp *I) {
    for (int i = 0; i < I->codes_capacity; i++) {
        InterpCode *code = I->codes[i];
        if (code == NULL) continue;
        for (int k = 0; k < code->op_count; k++) {
            InterpCall *call = code->ops[k].call;
            if (call) { free(call->args); free(call->values); free(call->types); free(call); }
        }
        free(code->ops);
        free(code);
    }
    free(I->codes);
    I->codes = NULL;
    I->codes_capacity = 0;
}

static int64_t interp_call(Interp *I, IrFunction *func, int64_t *args, int arg_count) {
    return interp_run(I, interp_code_of(I, func->global), args, arg_count);
}

// The functions by their addresses, for a call through a pointer: a hash table of their globals, linear probing. A C
// function is in it too, by the address of its code
static void interp_function_add(Interp *I, uint8_t *address, int global) {
    if (address == NULL) return;
    if ((I->function_count + 1) * 2 > I->function_capacity) {
        int        old_capacity = I->function_capacity;
        uintptr_t *old_keys     = I->function_keys;
        int       *old_globals  = I->function_globals;
        I->function_capacity = old_capacity ? old_capacity * 2 : 256;
        I->function_keys     = calloc(I->function_capacity, sizeof(uintptr_t));
        I->function_globals  = calloc(I->function_capacity, sizeof(int));
        I->function_count    = 0;
        for (int i = 0; i < old_capacity; i++) {
            if (old_keys[i]) interp_function_add(I, (uint8_t *) old_keys[i], old_globals[i]);
        }
        free(old_keys);
        free(old_globals);
    }
    uintptr_t mask = I->function_capacity - 1;
    uintptr_t at = interp_block_hash((uintptr_t) address) & mask;
    while (I->function_keys[at]) {
        if (I->function_keys[at] == (uintptr_t) address) return;   // The first global with the address keeps it
        at = (at + 1) & mask;
    }
    I->function_keys[at]    = (uintptr_t) address;
    I->function_globals[at] = global;
    I->function_count += 1;
}

static IrGlobal *interp_function_at(Interp *I, uint8_t *address) {
    if (I->function_capacity == 0 || address == NULL) return NULL;
    uintptr_t mask = I->function_capacity - 1;
    for (uintptr_t at = interp_block_hash((uintptr_t) address) & mask; I->function_keys[at]; at = (at + 1) & mask) {
        if (I->function_keys[at] == (uintptr_t) address) return I->module->globals.items[I->function_globals[at]];
    }
    return NULL;
}

// The code of the node of the tree at the address, or NULL
static Ast *interp_node_ast(Interp *I, uint8_t *address) {
    if (address == NULL || I->node_table_size == 0) return NULL;
    uintptr_t mask = I->node_table_size - 1;
    for (uintptr_t at = interp_block_hash((uintptr_t) address) & mask; I->node_table[at]; at = (at + 1) & mask) {
        if (I->node_addresses[I->node_table[at] - 1] == address) return I->node_asts[I->node_table[at] - 1];
    }
    return NULL;
}

// A function of std/prelude/compiler.sd that the compiler takes in place of the program, e.g compiler.reportInEval
static bool interp_is_compiler_function(Interp *I, IrFunction *func, const char *name) {
    if (func == NULL || I->parser == NULL || I->parser->compiler_file_path == NULL || func->source_file == NULL) return false;
    if (func->source_name == NULL || strstr(func->source_name, name) == NULL) return false;
    return strcmp(func->source_file, I->parser->compiler_file_path) == 0 || strstr(func->source_file, "compiler.sd") != NULL;
}

static bool interp_is_compiler_report(Interp *I, IrFunction *func) {
    return interp_is_compiler_function(I, func, "reportInEval");
}

// compiler.reportAt(at): where a report with null is, and an error of a check that fails: at a node of the tree, or
// where it was at first
static int64_t interp_report_at(Interp *I, int64_t *args) {
    Ast *at = interp_node_ast(I, (uint8_t *) args[0]);
    I->at = at ? at : I->at_first;
    return 0;
}

// compiler.reportInEval(kind, at, data, count): at a node of the tree of the call, or at the eval or the call
static int64_t interp_report(Interp *I, int64_t *args) {
    const char *labels[] = { LABEL_ERROR, LABEL_WARNING, LABEL_NOTE, LABEL_HINT };
    int64_t kind = args[0] >= 0 && args[0] < 4 ? args[0] : 0;
    Ast *at = interp_node_ast(I, (uint8_t *) args[1]);
    if (at == NULL) at = I->at;
    report_error_ast(I->parser, labels[kind], at, "%.*s", (int) args[3], (const char *) args[2]);
    if (kind == 0) I->reported_error = true;
    return 0;
}

static InterpCallKind interp_c_kind(const char *name) {
    if (strcmp(name, "runtime_compare_strings") == 0) return CALL_COMPARE_STRINGS;
    if (strcmp(name, "runtime_builtin_assert") == 0)  return CALL_ASSERT;
    if (strcmp(name, "exit") == 0 || strcmp(name, "_exit") == 0 || strcmp(name, "ExitProcess") == 0) return CALL_EXIT;
    if (strcmp(name, "abort") == 0)               return CALL_ABORT;
    // The key of the @threadLocal blocks (std/prelude/thread_blocks.sd): an eval has one thread, so one block
    if (strcmp(name, "pthread_key_create") == 0)  return CALL_KEY_CREATE;
    if (strcmp(name, "FlsAlloc") == 0)            return CALL_FLS_ALLOC;
    if (strcmp(name, "pthread_getspecific") == 0 || strcmp(name, "FlsGetValue") == 0) return CALL_GET_SPECIFIC;
    if (strcmp(name, "pthread_setspecific") == 0) return CALL_SET_SPECIFIC;
    if (strcmp(name, "FlsSetValue") == 0)         return CALL_FLS_SET;
    return CALL_C;
}

static int64_t interp_call_c(Interp *I, InterpCallKind kind, IrGlobal *global, InterpCall *c, int64_t *args) {
    switch (kind) {
    case CALL_COMPARE_STRINGS: return interp_compare_strings((uint8_t *) args[0], (uint8_t *) args[1]);
    case CALL_ASSERT:
        if ((args[0] & 0xff) == 0) interp_fail(I, "An assert failed in eval, at line %lld", (long long) args[2]);
        return 0;
    case CALL_EXIT:         interp_fail(I, "eval ended the program with exit(%lld)", (long long) args[0]);
    case CALL_ABORT:        interp_fail(I, "eval aborted");
    case CALL_KEY_CREATE:   if (args[0]) *(uint32_t *) args[0] = 1; return 0;
    case CALL_FLS_ALLOC:    return 1;
    case CALL_GET_SPECIFIC: return (int64_t) I->thread_block;
    case CALL_SET_SPECIFIC: I->thread_block = (void *) args[1]; return 0;
    case CALL_FLS_SET:      I->thread_block = (void *) args[1]; return 1;
    default:                return interp_call_c_function(I, global, c->call, args, c->types);
    }
}

#ifdef __GNUC__
__attribute__((noinline))
#endif
static int64_t interp_call_op(Interp *I, int64_t *regs, InterpCall *c) {
    int64_t args[64];
    if (c->kind == CALL_TOO_MANY) interp_fail(I, "eval can't make a call with more than 64 arguments");
    for (int i = 0; i < c->arg_count; i++) args[i] = c->args[i] >= 0 ? regs[c->args[i]] : c->values[i];
    switch (c->kind) {
    case CALL_FUNCTION:
        if (c->code == NULL) c->code = interp_code_of(I, c->global);
        return interp_run(I, c->code, args, c->arg_count);
    case CALL_REPORT:
        return interp_report(I, args);
    case CALL_REPORT_AT:
        return interp_report_at(I, args);
    case CALL_POINTER: {
        if (c->last && (uint8_t *) regs[c->callee] == c->last) return interp_run(I, c->code, args, c->arg_count);
        IrGlobal *global = interp_function_at(I, (uint8_t *) regs[c->callee]);
        if (global == NULL) interp_fail(I, "eval called a pointer that isn't a function");
        if (global->kind == IR_GLOBAL_FUNCTION) {
            if (interp_is_compiler_report(I, global->function) && c->arg_count == 4) return interp_report(I, args);
            c->code = interp_code_of(I, global->index);
            c->last = (uint8_t *) regs[c->callee];
            return interp_run(I, c->code, args, c->arg_count);
        }
        return interp_call_c(I, interp_c_kind(global->name), global, c, args);
    }
    default:
        return interp_call_c(I, c->kind, I->module->globals.items[c->global], c, args);
    }
}

// Memory for the frame of a call, on the stack of the interpreter, which is given back when the call returns. It isn't
// zeroed: the IR writes each value before it reads it, as in a native frame. On the heap when the stack is full
static void *interp_frame_allocate(Interp *I, int64_t size, bool *heap) {
    size = (size + 15) & ~(int64_t) 15;
    if (I->stack == NULL) {
        I->stack_capacity = 8 << 20;
        I->stack = malloc(I->stack_capacity);
    }
    if (I->stack && I->stack_top + size <= I->stack_capacity) {
        uint8_t *memory = I->stack + I->stack_top;
        I->stack_top += size;
        *heap = false;
        return memory;
    }
    *heap = true;
    return calloc(1, size);
}

// An operation of the IR that the loop doesn't have a code of its own for
static void interp_generic(Interp *I, const InterpOp *op, int64_t *regs) {
#define GENERIC_FAIL(...) do { I->line = op->line; interp_fail(I, __VA_ARGS__); } while (0)
    IrType  type = op->type, from = op->src_type;
    int64_t a = op->a >= 0 ? regs[op->a] : 0;
    int64_t b = op->b >= 0 ? regs[op->b] : 0;
    int64_t value = 0;
    switch (op->irop) {
    case IR_SDIV:
        if (b == 0) GENERIC_FAIL("eval divided by zero");
        value = (b == -1) ? interp_canonical(type, (int64_t)(0 - (uint64_t) a)) : interp_canonical(type, a / b);
        break;
    case IR_SREM:
        if (b == 0) GENERIC_FAIL("eval divided by zero");
        value = (b == -1) ? 0 : interp_canonical(type, a % b);
        break;
    case IR_UDIV:
        if (interp_unsigned_bits(type, b) == 0) GENERIC_FAIL("eval divided by zero");
        value = interp_canonical(type, (int64_t)(interp_unsigned_bits(type, a) / interp_unsigned_bits(type, b)));
        break;
    case IR_UREM:
        if (interp_unsigned_bits(type, b) == 0) GENERIC_FAIL("eval divided by zero");
        value = interp_canonical(type, (int64_t)(interp_unsigned_bits(type, a) % interp_unsigned_bits(type, b)));
        break;
    case IR_SHL:  value = interp_canonical(type, (int64_t)((uint64_t) a << ((uint64_t) b & (interp_type_width(type) - 1)))); break;
    case IR_LSHR: value = interp_canonical(type, (int64_t)(interp_unsigned_bits(type, a) >> ((uint64_t) b & (interp_type_width(type) - 1)))); break;
    case IR_ASHR: value = interp_canonical(type, a >> ((uint64_t) b & (interp_type_width(type) - 1))); break;
    case IR_NEG:  value = interp_canonical(type, (int64_t)(0 - (uint64_t) a)); break;
    case IR_NOT:  value = interp_canonical(type, ~a); break;

    case IR_FADD: value = interp_make_float(type, interp_get_float(type, a) + interp_get_float(type, b)); break;
    case IR_FSUB: value = interp_make_float(type, interp_get_float(type, a) - interp_get_float(type, b)); break;
    case IR_FMUL: value = interp_make_float(type, interp_get_float(type, a) * interp_get_float(type, b)); break;
    case IR_FDIV: value = interp_make_float(type, interp_get_float(type, a) / interp_get_float(type, b)); break;
    case IR_FNEG: value = interp_make_float(type, -interp_get_float(type, a)); break;

    case IR_ICMP: {
        uint64_t ua = interp_unsigned_bits(type, a), ub = interp_unsigned_bits(type, b);
        int64_t  sa = interp_canonical(type, a),     sb = interp_canonical(type, b);
        switch (op->cmp) {
        case IR_CMP_EQ:  value = ua == ub; break;
        case IR_CMP_NE:  value = ua != ub; break;
        case IR_CMP_SLT: value = sa <  sb; break;
        case IR_CMP_SLE: value = sa <= sb; break;
        case IR_CMP_SGT: value = sa >  sb; break;
        case IR_CMP_SGE: value = sa >= sb; break;
        case IR_CMP_ULT: value = ua <  ub; break;
        case IR_CMP_ULE: value = ua <= ub; break;
        case IR_CMP_UGT: value = ua >  ub; break;
        case IR_CMP_UGE: value = ua >= ub; break;
        default: GENERIC_FAIL("Compiler Error: a float comparison in an icmp in eval");
        }
        break;
    }
    case IR_FCMP: {
        double fa = interp_get_float(type, a), fb = interp_get_float(type, b);
        bool unordered = isnan(fa) || isnan(fb);
        switch (op->cmp) {
        case IR_CMP_OEQ: value = !unordered && fa == fb; break;
        case IR_CMP_UNE: value = unordered || fa != fb; break;
        case IR_CMP_OLT: value = !unordered && fa <  fb; break;
        case IR_CMP_OLE: value = !unordered && fa <= fb; break;
        case IR_CMP_OGT: value = !unordered && fa >  fb; break;
        case IR_CMP_OGE: value = !unordered && fa >= fb; break;
        default: GENERIC_FAIL("Compiler Error: an integer comparison in an fcmp in eval");
        }
        break;
    }

    case IR_SEXT:   value = interp_canonical(type, interp_canonical(from, a)); break;
    case IR_ZEXT:   value = interp_canonical(type, (int64_t) interp_unsigned_bits(from, a)); break;
    case IR_TRUNC:  value = interp_canonical(type, a); break;
    case IR_SITOFP: value = interp_make_float(type, (double) interp_canonical(from, a)); break;
    case IR_UITOFP: value = interp_make_float(type, (double) interp_unsigned_bits(from, a)); break;
    case IR_FPTOSI: value = interp_canonical(type, (int64_t) interp_get_float(from, a)); break;
    case IR_FPTOUI: value = interp_canonical(type, (int64_t)(uint64_t) interp_get_float(from, a)); break;
    case IR_FPEXT:
    case IR_FPTRUNC: value = interp_make_float(type, interp_get_float(from, a)); break;
    case IR_BITCAST:
        if (ir_type_is_float(type) || ir_type_is_float(from)) value = (int64_t) interp_unsigned_bits(ir_type_size(type) == 4 ? IR_I32 : IR_I64, a);
        else value = interp_canonical(type, a);
        if (!ir_type_is_float(type)) value = interp_canonical(type, value);
        break;
    default:
        GENERIC_FAIL("Compiler Error: eval can't run the IR operation %d", op->irop);
    }
    if (op->dst >= 0) regs[op->dst] = value;
#undef GENERIC_FAIL
}

#if defined(__GNUC__) || defined(__clang__)
#define INTERP_THREADED 1
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#else
#define INTERP_THREADED 0
#endif

static int64_t interp_run(Interp *I, InterpCode *code, int64_t *args, int arg_count) {
    IrFunction *func = code->func;
    if (++I->depth > INTERP_MAX_DEPTH) interp_fail(I, "eval called more than %d functions in each other, e.g a recursion that doesn't end", INTERP_MAX_DEPTH);
    if (arg_count != func->params.count) interp_fail(I, "Compiler Error: %s got %d arguments in eval, and takes %d", func->name, arg_count, func->params.count);
    IrFunction *saved_current = I->current;
    I->current = func;

    int64_t  stack_top = I->stack_top;
    bool     heap;
    uint8_t *frame = interp_frame_allocate(I, code->frame_size, &heap);
    int64_t *regs  = (int64_t *) frame;
    uint8_t *fp    = frame + code->slot_base;
    for (int i = 0; i < arg_count; i++) regs[func->params.items[i]] = args[i];

    const InterpOp *ops = code->ops, *pc = ops;
    int64_t result = 0;
    int64_t steps  = I->steps;   // Kept here, and in I while it calls
    int64_t limit  = eval_step_limit > 0 ? eval_step_limit : INT64_MAX;

    // Each operation goes right to the next one's code: a jump of its own, which the processor predicts better than the
    // one of a switch. Without labels as values (MSVC), the switch
#if INTERP_THREADED
    static const void *const dispatch[OP_COUNT] = {
#define INTERP_OPCODE_LABEL(name) [name] = &&L_##name,
        INTERP_OPCODES(INTERP_OPCODE_LABEL)
#undef INTERP_OPCODE_LABEL
    };
#define CASE(name)  case name: L_##name:
#define DISPATCH()  goto *dispatch[pc->code]
#else
#define CASE(name)  case name:
#define DISPATCH()  continue
#endif

#define FAIL(...)   do { I->line = pc->line; interp_fail(I, __VA_ARGS__); } while (0)
#define GO(t, n)    do { pc = ops + (t); DISPATCH(); } while (0)
#define BRANCH(c)   do { if (c) GO(pc->target, pc->steps); else GO(pc->target2, pc->steps2); } while (0)
#define NEXT(stmt)  { stmt; pc++; DISPATCH(); }
#define AT_R        uint8_t *p = (uint8_t *) regs[pc->a] + pc->imm
#define AT_F        uint8_t *p = fp + pc->imm
#define AT_A        uint8_t *p = (uint8_t *)(intptr_t) pc->imm
#define AT_X        uint8_t *p = (uint8_t *)(intptr_t)((uint64_t) regs[pc->a] + (uint64_t) regs[pc->b] + (uint64_t) pc->imm)
#define READ_CHECK  if ((uintptr_t) p < 4096) FAIL("eval read through a null pointer")
#define WRITE_CHECK if ((uintptr_t) p < 4096) FAIL("eval wrote through a null pointer")
#define LOADS(M, AT, CHECK) \
    CASE(OP_LD8_##M)   { AT; CHECK; regs[pc->dst] = *(int8_t *) p; pc++; DISPATCH(); } \
    CASE(OP_LD16_##M)  { AT; CHECK; int16_t  v; memcpy(&v, p, 2); regs[pc->dst] = v; pc++; DISPATCH(); } \
    CASE(OP_LD32_##M)  { AT; CHECK; int32_t  v; memcpy(&v, p, 4); regs[pc->dst] = v; pc++; DISPATCH(); } \
    CASE(OP_LD64_##M)  { AT; CHECK; int64_t  v; memcpy(&v, p, 8); regs[pc->dst] = v; pc++; DISPATCH(); } \
    CASE(OP_LDF32_##M) { AT; CHECK; uint32_t v; memcpy(&v, p, 4); regs[pc->dst] = v; pc++; DISPATCH(); }
#define STORES(M, AT, CHECK) \
    CASE(OP_ST8_##M)   { AT; CHECK; *p = (uint8_t) regs[pc->b]; pc++; DISPATCH(); } \
    CASE(OP_ST16_##M)  { AT; CHECK; int16_t v = (int16_t) regs[pc->b]; memcpy(p, &v, 2); pc++; DISPATCH(); } \
    CASE(OP_ST32_##M)  { AT; CHECK; int32_t v = (int32_t) regs[pc->b]; memcpy(p, &v, 4); pc++; DISPATCH(); } \
    CASE(OP_ST64_##M)  { AT; CHECK; memcpy(p, &regs[pc->b], 8); pc++; DISPATCH(); }
#define A           regs[pc->a]
#define B           regs[pc->b]
#define UA          ((uint64_t) regs[pc->a])
#define UB          ((uint64_t) regs[pc->b])
#define UI          ((uint64_t) pc->imm)

    for (;;) {
        switch (pc->code) {
        CASE(OP_CONST)  NEXT(regs[pc->dst] = pc->imm)
        CASE(OP_COPY)   NEXT(regs[pc->dst] = A)
        CASE(OP_FRAME)  NEXT(regs[pc->dst] = (int64_t)(fp + pc->imm))
        CASE(OP_FAIL_GLOBAL) FAIL("eval uses '%s', which isn't in the compiler", I->module->globals.items[pc->imm]->name);
        CASE(OP_NO_END)      FAIL("Compiler Error: a block without an end in eval");

        LOADS(R, AT_R, READ_CHECK)
        LOADS(F, AT_F, (void) 0)
        LOADS(A, AT_A, (void) 0)
        LOADS(X, AT_X, READ_CHECK)
        STORES(R, AT_R, WRITE_CHECK)
        STORES(F, AT_F, (void) 0)
        STORES(A, AT_A, (void) 0)
        CASE(OP_MEMCPY) {
            uint8_t *to = (uint8_t *) A, *from = (uint8_t *) B;
            uint64_t x, y;
            switch (pc->imm) {
            case 0:  break;
            case 8:  memcpy(&x, from, 8); memcpy(to, &x, 8); break;
            case 16: memcpy(&x, from, 8); memcpy(&y, from + 8, 8); memcpy(to, &x, 8); memcpy(to + 8, &y, 8); break;
            default: memmove(to, from, (size_t) pc->imm); break;
            }
            pc++;
            DISPATCH();
        }
        CASE(OP_MEMSET) NEXT(if (pc->imm) memset((void *) A, (int)(uint8_t) pc->imm2, (size_t) pc->imm))

        CASE(OP_ADD_64)  NEXT(regs[pc->dst] = (int64_t)(UA + UB))
        CASE(OP_ADD_32)  NEXT(regs[pc->dst] = (int32_t)(uint32_t)(UA + UB))
        CASE(OP_ADD_N)   NEXT(regs[pc->dst] = interp_canonical(pc->type, (int64_t)(UA + UB)))
        CASE(OP_ADDI_64) NEXT(regs[pc->dst] = (int64_t)(UA + UI))
        CASE(OP_ADDI_32) NEXT(regs[pc->dst] = (int32_t)(uint32_t)(UA + UI))
        CASE(OP_ADDI_N)  NEXT(regs[pc->dst] = interp_canonical(pc->type, (int64_t)(UA + UI)))
        CASE(OP_SUB_64)  NEXT(regs[pc->dst] = (int64_t)(UA - UB))
        CASE(OP_SUB_32)  NEXT(regs[pc->dst] = (int32_t)(uint32_t)(UA - UB))
        CASE(OP_SUB_N)   NEXT(regs[pc->dst] = interp_canonical(pc->type, (int64_t)(UA - UB)))
        CASE(OP_MUL_64)  NEXT(regs[pc->dst] = (int64_t)(UA * UB))
        CASE(OP_MUL_32)  NEXT(regs[pc->dst] = (int32_t)(uint32_t)(UA * UB))
        CASE(OP_MUL_N)   NEXT(regs[pc->dst] = interp_canonical(pc->type, (int64_t)(UA * UB)))
        CASE(OP_MULI_64) NEXT(regs[pc->dst] = (int64_t)(UA * UI))
        CASE(OP_MULI_32) NEXT(regs[pc->dst] = (int32_t)(uint32_t)(UA * UI))
        CASE(OP_MULI_N)  NEXT(regs[pc->dst] = interp_canonical(pc->type, (int64_t)(UA * UI)))
        CASE(OP_AND)     NEXT(regs[pc->dst] = A & B)
        CASE(OP_ANDI)    NEXT(regs[pc->dst] = A & pc->imm)
        CASE(OP_OR)      NEXT(regs[pc->dst] = A | B)
        CASE(OP_ORI)     NEXT(regs[pc->dst] = A | pc->imm)
        CASE(OP_XOR)     NEXT(regs[pc->dst] = A ^ B)
        CASE(OP_XORI)    NEXT(regs[pc->dst] = A ^ pc->imm)
        CASE(OP_ZEXT8)   NEXT(regs[pc->dst] = (uint8_t) A)
        CASE(OP_ZEXT16)  NEXT(regs[pc->dst] = (uint16_t) A)
        CASE(OP_ZEXT32)  NEXT(regs[pc->dst] = (uint32_t) A)
        CASE(OP_TRUNC8)  NEXT(regs[pc->dst] = (int8_t) A)
        CASE(OP_TRUNC16) NEXT(regs[pc->dst] = (int16_t) A)
        CASE(OP_TRUNC32) NEXT(regs[pc->dst] = (int32_t) A)

        // A register is kept sign extended, which keeps the order of unsigned numbers of the same width
        CASE(OP_EQ)   NEXT(regs[pc->dst] = A == B)
        CASE(OP_NE)   NEXT(regs[pc->dst] = A != B)
        CASE(OP_SLT)  NEXT(regs[pc->dst] = A <  B)
        CASE(OP_SLE)  NEXT(regs[pc->dst] = A <= B)
        CASE(OP_SGT)  NEXT(regs[pc->dst] = A >  B)
        CASE(OP_SGE)  NEXT(regs[pc->dst] = A >= B)
        CASE(OP_ULT)  NEXT(regs[pc->dst] = UA <  UB)
        CASE(OP_ULE)  NEXT(regs[pc->dst] = UA <= UB)
        CASE(OP_UGT)  NEXT(regs[pc->dst] = UA >  UB)
        CASE(OP_UGE)  NEXT(regs[pc->dst] = UA >= UB)
        CASE(OP_EQI)  NEXT(regs[pc->dst] = A == pc->imm)
        CASE(OP_NEI)  NEXT(regs[pc->dst] = A != pc->imm)
        CASE(OP_SLTI) NEXT(regs[pc->dst] = A <  pc->imm)
        CASE(OP_SLEI) NEXT(regs[pc->dst] = A <= pc->imm)
        CASE(OP_SGTI) NEXT(regs[pc->dst] = A >  pc->imm)
        CASE(OP_SGEI) NEXT(regs[pc->dst] = A >= pc->imm)
        CASE(OP_ULTI) NEXT(regs[pc->dst] = UA <  UI)
        CASE(OP_ULEI) NEXT(regs[pc->dst] = UA <= UI)
        CASE(OP_UGTI) NEXT(regs[pc->dst] = UA >  UI)
        CASE(OP_UGEI) NEXT(regs[pc->dst] = UA >= UI)

        CASE(OP_GENERIC) NEXT(interp_generic(I, pc, regs))
        CASE(OP_CALL) {
            I->line  = pc->line;
            I->steps = steps;
            int64_t value = interp_call_op(I, regs, pc->call);
            steps = I->steps;
            if (pc->dst >= 0) regs[pc->dst] = value;
            pc++;
            DISPATCH();
        }

        CASE(OP_JMP)    GO(pc->target, pc->steps);
        CASE(OP_BR)     BRANCH(A & 0xff);
        CASE(OP_BEQ)    BRANCH(A == B);
        CASE(OP_BNE)    BRANCH(A != B);
        CASE(OP_BSLT)   BRANCH(A <  B);
        CASE(OP_BSLE)   BRANCH(A <= B);
        CASE(OP_BSGT)   BRANCH(A >  B);
        CASE(OP_BSGE)   BRANCH(A >= B);
        CASE(OP_BULT)   BRANCH(UA <  UB);
        CASE(OP_BULE)   BRANCH(UA <= UB);
        CASE(OP_BUGT)   BRANCH(UA >  UB);
        CASE(OP_BUGE)   BRANCH(UA >= UB);
        CASE(OP_BEQI)   BRANCH(A == pc->imm);
        CASE(OP_BNEI)   BRANCH(A != pc->imm);
        CASE(OP_BSLTI)  BRANCH(A <  pc->imm);
        CASE(OP_BSLEI)  BRANCH(A <= pc->imm);
        CASE(OP_BSGTI)  BRANCH(A >  pc->imm);
        CASE(OP_BSGEI)  BRANCH(A >= pc->imm);
        CASE(OP_BULTI)  BRANCH(UA <  UI);
        CASE(OP_BULEI)  BRANCH(UA <= UI);
        CASE(OP_BUGTI)  BRANCH(UA >  UI);
        CASE(OP_BUGEI)  BRANCH(UA >= UI);
        CASE(OP_BRANGE) BRANCH(A >= pc->imm && A <= pc->imm2);
        CASE(OP_RET)    result = pc->a >= 0 ? A : 0; goto done;
        CASE(OP_LOOP) {
            if ((steps += pc->steps) > limit) { I->steps = steps; FAIL("eval ran too long for the editor (more than %lld instructions); a build runs it as long as it takes", (long long) limit); }
            pc = ops + pc->target;
            DISPATCH();
        }
        CASE(OP_ADDI_CK32) { int64_t v = (int64_t)(UA + UI); if (v != (int32_t) v) GO(pc->target2, 0); regs[pc->dst] = v; pc++; DISPATCH(); }
        CASE(OP_ADD_CK32)  { int64_t v = (int64_t)(UA + UB); if (v != (int32_t) v) GO(pc->target2, 0); regs[pc->dst] = v; pc++; DISPATCH(); }
        CASE(OP_ADDI_CK64) { uint64_t v = UA + UI; if ((int64_t)((UA ^ v) & (UI ^ v)) < 0) GO(pc->target2, 0); regs[pc->dst] = (int64_t) v; pc++; DISPATCH(); }
        CASE(OP_STREQ) NEXT(regs[pc->dst] = interp_compare_strings((uint8_t *)(pc->a >= 0 ? A : pc->imm), (uint8_t *)(pc->b >= 0 ? B : pc->imm2)))
        CASE(OP_ADD_CK64)  { uint64_t v = UA + UB; if ((int64_t)((UA ^ v) & (UB ^ v)) < 0) GO(pc->target2, 0); regs[pc->dst] = (int64_t) v; pc++; DISPATCH(); }

        default:
#if INTERP_THREADED
        L_OP_DEAD:
#endif
            FAIL("Compiler Error: eval can't run the operation %d", pc->code);
        }
    }
done:
    I->steps = steps;
#undef CASE
#undef DISPATCH
#undef FAIL
#undef GO
#undef BRANCH
#undef NEXT
#undef AT_R
#undef AT_F
#undef AT_A
#undef AT_X
#undef READ_CHECK
#undef WRITE_CHECK
#undef LOADS
#undef STORES
#undef A
#undef B
#undef UA
#undef UB
#undef UI
    if (heap) free(frame);
    I->stack_top = stack_top;
    I->depth -= 1;
    I->current = saved_current;
    return result;
}

#if INTERP_THREADED
#pragma GCC diagnostic pop
#endif

//
// The translation
//

#define INTERP_NO_FRAME INT32_MIN

typedef struct InterpUse {
    int block;
    int at;            // The instruction, or the count of them for the end of the block
} InterpUse;

typedef struct InterpTranslator {
    Interp      *I;
    IrFunction  *func;
    int          vregs;
    int          regs;           // The vregs, the slots that are registers, and one for values that aren't used
    int          scratch;
    IrInst     **def;            // The instruction of each vreg, NULL for a parameter
    int         *def_block;
    int         *def_at;
    int         *use_start;      // The uses of vreg v: uses[use_start[v] .. use_start[v + 1]]
    InterpUse   *uses;
    int         *slot_reg;       // The register of a slot that is one, or -1
    IrType      *slot_type;
    int         *slot_offset;    // From the frame's slots
    int         *moved;          // A vreg that is written right into the register of a slot it is stored to: the register, or -1
    bool        *aliased;        // A load of a slot that is a register, whose uses read the register itself
    uint8_t    **dropped;        // Of each block: the stores of moved vregs
    int         *block_of_id;    // The place of a block in the layout, by its id

    // While the operations are made
    int         *rd;             // The register a vreg is read from
    bool        *known;          // A vreg whose value is known_value
    int64_t     *known_value;
    int         *frame;          // A vreg that is an address in the frame: its offset from the slots, or INTERP_NO_FRAME
    IrArray(InterpOp) ops;
    int         *block_first;    // The first operation of each block
    int         *block_term;     // Its last, the one of its terminator
    int          line;
} InterpTranslator;

static bool interp_same_class(IrType x, IrType y) {
    return x == y || ((x == IR_I64 || x == IR_PTR) && (y == IR_I64 || y == IR_PTR));
}

// The vregs an instruction reads, into out (room for 3 and its arguments): their count
static int interp_inst_reads(IrInst *inst, int *out) {
    int n = 0;
    if (inst->op == IR_CALL) {
        IrCall *call = inst->call;
        if (call->callee_kind == IR_CALLEE_VREG) out[n++] = call->callee;
        for (int i = 0; i < call->arg_count; i++) out[n++] = call->args[i];
        return n;
    }
    if (inst->a >= 0) out[n++] = inst->a;
    if (inst->b >= 0) out[n++] = inst->b;
    if ((inst->op == IR_LOAD || inst->op == IR_STORE) && inst->addr.kind == IR_ADDR_VREG) out[n++] = inst->addr.base;
    return n;
}

static bool interp_def_constant(InterpTranslator *T, int vreg, int64_t value) {
    IrInst *def = vreg >= 0 ? T->def[vreg] : NULL;
    return def && def->op == IR_CONST && interp_canonical(def->type, def->imm) == value;
}

// The vreg whose value an instruction has, e.g of a sign extension (a register is kept sign extended) or of x * 1, or -1
static int interp_same_value(InterpTranslator *T, IrInst *inst) {
    switch (inst->op) {
    case IR_COPY:
    case IR_SEXT:
        return inst->a;
    case IR_BITCAST:
        return !ir_type_is_float(inst->type) && !ir_type_is_float(ir_vreg_type(T->func, inst->a)) ? inst->a : -1;
    case IR_TRUNC:
        return inst->type == IR_I64 || inst->type == IR_PTR ? inst->a : -1;
    case IR_MUL:
        if (interp_def_constant(T, inst->b, 1)) return inst->a;
        if (interp_def_constant(T, inst->a, 1)) return inst->b;
        return -1;
    case IR_ADD:
    case IR_PTR_ADD:
    case IR_OR:
    case IR_XOR:
        if (interp_def_constant(T, inst->b, 0)) return inst->a;
        if (inst->op != IR_PTR_ADD && interp_def_constant(T, inst->a, 0)) return inst->b;
        return -1;
    case IR_SUB:
        return interp_def_constant(T, inst->b, 0) ? inst->a : -1;
    default:
        return -1;
    }
}

static IrInst *interp_inst_at(InterpTranslator *T, InterpUse use) {
    IrBlock *block = T->func->blocks.items[use.block];
    return use.at < block->insts.count ? &block->insts.items[use.at] : NULL;
}

static int interp_promoted_slot(InterpTranslator *T, IrInst *inst);

// Where the register of the slot is first written in the block from 'from' on: at its store, or at the value that is put
// right in it (moved). The end of the block, where its terminator reads, when it isn't
static int interp_slot_written(InterpTranslator *T, int b, int slot, int from) {
    IrBlock *block = T->func->blocks.items[b];
    for (int q = from; q < block->insts.count; q++) {
        IrInst *store = &block->insts.items[q];
        if (store->op != IR_STORE || interp_promoted_slot(T, store) != slot) continue;
        return T->dropped[b][q] ? T->def_at[store->a] : q;
    }
    return block->insts.count;
}

// If each read of the vreg, and of the vregs of the same value, comes before the register of the slot is written again: in
// the block, after 'from' and at 'to' at the latest, or in a block that only the block goes to, when the block doesn't
// write it (e.g the block after the check for an overflow)
static bool interp_uses_within(InterpTranslator *T, int vreg, int slot, int block, int from, int to, int depth) {
    if (depth > 16) return false;
    IrBlock *here = T->func->blocks.items[block];
    for (int u = T->use_start[vreg]; u < T->use_start[vreg + 1]; u++) {
        InterpUse use = T->uses[u];
        if (use.block == block) {
            if (use.at <= from || use.at > to) return false;
        } else {
            IrBlock *there = T->func->blocks.items[use.block];
            // It is translated after the block, so the register is known there
            if (to < here->insts.count || use.block < block || there->preds.count != 1 || there->preds.items[0] != here) return false;
            if (use.at > interp_slot_written(T, use.block, slot, 0)) return false;
        }
        IrInst *user = interp_inst_at(T, use);
        if (user && user->dst >= 0 && T->moved[user->dst] < 0 && interp_same_value(T, user) == vreg) {
            if (!interp_uses_within(T, user->dst, slot, block, from, to, depth + 1)) return false;
        }
    }
    return true;
}

static int interp_promoted_slot(InterpTranslator *T, IrInst *inst) {
    if ((inst->op != IR_LOAD && inst->op != IR_STORE) || inst->addr.kind != IR_ADDR_SLOT) return -1;
    return T->slot_reg[inst->addr.base] >= 0 ? inst->addr.base : -1;
}

static void interp_analyze(InterpTranslator *T) {
    IrFunction *func = T->func;
    int nv = T->vregs, ns = func->slots.count, nb = func->blocks.count;

    // Where each vreg is made and read
    T->def       = calloc(nv + 1, sizeof(IrInst *));
    T->def_block = calloc(nv + 1, sizeof(int));
    T->def_at    = calloc(nv + 1, sizeof(int));
    T->use_start = calloc(nv + 2, sizeof(int));
    int max_reads = 4;
    for (int b = 0; b < nb; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op == IR_CALL && inst->call->arg_count + 4 > max_reads) max_reads = inst->call->arg_count + 4;
        }
    }
    int *reads = malloc(max_reads * sizeof(int));
    for (int pass = 0; pass < 2; pass++) {
        int *fill = pass ? calloc(nv + 1, sizeof(int)) : NULL;
        for (int b = 0; b < nb; b++) {
            IrBlock *block = func->blocks.items[b];
            for (int i = 0; i <= block->insts.count; i++) {
                int n = 0;
                if (i < block->insts.count) {
                    IrInst *inst = &block->insts.items[i];
                    if (pass == 0 && inst->dst >= 0 && inst->dst < nv) { T->def[inst->dst] = inst; T->def_block[inst->dst] = b; T->def_at[inst->dst] = i; }
                    n = interp_inst_reads(inst, reads);
                } else if (block->term.kind == IR_TERM_BR) {
                    reads[n++] = block->term.cond;
                } else if (block->term.kind == IR_TERM_RET && block->term.value >= 0) {
                    reads[n++] = block->term.value;
                }
                for (int r = 0; r < n; r++) {
                    int v = reads[r];
                    if (v < 0 || v >= nv) continue;
                    if (pass == 0) T->use_start[v + 1] += 1;
                    else T->uses[T->use_start[v] + fill[v]++] = (InterpUse){ b, i };
                }
            }
        }
        if (pass == 0) {
            for (int v = 0; v < nv; v++) T->use_start[v + 1] += T->use_start[v];
            T->uses = malloc((T->use_start[nv] + 1) * sizeof(InterpUse));
        }
        free(fill);
    }
    free(reads);

    // The slots that are registers: each read and write of it is of the whole slot, and its address isn't taken
    T->slot_reg  = malloc((ns + 1) * sizeof(int));
    T->slot_type = malloc((ns + 1) * sizeof(IrType));
    bool *keep   = calloc(ns + 1, sizeof(bool));
    for (int s = 0; s < ns; s++) T->slot_type[s] = IR_VOID;
    for (int b = 0; b < nb; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op == IR_SLOT_ADDR && inst->imm >= 0 && inst->imm < ns) keep[inst->imm] = true;
            if ((inst->op != IR_LOAD && inst->op != IR_STORE) || inst->addr.kind != IR_ADDR_SLOT) continue;
            int s = inst->addr.base;
            if (inst->addr.offset != 0 || ir_type_size(inst->type) != func->slots.items[s].size) keep[s] = true;
            else if (T->slot_type[s] == IR_VOID) T->slot_type[s] = inst->type;
            else if (!interp_same_class(T->slot_type[s], inst->type)) keep[s] = true;
        }
    }
    T->regs = nv;
    for (int s = 0; s < ns; s++) T->slot_reg[s] = !keep[s] && T->slot_type[s] != IR_VOID ? T->regs++ : -1;
    T->scratch = T->regs++;
    free(keep);

    // A store of a value into a slot that is a register, right after the value is made: the value is made in the register
    T->moved   = malloc((nv + 1) * sizeof(int));
    T->aliased = calloc(nv + 1, sizeof(bool));
    T->dropped = calloc(nb + 1, sizeof(uint8_t *));
    for (int v = 0; v < nv; v++) T->moved[v] = -1;
    for (int b = 0; b < nb; b++) {
        IrBlock *block = func->blocks.items[b];
        T->dropped[b] = calloc(block->insts.count + 1, 1);
        for (int q = 0; q < block->insts.count; q++) {
            IrInst *store = &block->insts.items[q];
            if (store->op != IR_STORE) continue;
            int s = interp_promoted_slot(T, store);
            int v = store->a;
            if (s < 0 || v < 0 || v >= nv || T->def[v] == NULL || T->def_block[v] != b) continue;
            if (T->use_start[v + 1] - T->use_start[v] != 1) continue;
            IrInst *def = T->def[v];
            if (def->op == IR_CALL || !interp_same_class(ir_vreg_type(func, v), store->type)) continue;
            bool clean = true;
            for (int p = T->def_at[v] + 1; p < q && clean; p++) {
                if (interp_promoted_slot(T, &block->insts.items[p]) == s) clean = false;
            }
            if (!clean) continue;
            T->moved[v] = T->slot_reg[s];
            T->dropped[b][q] = 1;
        }
    }

    // A load of a slot that is a register, whose uses come before the register is written again: they read the register
    for (int b = 0; b < nb; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int p = 0; p < block->insts.count; p++) {
            IrInst *load = &block->insts.items[p];
            if (load->op != IR_LOAD || load->dst < 0 || T->moved[load->dst] >= 0) continue;
            int s = interp_promoted_slot(T, load);
            if (s < 0) continue;
            int written = interp_slot_written(T, b, s, p + 1);
            T->aliased[load->dst] = interp_uses_within(T, load->dst, s, b, p, written, 0);
        }
    }
}

static void interp_emit(InterpTranslator *T, InterpOp op) {
    op.line = T->line;
    ir_array_push(T->ops, op);
}

static int interp_width_code(IrType type, int code_64, int code_32, int code_n) {
    if (type == IR_I64 || type == IR_PTR) return code_64;
    if (type == IR_I32) return code_32;
    return code_n;
}

static int64_t interp_fold(IrOp op, IrType type, int64_t a, int64_t b) {
    uint64_t ua = (uint64_t) a, ub = (uint64_t) b;
    switch (op) {
    case IR_ADD: case IR_PTR_ADD: return interp_canonical(type, (int64_t)(ua + ub));
    case IR_SUB: return interp_canonical(type, (int64_t)(ua - ub));
    case IR_MUL: return interp_canonical(type, (int64_t)(ua * ub));
    case IR_AND: return a & b;
    case IR_OR:  return a | b;
    case IR_XOR: return interp_canonical(type, a ^ b);
    default:     return 0;
    }
}

static bool interp_compare(int index, int64_t a, int64_t b) {
    uint64_t ua = (uint64_t) a, ub = (uint64_t) b;
    switch (index) {
    case 0: return a == b;   case 1: return a != b;
    case 2: return a <  b;   case 3: return a <= b;
    case 4: return a >  b;   case 5: return a >= b;
    case 6: return ua <  ub; case 7: return ua <= ub;
    case 8: return ua >  ub; default: return ua >= ub;
    }
}

// Where an address is: the mode of the operation (0 a register, 1 the frame, 2 no base), and its base and immediate.
// False when it is a global that isn't in the compiler
static bool interp_address(InterpTranslator *T, IrAddr addr, int *mode, int *base, int64_t *imm) {
    *base = -1;
    switch (addr.kind) {
    case IR_ADDR_SLOT:
        *mode = 1; *imm = (int64_t) T->slot_offset[addr.base] + addr.offset;
        return true;
    case IR_ADDR_GLOBAL: {
        uint8_t *address = T->I->addresses[addr.base];
        if (address == NULL) return false;
        *mode = 2; *imm = (int64_t)(intptr_t)(address + addr.offset);
        return true;
    }
    default: {
        int v = addr.base;
        if (T->frame[v] != INTERP_NO_FRAME) { *mode = 1; *imm = (int64_t) T->frame[v] + addr.offset; return true; }
        if (T->known[v] && (uint64_t) T->known_value[v] >= 4096) { *mode = 2; *imm = T->known_value[v] + addr.offset; return true; }
        *mode = 0; *base = T->rd[v]; *imm = addr.offset;
        return true;
    }
    }
}

static int interp_load_code(IrType type, int mode) {
    int code;
    switch (type) {
    case IR_I8:  code = OP_LD8_R;   break;
    case IR_I16: code = OP_LD16_R;  break;
    case IR_I32: code = OP_LD32_R;  break;
    case IR_F32: code = OP_LDF32_R; break;
    default:     code = OP_LD64_R;  break;
    }
    return code + mode * (OP_LD8_F - OP_LD8_R);
}

static int interp_store_code(IrType type, int mode) {
    int code;
    switch (ir_type_size(type)) {
    case 1:  code = OP_ST8_R;  break;
    case 2:  code = OP_ST16_R; break;
    case 4:  code = OP_ST32_R; break;
    default: code = OP_ST64_R; break;
    }
    return code + mode * (OP_ST8_F - OP_ST8_R);
}

// The value of the vreg is the one of another: it is read where that one is, or copied into the register it is moved to
static void interp_same(InterpTranslator *T, int dst, int src) {
    if (T->moved[dst] >= 0) {
        InterpOp op = { .dst = T->moved[dst], .a = -1, .b = -1 };
        if (T->known[src]) { op.code = OP_CONST; op.imm = T->known_value[src]; }
        else               { op.code = OP_COPY;  op.a = T->rd[src]; }
        interp_emit(T, op);
        return;
    }
    T->rd[dst]          = T->rd[src];
    T->known[dst]       = T->known[src];
    T->known_value[dst] = T->known_value[src];
    T->frame[dst]       = T->frame[src];
}

// The vreg's value is known: it is made by a constant, unless it isn't read
static void interp_known(InterpTranslator *T, int dst, int64_t value) {
    InterpOp op = { .code = OP_CONST, .dst = dst, .a = -1, .b = -1, .imm = value };
    if (T->moved[dst] >= 0) op.dst = T->moved[dst];
    else { T->known[dst] = true; T->known_value[dst] = value; }
    interp_emit(T, op);
}

static void interp_emit_inst(InterpTranslator *T, int b, int at, IrInst *inst) {
    IrFunction *func = T->func;
    int dst = inst->dst;
    InterpOp op = { .dst = dst >= 0 ? (T->moved[dst] >= 0 ? T->moved[dst] : dst) : T->scratch, .a = -1, .b = -1, .type = (uint8_t) inst->type };

    if (dst < 0) {
        // A value that isn't kept: only what can fail or has an effect is made
        switch (inst->op) {
        case IR_LOAD: case IR_STORE: case IR_MEMCPY: case IR_MEMSET: case IR_CALL:
        case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM:
            break;
        default:
            return;
        }
    }

    switch (inst->op) {
    case IR_NOP:
        return;
    case IR_CONST:
        interp_known(T, dst, interp_canonical(inst->type, inst->imm));
        return;
    case IR_CONST_FLOAT:
        interp_known(T, dst, interp_make_float(inst->type, inst->fimm));
        return;
    case IR_SLOT_ADDR:
        op.code = OP_FRAME;
        op.imm  = T->slot_offset[inst->imm];
        if (T->moved[dst] < 0) T->frame[dst] = T->slot_offset[inst->imm];
        interp_emit(T, op);
        return;
    case IR_GLOBAL_ADDR: {
        uint8_t *address = T->I->addresses[inst->imm];
        if (address == NULL) { op.code = OP_FAIL_GLOBAL; op.imm = inst->imm; interp_emit(T, op); return; }
        interp_known(T, dst, (int64_t)(intptr_t) address);
        return;
    }

    case IR_LOAD: {
        int s = interp_promoted_slot(T, inst);
        if (s >= 0) {
            if (T->aliased[dst]) { T->rd[dst] = T->slot_reg[s]; return; }
            op.code = OP_COPY;
            op.a    = T->slot_reg[s];
            interp_emit(T, op);
            return;
        }
        int mode, base; int64_t imm;
        if (!interp_address(T, inst->addr, &mode, &base, &imm)) { op.code = OP_FAIL_GLOBAL; op.imm = inst->addr.base; interp_emit(T, op); return; }
        op.code = interp_load_code(inst->type, mode);
        op.a    = base;
        op.imm  = imm;
        interp_emit(T, op);
        return;
    }
    case IR_STORE: {
        int value = inst->a;
        int s = interp_promoted_slot(T, inst);
        if (s >= 0) {
            if (T->dropped[b][at]) return;
            op.dst = T->slot_reg[s];
            IrType from = ir_vreg_type(func, value);
            if (T->known[value]) {
                op.code = OP_CONST;
                op.imm  = interp_canonical(inst->type, T->known_value[value]);
            } else if (!interp_same_class(from, inst->type) && inst->type == IR_I8)  { op.code = OP_TRUNC8;  op.a = T->rd[value]; }
            else if (!interp_same_class(from, inst->type) && inst->type == IR_I16) { op.code = OP_TRUNC16; op.a = T->rd[value]; }
            else if (!interp_same_class(from, inst->type) && inst->type == IR_I32) { op.code = OP_TRUNC32; op.a = T->rd[value]; }
            else { op.code = OP_COPY; op.a = T->rd[value]; }
            interp_emit(T, op);
            return;
        }
        int mode, base; int64_t imm;
        if (!interp_address(T, inst->addr, &mode, &base, &imm)) { op.code = OP_FAIL_GLOBAL; op.imm = inst->addr.base; op.dst = -1; interp_emit(T, op); return; }
        op.code = interp_store_code(inst->type, mode);
        op.dst  = -1;
        op.a    = base;
        op.b    = T->rd[value];
        op.imm  = imm;
        interp_emit(T, op);
        return;
    }
    case IR_MEMCPY:
    case IR_MEMSET:
        op.code = inst->op == IR_MEMCPY ? OP_MEMCPY : OP_MEMSET;
        op.dst  = -1;
        op.a    = T->rd[inst->a];
        op.b    = inst->op == IR_MEMCPY ? T->rd[inst->b] : -1;
        op.imm  = inst->imm;
        op.imm2 = inst->imm2;
        interp_emit(T, op);
        return;

    case IR_COPY:
    case IR_SEXT:
    case IR_BITCAST:
    case IR_TRUNC:
    case IR_PTR_ADD:
    case IR_ADD:
    case IR_SUB:
    case IR_MUL:
    case IR_AND:
    case IR_OR:
    case IR_XOR: {
        int same = interp_same_value(T, inst);
        if (same >= 0) { interp_same(T, dst, same); return; }
        if (inst->op == IR_BITCAST) break;   // Of a float
        if (inst->op == IR_TRUNC) {
            if (T->known[inst->a]) { interp_known(T, dst, interp_canonical(inst->type, T->known_value[inst->a])); return; }
            op.code = inst->type == IR_I8 ? OP_TRUNC8 : inst->type == IR_I16 ? OP_TRUNC16 : OP_TRUNC32;
            op.a    = T->rd[inst->a];
            interp_emit(T, op);
            return;
        }
        int a = inst->a, c = inst->b;
        IrType type = inst->op == IR_PTR_ADD ? IR_I64 : inst->type;
        if (T->known[a] && T->known[c]) { interp_known(T, dst, interp_fold(inst->op, type, T->known_value[a], T->known_value[c])); return; }
        bool commutes = inst->op != IR_SUB;
        if (commutes && T->known[a]) { int t = a; a = c; c = t; }
        if ((inst->op == IR_PTR_ADD || inst->op == IR_ADD) && T->known[c] && T->frame[a] != INTERP_NO_FRAME && T->moved[dst] < 0) {
            int64_t offset = T->frame[a] + T->known_value[c];
            if (offset > INT32_MIN && offset < INT32_MAX) {
                op.code = OP_FRAME;
                op.imm  = offset;
                T->frame[dst] = (int) offset;
                interp_emit(T, op);
                return;
            }
        }
        op.a = T->rd[a];
        if (T->known[c]) {
            int64_t k = T->known_value[c];
            switch (inst->op) {
            case IR_SUB:     op.code = interp_width_code(type, OP_ADDI_64, OP_ADDI_32, OP_ADDI_N); k = (int64_t)(0 - (uint64_t) k); break;
            case IR_PTR_ADD:
            case IR_ADD:     op.code = interp_width_code(type, OP_ADDI_64, OP_ADDI_32, OP_ADDI_N); break;
            case IR_MUL:     op.code = interp_width_code(type, OP_MULI_64, OP_MULI_32, OP_MULI_N); break;
            case IR_AND:     op.code = OP_ANDI; break;
            case IR_OR:      op.code = OP_ORI;  break;
            default:         op.code = OP_XORI; break;
            }
            op.imm = k;
        } else {
            op.b = T->rd[c];
            switch (inst->op) {
            case IR_SUB:     op.code = interp_width_code(type, OP_SUB_64, OP_SUB_32, OP_SUB_N); break;
            case IR_PTR_ADD:
            case IR_ADD:     op.code = interp_width_code(type, OP_ADD_64, OP_ADD_32, OP_ADD_N); break;
            case IR_MUL:     op.code = interp_width_code(type, OP_MUL_64, OP_MUL_32, OP_MUL_N); break;
            case IR_AND:     op.code = OP_AND; break;
            case IR_OR:      op.code = OP_OR;  break;
            default:         op.code = OP_XOR; break;
            }
        }
        op.type = (uint8_t) type;
        interp_emit(T, op);
        return;
    }
    case IR_ZEXT: {
        IrType from = ir_vreg_type(func, inst->a);
        if (from == IR_I64 || from == IR_PTR) { interp_same(T, dst, inst->a); return; }
        if (T->known[inst->a]) { interp_known(T, dst, interp_canonical(inst->type, (int64_t) interp_unsigned_bits(from, T->known_value[inst->a]))); return; }
        op.code = from == IR_I8 ? OP_ZEXT8 : from == IR_I16 ? OP_ZEXT16 : OP_ZEXT32;
        op.a    = T->rd[inst->a];
        interp_emit(T, op);
        return;
    }
    case IR_ICMP: {
        int index = (int) inst->cmp - IR_CMP_EQ;
        if (index < 0 || index > 9) break;
        static const int swapped[10] = { 0, 1, 4, 5, 2, 3, 8, 9, 6, 7 };
        int a = inst->a, c = inst->b;
        if (T->known[a] && T->known[c]) { interp_known(T, dst, interp_compare(index, T->known_value[a], T->known_value[c])); return; }
        if (T->known[a]) { int t = a; a = c; c = t; index = swapped[index]; }
        op.a = T->rd[a];
        if (T->known[c]) { op.code = OP_EQI + index; op.imm = T->known_value[c]; }
        else             { op.code = OP_EQ + index;  op.b = T->rd[c]; }
        interp_emit(T, op);
        return;
    }
    case IR_CALL: {
        IrCall *call = inst->call;
        InterpCall *c = calloc(1, sizeof(InterpCall));
        c->call      = call;
        c->arg_count = call->arg_count;
        c->args      = malloc((call->arg_count + 1) * sizeof(int));
        c->values    = calloc(call->arg_count + 1, sizeof(int64_t));
        c->types     = malloc((call->arg_count + 1) * sizeof(IrType));
        for (int i = 0; i < call->arg_count; i++) {
            int v = call->args[i];
            c->args[i]  = T->known[v] ? -1 : T->rd[v];
            c->values[i] = T->known[v] ? T->known_value[v] : 0;
            c->types[i] = ir_vreg_type(func, v);
        }
        if (call->arg_count > 64) {
            c->kind = CALL_TOO_MANY;
        } else if (call->callee_kind == IR_CALLEE_VREG) {
            c->kind   = CALL_POINTER;
            c->callee = T->rd[call->callee];
        } else {
            IrGlobal *global = T->I->module->globals.items[call->callee];
            c->global = call->callee;
            if (global->kind == IR_GLOBAL_FUNCTION) {
                c->kind = interp_is_compiler_report(T->I, global->function) && call->arg_count == 4 ? CALL_REPORT : CALL_FUNCTION;
                if (c->kind == CALL_FUNCTION && call->arg_count == 1 && interp_is_compiler_function(T->I, global->function, "reportAt")) c->kind = CALL_REPORT_AT;
            }
            else                                    c->kind = interp_c_kind(global->name);
        }
        if (c->kind == CALL_COMPARE_STRINGS && c->arg_count == 2 && dst >= 0) {
            op.code = OP_STREQ;
            op.a    = c->args[0];
            op.b    = c->args[1];
            op.imm  = c->args[0] < 0 ? c->values[0] : 0;
            op.imm2 = c->args[1] < 0 ? c->values[1] : 0;
            free(c->args); free(c->values); free(c->types); free(c);
            interp_emit(T, op);
            return;
        }
        op.code = OP_CALL;
        op.call = c;
        op.dst  = dst >= 0 ? op.dst : -1;
        interp_emit(T, op);
        return;
    }
    default:
        break;
    }

    // The rest
    op.code     = OP_GENERIC;
    op.irop     = (uint8_t) inst->op;
    op.cmp      = (uint8_t) inst->cmp;
    op.src_type = (uint8_t) ir_vreg_type(func, inst->a);
    op.a        = inst->a >= 0 ? T->rd[inst->a] : -1;
    op.b        = inst->b >= 0 ? T->rd[inst->b] : -1;
    op.imm      = inst->imm;
    interp_emit(T, op);
}

static void interp_emit_term(InterpTranslator *T, IrBlock *block) {
    IrTerm *term = &block->term;
    InterpOp op = { .dst = -1, .a = -1, .b = -1 };
    switch (term->kind) {
    case IR_TERM_JMP:
        op.code   = OP_JMP;
        op.target = T->block_of_id[term->target->id];
        break;
    case IR_TERM_BR:
        if (T->known[term->cond]) {
            op.code   = OP_JMP;
            op.target = T->block_of_id[((T->known_value[term->cond] & 0xff) ? term->target : term->else_target)->id];
            break;
        }
        op.code    = OP_BR;
        op.a       = T->rd[term->cond];
        op.target  = T->block_of_id[term->target->id];
        op.target2 = T->block_of_id[term->else_target->id];
        break;
    case IR_TERM_RET:
        op.code = OP_RET;
        op.a    = term->value >= 0 ? T->rd[term->value] : -1;
        break;
    default:
        op.code = OP_NO_END;
        break;
    }
    interp_emit(T, op);
}

// The registers an operation reads, into out (room for 2 and the arguments of a call): their count
static int interp_op_reads(const InterpOp *op, int *out) {
    int n = 0;
    if (op->code == OP_CALL) {
        if (op->call->kind == CALL_POINTER) out[n++] = op->call->callee;
        for (int i = 0; i < op->call->arg_count; i++) if (op->call->args[i] >= 0) out[n++] = op->call->args[i];
        return n;
    }
    if (op->a >= 0) out[n++] = op->a;
    if (op->b >= 0) out[n++] = op->b;
    return n;
}

// An operation that only makes its value, which can be left out when the value isn't read
static bool interp_op_pure(const InterpOp *op) {
    if (op->code == OP_CONST || op->code == OP_COPY || op->code == OP_FRAME) return true;
    if (op->code >= OP_ADD_64 && op->code <= OP_UGEI) return true;
    if (op->code == OP_GENERIC) {
        switch (op->irop) {
        case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM: case IR_ICMP: case IR_FCMP: return false;
        default: return true;
        }
    }
    return false;
}

static int interp_previous(InterpTranslator *T, int block, int index) {
    for (int i = index - 1; i >= T->block_first[block]; i--) {
        if (T->ops.items[i].code != OP_DEAD) return i;
    }
    return -1;
}

//
// Inlining: a call of a small function is replaced by a copy of its body, before the function is translated. A call
// costs much more than an operation (the arguments, a frame, and back), and the functions of the library that checks
// call are mostly small, e.g List.indexRef and List.elements. The copy is made for the interpreter only: the IR of the
// module stays as it is. The parameters of the copy are the arguments, its vregs and slots are new ones of the function,
// and its returns store their value in a slot and go on after the call, where the slot is read (a register once the
// slot is promoted)
//

#define INTERP_INLINE_SIZE   48   // The instructions of a function that is put in where it is called
#define INTERP_INLINE_BUDGET 600  // And of all the copies in a function
#define INTERP_INLINE_DEPTH  4

static int interp_function_size(IrFunction *func) {
    int size = 0;
    for (int b = 0; b < func->blocks.count; b++) size += func->blocks.items[b]->insts.count + 1;
    return size;
}

// The function a call can be replaced by, or NULL
static IrFunction *interp_inline_callee(Interp *I, IrFunction *caller, IrInst *inst) {
    IrCall *call = inst->call;
    if (call->callee_kind != IR_CALLEE_DIRECT || call->callee < 0 || call->callee >= I->module->globals.count) return NULL;
    IrGlobal *global = I->module->globals.items[call->callee];
    if (global->kind != IR_GLOBAL_FUNCTION || global->function == NULL) return NULL;
    IrFunction *callee = global->function;
    if (callee == caller || callee->blocks.count == 0 || callee->params.count != call->arg_count) return NULL;
    if (interp_is_compiler_report(I, callee) || interp_is_compiler_function(I, callee, "reportAt")) return NULL;   // Taken by the compiler
    if (interp_function_size(callee) > INTERP_INLINE_SIZE) return NULL;
    for (int b = 0; b < callee->blocks.count; b++) {
        IrBlock *block = callee->blocks.items[b];
        if (block->term.kind == IR_TERM_NONE) return NULL;
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *in = &block->insts.items[i];
            if (in->op == IR_CALL && in->call->callee_kind == IR_CALLEE_DIRECT && in->call->callee == callee->global) return NULL;   // Recursive
        }
    }
    return callee;
}

static IrInst interp_inline_copy(IrInst *from, int *vreg_of, int slot_base, int line) {
    IrInst inst = *from;
    if (inst.dst >= 0) inst.dst = vreg_of[inst.dst];
    if (inst.a >= 0)   inst.a   = vreg_of[inst.a];
    if (inst.b >= 0)   inst.b   = vreg_of[inst.b];
    if (inst.addr.kind == IR_ADDR_VREG) inst.addr.base = vreg_of[inst.addr.base];
    if (inst.addr.kind == IR_ADDR_SLOT) inst.addr.base += slot_base;
    if (inst.op == IR_SLOT_ADDR) inst.imm += slot_base;
    if (inst.op == IR_CALL) {
        IrCall *call = malloc(sizeof(IrCall));
        *call = *from->call;
        call->args = malloc((call->arg_count + 1) * sizeof(int));
        for (int i = 0; i < call->arg_count; i++) call->args[i] = vreg_of[from->call->args[i]];
        if (call->callee_kind == IR_CALLEE_VREG) call->callee = vreg_of[call->callee];
        inst.call = call;
    }
    inst.line  = line;   // Where the call is: the lines of the copy are of another file
    inst.scope = 0;
    return inst;
}

// A copy of the function, with its calls of small functions replaced by their bodies
static IrFunction *interp_inline(Interp *I, IrFunction *func) {
    // The copy: its own blocks, instructions, vregs and slots, as they grow
    IrFunction *copy = malloc(sizeof(IrFunction));
    *copy = *func;
    copy->liveness = NULL;
    copy->vreg_types.items = NULL; copy->vreg_types.count = copy->vreg_types.capacity = 0;
    for (int v = 0; v < func->vreg_types.count; v++) ir_array_push(copy->vreg_types, func->vreg_types.items[v]);
    copy->slots.items = NULL; copy->slots.count = copy->slots.capacity = 0;
    for (int v = 0; v < func->slots.count; v++) ir_array_push(copy->slots, func->slots.items[v]);
    copy->blocks.items = NULL; copy->blocks.count = copy->blocks.capacity = 0;
    IrBlock **blocks_of = malloc(func->blocks.count * sizeof(IrBlock *));
    for (int b = 0; b < func->blocks.count; b++) {
        IrBlock *block = malloc(sizeof(IrBlock));
        *block = *func->blocks.items[b];
        block->insts.items = NULL; block->insts.count = block->insts.capacity = 0;
        for (int i = 0; i < func->blocks.items[b]->insts.count; i++) ir_array_push(block->insts, func->blocks.items[b]->insts.items[i]);
        block->preds.items = NULL; block->preds.count = block->preds.capacity = 0;
        blocks_of[b] = block;
        ir_array_push(copy->blocks, block);
    }
    for (int b = 0; b < copy->blocks.count; b++) {
        IrTerm *term = &copy->blocks.items[b]->term;
        for (int k = 0; k < func->blocks.count; k++) {
            if (term->target == func->blocks.items[k])      term->target = blocks_of[k];
            if (term->else_target == func->blocks.items[k]) term->else_target = blocks_of[k];
        }
    }
    free(blocks_of);

    IrArray(int) depth_of = {0};   // The depth of inlining of each block of the copy
    for (int b = 0; b < copy->blocks.count; b++) ir_array_push(depth_of, 0);
    int budget = INTERP_INLINE_BUDGET;

    for (int b = 0; b < copy->blocks.count; b++) {
        if (depth_of.items[b] >= INTERP_INLINE_DEPTH) continue;
        for (int i = 0; i < copy->blocks.items[b]->insts.count; i++) {
            IrBlock *block = copy->blocks.items[b];
            IrInst *inst = &block->insts.items[i];
            if (inst->op != IR_CALL) continue;
            IrFunction *callee = interp_inline_callee(I, copy, inst);
            if (!callee) continue;
            int size = interp_function_size(callee);
            if (size > budget) continue;
            budget -= size;
            IrInst call_inst = *inst;
            int depth = depth_of.items[b] + 1;

            // After the call: the rest of the block, which starts with the value of the call
            IrBlock *after = ir_block_new(copy, "inline.after");
            after->term = block->term;
            int ret_slot = -1;
            if (call_inst.dst >= 0 && callee->return_type != IR_VOID) {
                ret_slot = ir_new_slot(copy, ir_type_size(callee->return_type), ir_type_size(callee->return_type), "inline.result");
                IrInst load = {0};
                load.op = IR_LOAD; load.type = callee->return_type; load.dst = call_inst.dst; load.a = IR_NO_VREG; load.b = IR_NO_VREG;
                load.addr.kind = IR_ADDR_SLOT; load.addr.base = ret_slot; load.addr.offset = 0; load.line = call_inst.line;
                ir_array_push(after->insts, load);
            }
            for (int k = i + 1; k < block->insts.count; k++) ir_array_push(after->insts, block->insts.items[k]);
            block->insts.count = i;

            // The body: new vregs for its own, the arguments for its parameters, and new slots
            int *vreg_of = malloc((callee->vreg_types.count + 1) * sizeof(int));
            for (int v = 0; v < callee->vreg_types.count; v++) vreg_of[v] = -1;
            for (int p = 0; p < callee->params.count; p++) vreg_of[callee->params.items[p]] = call_inst.call->args[p];
            for (int v = 0; v < callee->vreg_types.count; v++) {
                if (vreg_of[v] < 0) vreg_of[v] = callee->vreg_types.items[v] == IR_VOID ? -1 : ir_new_vreg(copy, callee->vreg_types.items[v]);
            }
            int slot_base = copy->slots.count;
            for (int s = 0; s < callee->slots.count; s++) ir_new_slot(copy, callee->slots.items[s].size, callee->slots.items[s].align, callee->slots.items[s].name);

            IrBlock **body = malloc(callee->blocks.count * sizeof(IrBlock *));
            for (int k = 0; k < callee->blocks.count; k++) body[k] = ir_block_new(copy, callee->blocks.items[k]->name);
            for (int k = 0; k < callee->blocks.count; k++) {
                IrBlock *from = callee->blocks.items[k], *to = body[k];
                for (int q = 0; q < from->insts.count; q++) ir_array_push(to->insts, interp_inline_copy(&from->insts.items[q], vreg_of, slot_base, call_inst.line));
                to->term = from->term;
                if (from->term.cond >= 0) to->term.cond = vreg_of[from->term.cond];
                for (int t = 0; t < callee->blocks.count; t++) {
                    if (from->term.target == callee->blocks.items[t])      to->term.target = body[t];
                    if (from->term.else_target == callee->blocks.items[t]) to->term.else_target = body[t];
                }
                if (from->term.kind == IR_TERM_RET) {
                    if (ret_slot >= 0 && from->term.value >= 0) {
                        IrInst store = {0};
                        store.op = IR_STORE; store.type = callee->return_type; store.dst = IR_NO_VREG; store.a = vreg_of[from->term.value]; store.b = IR_NO_VREG;
                        store.addr.kind = IR_ADDR_SLOT; store.addr.base = ret_slot; store.addr.offset = 0; store.line = call_inst.line;
                        ir_array_push(to->insts, store);
                    }
                    to->term.kind = IR_TERM_JMP;
                    to->term.value = IR_NO_VREG;
                    to->term.cond = IR_NO_VREG;
                    to->term.target = after;
                    to->term.else_target = NULL;
                }
            }
            block->term.kind = IR_TERM_JMP;
            block->term.cond = IR_NO_VREG;
            block->term.value = IR_NO_VREG;
            block->term.target = body[0];
            block->term.else_target = NULL;

            // In the layout: the body after the block, then the rest
            int at = b + 1;
            int added = callee->blocks.count + 1;
            for (int k = 0; k < added; k++) { ir_array_push(copy->blocks, NULL); ir_array_push(depth_of, 0); }
            memmove(&copy->blocks.items[at + added], &copy->blocks.items[at], (copy->blocks.count - added - at) * sizeof(IrBlock *));
            memmove(&depth_of.items[at + added], &depth_of.items[at], (depth_of.count - added - at) * sizeof(int));
            for (int k = 0; k < callee->blocks.count; k++) { copy->blocks.items[at + k] = body[k]; depth_of.items[at + k] = depth; }
            copy->blocks.items[at + callee->blocks.count] = after;
            depth_of.items[at + callee->blocks.count] = depth_of.items[b];
            free(body);
            free(vreg_of);
            break;   // The rest of the block is in 'after', which comes later
        }
    }
    free(depth_of.items);

    // The layout is in reverse postorder, so a block is translated after the blocks that come before it in each path,
    // where its values are made (the translator knows a register by the instruction that makes it)
    int nb = copy->blocks.count;
    for (int b = 0; b < nb; b++) copy->blocks.items[b]->index = b;
    bool *seen = calloc(nb + 1, sizeof(bool));
    int *order = malloc((nb + 1) * sizeof(int)), placed = nb;
    int *stack = malloc((nb + 1) * sizeof(int)), *next = calloc(nb + 1, sizeof(int)), top = 0;
    stack[top++] = 0; seen[0] = true;
    while (top > 0) {
        IrBlock *block = copy->blocks.items[stack[top - 1]];
        int count = ir_block_successor_count(block);
        // The else of a branch first, so the then comes right after the block
        if (next[block->index] < count) {
            int j = count - 1 - next[block->index]++;
            IrBlock *succ = ir_block_successor(block, j);
            if (succ && !seen[succ->index]) { seen[succ->index] = true; stack[top++] = succ->index; }
            continue;
        }
        order[--placed] = block->index;
        top--;
    }
    IrBlock **old = malloc((nb + 1) * sizeof(IrBlock *));
    memcpy(old, copy->blocks.items, nb * sizeof(IrBlock *));
    copy->blocks.count = 0;
    for (int k = placed; k < nb; k++) copy->blocks.items[copy->blocks.count++] = old[order[k]];
    free(old); free(seen); free(order); free(stack); free(next);

    for (int b = 0; b < copy->blocks.count; b++) copy->blocks.items[b]->index = b;
    for (int b = 0; b < copy->blocks.count; b++) {
        IrBlock *block = copy->blocks.items[b];
        for (int j = 0; j < ir_block_successor_count(block); j++) {
            IrBlock *succ = ir_block_successor(block, j);
            if (succ) ir_array_push(succ->preds, block);
        }
    }
    return copy;
}


//
// Slots that are values: what the translator keeps in registers is a slot of 8 bytes or less whose address isn't taken.
// Two changes of the copy make more of them:
//   * A slot that is written once, before each read of it, is the value written: each read is a copy of it, e.g of a
//     parameter, or of the pointer to the result of a function put in where it is called.
//   * A slot of 16 bytes that is only read and written as its two halves, or copied whole with memcpy, e.g a string or a
//     slice, is two slots of 8 bytes. A memcpy of it is copies of the two halves.
//

static void interp_count_reads(IrFunction *func, int *reads) {
    int nv = func->vreg_types.count;
    memset(reads, 0, (nv + 1) * sizeof(int));
    for (int b = 0; b < func->blocks.count; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->a >= 0 && inst->a < nv) reads[inst->a]++;
            if (inst->b >= 0 && inst->b < nv) reads[inst->b]++;
            if ((inst->op == IR_LOAD || inst->op == IR_STORE) && inst->addr.kind == IR_ADDR_VREG && inst->addr.base >= 0) reads[inst->addr.base]++;
            if (inst->op == IR_CALL) {
                if (inst->call->callee_kind == IR_CALLEE_VREG && inst->call->callee >= 0) reads[inst->call->callee]++;
                for (int k = 0; k < inst->call->arg_count; k++) if (inst->call->args[k] >= 0) reads[inst->call->args[k]]++;
            }
        }
        if (block->term.kind == IR_TERM_BR && block->term.cond >= 0) reads[block->term.cond]++;
        if (block->term.kind == IR_TERM_RET && block->term.value >= 0) reads[block->term.value]++;
    }
}

// The immediate dominator of each block (by its index), -1 of the entry and of blocks that aren't reached
static int *interp_dominators(IrFunction *func) {
    int nb = func->blocks.count;
    int *idom = malloc((nb + 1) * sizeof(int));
    for (int b = 0; b < nb; b++) idom[b] = -2;
    idom[0] = 0;
    for (bool changed = true; changed; ) {
        changed = false;
        for (int b = 1; b < nb; b++) {
            IrBlock *block = func->blocks.items[b];
            int dom = -2;
            for (int p = 0; p < block->preds.count; p++) {
                int q = block->preds.items[p]->index;
                if (idom[q] == -2) continue;
                if (dom == -2) { dom = q; continue; }
                int x = q, y = dom;
                while (x != y) {
                    while (x > y) x = idom[x];
                    while (y > x) y = idom[y];
                }
                dom = x;
            }
            if (dom != idom[b]) { idom[b] = dom; changed = true; }
        }
    }
    idom[0] = -1;
    return idom;
}

static bool interp_dominates(int *idom, int a, int b) {
    for (int steps = 0; b >= 0 && steps < 100000; steps++) {
        if (a == b) return true;
        if (idom[b] < 0) return false;
        b = idom[b];
    }
    return false;
}

static bool interp_forward_slots(IrFunction *func) {
    int ns = func->slots.count, nb = func->blocks.count;
    int *stores = calloc(ns + 1, sizeof(int));
    int *store_block = malloc((ns + 1) * sizeof(int));
    int *store_at = malloc((ns + 1) * sizeof(int));
    bool *keep = calloc(ns + 1, sizeof(bool));
    for (int b = 0; b < nb; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op == IR_SLOT_ADDR && inst->imm >= 0 && inst->imm < ns) keep[inst->imm] = true;
            if ((inst->op != IR_LOAD && inst->op != IR_STORE) || inst->addr.kind != IR_ADDR_SLOT) continue;
            int sl = inst->addr.base;
            if (inst->addr.offset != 0 || ir_type_size(inst->type) != func->slots.items[sl].size || ir_type_is_float(inst->type)) keep[sl] = true;
            if (inst->op == IR_STORE) { stores[sl]++; store_block[sl] = b; store_at[sl] = i; }
        }
    }
    int *idom = NULL;
    bool changed = false;
    for (int b = 0; b < nb; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op != IR_LOAD || inst->addr.kind != IR_ADDR_SLOT) continue;
            int sl = inst->addr.base;
            if (keep[sl] || stores[sl] != 1) continue;
            IrInst *store = &func->blocks.items[store_block[sl]]->insts.items[store_at[sl]];
            if (store->a < 0 || ir_type_size(store->type) != ir_type_size(inst->type)) continue;
            bool before = store_block[sl] == b ? store_at[sl] < i : false;
            if (store_block[sl] != b) {
                if (!idom) idom = interp_dominators(func);
                before = interp_dominates(idom, store_block[sl], b);
            }
            if (!before) continue;
            int dst = inst->dst, line = inst->line;
            IrType type = inst->type;
            *inst = (IrInst){ .op = IR_COPY, .type = type, .dst = dst, .a = store->a, .b = IR_NO_VREG, .line = line };
            changed = true;
        }
    }
    free(idom); free(stores); free(store_block); free(store_at); free(keep);
    return changed;
}

static bool interp_split_slots(IrFunction *func) {
    int ns = func->slots.count, nb = func->blocks.count, nv = func->vreg_types.count;
    bool *ok = malloc((ns + 1) * sizeof(bool));
    for (int sl = 0; sl < ns; sl++) ok[sl] = func->slots.items[sl].size == 16;
    int *addr_of = malloc((nv + 1) * sizeof(int));   // The slot whose address a vreg is, or -1
    for (int v = 0; v < nv; v++) addr_of[v] = -1;
    int *reads = malloc((nv + 1) * sizeof(int));
    interp_count_reads(func, reads);
    int *memcpy_reads = calloc(nv + 1, sizeof(int));
    for (int b = 0; b < nb; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op == IR_SLOT_ADDR && inst->imm >= 0 && inst->imm < ns && inst->dst >= 0) addr_of[inst->dst] = (int) inst->imm;
            if (inst->op == IR_MEMCPY && inst->imm == 16) {
                if (inst->a >= 0) memcpy_reads[inst->a]++;
                if (inst->b >= 0) memcpy_reads[inst->b]++;
            }
            if ((inst->op == IR_LOAD || inst->op == IR_STORE) && inst->addr.kind == IR_ADDR_SLOT) {
                int sl = inst->addr.base;
                if (!((inst->addr.offset == 0 || inst->addr.offset == 8) && ir_type_size(inst->type) == 8 && !ir_type_is_float(inst->type))) ok[sl] = false;
            }
        }
    }
    // Its address is only given to memcpy, of the whole slot
    for (int v = 0; v < nv; v++) if (addr_of[v] >= 0 && memcpy_reads[v] != reads[v]) ok[addr_of[v]] = false;
    bool any = false;
    for (int sl = 0; sl < ns; sl++) any |= ok[sl];
    if (!any) { free(ok); free(addr_of); free(reads); free(memcpy_reads); return false; }

    int *half = malloc((ns + 1) * sizeof(int));   // The first of the two slots of a slot that is split
    for (int sl = 0; sl < ns; sl++) {
        half[sl] = -1;
        if (!ok[sl]) continue;
        half[sl] = ir_new_slot(func, 8, 8, func->slots.items[sl].name);
        ir_new_slot(func, 8, 8, func->slots.items[sl].name);
    }
    for (int b = 0; b < nb; b++) {
        IrBlock *block = func->blocks.items[b];
        IrArray(IrInst) out = {0};
        for (int i = 0; i < block->insts.count; i++) {
            IrInst inst = block->insts.items[i];
            if ((inst.op == IR_LOAD || inst.op == IR_STORE) && inst.addr.kind == IR_ADDR_SLOT && half[inst.addr.base] >= 0) {
                inst.addr.base = half[inst.addr.base] + inst.addr.offset / 8;
                inst.addr.offset = 0;
                ir_array_push(out, inst);
                continue;
            }
            if (inst.op == IR_SLOT_ADDR && inst.imm >= 0 && inst.imm < ns && half[inst.imm] >= 0) continue;   // Read only by the memcpys
            bool to_split   = inst.op == IR_MEMCPY && inst.imm == 16 && inst.a >= 0 && addr_of[inst.a] >= 0 && half[addr_of[inst.a]] >= 0;
            bool from_split = inst.op == IR_MEMCPY && inst.imm == 16 && inst.b >= 0 && addr_of[inst.b] >= 0 && half[addr_of[inst.b]] >= 0;
            if (to_split || from_split) {
                for (int h = 0; h < 2; h++) {
                    int value = ir_new_vreg(func, IR_I64);
                    IrInst load = { .op = IR_LOAD, .type = IR_I64, .dst = value, .a = IR_NO_VREG, .b = IR_NO_VREG, .line = inst.line, .scope = inst.scope };
                    if (from_split) load.addr = (IrAddr){ IR_ADDR_SLOT, half[addr_of[inst.b]] + h, 0 };
                    else            load.addr = (IrAddr){ IR_ADDR_VREG, inst.b, 8 * h };
                    IrInst store = { .op = IR_STORE, .type = IR_I64, .dst = IR_NO_VREG, .a = value, .b = IR_NO_VREG, .line = inst.line, .scope = inst.scope };
                    if (to_split) store.addr = (IrAddr){ IR_ADDR_SLOT, half[addr_of[inst.a]] + h, 0 };
                    else          store.addr = (IrAddr){ IR_ADDR_VREG, inst.a, 8 * h };
                    ir_array_push(out, load);
                    ir_array_push(out, store);
                }
                continue;
            }
            ir_array_push(out, inst);
        }
        free(block->insts.items);
        block->insts.items = out.items;
        block->insts.count = out.count;
        block->insts.capacity = out.capacity;
    }
    free(ok); free(addr_of); free(reads); free(memcpy_reads); free(half);
    return true;
}

// Stores that nothing reads: of a slot that isn't read and whose address isn't taken, and a store that is written over in
// its block before it is read
static bool interp_dead_stores(IrFunction *func) {
    int ns = func->slots.count;
    bool *read = calloc(ns + 1, sizeof(bool));
    int *last = malloc((ns + 1) * sizeof(int));
    bool changed = false;
    for (int b = 0; b < func->blocks.count; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op == IR_SLOT_ADDR && inst->imm >= 0 && inst->imm < ns) read[inst->imm] = true;
            if (inst->op == IR_LOAD && inst->addr.kind == IR_ADDR_SLOT) read[inst->addr.base] = true;
        }
    }
    for (int b = 0; b < func->blocks.count; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int sl = 0; sl < ns; sl++) last[sl] = -1;
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op == IR_SLOT_ADDR && inst->imm >= 0 && inst->imm < ns) last[inst->imm] = -1;
            if ((inst->op != IR_LOAD && inst->op != IR_STORE) || inst->addr.kind != IR_ADDR_SLOT) continue;
            int sl = inst->addr.base;
            bool whole = inst->addr.offset == 0 && ir_type_size(inst->type) == func->slots.items[sl].size;
            if (inst->op == IR_LOAD) { last[sl] = -1; continue; }
            if (!read[sl]) { inst->op = IR_NOP; changed = true; continue; }
            if (whole && last[sl] >= 0) { block->insts.items[last[sl]].op = IR_NOP; changed = true; }
            last[sl] = whole ? i : -1;
        }
    }
    free(read); free(last);
    return changed;
}

static void interp_simplify(IrFunction *func) {
    for (int round = 0; round < 4; round++) {
        bool changed = interp_forward_slots(func);
        changed |= interp_dead_stores(func);
        changed |= interp_split_slots(func);
        if (!changed) break;
    }
}

static InterpCode *interp_translate(Interp *I, IrFunction *func) {
    func = interp_inline(I, func);
    interp_simplify(func);
    InterpTranslator *T = calloc(1, sizeof(InterpTranslator));
    T->I     = I;
    T->func  = func;
    T->vregs = func->vreg_types.count;
    int nv = T->vregs, ns = func->slots.count, nb = func->blocks.count;
    interp_analyze(T);

    // The frame: the registers, then the slots that aren't registers, each at its alignment
    T->slot_offset = calloc(ns + 1, sizeof(int));
    bool *used = calloc(ns + 1, sizeof(bool));   // A slot that the copy doesn't use, e.g one that was split, has no place
    for (int b = 0; b < nb; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op == IR_SLOT_ADDR && inst->imm >= 0 && inst->imm < ns) used[inst->imm] = true;
            if ((inst->op == IR_LOAD || inst->op == IR_STORE) && inst->addr.kind == IR_ADDR_SLOT) used[inst->addr.base] = true;
        }
    }
    int slot_bytes = 0;
    for (int s = 0; s < ns; s++) {
        if (T->slot_reg[s] >= 0 || !used[s]) continue;
        int align = func->slots.items[s].align > 0 ? func->slots.items[s].align : 1;
        slot_bytes = (slot_bytes + align - 1) / align * align;
        T->slot_offset[s] = slot_bytes;
        slot_bytes += func->slots.items[s].size;
    }
    int slot_base = (T->regs * 8 + 15) & ~15;

    int max_id = func->next_block_id;
    for (int b = 0; b < nb; b++) if (func->blocks.items[b]->id >= max_id) max_id = func->blocks.items[b]->id + 1;
    T->block_of_id = calloc(max_id + 1, sizeof(int));
    for (int b = 0; b < nb; b++) T->block_of_id[func->blocks.items[b]->id] = b;

    T->rd          = malloc((nv + 1) * sizeof(int));
    T->known       = calloc(nv + 1, sizeof(bool));
    T->known_value = calloc(nv + 1, sizeof(int64_t));
    T->frame       = malloc((nv + 1) * sizeof(int));
    for (int v = 0; v < nv; v++) { T->rd[v] = v; T->frame[v] = INTERP_NO_FRAME; }
    T->block_first = calloc(nb + 1, sizeof(int));
    T->block_term  = calloc(nb + 1, sizeof(int));

    for (int b = 0; b < nb; b++) {
        IrBlock *block = func->blocks.items[b];
        T->block_first[b] = T->ops.count;
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->line) T->line = inst->line & ~IR_LINE_GENERATED;
            interp_emit_inst(T, b, i, inst);
        }
        T->block_term[b] = T->ops.count;
        interp_emit_term(T, block);
    }
    T->block_first[nb] = T->ops.count;

    // What isn't read is left out. A register of a slot is state, so what writes it stays
    int n = T->ops.count;
    InterpOp *ops = T->ops.items;
    int *reads = calloc(T->regs + 1, sizeof(int));
    int max_reads = 2;
    for (int i = 0; i < n; i++) if (ops[i].code == OP_CALL && ops[i].call->arg_count + 2 > max_reads) max_reads = ops[i].call->arg_count + 2;
    int *list = malloc(max_reads * sizeof(int));
    for (int i = 0; i < n; i++) {
        int count = interp_op_reads(&ops[i], list);
        for (int r = 0; r < count; r++) reads[list[r]] += 1;
    }
    for (bool changed = true; changed; ) {
        changed = false;
        for (int i = n - 1; i >= 0; i--) {
            InterpOp *op = &ops[i];
            if (op->code == OP_DEAD || !interp_op_pure(op) || op->dst < 0 || op->dst >= nv || reads[op->dst] > 0) continue;
            int count = interp_op_reads(op, list);
            for (int r = 0; r < count; r++) reads[list[r]] -= 1;
            op->code = OP_DEAD;
            changed = true;
        }
    }

    // A branch on a comparison right before it, which nothing else reads, does the comparison
    for (int b = 0; b < nb; b++) {
        InterpOp *br = &ops[T->block_term[b]];
        if (br->code != OP_BR || br->a < 0 || br->a >= nv || reads[br->a] != 1) continue;
        int p = interp_previous(T, b, T->block_term[b]);
        if (p < 0 || ops[p].dst != br->a) continue;
        InterpOp *cmp = &ops[p];
        if (cmp->code >= OP_EQ && cmp->code <= OP_UGEI) {
            br->code = (uint16_t)(OP_BEQ + (cmp->code - OP_EQ));
            br->a    = cmp->a;
            br->b    = cmp->b;
            br->imm  = cmp->imm;
            cmp->code = OP_DEAD;
            continue;
        }
        // min <= x && x <= max: the check that a value fits its width
        if (cmp->code != OP_AND || cmp->a < 0 || cmp->b < 0 || cmp->a >= nv || cmp->b >= nv || reads[cmp->a] != 1 || reads[cmp->b] != 1) continue;
        int p2 = interp_previous(T, b, p);
        int p3 = p2 >= 0 ? interp_previous(T, b, p2) : -1;
        if (p3 < 0) continue;
        InterpOp *x = &ops[p3], *y = &ops[p2];
        if (!((x->dst == cmp->a && y->dst == cmp->b) || (x->dst == cmp->b && y->dst == cmp->a))) continue;
        if (x->code == OP_SLEI && y->code == OP_SGEI) { InterpOp *t = x; x = y; y = t; }
        if (x->code != OP_SGEI || y->code != OP_SLEI || x->a != y->a) continue;
        br->code = OP_BRANGE;
        br->a    = x->a;
        br->imm  = x->imm;
        br->imm2 = y->imm;
        ops[p].code = ops[p2].code = ops[p3].code = OP_DEAD;
    }

    // An add with the check that it fits, e.g of i += 1: the add, the check and the truncation are one operation. Of i32:
    // x + y, min <= sum <= max, and the truncation at the start of the block it goes to when it fits. Of i64: the sign
    // of (x ^ sum) & (y ^ sum)
    memset(reads, 0, (T->regs + 1) * sizeof(int));
    for (int i = 0; i < n; i++) {
        if (ops[i].code == OP_DEAD) continue;
        int count = interp_op_reads(&ops[i], list);
        for (int r = 0; r < count; r++) reads[list[r]] += 1;
    }
    for (int b = 0; b < nb; b++) {
        InterpOp *br = &ops[T->block_term[b]];
        if (br->code == OP_BRANGE && br->imm == INT32_MIN && br->imm2 == INT32_MAX && br->a >= 0 && br->a < nv && reads[br->a] == 2) {
            int p = interp_previous(T, b, T->block_term[b]);
            if (p < 0 || ops[p].dst != br->a || (ops[p].code != OP_ADDI_64 && ops[p].code != OP_ADD_64)) continue;
            int t = br->target, f = T->block_first[t];
            if (t == b || func->blocks.items[t]->preds.count != 1) continue;
            while (f < T->block_term[t] && ops[f].code == OP_DEAD) f++;
            if (f >= T->block_term[t] || ops[f].code != OP_TRUNC32 || ops[f].a != br->a) continue;
            ops[p].code    = ops[p].code == OP_ADDI_64 ? OP_ADDI_CK32 : OP_ADD_CK32;
            ops[p].dst     = ops[f].dst;
            ops[p].target2 = br->target2;
            ops[f].code    = OP_DEAD;
            br->code = OP_JMP;
            continue;
        }
        if (br->code != OP_BSGEI || br->imm != 0 || br->a < 0 || br->a >= nv || reads[br->a] != 1) continue;
        int pa = interp_previous(T, b, T->block_term[b]);
        if (pa < 0 || ops[pa].code != OP_AND || ops[pa].dst != br->a) continue;
        int p1 = interp_previous(T, b, pa), p2 = p1 >= 0 ? interp_previous(T, b, p1) : -1, pd = p2 >= 0 ? interp_previous(T, b, p2) : -1;
        if (pd < 0 || (ops[pd].code != OP_ADDI_64 && ops[pd].code != OP_ADD_64)) continue;
        InterpOp *add = &ops[pd], *x = &ops[p1], *y = &ops[p2];
        int d = add->dst;
        if (d < 0 || x->dst < 0 || y->dst < 0 || x->dst >= nv || y->dst >= nv || reads[x->dst] != 1 || reads[y->dst] != 1) continue;
        if (!((ops[pa].a == x->dst && ops[pa].b == y->dst) || (ops[pa].a == y->dst && ops[pa].b == x->dst))) continue;
        // One is x ^ sum and the other y ^ sum (y the immediate of an ADDI)
        bool ok = false;
        for (int k = 0; k < 2 && !ok; k++) {
            InterpOp *u = k ? y : x, *w = k ? x : y;
            bool u_left  = u->code == OP_XOR && ((u->a == add->a && u->b == d) || (u->a == d && u->b == add->a));
            bool w_right = add->code == OP_ADDI_64 ? (w->code == OP_XORI && w->a == d && w->imm == add->imm)
                                                   : (w->code == OP_XOR && ((w->a == add->b && w->b == d) || (w->a == d && w->b == add->b)));
            ok = u_left && w_right;
        }
        if (!ok || add->a == d || (add->code == OP_ADD_64 && add->b == d)) continue;
        add->code    = add->code == OP_ADDI_64 ? OP_ADDI_CK64 : OP_ADD_CK64;
        add->target2 = br->target2;
        x->code = y->code = ops[pa].code = OP_DEAD;
        br->code = OP_JMP;
    }

    // An address made right before a load or store, which nothing else reads, is made by it: x + k is in its immediate,
    // and the load of x + y adds them itself
    for (int b = 0; b < nb; b++) {
        for (int i = T->block_first[b]; i < T->block_term[b]; i++) {
            InterpOp *op = &ops[i];
            bool load  = op->code >= OP_LD8_R && op->code <= OP_LDF32_R;
            bool store = op->code >= OP_ST8_R && op->code <= OP_ST64_R;
            if (!(load || store) || op->a < 0 || op->a >= nv || reads[op->a] != 1) continue;
            int p = interp_previous(T, b, i);
            if (p < 0 || ops[p].dst != op->a) continue;
            InterpOp *add = &ops[p];
            if (add->code == OP_ADDI_64 && add->a != op->a) {
                op->a    = add->a;
                op->imm += add->imm;
                add->code = OP_DEAD;
            } else if (add->code == OP_ADD_64 && load && add->a != op->a && add->b != op->a) {
                op->code = (uint16_t)(op->code - OP_LD8_R + OP_LD8_X);
                op->a    = add->a;
                op->b    = add->b;
                add->code = OP_DEAD;
            }
        }
    }

    // A block of only a jump is gone through. A jump to the block right after is left out
    int *to = malloc((nb + 1) * sizeof(int));
    for (int b = 0; b < nb; b++) {
        int at = b;
        for (int hops = 0; hops < nb; hops++) {
            int first = T->block_first[at];
            while (first < T->block_term[at] && ops[first].code == OP_DEAD) first++;
            if (first != T->block_term[at] || ops[first].code != OP_JMP || ops[first].target == at) break;
            at = ops[first].target;
        }
        to[b] = at;
    }
    for (int i = 0; i < n; i++) if (ops[i].code >= OP_ADDI_CK32 && ops[i].code <= OP_ADD_CK64) ops[i].target2 = to[ops[i].target2];
    for (int b = 0; b < nb; b++) {
        InterpOp *term = &ops[T->block_term[b]];
        if (term->code == OP_JMP || term->code == OP_BR || (term->code >= OP_BEQ && term->code <= OP_BRANGE)) {
            term->target = to[term->target];
            if (term->code != OP_JMP) term->target2 = to[term->target2];
        }
        if (term->code == OP_JMP && term->target > b) {
            bool next = true;   // Only left out operations between it and where it goes
            for (int k = T->block_term[b] + 1; k < T->block_first[term->target] && next; k++) if (ops[k].code != OP_DEAD) next = false;
            if (next) term->code = OP_DEAD;
        }
    }

    // Compact
    int *index = malloc((n + 1) * sizeof(int));
    int live = 0;
    for (int i = 0; i < n; i++) { index[i] = live; if (ops[i].code != OP_DEAD) live++; }
    index[n] = live;
    InterpCode *code = calloc(1, sizeof(InterpCode));
    code->func       = func;
    code->ops        = malloc((2 * live + 1) * sizeof(InterpOp));   // With room for the jumps back of branches
    code->op_count   = live;
    code->slot_base  = slot_base;
    code->frame_size = slot_base + slot_bytes + 16;
    for (int i = 0, k = 0; i < n; i++) {
        if (ops[i].code == OP_DEAD) continue;
        InterpOp op = ops[i];
        if (op.code == OP_JMP || op.code == OP_BR || (op.code >= OP_BEQ && op.code <= OP_BRANGE)) {
            int t1 = op.target, t2 = op.target2;
            op.target = index[T->block_first[t1]];
            op.steps  = index[T->block_first[t1 + 1]] - index[T->block_first[t1]];
            if (op.code != OP_JMP) {
                op.target2 = index[T->block_first[t2]];
                op.steps2  = index[T->block_first[t2 + 1]] - index[T->block_first[t2]];
            }
            if (op.steps  < 1) op.steps  = 1;
            if (op.steps2 < 1) op.steps2 = 1;
        }
        if (op.code >= OP_ADDI_CK32 && op.code <= OP_ADD_CK64) op.target2 = index[T->block_first[op.target2]];
        code->ops[k++] = op;
    }

    // A jump back counts the steps (OP_LOOP), and a branch back goes through one, after the operations
    int extra = live;
    for (int k = 0; k < live; k++) {
        InterpOp *op = &code->ops[k];
        bool branch = op->code == OP_BR || (op->code >= OP_BEQ && op->code <= OP_BRANGE);
        if (op->code == OP_JMP) {
            if (op->target <= k) { op->code = OP_LOOP; op->steps = k - op->target + 1; }
            continue;
        }
        if (!branch && !(op->code >= OP_ADDI_CK32 && op->code <= OP_ADD_CK64)) continue;
        if (branch && op->target <= k) {
            code->ops[extra] = (InterpOp){ .code = OP_LOOP, .dst = -1, .a = -1, .b = -1, .line = op->line, .target = op->target, .steps = k - op->target + 1 };
            op->target = extra++;
        }
        if (op->target2 <= k) {
            code->ops[extra] = (InterpOp){ .code = OP_LOOP, .dst = -1, .a = -1, .b = -1, .line = op->line, .target = op->target2, .steps = k - op->target2 + 1 };
            op->target2 = extra++;
        }
    }
    code->op_count = extra;
    if (live == 0) { code->ops[0] = (InterpOp){ .code = OP_RET, .dst = -1, .a = -1, .b = -1 }; code->op_count = 1; }

    free(index); free(to); free(list); free(reads);
    for (int b = 0; b < nb; b++) free(T->dropped[b]);
    free(T->dropped); free(T->def); free(T->def_block); free(T->def_at); free(T->use_start); free(T->uses);
    free(used); free(T->slot_reg); free(T->slot_type); free(T->slot_offset); free(T->moved); free(T->aliased); free(T->block_of_id);
    free(T->rd); free(T->known); free(T->known_value); free(T->frame); free(T->block_first); free(T->block_term);
    free(T->ops.items);
    free(T);
    return code;
}

// The memory of the globals: a copy of the data of each, with its pointers to the others, a byte for each function as
// its address, and the C functions and data of this process that an eval may use
static void interp_place_globals_from(Interp *I, int from);

static void interp_place_globals(Interp *I) {
    interp_place_globals_from(I, 0);
}

// Places the globals of the module from the index on, which were lowered after the others (a session of the interpreter)
static void interp_place_globals_from(Interp *I, int from) {
    IrModule *module = I->module;
    if (from == 0 || module->globals.count + 1 > I->addresses_capacity) {
        int capacity = from == 0 ? module->globals.count + 1 : (module->globals.count + 1) * 2;
        I->addresses = realloc(from == 0 ? NULL : I->addresses, capacity * sizeof(uint8_t *));
        I->addresses_capacity = capacity;
    }
    for (int i = from; i <= module->globals.count; i++) I->addresses[i] = NULL;
    for (int i = from; i < module->globals.count; i++) {
        IrGlobal *global = module->globals.items[i];
        if (global->kind == IR_GLOBAL_DATA) {
            int align = global->align > 0 ? global->align : 1;
            uint8_t *memory = calloc(1, global->size + align + 1);
            uint8_t *aligned = (uint8_t *)(((uintptr_t) memory + align - 1) & ~(uintptr_t)(align - 1));
            if (global->data && global->size) memcpy(aligned, global->data, global->size);
            I->addresses[i] = aligned;
        } else if (global->kind == IR_GLOBAL_FUNCTION) {
            I->addresses[i] = malloc(1);
            interp_function_add(I, I->addresses[i], i);
        } else {
            I->addresses[i] = interp_find_c_function(global->name, global->library);   // NULL if not found: an error when it is called
            interp_function_add(I, I->addresses[i], i);
        }
    }
    for (int i = from; i < module->globals.count; i++) {
        IrGlobal *global = module->globals.items[i];
        if (global->kind != IR_GLOBAL_DATA) continue;
        for (int r = 0; r < global->relocs.count; r++) {
            IrReloc reloc = global->relocs.items[r];
            uint8_t *at = I->addresses[i] + reloc.offset;
            int64_t addend;
            memcpy(&addend, at, 8);
            uint8_t *target = I->addresses[reloc.target];
            int64_t pointer = target ? (int64_t)(target + addend + reloc.addend) : 0;
            memcpy(at, &pointer, 8);
        }
    }
}

// Runs the function of an eval, and writes its value into 'out': a scalar, or the bytes of an aggregate (e.g a string).
// An error is reported at the eval
//
// The value of an eval, copied out (run_bake): the value, and what it points to, by its type. A pointer into a block of
// C memory, or into data of the compiler's own (a string literal), copies the block, as elements of the type it points
// to, and each element is copied in turn. A pointer to a variable, a function, the descriptor of a type or the table of
// an interface becomes a pointer to the same of the program. A pointer to anything else, e.g a local variable of the
// eval, is an error: it doesn't exist when the program runs
//

typedef struct BakeRegion {
    uint8_t *start;
    int64_t  size;
    int      global;   // Of the interpreter, or -1 for a block of C memory
    int      blob;     // The copy, once it is made, or -1
} BakeRegion;

typedef struct BakeWalked {
    int     blob;
    int64_t first;     // Offset of the first element
    Type   *type;
} BakeWalked;

typedef struct Baker {
    Interp       *I;
    Parser       *parser;
    RunValue     *value;
    BakeRegion   *regions;     // By their start
    int           region_count;
    IrArray(BakeWalked) walked;
    int           speculative; // Walking the elements of a block that nothing is known to refer to, e.g the unused capacity of a list: a bad pointer there is made null
    uint8_t       run_data_allocator[16]; // The Allocator of the memory in the data of the program (RunData in allocator.sd)
    bool          has_run_data_allocator;
} Baker;

static int bake_compare_regions(const void *a, const void *b) {
    const BakeRegion *x = a, *y = b;
    return x->start < y->start ? -1 : x->start > y->start ? 1 : 0;
}

static BakeRegion *bake_region_of(Baker *B, uint8_t *p) {
    int low = 0, high = B->region_count - 1, found = -1;
    while (low <= high) {
        int mid = (low + high) / 2;
        if (B->regions[mid].start <= p) { found = mid; low = mid + 1; }
        else high = mid - 1;
    }
    // The last region that starts at or before it, and holds it (or ends right at it, e.g the end of a slice)
    for (int i = found; i >= 0 && i >= found - 1; i--) {
        BakeRegion *r = &B->regions[i];
        int64_t size = r->size > 0 ? r->size : 1;
        if (p < r->start + size || (p == r->start + size && i == found)) return r;
    }
    return NULL;
}

static void bake_add_reloc(Baker *B, int blob, int64_t offset, RunReloc reloc) {
    RunBlob *b = &B->value->blobs.items[blob];
    memset(b->data + offset, 0, 8);   // The address is the relocation's, not the bytes'
    reloc.offset = (int) offset;
    for (int i = 0; i < b->relocs.count; i++) {
        if (b->relocs.items[i].offset == reloc.offset) { b->relocs.items[i] = reloc; return; }
    }
    ir_array_push(b->relocs, reloc);
}

static int bake_new_blob(Baker *B, const uint8_t *bytes, int64_t size, int align, int prefix) {
    RunBlob blob = {0};
    blob.size   = size;
    blob.align  = align;
    blob.prefix = prefix;
    blob.data   = calloc(1, size > 0 ? size : 1);
    if (bytes && size > 0) memcpy(blob.data, bytes, size);
    ir_array_push(B->value->blobs, blob);
    return B->value->blobs.count - 1;
}

static void bake_value(Baker *B, Type *type, int blob, int64_t offset);
static void bake_pointer(Baker *B, Type *pointee, int blob, int64_t offset);

static int64_t bake_read(Baker *B, int blob, int64_t offset) {
    int64_t v;
    memcpy(&v, B->value->blobs.items[blob].data + offset, 8);
    return v;
}

// The pointer at the offset of the blob, to 'count' values of the pointee type (NULL when it isn't known, e.g *void).
// The other elements of the block are copied too, as a pointer can be moved over them
static void bake_pointer_count(Baker *B, Type *pointee, int blob, int64_t offset, int64_t count) {
    uint8_t *p = (uint8_t *) bake_read(B, blob, offset);
    if (p == NULL) return;
    BakeRegion *r = bake_region_of(B, p);
    if (r == NULL) {
        if (B->speculative > 0) { memset(B->value->blobs.items[blob].data + offset, 0, 8); return; }
        interp_fail(B->I, "The value of eval has a pointer to memory that the program won't have, e.g of a local variable of the eval");
    }
    int64_t addend = p - r->start;

    IrGlobal *global = r->global >= 0 ? B->I->module->globals.items[r->global] : NULL;
    if (global && global->source_kind != IR_SOURCE_NONE) {
        RunReloc reloc = { 0, -1, global->source_kind, global->source, global->source2, addend };
        bake_add_reloc(B, blob, offset, reloc);
        return;
    }
    if (global && global->kind != IR_GLOBAL_DATA) {
        interp_fail(B->I, "The value of eval has a pointer to '%s', which the program won't have", global->name);
    }

    // A copy of the block, with zeros before it (see RunData in allocator.sd)
    bool first_time = r->blob < 0;
    if (first_time) {
        int align = 16;
        if (global && global->align > align) align = global->align;
        r->blob = bake_new_blob(B, r->start, r->size, align, align);
    }
    int target = r->blob;
    RunReloc reloc = { 0, target, IR_SOURCE_NONE, NULL, NULL, addend };
    bake_add_reloc(B, blob, offset, reloc);

    if (pointee && pointee->kind != TYPE_VOID && pointee->size > 0) {
        // Each element of the type in the block, in step with the one it points to
        int64_t size  = pointee->size;
        int64_t first = addend % size;
        for (int i = 0; i < B->walked.count; i++) {
            BakeWalked w = B->walked.items[i];
            if (w.blob == target && w.first == first && w.type == pointee) return;
        }
        BakeWalked walked = { target, first, pointee };
        ir_array_push(B->walked, walked);
        for (int64_t at = first; at + size <= r->size; at += size) {
            bool referred = at >= addend && at < addend + count * size;
            if (!referred) B->speculative += 1;
            bake_value(B, pointee, target, at);
            if (!referred) B->speculative -= 1;
        }
    } else if (first_time && global) {
        // Data of the compiler's own: its pointers are known from its relocations
        for (int i = 0; i < global->relocs.count; i++) bake_pointer(B, NULL, target, global->relocs.items[i].offset);
    }
}

static void bake_pointer(Baker *B, Type *pointee, int blob, int64_t offset) {
    bake_pointer_count(B, pointee, blob, offset, 1);
}

static AstIdentifier *bake_member(TypeStruct *type, const char *name) {
    DynamicArray members = type->node->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = da_get_deref(members, i);
        if (strcmp(member->name, name) == 0) return member;
    }
    return NULL;
}

// The type of what a global of the interpreter stands for, e.g the type of a descriptor
static IrGlobal *bake_global_at(Baker *B, uint8_t *p) {
    if (p == NULL) return NULL;
    BakeRegion *r = bake_region_of(B, p);
    return r && r->global >= 0 ? B->I->module->globals.items[r->global] : NULL;
}

static void bake_value(Baker *B, Type *type, int blob, int64_t offset) {
    if (type == NULL) return;
    switch (type->kind) {
    case TYPE_STRING:
        bake_pointer_count(B, primitive_type(PRIMITIVE_U8), blob, offset, bake_read(B, blob, offset + 8));
        return;
    case TYPE_POINTER:
        bake_pointer(B, ((TypePointer *) type)->pointer_to, blob, offset);
        return;
    case TYPE_FUNCTION:
        bake_pointer(B, NULL, blob, offset);
        return;
    case TYPE_ARRAY: {
        TypeArray *array = (TypeArray *) type;
        if (array->array_kind == ARRAY_FIXED) {
            int64_t count = fixed_array_count(array);
            int64_t size  = array->elem_type->size;
            for (int64_t i = 0; i < count; i++) bake_value(B, array->elem_type, blob, offset + i * size);
        } else if (array->array_kind == ARRAY_SLICE) {
            bake_pointer_count(B, array->elem_type, blob, offset, bake_read(B, blob, offset + 8));
        } else if (array->struct_defn) {
            bake_value(B, (Type *) array->struct_defn, blob, offset);
        }
        return;
    }
    case TYPE_VARIADIC:
        bake_pointer(B, ((TypeVariadic *) type)->type, blob, offset);
        return;
    case TYPE_ANY: {
        // The value and the descriptor of its type
        IrGlobal *descriptor = bake_global_at(B, (uint8_t *) bake_read(B, blob, offset + 8));
        Type *held = descriptor && descriptor->source_kind == IR_SOURCE_TYPE_INFO ? descriptor->source : NULL;
        bake_pointer(B, held, blob, offset);
        bake_pointer(B, NULL, blob, offset + 8);
        return;
    }
    case TYPE_STRUCT: {
        TypeStruct *ts = (TypeStruct *) type;
        if (ts->node == NULL || ts->node->members == NULL) return;
        if (is_optional_type(type)) {
            if (B->value->blobs.items[blob].data[offset + optional_present_offset(type)] == 0) {
                memset(B->value->blobs.items[blob].data + offset, 0, type->size);   // Empty: what it held doesn't matter
                return;
            }
        }
        if (ts->node->is_interface) {
            AstIdentifier *value = bake_member(ts, "$value");
            AstIdentifier *table = bake_member(ts, "$table");
            if (!value || !table) return;
            if (bake_read(B, blob, offset + table->member_offset) == 0) return;

            // The memory of the eval that an Allocator points to is copied into the data of the program, which it
            // can't allocate from: the allocator of that memory there is RunData
            bool is_allocator = ts->identifier && strcmp(ts->identifier->name, "Allocator") == 0 && ts->node->head.file == B->parser->allocator_file;
            if (is_allocator && B->has_run_data_allocator) {
                memcpy(B->value->blobs.items[blob].data + offset + value->member_offset, B->run_data_allocator, 8);
                memcpy(B->value->blobs.items[blob].data + offset + table->member_offset, B->run_data_allocator + 8, 8);
            }

            // The table of the interface tells the type of the value
            IrGlobal *table_global = bake_global_at(B, (uint8_t *) bake_read(B, blob, offset + table->member_offset));
            Type *held = table_global && table_global->source_kind == IR_SOURCE_INTERFACE_TABLE ? table_global->source : NULL;
            if (held && held->kind == TYPE_POINTER) held = ((TypePointer *) held)->pointer_to;
            bake_pointer(B, held, blob, offset + value->member_offset);
            bake_pointer(B, NULL, blob, offset + table->member_offset);
            return;
        }
        DynamicArray members = ts->node->members->identifiers;
        if (ts->node->is_union) {
            uint32_t tag;
            memcpy(&tag, B->value->blobs.items[blob].data + offset, 4);
            if (tag > 0 && (int) tag < members.count) {
                AstIdentifier *variant = da_get_deref(members, tag);
                bake_value(B, variant->type, blob, offset + variant->member_offset);
            }
            return;
        }
        for (int i = 0; i < members.count; i++) {
            AstIdentifier *member = da_get_deref(members, i);
            if (member->flags & IDENTIFIER_IS_CONSTANT) continue;
            bake_value(B, member->type, blob, offset + member->member_offset);
        }
        return;
    }
    default:
        return; // Numbers, bools and enums are their bytes
    }
}

static RunValue *run_bake(Interp *I, Parser *parser, Type *type, uint8_t *bytes, IrFunction *run_data_allocator) {
    Baker *B = calloc(1, sizeof(Baker));
    B->I      = I;
    B->parser = parser;
    B->value  = calloc(1, sizeof(RunValue));

    // The regions of memory a pointer can point into: the globals and the blocks of C memory
    IrModule *module = I->module;
    B->regions = malloc((module->globals.count + I->blocks.count + 1) * sizeof(BakeRegion));
    for (int i = 0; i < module->globals.count; i++) {
        if (I->addresses[i] == NULL) continue;
        IrGlobal *global = module->globals.items[i];
        int64_t size = global->kind == IR_GLOBAL_DATA ? global->size : 1;
        B->regions[B->region_count++] = (BakeRegion){ I->addresses[i], size, i, -1 };
    }
    for (int i = 0; i < I->blocks.count; i++) {
        B->regions[B->region_count++] = (BakeRegion){ I->blocks.items[i].start, I->blocks.items[i].size, -1, -1 };
    }
    qsort(B->regions, B->region_count, sizeof(BakeRegion), bake_compare_regions);

    if (run_data_allocator) {
        int64_t args[1] = { (int64_t) B->run_data_allocator };
        if (interp_call(I, run_data_allocator, args, 1) == 0) B->has_run_data_allocator = true;
    }

    bake_new_blob(B, bytes, type->size, type_alignment(type), 0);
    bake_value(B, type, 0, 0);
    free(B->regions);
    free(B->walked.items);
    RunValue *value = B->value;
    free(B);
    return value;
}

// Runs the thunk of an eval (a function without parameters that gives the value) and gives its value: its bytes in
// 'out' (at least 16), and copied out with what it points to in *value when value isn't NULL
// The type whose descriptor the last eval of a pointer gave, e.g of #type(T). NULL if it isn't a descriptor
static Type *run_last_type_value;
Type *run_type_value(void) { return run_last_type_value; }

// How long the eval's took, for the report of the compiler (saad build --report). An eval inside another counts once, in
// the outer one
EvalTimes eval_times;

static double eval_clock(void) {
#ifdef _WIN32
    return (double) clock() / CLOCKS_PER_SEC;   // The time on the wall on Windows
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec + now.tv_nsec * 1e-9;
#endif
}

static bool run_thunk(Parser *parser, AstFunctionDefn *thunk, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, Type *type, uint8_t *out, void **value_out);

bool run_thunk_at_compile_time(Parser *parser, AstFunctionDefn *thunk, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, Type *type, uint8_t *out, void **value_out) {
    static int depth = 0;
    double start = eval_clock();
    depth++;
    bool ok = run_thunk(parser, thunk, ensure_checked, context, type, out, value_out);
    depth--;
    if (depth > 0) return ok;
    double seconds = eval_clock() - start;
    eval_times.seconds += seconds;
    eval_times.runs    += 1;
    return ok;
}

static bool run_thunk(Parser *parser, AstFunctionDefn *thunk, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, Type *type, uint8_t *out, void **value_out) {
    run_last_type_value = NULL;
    RunValue **value = (RunValue **) value_out;
    int thunk_global = -1, thrown_offset = -1, run_data_global = -1;
    IrModule *module = lower_run_thunk(parser, thunk, ensure_checked, context, &thunk_global, &thrown_offset, &run_data_global);
    if (module == NULL) return false;

    Interp *I = calloc(1, sizeof(Interp));
    I->module = module;
    I->parser = parser;
    I->at     = (Ast *)thunk;
    I->at_first = I->at;
    interp_place_globals(I);

    IrFunction *func = module->globals.items[thunk_global]->function;
    if (func == NULL) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)thunk, "Compiler Error: the function of eval wasn't lowered");
        return false;
    }

    if (setjmp(I->on_error)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)thunk, "%s", I->error);
        if (I->current && I->current->source_file && I->current != func) {
            report_error_ast(parser, LABEL_NOTE, NULL, "It was running %s, at %s:%d", I->current->source_name ? I->current->source_name : I->current->name, I->current->source_file, I->line);
        }
        return false;
    }

    // A function writes its results through the pointers of its first parameters, and gives 0, or an error it throws
    bool has_result = type && type->kind != TYPE_VOID;
    if (func->params.count != (has_result ? 1 : 0)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)thunk, "Compiler Error: the function of eval takes %d parameters", func->params.count);
        return false;
    }
    int64_t size = has_result && type->size > 16 ? type->size : 16;
    uint8_t *result = calloc(1, size + 16);
    int64_t args[1] = { (int64_t) result };
    int64_t thrown = interp_call(I, func, args, has_result ? 1 : 0);
    if (thrown != 0) {
        // thrownError: an error (*Error) whose first member is its message, a string (data, count)
        const char *text = NULL;
        int64_t     count = 0;
        if (I->thread_block && thrown_offset >= 0) {
            uint8_t *err = *(uint8_t **)((uint8_t *) I->thread_block + thrown_offset);
            if (err) { text = *(const char **) err; count = *(int64_t *)(err + 8); }
        }
        if (text && count > 0) report_error_ast(parser, LABEL_ERROR, (Ast *)thunk, "eval threw an error: %.*s", (int) count, text);
        else                   report_error_ast(parser, LABEL_ERROR, (Ast *)thunk, "eval threw an error");
        return false;
    }
    if (I->reported_error) return false;
    memcpy(out, result, 16);
    if (type && type->kind == TYPE_POINTER) {
        // A descriptor is a global of the type it describes, e.g a *Type of #type(T)
        uint8_t *pointer = *(uint8_t **) result;
        for (int i = 0; pointer && i < module->globals.count; i++) {
            IrGlobal *global = module->globals.items[i];
            if (I->addresses[i] == pointer && global->source_kind == IR_SOURCE_TYPE_INFO) run_last_type_value = global->source;
        }
    }
    if (type && type->kind == TYPE_STRING) {
        // Its bytes outlive the memory of the eval
        char *data; int64_t count;
        memcpy(&data, result, 8);
        memcpy(&count, result + 8, 8);
        char *copy = malloc(count + 1);
        if (count > 0) memcpy(copy, data, count);
        copy[count] = 0;
        memcpy(out, &copy, 8);
    }
    if (value && has_result) {
        IrFunction *run_data = run_data_global >= 0 ? module->globals.items[run_data_global]->function : NULL;
        *value = run_bake(I, parser, type, result, run_data);
    }

    // What the eval allocated is copied out: its memory is given back
    for (int i = 0; i < I->blocks.count; i++) {
        if (I->blocks.items[i].from_malloc && I->blocks.items[i].start != I->thread_block) free(I->blocks.items[i].start);
    }
    free(I->thread_block);
    free(I->stack);
    interp_free_codes(I);
    return true;
}


//
// compiler.functionChecked (std/prelude/compiler.sd), e.g with the checks of CheckCalls attributes, runs in a session of the
// interpreter that lasts as long as the compiler: what it uses is lowered once, and its globals stay from one function
// to the next. The tree of each function is copied into memory of the session, with its pointers set
//

void     *lower_session_new(Parser *parser, AstFunctionDefn *runner, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, int *runner_global, int *thrown_offset, int *run_data_allocator_global);
IrModule *lower_session_module(void *session);
int       lower_session_function(void *session, AstFunctionDefn *func);
int       lower_session_type_info(void *session, Type *type);
int       lower_session_attributes(void *session, AstIdentifier *ident);

typedef struct InterpSession {
    Parser   *parser;
    void     *lowering;
    Interp   *I;
    int       placed;         // The globals of the module that are placed
    int       runner_global;
    int       thrown_offset;
    uint8_t   run_data_allocator[16];
    bool      has_run_data_allocator;

    IrArray(struct { AstIdentifier *function; uint8_t *address; }) attributes;   // The attribute values of each function, once lowered
    void    **type_keys;      // The address of the descriptor of each type: a hash table, linear probing
    uint8_t **type_addresses;
    int       type_capacity;
    int       type_count;
    uint8_t  *memory;         // Of the trees, which the checks may keep: it isn't given back
    int64_t   memory_left;
} InterpSession;

static InterpSession *interp_session = NULL;

static void interp_session_place(InterpSession *S) {
    IrModule *module = S->I->module;
    if (S->placed == module->globals.count) return;
    interp_place_globals_from(S->I, S->placed);
    S->placed = module->globals.count;
}

static InterpSession *interp_session_get(Parser *parser, AstFunctionDefn *runner, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, Ast *at) {
    static Parser *failed;   // The runner couldn't be lowered for it, which is reported once
    if (interp_session && interp_session->parser == parser) return interp_session;
    if (failed == parser) return NULL;
    InterpSession *volatile S = calloc(1, sizeof(InterpSession));
    S->parser = parser;
    int run_data_global = -1;
    S->lowering = lower_session_new(parser, runner, ensure_checked, context, &S->runner_global, &S->thrown_offset, &run_data_global);
    if (S->lowering == NULL) { failed = parser; return NULL; }
    S->I = calloc(1, sizeof(Interp));
    S->I->module = lower_session_module(S->lowering);
    S->I->parser = parser;
    interp_session_place(S);

    // The Allocator of the lists of the trees: RunData of allocator.sd, which copies them to the heap when they grow
    IrFunction *run_data = run_data_global >= 0 ? S->I->module->globals.items[run_data_global]->function : NULL;
    if (run_data) {
        if (setjmp(S->I->on_error)) {
            report_error_ast(parser, LABEL_ERROR, at, "Compiler Error: runDataAllocator failed in the interpreter: %s", S->I->error);
            return NULL;
        }
        int64_t args[1] = { (int64_t) S->run_data_allocator };
        if (interp_call(S->I, run_data, args, 1) == 0) S->has_run_data_allocator = true;
    }
    interp_session = S;
    return S;
}

// The address of the attribute values of the function in the session (an array of any), lowered the first time. NULL
// when they can't be lowered, which is reported
static uint8_t *interp_session_attributes(InterpSession *S, AstIdentifier *function) {
    for (int i = 0; i < S->attributes.count; i++) {
        if (S->attributes.items[i].function == function) return S->attributes.items[i].address;
    }
    int global = lower_session_attributes(S->lowering, function);
    if (global < 0) return NULL;
    interp_session_place(S);
    typeof(*S->attributes.items) entry = { function, S->I->addresses[global] };
    ir_array_push(S->attributes, entry);
    return entry.address;
}

// The address of the descriptor of the type in the session, lowered the first time. NULL when it can't be lowered
static uint8_t *interp_session_type_info(InterpSession *S, Type *type) {
    if (S->type_count * 2 + 2 > S->type_capacity) {
        int     old_capacity = S->type_capacity;
        void  **old_keys = S->type_keys;
        uint8_t **old_addresses = S->type_addresses;
        S->type_capacity  = old_capacity ? old_capacity * 2 : 256;
        S->type_keys      = calloc(S->type_capacity, sizeof(void *));
        S->type_addresses = calloc(S->type_capacity, sizeof(uint8_t *));
        uintptr_t mask = S->type_capacity - 1;
        for (int i = 0; i < old_capacity; i++) {
            if (!old_keys[i]) continue;
            uintptr_t at = interp_block_hash((uintptr_t) old_keys[i]) & mask;
            while (S->type_keys[at]) at = (at + 1) & mask;
            S->type_keys[at] = old_keys[i];
            S->type_addresses[at] = old_addresses[i];
        }
        free(old_keys);
        free(old_addresses);
    }
    uintptr_t mask = S->type_capacity - 1;
    uintptr_t at = interp_block_hash((uintptr_t) type) & mask;
    while (S->type_keys[at]) {
        if (S->type_keys[at] == type) return S->type_addresses[at];
        at = (at + 1) & mask;
    }
    int global = lower_session_type_info(S->lowering, type);
    if (global < 0) return NULL;
    interp_session_place(S);
    S->type_keys[at] = type;
    S->type_addresses[at] = S->I->addresses[global];
    S->type_count += 1;
    return S->I->addresses[global];
}

// Memory of the session for a tree, 16 aligned
static uint8_t *interp_session_memory(InterpSession *S, int64_t size) {
    size = (size + 15) & ~(int64_t) 15;
    if (size > 64 * 1024) return calloc(1, size);
    if (size > S->memory_left) {
        S->memory = calloc(1, 1 << 20);
        S->memory_left = 1 << 20;
    }
    uint8_t *memory = S->memory;
    S->memory      += size;
    S->memory_left -= size;
    return memory;
}

// The name of the function that is called at the code, for a message, e.g of a check of it that failed
static const char *interp_called_name(Ast *at) {
    if (!at || at->kind != AST_FUNCTION_CALL) return NULL;
    AstFunctionDefn *func = ((AstFunctionCall *) at)->func_defn;
    return func && func->identifier ? func->identifier->name : NULL;
}

// The functions whose attribute values couldn't be lowered, e.g as a check of them has errors: reported once. A call of
// them gets no attributes after that
static struct { Parser *parser; IrArray(AstIdentifier *) functions; } interp_failed_attributes;

// Runs runner(tree): compiler.functionChecked with the tree of a function. The tree is one blob, whose pointers are its
// relocations: into the blob, to the descriptor of a type, or to the attribute values of a function. allocators are the
// offsets of the Allocators of the lists of the tree, and node_offsets those of its nodes, which reports point at
// (node_asts). False when a check reports an error or fails, which is reported
bool run_function_checked(Parser *parser, AstFunctionDefn *runner, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context,
                          uint8_t *tree, int64_t tree_size, RunReloc *relocs, int reloc_count, int *allocators, int allocator_count,
                          int *node_offsets, Ast **node_asts, int node_count, Ast *at) {
    if (interp_failed_attributes.parser != parser) {
        interp_failed_attributes.parser = parser;
        interp_failed_attributes.functions.count = 0;
    }
    InterpSession *S = interp_session_get(parser, runner, ensure_checked, context, at);
    if (S == NULL) return false;
    Interp *I = S->I;

    uint8_t *base = interp_session_memory(S, tree_size);
    memcpy(base, tree, tree_size);
    for (int i = 0; i < reloc_count; i++) {
        RunReloc reloc = relocs[i];
        uint8_t *target = NULL;
        if (reloc.blob == 0) {
            target = base + reloc.addend;
        } else if (reloc.kind == IR_SOURCE_TYPE_INFO) {
            target = interp_session_type_info(S, reloc.source);
            if (target == NULL) { interp_session = NULL; return false; }
            target += reloc.addend;
        } else if (reloc.kind == IR_SOURCE_ATTRIBUTES) {
            bool failed = false;
            for (int j = 0; j < interp_failed_attributes.functions.count; j++) {
                if (interp_failed_attributes.functions.items[j] == reloc.source) failed = true;
            }
            if (!failed) target = interp_session_attributes(S, reloc.source);
            if (target == NULL && !failed) {
                // Reported. The module may be half lowered, so a new session is made
                ir_array_push(interp_failed_attributes.functions, (AstIdentifier *) reloc.source);
                interp_session = NULL;
                return false;
            }
            if (target == NULL) memset(base + reloc.offset + 8, 0, 8);   // No attributes
        }
        memcpy(base + reloc.offset, &target, 8);
    }
    for (int i = 0; i < allocator_count; i++) {
        if (S->has_run_data_allocator) memcpy(base + allocators[i], S->run_data_allocator, 16);
    }
    uint8_t *small[64];
    uint8_t **node_addresses = node_count <= 64 ? small : malloc(node_count * sizeof(uint8_t *));
    for (int i = 0; i < node_count; i++) node_addresses[i] = base + node_offsets[i];
    int table_size = 16;
    while (table_size < node_count * 2) table_size *= 2;
    int *node_table = calloc(table_size, sizeof(int));
    for (int i = 0; i < node_count; i++) {
        uintptr_t mask = table_size - 1, slot = interp_block_hash((uintptr_t) node_addresses[i]) & mask;
        while (node_table[slot]) slot = (slot + 1) & mask;
        node_table[slot] = i + 1;
    }
    I->node_table      = node_table;
    I->node_table_size = table_size;

    I->steps          = 0;
    I->depth          = 0;
    I->stack_top      = 0;
    I->current        = NULL;
    I->at             = at;
    I->at_first       = at;
    I->reported_error = false;
    I->node_addresses = node_addresses;
    I->node_asts      = node_asts;
    I->node_count     = node_count;

    IrFunction *func = I->module->globals.items[S->runner_global]->function;
    volatile bool ok = true;
    if (setjmp(I->on_error)) {
        const char *name = interp_called_name(I->at);
        if (name) report_error_ast(parser, LABEL_ERROR, I->at, "The check of '%s' failed: %s", name, I->error);
        else      report_error_ast(parser, LABEL_ERROR, I->at, "A check failed: %s", I->error);
        if (I->current && I->current->source_file) {
            report_error_ast(parser, LABEL_NOTE, NULL, "It was running %s, at %s:%d", I->current->source_name ? I->current->source_name : I->current->name, I->current->source_file, I->line);
        }
        ok = false;
    } else {
        int64_t args[1] = { (int64_t) base };
        int64_t thrown = interp_call(I, func, args, 1);
        if (thrown != 0) {
            const char *text = NULL;
            int64_t     count = 0;
            if (I->thread_block && S->thrown_offset >= 0) {
                uint8_t *err = *(uint8_t **)((uint8_t *) I->thread_block + S->thrown_offset);
                if (err) { text = *(const char **) err; count = *(int64_t *)(err + 8); }
            }
            const char *name = interp_called_name(I->at);
            StringBuilder sb = sb_init(64);
            if (name) sb_append(&sb, "The check of '%s' threw an error", name);
            else      sb_append(&sb, "A check threw an error");
            if (text && count > 0) report_error_ast(parser, LABEL_ERROR, I->at, "%s: %.*s", sb_to_string(&sb), (int) count, text);
            else                   report_error_ast(parser, LABEL_ERROR, I->at, "%s", sb_to_string(&sb));
            ok = false;
        }
        if (I->reported_error) ok = false;
    }
    I->node_addresses = NULL;
    I->node_asts      = NULL;
    I->node_count     = 0;
    I->node_table      = NULL;
    I->node_table_size = 0;
    free(node_table);
    if (node_addresses != small) free(node_addresses);
    return ok;
}
