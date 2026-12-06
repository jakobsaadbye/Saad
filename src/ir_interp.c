//////////////////////////////////////////////////////////////////////////////////////////
//
// The interpreter of the IR, for #run (see docs/compile_time.md)
//
// It runs the IR that the backends get, so a function does the same while compiling as when the program runs. The
// memory of the interpreted program is the memory of the compiler: a pointer is a pointer of this process, laid out like
// the x64 target (8 byte pointers, little endian), so the value of a #run can be read as it is.
//
//   * A vreg holds 64 bits. An integer is kept sign extended from the width of its type, so a comparison or a
//     conversion only has to look at the width when it is unsigned.
//   * A slot is memory of its function's frame; a global is a copy of its data, with its relocations set to the
//     addresses of the copies.
//   * A function has an address of its own (a byte of memory), so a pointer to it can be stored and called.
//   * A C function is called directly, if it is in the list of the ones a #run may call (files, the clock, memory,
//     maths and the block of a thread). Others are an error.
//
//////////////////////////////////////////////////////////////////////////////////////////

#include <setjmp.h>
#include <stdarg.h>
#include <math.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

IrModule *lower_run_thunk(Parser *parser, AstFunctionDefn *thunk, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, int *thunk_global_index, int *thrown_offset);

#define INTERP_MAX_DEPTH 2000
#define INTERP_MAX_STEPS 4000000000LL   // About 10 seconds

typedef struct Interp {
    IrModule  *module;
    uint8_t  **addresses;    // The address of each global
    int64_t    steps;
    int        depth;
    char       error[512];
    jmp_buf    on_error;
    IrFunction *current;     // For the error: the function that was running
    int         line;
    void       *thread_block; // The block of the @threadLocal globals: a #run is one thread, with one key
} Interp;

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

// What a #run may call of C: memory, files, the clock, maths and the block of a thread
static const char *interp_allowed_c_functions[] = {
    "malloc", "calloc", "realloc", "free", "memcpy", "memmove", "memset", "memcmp", "strlen", "strcmp", "strncmp",
    "write", "read", "open", "close", "lseek", "fstat", "stat", "fopen", "fclose", "fread", "fwrite", "fflush", "fseek",
    "ftell", "fputs", "puts", "putchar", "getenv", "clock", "clock_gettime", "time", "gettimeofday", "nanosleep",
    "sprintf", "pthread_getspecific", "pthread_setspecific", "pthread_key_create", "pthread_self", "mmap", "munmap", "getpid",
    "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "sqrt", "pow", "exp", "log", "log2", "log10", "floor", "ceil",
    "round", "trunc", "fmod", "sinf", "cosf", "tanf", "sqrtf", "powf", "expf", "logf", "floorf", "ceilf", "roundf", "fmodf",
    "atan2f", "strtod", "strtol", "strtoll", "snprintf", "getcwd", "mkdir", "unlink", "rename", "opendir", "readdir", "closedir",
    "FlsAlloc", "FlsGetValue", "FlsSetValue", "GetStdHandle", "WriteFile", "ReadFile", "CreateFileA", "CreateFileW",
    "CloseHandle", "GetFileSizeEx", "GetLastError", "QueryPerformanceCounter", "QueryPerformanceFrequency",
    "VirtualAlloc", "VirtualFree", "GetProcessHeap", "HeapAlloc", "HeapFree", "HeapReAlloc", "Sleep",
    "MultiByteToWideChar", "WideCharToMultiByte", "GetCurrentDirectoryA", "GetFullPathNameA",
    NULL,
};

