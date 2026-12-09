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
#define INTERP_MAX_STEPS 4000000000LL   // About 10 seconds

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
    bool        reported_error;
    uint8_t    *stack;           // The frames of the calls, see interp_frame_allocate
    int64_t     stack_top;
    int64_t     stack_capacity;
    uint8_t   **node_addresses;  // The nodes of the tree of a call that the check of an OnCall is given, and what they are of
    Ast       **node_asts;
    int         node_count;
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

static int64_t interp_load_value(IrType type, const uint8_t *at) {
    switch (type) {
    case IR_I8:  return *(const int8_t *) at;
    case IR_I16: { int16_t v; memcpy(&v, at, 2); return v; }
    case IR_I32: { int32_t v; memcpy(&v, at, 4); return v; }
    case IR_F32: { uint32_t v; memcpy(&v, at, 4); return v; }
    default:     { int64_t v; memcpy(&v, at, 8); return v; }
    }
}

static void interp_store_value(IrType type, uint8_t *at, int64_t value) {
    memcpy(at, &value, ir_type_size(type));   // Little endian: the low bytes
}

//
// C functions
//

typedef struct InterpExtern {
    const char *name;
    void       *address;
} InterpExtern;

// A C function of this process, or of the library of its extern block, e.g extern "libraylib.so" { ... }, which is
// loaded the first time
static void *interp_find_c_function(const char *name, const char *library) {
#ifdef _WIN32
    const char *modules[] = { library, "msvcrt.dll", "ucrtbase.dll", "kernel32.dll", "user32.dll", NULL };
    for (int i = library ? 0 : 1; modules[i]; i++) {
        void *module = GetModuleHandleA(modules[i]);
        if (!module) module = LoadLibraryA(modules[i]);
        if (module) {
            void *address = GetProcAddress(module, name);
            if (address) return address;
        }
    }
    return NULL;
#else
    void *address = dlsym(RTLD_DEFAULT, name);
    if (address || !library) return address;
    char names[3][300];
    snprintf(names[0], sizeof(names[0]), "%s", library);
    snprintf(names[1], sizeof(names[1]), "lib%s.so", library);
    snprintf(names[2], sizeof(names[2]), "%s.so", library);
    for (int i = 0; i < 3; i++) {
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

typedef int64_t (*InterpIntFunction)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double, double, double, double);
typedef double  (*InterpDoubleFunction)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double, double, double, double);
typedef float   (*InterpFloatFunction)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double, double, double, double);
// The same with the doubles as '...': the caller then says in al how many vector registers it uses, which a C function
// with '...' (printf) needs to find them
typedef int64_t (*InterpVariadicFunction)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, ...);
static InterpIntFunction    as_function_int(void *p)    { InterpIntFunction f;    memcpy(&f, &p, sizeof(f)); return f; }
#ifndef _WIN32   // Floats aren't passed to C functions on Windows yet
static InterpDoubleFunction as_function_double(void *p) { InterpDoubleFunction f; memcpy(&f, &p, sizeof(f)); return f; }
static InterpFloatFunction  as_function_float(void *p)  { InterpFloatFunction f;  memcpy(&f, &p, sizeof(f)); return f; }
static InterpVariadicFunction as_function_variadic(void *p) { InterpVariadicFunction f; memcpy(&f, &p, sizeof(f)); return f; }
#endif