static void *interp_find_c_function(const char *name) {
    bool allowed = false;
    for (int i = 0; interp_allowed_c_functions[i]; i++) {
        if (strcmp(interp_allowed_c_functions[i], name) == 0) { allowed = true; break; }
    }
    if (!allowed) return NULL;
#ifdef _WIN32
    const char *modules[] = { "msvcrt.dll", "ucrtbase.dll", "kernel32.dll", NULL };
    for (int i = 0; modules[i]; i++) {
        HMODULE module = GetModuleHandleA(modules[i]);
        if (!module) module = LoadLibraryA(modules[i]);
        if (module) {
            FARPROC procedure = GetProcAddress(module, name);
            void *address = NULL;
            memcpy(&address, &procedure, sizeof(address));
            if (address) return address;
        }
    }
    return NULL;
#else
    return dlsym(RTLD_DEFAULT, name);
#endif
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
static InterpIntFunction    as_function_int(void *p)    { InterpIntFunction f;    memcpy(&f, &p, sizeof(f)); return f; }
static InterpDoubleFunction as_function_double(void *p) { InterpDoubleFunction f; memcpy(&f, &p, sizeof(f)); return f; }
static InterpFloatFunction  as_function_float(void *p)  { InterpFloatFunction f;  memcpy(&f, &p, sizeof(f)); return f; }

// Calls a C function with the arguments of their IR types. On System V, the integers go in their registers and the floats
// in theirs, each in order, so one signature of 6 integers and 8 doubles fits every function of up to that many
static int64_t interp_call_c_function(Interp *I, IrGlobal *global, IrCall *call, int64_t *args, IrType *arg_types) {
    const char *name = global->name;
    if (strcmp(name, "runtime_compare_strings") == 0) return interp_compare_strings((uint8_t *) args[0], (uint8_t *) args[1]);
    if (strcmp(name, "runtime_builtin_assert") == 0) {
        if ((args[0] & 0xff) == 0) interp_fail(I, "An assert failed in #run, at line %lld", (long long) args[2]);
        return 0;
    }
    if (strcmp(name, "exit") == 0 || strcmp(name, "_exit") == 0 || strcmp(name, "ExitProcess") == 0) {
        interp_fail(I, "#run ended the program with exit(%lld)", (long long) args[0]);
    }
    if (strcmp(name, "abort") == 0) interp_fail(I, "#run aborted");

    // The key of the @threadLocal blocks (std/prelude/thread_blocks.sd): a #run has one thread, so one block
    if (strcmp(name, "pthread_key_create") == 0) { if (args[0]) *(uint32_t *) args[0] = 1; return 0; }
    if (strcmp(name, "FlsAlloc") == 0)           return 1;
    if (strcmp(name, "pthread_getspecific") == 0 || strcmp(name, "FlsGetValue") == 0) return (int64_t) I->thread_block;
    if (strcmp(name, "pthread_setspecific") == 0 || strcmp(name, "FlsSetValue") == 0) {
        I->thread_block = (void *) args[1];
        return strcmp(name, "FlsSetValue") == 0 ? 1 : 0;
    }

    void *address = I->addresses[global->index];
    if (address == NULL) interp_fail(I, "#run can't call the C function '%s' (a #run can call the C functions of memory, files, the clock and maths)", name);

    int64_t ints[6] = {0};
    double  floats[8] = {0};
    int int_count = 0, float_count = 0;
    for (int i = 0; i < call->arg_count; i++) {
        if (call->arg_is_vararg && call->arg_is_vararg[i] && ir_type_is_float(arg_types[i])) {
            interp_fail(I, "#run can't pass a float to the '...' of the C function '%s'", name);
        }
        if (ir_type_is_float(arg_types[i])) {
            if (float_count == 8) interp_fail(I, "#run can't call '%s', which takes more than 8 floats", name);
            double d = 0;
            if (arg_types[i] == IR_F32) { uint64_t bits = (uint32_t) args[i]; memcpy(&d, &bits, 8); }   // The float in the low bits
            else memcpy(&d, &args[i], 8);
            floats[float_count++] = d;
        } else {
            if (int_count == 6) interp_fail(I, "#run can't call '%s', which takes more than 6 integers", name);
            ints[int_count++] = args[i];
        }
    }
#ifdef _WIN32
    if (float_count > 0) interp_fail(I, "#run can't call the C function '%s' with floats on Windows yet", name);
    if (ir_type_is_float(call->return_type)) interp_fail(I, "#run can't call the C function '%s', which gives a float, on Windows yet", name);
    return as_function_int(address)(ints[0], ints[1], ints[2], ints[3], ints[4], ints[5], 0, 0, 0, 0, 0, 0, 0, 0);
#else
    if (ir_type_is_float(call->return_type)) {
        if (call->return_type == IR_F32) {
            float f = as_function_float(address)(ints[0], ints[1], ints[2], ints[3], ints[4], ints[5], floats[0], floats[1], floats[2], floats[3], floats[4], floats[5], floats[6], floats[7]);
            return interp_make_float(IR_F32, f);
        }
        double d = as_function_double(address)(ints[0], ints[1], ints[2], ints[3], ints[4], ints[5], floats[0], floats[1], floats[2], floats[3], floats[4], floats[5], floats[6], floats[7]);
        return interp_make_float(IR_F64, d);
    }
    int64_t result = as_function_int(address)(ints[0], ints[1], ints[2], ints[3], ints[4], ints[5], floats[0], floats[1], floats[2], floats[3], floats[4], floats[5], floats[6], floats[7]);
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
        if (base == NULL) interp_fail(I, "#run uses '%s', which isn't in the compiler", I->module->globals.items[addr.base]->name);
        return base + addr.offset;
    }
    default: interp_fail(I, "Compiler Error: an address without a kind in #run");
    }
}

static int64_t interp_call_instruction(Interp *I, IrFunction *func, int64_t *regs, IrCall *call) {
    int64_t args[64];
    IrType  types[64];
    if (call->arg_count > 64) interp_fail(I, "#run can't make a call with more than 64 arguments");
    for (int i = 0; i < call->arg_count; i++) {
        args[i]  = regs[call->args[i]];
        types[i] = ir_vreg_type(func, call->args[i]);
    }

    IrGlobal *global = NULL;
    if (call->callee_kind == IR_CALLEE_DIRECT) {
        global = I->module->globals.items[call->callee];
    } else {
        global = interp_function_at(I, (uint8_t *) regs[call->callee]);
        if (global == NULL) interp_fail(I, "#run called a pointer that isn't a function");
    }
    if (global->kind == IR_GLOBAL_FUNCTION) return interp_call(I, global->function, args, call->arg_count);
    return interp_call_c_function(I, global, call, args, types);
}

static int64_t interp_call(Interp *I, IrFunction *func, int64_t *args, int arg_count) {
    if (++I->depth > INTERP_MAX_DEPTH) interp_fail(I, "#run called more than %d functions in each other, e.g a recursion that doesn't end", INTERP_MAX_DEPTH);
    IrFunction *saved_current = I->current;
    I->current = func;

    int64_t *regs = calloc(func->vreg_types.count > 0 ? func->vreg_types.count : 1, sizeof(int64_t));

    // The frame: the slots, each at its alignment
    int frame_size = 0;
    int *offsets = malloc((func->slots.count + 1) * sizeof(int));
    for (int i = 0; i < func->slots.count; i++) {
        int align = func->slots.items[i].align > 0 ? func->slots.items[i].align : 1;
        frame_size = (frame_size + align - 1) / align * align;
        offsets[i] = frame_size;
        frame_size += func->slots.items[i].size;
    }
    uint8_t *frame = calloc(1, frame_size + 16);
    uint8_t *aligned = (uint8_t *)(((uintptr_t) frame + 15) & ~(uintptr_t) 15);
    uint8_t **slots = malloc((func->slots.count + 1) * sizeof(uint8_t *));
    for (int i = 0; i < func->slots.count; i++) slots[i] = aligned + offsets[i];

    if (arg_count != func->params.count) interp_fail(I, "Compiler Error: %s got %d arguments in #run, and takes %d", func->name, arg_count, func->params.count);
    for (int i = 0; i < arg_count; i++) regs[func->params.items[i]] = args[i];

    int64_t result = 0;
    IrBlock *block = func->blocks.items[0];
    while (true) {
        for (int n = 0; n < block->insts.count; n++) {
            IrInst *inst = &block->insts.items[n];
            if (++I->steps > INTERP_MAX_STEPS) interp_fail(I, "#run ran too long (more than %lld instructions)", (long long) INTERP_MAX_STEPS);
            if (inst->line) I->line = inst->line;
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
                if (address == NULL) interp_fail(I, "#run uses '%s', which isn't in the compiler", I->module->globals.items[inst->imm]->name);
                value = (int64_t) address;
                break;
            }
            case IR_LOAD: {
                uint8_t *at = interp_address_of(I, regs, slots, inst->addr);
                if (at == NULL || (uintptr_t) at < 4096) interp_fail(I, "#run read through a null pointer");
                value = interp_load_value(type, at);
                break;
            }
            case IR_STORE: {
                uint8_t *at = interp_address_of(I, regs, slots, inst->addr);
                if (at == NULL || (uintptr_t) at < 4096) interp_fail(I, "#run wrote through a null pointer");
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
                if (b == 0) interp_fail(I, "#run divided by zero");
                value = (b == -1) ? interp_canonical(type, (int64_t)(0 - (uint64_t) a)) : interp_canonical(type, a / b);
                break;
            case IR_SREM:
                if (b == 0) interp_fail(I, "#run divided by zero");
                value = (b == -1) ? 0 : interp_canonical(type, a % b);
                break;
            case IR_UDIV:
                if (interp_unsigned_bits(type, b) == 0) interp_fail(I, "#run divided by zero");
                value = interp_canonical(type, (int64_t)(interp_unsigned_bits(type, a) / interp_unsigned_bits(type, b)));
                break;
            case IR_UREM:
                if (interp_unsigned_bits(type, b) == 0) interp_fail(I, "#run divided by zero");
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
                default: interp_fail(I, "Compiler Error: a float comparison in an icmp in #run");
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
                default: interp_fail(I, "Compiler Error: an integer comparison in an fcmp in #run");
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
                interp_fail(I, "Compiler Error: #run can't run the IR operation %d", inst->op);
            }
            if (inst->dst >= 0) regs[inst->dst] = value;
        }

        IrTerm *term = &block->term;
        if (term->kind == IR_TERM_JMP) { block = term->target; continue; }
        if (term->kind == IR_TERM_BR)  { block = (regs[term->cond] & 0xff) ? term->target : term->else_target; continue; }
        if (term->kind == IR_TERM_RET) { result = term->value >= 0 ? regs[term->value] : 0; break; }
        interp_fail(I, "Compiler Error: a block without an end in #run");
    }

    free(regs);
    free(frame);
    free(slots);
    free(offsets);
    I->depth -= 1;
    I->current = saved_current;
    return result;
}