// Calls a C function with the arguments of their IR types. On System V, the integers go in their registers and the floats
// in theirs, each in order, so one signature of 6 integers and 8 doubles fits every function of up to that many
static int64_t interp_call_c_function(Interp *I, IrGlobal *global, IrCall *call, int64_t *args, IrType *arg_types) {
    const char *name = global->name;
    if (strcmp(name, "runtime_compare_strings") == 0) return interp_compare_strings((uint8_t *) args[0], (uint8_t *) args[1]);
    if (strcmp(name, "runtime_builtin_assert") == 0) {
        if ((args[0] & 0xff) == 0) interp_fail(I, "An assert failed in eval, at line %lld", (long long) args[2]);
        return 0;
    }
    if (strcmp(name, "exit") == 0 || strcmp(name, "_exit") == 0 || strcmp(name, "ExitProcess") == 0) {
        interp_fail(I, "eval ended the program with exit(%lld)", (long long) args[0]);
    }
    if (strcmp(name, "abort") == 0) interp_fail(I, "eval aborted");

    // The key of the @threadLocal blocks (std/prelude/thread_blocks.sd): an eval has one thread, so one block
    if (strcmp(name, "pthread_key_create") == 0) { if (args[0]) *(uint32_t *) args[0] = 1; return 0; }
    if (strcmp(name, "FlsAlloc") == 0)           return 1;
    if (strcmp(name, "pthread_getspecific") == 0 || strcmp(name, "FlsGetValue") == 0) return (int64_t) I->thread_block;
    if (strcmp(name, "pthread_setspecific") == 0 || strcmp(name, "FlsSetValue") == 0) {
        I->thread_block = (void *) args[1];
        return strcmp(name, "FlsSetValue") == 0 ? 1 : 0;
    }

    void *address = I->addresses[global->index];
    if (address == NULL) {
        if (global->library) interp_fail(I, "eval can't find the C function '%s' in the library '%s'", name, global->library);
        interp_fail(I, "eval can't find the C function '%s'", name);
    }

    bool variadic = false;
    int64_t ints[6] = {0};
    double  floats[8] = {0};
    int int_count = 0, float_count = 0;
    for (int i = 0; i < call->arg_count; i++) {
        if (call->arg_is_vararg && call->arg_is_vararg[i]) variadic = true;
        if (ir_type_is_float(arg_types[i])) {
            if (float_count == 8) interp_fail(I, "eval can't call '%s', which takes more than 8 floats", name);
            double d = 0;
            bool through_dots = call->arg_is_vararg && call->arg_is_vararg[i];
            if (arg_types[i] == IR_F32 && through_dots) { float f; uint32_t bits = (uint32_t) args[i]; memcpy(&f, &bits, 4); d = f; } // Made a double, like C does
            else if (arg_types[i] == IR_F32) { uint64_t bits = (uint32_t) args[i]; memcpy(&d, &bits, 8); }   // The float in the low bits
            else memcpy(&d, &args[i], 8);
            floats[float_count++] = d;
        } else {
            if (int_count == 6) interp_fail(I, "eval can't call '%s', which takes more than 6 integers", name);
            ints[int_count++] = args[i];
        }
    }
#ifdef _WIN32
    (void)floats; (void)variadic;
    if (float_count > 0) interp_fail(I, "eval can't call the C function '%s' with floats on Windows yet", name);
    if (ir_type_is_float(call->return_type)) interp_fail(I, "eval can't call the C function '%s', which gives a float, on Windows yet", name);
    int64_t result = as_function_int(address)(ints[0], ints[1], ints[2], ints[3], ints[4], ints[5], 0, 0, 0, 0, 0, 0, 0, 0);
    interp_track_memory(I, name, args, result);
    return result;
#else
    if (ir_type_is_float(call->return_type)) {
        if (call->return_type == IR_F32) {
            float f = as_function_float(address)(ints[0], ints[1], ints[2], ints[3], ints[4], ints[5], floats[0], floats[1], floats[2], floats[3], floats[4], floats[5], floats[6], floats[7]);
            return interp_make_float(IR_F32, f);
        }
        double d = as_function_double(address)(ints[0], ints[1], ints[2], ints[3], ints[4], ints[5], floats[0], floats[1], floats[2], floats[3], floats[4], floats[5], floats[6], floats[7]);
        return interp_make_float(IR_F64, d);
    }
    int64_t result;
    if (variadic) result = as_function_variadic(address)(ints[0], ints[1], ints[2], ints[3], ints[4], ints[5], floats[0], floats[1], floats[2], floats[3], floats[4], floats[5], floats[6], floats[7]);
    else          result = as_function_int(address)(ints[0], ints[1], ints[2], ints[3], ints[4], ints[5], floats[0], floats[1], floats[2], floats[3], floats[4], floats[5], floats[6], floats[7]);
    interp_track_memory(I, name, args, result);
    return call->return_type == IR_VOID ? 0 : interp_canonical(call->return_type, result);
#endif
}