// The memory of the globals: a copy of the data of each, with its pointers to the others, a byte for each function as
// its address, and the C functions and data of this process that a #run may use
static void interp_place_globals(Interp *I) {
    IrModule *module = I->module;
    I->addresses = calloc(module->globals.count + 1, sizeof(uint8_t *));
    for (int i = 0; i < module->globals.count; i++) {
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
            I->addresses[i] = interp_find_c_function(global->name);   // NULL if not allowed: an error when it is used
        }
    }
    for (int i = 0; i < module->globals.count; i++) {
        IrGlobal *global = module->globals.items[i];
        if (global->kind != IR_GLOBAL_DATA) continue;
        for (int r = 0; r < global->relocs.count; r++) {
            IrReloc reloc = global->relocs.items[r];
            uint8_t *at = I->addresses[i] + reloc.offset;
            int64_t addend;
            memcpy(&addend, at, 8);
            uint8_t *target = I->addresses[reloc.target];
            int64_t pointer = target ? (int64_t)(target + addend) : 0;
            memcpy(at, &pointer, 8);
        }
    }
}

// Runs the function of a #run, and writes its value into 'out': a scalar, or the bytes of an aggregate (e.g a string).
// An error is reported at the #run
bool run_thunk_at_compile_time(Parser *parser, AstFunctionDefn *thunk, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, uint8_t *out, int out_size) {
    int thunk_global = -1, thrown_offset = -1;
    IrModule *module = lower_run_thunk(parser, thunk, ensure_checked, context, &thunk_global, &thrown_offset);
    if (module == NULL) return false;

    Interp *I = calloc(1, sizeof(Interp));
    I->module = module;
    interp_place_globals(I);

    IrFunction *func = module->globals.items[thunk_global]->function;
    if (func == NULL) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)thunk, "Compiler Error: the function of #run wasn't lowered");
        return false;
    }

    if (setjmp(I->on_error)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)thunk, "%s", I->error);
        if (I->current && I->current->source_file && I->current != func) {
            report_error_ast(parser, LABEL_NOTE, NULL, "It was running %s, at %s:%d", I->current->source_name ? I->current->source_name : I->current->name, I->current->source_file, I->line);
        }
        free(I->thread_block);
        return false;
    }

    // The value of an aggregate is written through the pointer of the first parameter
    // A function writes its results through the pointers of its first parameters, and gives 0, or an error it throws
    if (func->result_params != 1 || func->params.count != 1) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)thunk, "Compiler Error: the function of #run takes %d parameters", func->params.count);
        return false;
    }
    (void) out_size;
    int64_t args[1] = { (int64_t) out };
    int64_t thrown = interp_call(I, func, args, 1);
    if (thrown != 0) {
        // thrownError: an error (*Error) whose first member is its message, a string (data, count)
        const char *text = NULL;
        int64_t     count = 0;
        if (I->thread_block && thrown_offset >= 0) {
            uint8_t *err = *(uint8_t **)((uint8_t *) I->thread_block + thrown_offset);
            if (err) { text = *(const char **) err; count = *(int64_t *)(err + 8); }
        }
        if (text && count > 0) report_error_ast(parser, LABEL_ERROR, (Ast *)thunk, "#run threw an error: %.*s", (int) count, text);
        else                   report_error_ast(parser, LABEL_ERROR, (Ast *)thunk, "#run threw an error");
        free(I->thread_block);
        return false;
    }
    free(I->thread_block); // Made by newThreadBlock() with the C library's malloc
    return true;
}