//
// Functions of the program
//

static int64_t interp_call(Interp *I, IrFunction *func, int64_t *args, int arg_count);

// The global of a function by its address, for a call through a pointer
static IrGlobal *interp_function_at(Interp *I, uint8_t *address) {
    for (int i = 0; i < I->module->globals.count; i++) {
        if (I->addresses[i] == address) return I->module->globals.items[i];
    }
    return NULL;
}

static uint8_t *interp_address_of(Interp *I, int64_t *regs, uint8_t **slots, IrAddr addr) {
    switch (addr.kind) {
    case IR_ADDR_VREG:   return (uint8_t *) regs[addr.base] + addr.offset;
    case IR_ADDR_SLOT:   return slots[addr.base] + addr.offset;
    case IR_ADDR_GLOBAL: {
        uint8_t *base = I->addresses[addr.base];
        if (base == NULL) interp_fail(I, "eval uses '%s', which isn't in the compiler", I->module->globals.items[addr.base]->name);
        return base + addr.offset;
    }
    default: interp_fail(I, "Compiler Error: an address without a kind in eval");
    }
}

// compiler.reportInEval of std/prelude/compiler.sd, which the compiler takes in place of the program
static bool interp_is_compiler_report(Interp *I, IrFunction *func) {
    if (func == NULL || I->parser == NULL || I->parser->compiler_file_path == NULL || func->source_file == NULL) return false;
    if (func->source_name == NULL || strstr(func->source_name, "reportInEval") == NULL) return false;
    return strcmp(func->source_file, I->parser->compiler_file_path) == 0 || strstr(func->source_file, "compiler.sd") != NULL;
}

static int64_t interp_call_instruction(Interp *I, IrFunction *func, int64_t *regs, IrCall *call) {
    int64_t args[64];
    IrType  types[64];
    if (call->arg_count > 64) interp_fail(I, "eval can't make a call with more than 64 arguments");
    for (int i = 0; i < call->arg_count; i++) {
        args[i]  = regs[call->args[i]];
        types[i] = ir_vreg_type(func, call->args[i]);
    }

    IrGlobal *global = NULL;
    if (call->callee_kind == IR_CALLEE_DIRECT) {
        global = I->module->globals.items[call->callee];
    } else {
        global = interp_function_at(I, (uint8_t *) regs[call->callee]);
        if (global == NULL) interp_fail(I, "eval called a pointer that isn't a function");
    }
    if (global->kind == IR_GLOBAL_FUNCTION && interp_is_compiler_report(I, global->function) && call->arg_count == 4) {
        // compiler.reportInEval(kind, at, data, count): at a node of the tree of the call, or at the eval or the call
        const char *labels[] = { LABEL_ERROR, LABEL_WARNING, LABEL_NOTE, LABEL_HINT };
        int64_t kind = args[0] >= 0 && args[0] < 4 ? args[0] : 0;
        Ast *at = I->at;
        for (int i = 0; args[1] && i < I->node_count; i++) {
            if (I->node_addresses[i] == (uint8_t *) args[1]) at = I->node_asts[i];
        }
        report_error_ast(I->parser, labels[kind], at, "%.*s", (int) args[3], (const char *) args[2]);
        if (kind == 0) I->reported_error = true;
        return 0;
    }
    if (global->kind == IR_GLOBAL_FUNCTION) return interp_call(I, global->function, args, call->arg_count);
    return interp_call_c_function(I, global, call, args, types);
}

// Zeroed memory for the frame of a call, on the stack of the interpreter, which is given back when the call returns. On
// the heap when the stack is full
static void *interp_frame_allocate(Interp *I, int64_t size, bool *heap) {
    size = (size + 15) & ~(int64_t) 15;
    if (I->stack == NULL) {
        I->stack_capacity = 8 << 20;
        I->stack = malloc(I->stack_capacity);
    }
    if (I->stack && I->stack_top + size <= I->stack_capacity) {
        void *memory = I->stack + I->stack_top;
        I->stack_top += size;
        memset(memory, 0, size);
        *heap = false;
        return memory;
    }
    *heap = true;
    return calloc(1, size);
}

static int64_t interp_call(Interp *I, IrFunction *func, int64_t *args, int arg_count) {
    if (++I->depth > INTERP_MAX_DEPTH) interp_fail(I, "eval called more than %d functions in each other, e.g a recursion that doesn't end", INTERP_MAX_DEPTH);
    IrFunction *saved_current = I->current;
    I->current = func;

    int64_t stack_top = I->stack_top;
    bool regs_heap, offsets_heap, frame_heap, slots_heap;
    int64_t *regs = interp_frame_allocate(I, (func->vreg_types.count > 0 ? func->vreg_types.count : 1) * sizeof(int64_t), &regs_heap);

    // The frame: the slots, each at its alignment
    int frame_size = 0;
    int *offsets = interp_frame_allocate(I, (func->slots.count + 1) * sizeof(int), &offsets_heap);
    for (int i = 0; i < func->slots.count; i++) {
        int align = func->slots.items[i].align > 0 ? func->slots.items[i].align : 1;
        frame_size = (frame_size + align - 1) / align * align;
        offsets[i] = frame_size;
        frame_size += func->slots.items[i].size;
    }
    uint8_t *frame = interp_frame_allocate(I, frame_size + 16, &frame_heap);
    uint8_t *aligned = (uint8_t *)(((uintptr_t) frame + 15) & ~(uintptr_t) 15);
    uint8_t **slots = interp_frame_allocate(I, (func->slots.count + 1) * sizeof(uint8_t *), &slots_heap);
    for (int i = 0; i < func->slots.count; i++) slots[i] = aligned + offsets[i];

    if (arg_count != func->params.count) interp_fail(I, "Compiler Error: %s got %d arguments in eval, and takes %d", func->name, arg_count, func->params.count);
    for (int i = 0; i < arg_count; i++) regs[func->params.items[i]] = args[i];

    int64_t result = 0;
    IrBlock *block = func->blocks.items[0];
    while (true) {
        for (int n = 0; n < block->insts.count; n++) {
            IrInst *inst = &block->insts.items[n];
            if (++I->steps > INTERP_MAX_STEPS) interp_fail(I, "eval ran too long (more than %lld instructions)", (long long) INTERP_MAX_STEPS);
            if (inst->line) I->line = inst->line & ~IR_LINE_GENERATED;
            IrType  type = inst->type;
            int64_t a = inst->a >= 0 ? regs[inst->a] : 0;
            int64_t b = inst->b >= 0 ? regs[inst->b] : 0;
            int64_t value = 0;

            switch (inst->op) {
            case IR_NOP: continue;
            case IR_CONST:       value = interp_canonical(type, inst->imm); break;
            case IR_CONST_FLOAT: value = interp_make_float(type, inst->fimm); break;
            case IR_COPY:        value = a; break;
            case IR_SLOT_ADDR:   value = (int64_t) slots[inst->imm]; break;
            case IR_GLOBAL_ADDR: {
                uint8_t *address = I->addresses[inst->imm];
                if (address == NULL) interp_fail(I, "eval uses '%s', which isn't in the compiler", I->module->globals.items[inst->imm]->name);
                value = (int64_t) address;
                break;
            }
            case IR_LOAD: {
                uint8_t *at = interp_address_of(I, regs, slots, inst->addr);
                if (at == NULL || (uintptr_t) at < 4096) interp_fail(I, "eval read through a null pointer");
                value = interp_load_value(type, at);
                break;
            }
            case IR_STORE: {
                uint8_t *at = interp_address_of(I, regs, slots, inst->addr);
                if (at == NULL || (uintptr_t) at < 4096) interp_fail(I, "eval wrote through a null pointer");
                interp_store_value(type, at, a);
                continue;
            }
            case IR_PTR_ADD: value = a + b; break;
            case IR_MEMCPY:  if (inst->imm) memmove((void *) a, (void *) b, (size_t) inst->imm); continue;
            case IR_MEMSET:  if (inst->imm) memset((void *) a, (int)(uint8_t) inst->imm2, (size_t) inst->imm); continue;

            case IR_ADD: value = interp_canonical(type, (int64_t)((uint64_t) a + (uint64_t) b)); break;
            case IR_SUB: value = interp_canonical(type, (int64_t)((uint64_t) a - (uint64_t) b)); break;
            case IR_MUL: value = interp_canonical(type, (int64_t)((uint64_t) a * (uint64_t) b)); break;
            case IR_SDIV:
                if (b == 0) interp_fail(I, "eval divided by zero");
                value = (b == -1) ? interp_canonical(type, (int64_t)(0 - (uint64_t) a)) : interp_canonical(type, a / b);
                break;
            case IR_SREM:
                if (b == 0) interp_fail(I, "eval divided by zero");
                value = (b == -1) ? 0 : interp_canonical(type, a % b);
                break;
            case IR_UDIV:
                if (interp_unsigned_bits(type, b) == 0) interp_fail(I, "eval divided by zero");
                value = interp_canonical(type, (int64_t)(interp_unsigned_bits(type, a) / interp_unsigned_bits(type, b)));
                break;
            case IR_UREM:
                if (interp_unsigned_bits(type, b) == 0) interp_fail(I, "eval divided by zero");
                value = interp_canonical(type, (int64_t)(interp_unsigned_bits(type, a) % interp_unsigned_bits(type, b)));
                break;
            case IR_AND:  value = a & b; break;
            case IR_OR:   value = a | b; break;
            case IR_XOR:  value = interp_canonical(type, a ^ b); break;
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
                bool r = false;
                switch (inst->cmp) {
                case IR_CMP_EQ:  r = ua == ub; break;
                case IR_CMP_NE:  r = ua != ub; break;
                case IR_CMP_SLT: r = sa <  sb; break;
                case IR_CMP_SLE: r = sa <= sb; break;
                case IR_CMP_SGT: r = sa >  sb; break;
                case IR_CMP_SGE: r = sa >= sb; break;
                case IR_CMP_ULT: r = ua <  ub; break;
                case IR_CMP_ULE: r = ua <= ub; break;
                case IR_CMP_UGT: r = ua >  ub; break;
                case IR_CMP_UGE: r = ua >= ub; break;
                default: interp_fail(I, "Compiler Error: a float comparison in an icmp in eval");
                }
                value = r;
                break;
            }
            case IR_FCMP: {
                double fa = interp_get_float(type, a), fb = interp_get_float(type, b);
                bool unordered = isnan(fa) || isnan(fb);
                bool r = false;
                switch (inst->cmp) {
                case IR_CMP_OEQ: r = !unordered && fa == fb; break;
                case IR_CMP_UNE: r = unordered || fa != fb; break;
                case IR_CMP_OLT: r = !unordered && fa <  fb; break;
                case IR_CMP_OLE: r = !unordered && fa <= fb; break;
                case IR_CMP_OGT: r = !unordered && fa >  fb; break;
                case IR_CMP_OGE: r = !unordered && fa >= fb; break;
                default: interp_fail(I, "Compiler Error: an integer comparison in an fcmp in eval");
                }
                value = r;
                break;
            }

            case IR_SEXT:   value = interp_canonical(type, interp_canonical(ir_vreg_type(func, inst->a), a)); break;
            case IR_ZEXT:   value = interp_canonical(type, (int64_t) interp_unsigned_bits(ir_vreg_type(func, inst->a), a)); break;
            case IR_TRUNC:  value = interp_canonical(type, a); break;
            case IR_SITOFP: value = interp_make_float(type, (double) interp_canonical(ir_vreg_type(func, inst->a), a)); break;
            case IR_UITOFP: value = interp_make_float(type, (double) interp_unsigned_bits(ir_vreg_type(func, inst->a), a)); break;
            case IR_FPTOSI: value = interp_canonical(type, (int64_t) interp_get_float(ir_vreg_type(func, inst->a), a)); break;
            case IR_FPTOUI: value = interp_canonical(type, (int64_t)(uint64_t) interp_get_float(ir_vreg_type(func, inst->a), a)); break;
            case IR_FPEXT:
            case IR_FPTRUNC: value = interp_make_float(type, interp_get_float(ir_vreg_type(func, inst->a), a)); break;
            case IR_BITCAST: {
                IrType from = ir_vreg_type(func, inst->a);
                if (ir_type_is_float(type) || ir_type_is_float(from)) value = (int64_t) interp_unsigned_bits(ir_type_size(type) == 4 ? IR_I32 : IR_I64, a);
                else value = interp_canonical(type, a);
                if (!ir_type_is_float(type)) value = interp_canonical(type, value);
                break;
            }

            case IR_CALL: {
                value = interp_call_instruction(I, func, regs, inst->call);
                I->current = func;
                if (inst->dst < 0) continue;
                break;
            }
            default:
                interp_fail(I, "Compiler Error: eval can't run the IR operation %d", inst->op);
            }
            if (inst->dst >= 0) regs[inst->dst] = value;
        }

        IrTerm *term = &block->term;
        if (term->kind == IR_TERM_JMP) { block = term->target; continue; }
        if (term->kind == IR_TERM_BR)  { block = (regs[term->cond] & 0xff) ? term->target : term->else_target; continue; }
        if (term->kind == IR_TERM_RET) { result = term->value >= 0 ? regs[term->value] : 0; break; }
        interp_fail(I, "Compiler Error: a block without an end in eval");
    }

    if (regs_heap)    free(regs);
    if (frame_heap)   free(frame);
    if (slots_heap)   free(slots);
    if (offsets_heap) free(offsets);
    I->stack_top = stack_top;
    I->depth -= 1;
    I->current = saved_current;
    return result;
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
        } else {
            I->addresses[i] = interp_find_c_function(global->name, global->library);   // NULL if not found: an error when it is called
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
    return true;
}


//
// The checks of OnCall attributes (std/prelude/compiler.sd) run in a session of the interpreter that lasts as long as the
// compiler: a check is lowered once, with what it uses, and each tree it is given is a value lowered into the same
// module. Its globals stay from one call to the next
//

void     *lower_session_new(Parser *parser, AstFunctionDefn *runner, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, int *runner_global, int *thrown_offset, int *run_data_allocator_global);
IrModule *lower_session_module(void *session);
int       lower_session_function(void *session, AstFunctionDefn *func);
int       lower_session_value(void *session, RunValue *value);

typedef struct InterpSession {
    Parser  *parser;
    void    *lowering;
    Interp  *I;
    int      placed;         // The globals of the module that are placed
    int      runner_global;
    int      thrown_offset;
    uint8_t  run_data_allocator[16];
    bool     has_run_data_allocator;
} InterpSession;

static InterpSession *interp_session = NULL;

static void interp_session_place(InterpSession *S) {
    IrModule *module = S->I->module;
    if (S->placed == module->globals.count) return;
    interp_place_globals_from(S->I, S->placed);
    S->placed = module->globals.count;
}

static InterpSession *interp_session_get(Parser *parser, AstFunctionDefn *runner, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, Ast *at) {
    if (interp_session && interp_session->parser == parser) return interp_session;
    InterpSession *volatile S = calloc(1, sizeof(InterpSession));
    S->parser = parser;
    int run_data_global = -1;
    S->lowering = lower_session_new(parser, runner, ensure_checked, context, &S->runner_global, &S->thrown_offset, &run_data_global);
    if (S->lowering == NULL) return NULL;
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

// Runs the check of the OnCall attribute of a function for a call: runner(check, tree), with the tree baked into the
// session as one blob. allocators are the offsets of the Allocators of the lists of the tree, and node_offsets those of its
// nodes, which reports point at (node_asts). False when the check reports an error or fails, which is reported
bool run_on_call(Parser *parser, AstFunctionDefn *runner, AstFunctionDefn *check, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context,
                 RunValue *tree, int *allocators, int allocator_count, int *node_offsets, Ast **node_asts, int node_count, Ast *at, const char *function_name) {
    InterpSession *S = interp_session_get(parser, runner, ensure_checked, context, at);
    if (S == NULL) return false;
    Interp *I = S->I;

    int check_global = lower_session_function(S->lowering, check);
    if (check_global < 0) { interp_session = NULL; return false; }   // Reported. The module may be half lowered, so a new session is made
    int global = lower_session_value(S->lowering, tree);
    if (global < 0) { interp_session = NULL; return false; }
    interp_session_place(S);

    uint8_t *base = I->addresses[global] + tree->blobs.items[0].prefix;
    for (int i = 0; i < allocator_count; i++) {
        if (S->has_run_data_allocator) memcpy(base + allocators[i], S->run_data_allocator, 16);
    }
    uint8_t **node_addresses = malloc((node_count + 1) * sizeof(uint8_t *));
    for (int i = 0; i < node_count; i++) node_addresses[i] = base + node_offsets[i];

    I->steps          = 0;
    I->depth          = 0;
    I->stack_top      = 0;
    I->current        = NULL;
    I->at             = at;
    I->reported_error = false;
    I->node_addresses = node_addresses;
    I->node_asts      = node_asts;
    I->node_count     = node_count;

    IrFunction *func = I->module->globals.items[S->runner_global]->function;
    volatile bool ok = true;
    if (setjmp(I->on_error)) {
        report_error_ast(parser, LABEL_ERROR, at, "The check of '%s' failed: %s", function_name, I->error);
        if (I->current && I->current->source_file) {
            report_error_ast(parser, LABEL_NOTE, NULL, "It was running %s, at %s:%d", I->current->source_name ? I->current->source_name : I->current->name, I->current->source_file, I->line);
        }
        ok = false;
    } else {
        int64_t args[2] = { (int64_t) I->addresses[check_global], (int64_t) node_addresses[0] };
        int64_t thrown = interp_call(I, func, args, 2);
        if (thrown != 0) {
            const char *text = NULL;
            int64_t     count = 0;
            if (I->thread_block && S->thrown_offset >= 0) {
                uint8_t *err = *(uint8_t **)((uint8_t *) I->thread_block + S->thrown_offset);
                if (err) { text = *(const char **) err; count = *(int64_t *)(err + 8); }
            }
            if (text && count > 0) report_error_ast(parser, LABEL_ERROR, at, "The check of '%s' threw an error: %.*s", function_name, (int) count, text);
            else                   report_error_ast(parser, LABEL_ERROR, at, "The check of '%s' threw an error", function_name);
            ok = false;
        }
        if (I->reported_error) ok = false;
    }
    I->node_addresses = NULL;
    I->node_asts      = NULL;
    I->node_count     = 0;
    free(node_addresses);
    return ok;
}
