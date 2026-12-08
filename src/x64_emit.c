//////////////////////////////////////////////////////////////////////////////////////////
//
// x64 backend (Win64 ABI): instructions for the assembler of x64_asm.c, as an AsmOp and operands
//
// Register usage
// --------------
//   rsp, rbp           stack and frame pointer
//   rax, rcx, rdx      reserved: return values, div/idiv, shift counts, call setup
//   r10, r11           reserved: scratch for spilled operands and parallel moves
//   xmm14, xmm15       reserved: scratch for spilled float operands
//   everything else    allocatable (see x64_target)
//
// Frame layout (rbp is 16 byte aligned after `push rbp`)
// -----------------------------------------------------
//   [rbp + 16 + 8*i]   incoming argument i (i >= 4 is passed on the stack, 0..3 is shadow space)
//   [rbp + 8]          return address
//   [rbp]              saved rbp
//   [rbp - ...]        saved callee-saved xmm registers (16 bytes each, aligned)
//                      saved callee-saved gprs
//                      IR stack slots
//                      spill slots (8 bytes each)
//   [rsp + 8*i]        outgoing argument i (32 bytes of shadow space + stack arguments)
//
// Frames of 4 KB or more are probed page by page in the prologue (required on Windows).
//
//////////////////////////////////////////////////////////////////////////////////////////

typedef enum X64Reg {
    X64_RAX, X64_RCX, X64_RDX, X64_RBX, X64_RSP, X64_RBP, X64_RSI, X64_RDI,
    X64_R8,  X64_R9,  X64_R10, X64_R11, X64_R12, X64_R13, X64_R14, X64_R15,
    X64_XMM0, X64_XMM1, X64_XMM2,  X64_XMM3,  X64_XMM4,  X64_XMM5,  X64_XMM6,  X64_XMM7,
    X64_XMM8, X64_XMM9, X64_XMM10, X64_XMM11, X64_XMM12, X64_XMM13, X64_XMM14, X64_XMM15,
    X64_REG_COUNT,
    X64_NO_REG = -1,
} X64Reg;

static const char *x64_gpr_names[16][4] = {
    { "rax", "eax",  "ax",   "al"   },
    { "rcx", "ecx",  "cx",   "cl"   },
    { "rdx", "edx",  "dx",   "dl"   },
    { "rbx", "ebx",  "bx",   "bl"   },
    { "rsp", "esp",  "sp",   "spl"  },
    { "rbp", "ebp",  "bp",   "bpl"  },
    { "rsi", "esi",  "si",   "sil"  },
    { "rdi", "edi",  "di",   "dil"  },
    { "r8",  "r8d",  "r8w",  "r8b"  },
    { "r9",  "r9d",  "r9w",  "r9b"  },
    { "r10", "r10d", "r10w", "r10b" },
    { "r11", "r11d", "r11w", "r11b" },
    { "r12", "r12d", "r12w", "r12b" },
    { "r13", "r13d", "r13w", "r13b" },
    { "r14", "r14d", "r14w", "r14b" },
    { "r15", "r15d", "r15w", "r15b" },
};

static const char *x64_xmm_names[16] = {
    "xmm0", "xmm1", "xmm2",  "xmm3",  "xmm4",  "xmm5",  "xmm6",  "xmm7",
    "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15",
};

static bool x64_is_xmm(int reg) { return reg >= X64_XMM0 && reg <= X64_XMM15; }

// Name of a register at a width in bytes (1, 2, 4, 8). Width is ignored for xmm registers
static const char *x64_reg(int reg, int width) {
    if (x64_is_xmm(reg)) return x64_xmm_names[reg - X64_XMM0];
    switch (width) {
    case 1:  return x64_gpr_names[reg][3];
    case 2:  return x64_gpr_names[reg][2];
    case 4:  return x64_gpr_names[reg][1];
    default: return x64_gpr_names[reg][0];
    }
}

static const char *x64_register_name(int reg) { return x64_reg(reg, 8); }

static const int x64_gpr_arg_regs[4] = { X64_RCX, X64_RDX, X64_R8, X64_R9 };

TargetDesc x64_target(void) {
    TargetDesc target = {0};
    target.name = "x64-win64";
    target.register_name = x64_register_name;

    // Caller-saved registers first, so short lived values don't force a callee-saved register save
    int gprs[] = { X64_R8, X64_R9, X64_RBX, X64_RSI, X64_RDI, X64_R12, X64_R13, X64_R14, X64_R15 };
    for (int i = 0; i < (int)(sizeof(gprs) / sizeof(gprs[0])); i++) {
        target.allocatable[REG_CLASS_GPR][target.allocatable_count[REG_CLASS_GPR]++] = gprs[i];
    }
    for (int r = X64_XMM0; r <= X64_XMM13; r++) {
        target.allocatable[REG_CLASS_FPR][target.allocatable_count[REG_CLASS_FPR]++] = r;
    }

    int callee_saved[] = { X64_RBX, X64_RBP, X64_RSI, X64_RDI, X64_R12, X64_R13, X64_R14, X64_R15 };
    for (int i = 0; i < (int)(sizeof(callee_saved) / sizeof(callee_saved[0])); i++) target.is_callee_saved[callee_saved[i]] = true;
    for (int r = X64_XMM6; r <= X64_XMM15; r++) target.is_callee_saved[r] = true;

    return target;
}

//////////////////////////////////////////////////////////////////////////////////////////
// Emitter state
//////////////////////////////////////////////////////////////////////////////////////////

typedef struct X64FloatConstant {
    uint64_t bits;
    int      size;
    int      id;
} X64FloatConstant;

// For the debug information (dwarf.c): labels in the code of a function, whose addresses are known after assembling.
// The label .Ldbg<label> of a function is the symbol '<function>.Ldbg<label>' of the AsmObject
typedef struct X64DebugMark {
    int label;
    int line;          // The code from the label on is of this line and scope, until the next mark
    int scope;
} X64DebugMark;

typedef struct X64DebugFunction {
    IrFunction *func;
    int        *slot_offsets;     // rbp relative offset of every IR slot
    int         prologue_label;   // After the prologue, where the code of the function starts
    int         end_label;        // After the last instruction
    IrArray(X64DebugMark) marks;
} X64DebugFunction;

typedef struct X64Emitter {
    IrModule       *module;
    bool            debug;          // Labels for the debug information (debug_functions)
    bool            dump;           // The registers of each function, and the listing of the code, as text
    IrArray(X64DebugFunction) debug_functions;
    int             next_debug_label;
    TargetDesc      target;
    Assembler       as;             // The machine code is made right away, without a text (x64_asm.c)
    AsmObject      *obj;
    int            *global_symbols; // The symbol of each IR global in obj, or -1 until it is used
    bool            failed;         // An instruction the encoder couldn't make, in obj->error
    StringBuilder   listing;        // With dump: the code as text, for build/out.asm
    StringBuilder   regalloc_dump;
    IrArray(X64FloatConstant) float_constants;

    // Per function
    IrFunction     *func;
    RegAllocResult  ra;
    int            *slot_offsets;   // rbp relative offset of every IR slot
    int             spill_base;     // rbp relative offset of spill slot 0
    int             frame_size;
    int             saved_gpr_offset[X64_REG_COUNT];
    int             next_local_label;
    int            *block_symbols;  // The label of each block of the current function by its id, or -1 until it is used
    IrBlock        *next_block;     // Block emitted after the current one (for fall-through)
} X64Emitter;

// The text of an instruction, for the listing of --dump (build/out.asm), which x64_assemble() can read again

static void asm_format_operand(StringBuilder *sb, AsmObject *obj, const AsmOperand *op) {
    static const char *sizes[9] = { "", "byte ", "word ", "", "dword ", "", "", "", "qword " };
    switch (op->kind) {
    case ASM_REG: {
        const char *const *names = op->width == 1 ? asm_reg8 : op->width == 2 ? asm_reg16 : op->width == 4 ? asm_reg32 : asm_reg64;
        sb_append(sb, "%s", names[op->reg]);
        return;
    }
    case ASM_XMM:   sb_append(sb, "xmm%d", op->reg); return;
    case ASM_IMM:   sb_append(sb, "%lld", (long long) op->imm); return;
    case ASM_LABEL: sb_append(sb, "$%s", obj->symbols[op->symbol].name); return;
    case ASM_MEM:
        sb_append(sb, "%s[", op->width >= 1 && op->width <= 8 ? sizes[op->width] : "");
        if (op->base < 0) {
            sb_append(sb, "rel $%s", obj->symbols[op->symbol].name);
        } else {
            sb_append(sb, "%s", asm_reg64[op->base]);
            if (op->index >= 0) sb_append(sb, " + %s", asm_reg64[op->index]);
        }
        if (op->disp) sb_append(sb, "%+lld", (long long) op->disp);
        sb_append(sb, "]");
        return;
    case ASM_NONE:
        return;
    }
}

static void asm_format_instruction(StringBuilder *sb, AsmObject *obj, AsmOp op, int cc, const AsmOperand *ops, int n) {
    char mnemonic[16];
    if (op == ASM_OP_SETCC || op == ASM_OP_JCC) snprintf(mnemonic, sizeof(mnemonic), "%s%s", asm_op_names[op], asm_condition_names[cc & 15]);
    else                                         snprintf(mnemonic, sizeof(mnemonic), "%s", asm_op_names[op]);
    sb_append(sb, "\t%-12s", mnemonic);
    for (int i = 0; i < n; i++) {
        if (i > 0) sb_append(sb, ", ");
        asm_format_operand(sb, obj, &ops[i]);
    }
    sb_append(sb, "\n");
}

//////////////////////////////////////////////////////////////////////////////////////////
// Operands and instructions. The emitter gives the assembler (x64_asm.c) each instruction as an AsmOp and its operands,
// so no text is written and read again
//////////////////////////////////////////////////////////////////////////////////////////

// The conditions of jcc and setcc
enum { X64_CC_O, X64_CC_NO, X64_CC_B, X64_CC_AE, X64_CC_E, X64_CC_NE, X64_CC_BE, X64_CC_A,
       X64_CC_S, X64_CC_NS, X64_CC_P, X64_CC_NP, X64_CC_L, X64_CC_GE, X64_CC_LE, X64_CC_G };

// A register: a general one at a width in bytes (1, 2, 4, 8), or an xmm register
static AsmOperand x64_r(int reg, int width) {
    AsmOperand op = { .kind = ASM_REG, .base = -1, .index = -1, .symbol = -1 };
    if (x64_is_xmm(reg)) {
        op.kind  = ASM_XMM;
        op.reg   = reg - X64_XMM0;
        op.width = 16;
        return op;
    }
    op.reg   = reg;
    op.width = width;
    op.high8 = width == 1 && reg >= 4 && reg <= 7;   // spl, bpl, sil, dil
    return op;
}

// [base + disp], of 'width' bytes (0 when the other operand says it)
static AsmOperand x64_m(int base, int disp, int width) {
    return (AsmOperand){ .kind = ASM_MEM, .base = base, .index = -1, .disp = disp, .width = width, .symbol = -1 };
}

// [base + index]
static AsmOperand x64_mi(int base, int index) {
    return (AsmOperand){ .kind = ASM_MEM, .base = base, .index = index, .symbol = -1 };
}

// [rel symbol + disp]
static AsmOperand x64_rip(int symbol, int disp, int width) {
    return (AsmOperand){ .kind = ASM_MEM, .base = -1, .index = -1, .disp = disp, .width = width, .symbol = symbol };
}

static AsmOperand x64_i(int64_t imm) {
    return (AsmOperand){ .kind = ASM_IMM, .base = -1, .index = -1, .imm = imm, .symbol = -1 };
}

static AsmOperand x64_l(int symbol) {
    return (AsmOperand){ .kind = ASM_LABEL, .base = -1, .index = -1, .symbol = symbol };
}

static void x64_emit_op(X64Emitter *x, AsmOp op, int cc, AsmOperand *ops, int n) {
    if (x->dump) asm_format_instruction(&x->listing, x->obj, op, cc, ops, n);
    if (!x->failed && !asm_emit(&x->as, op, cc, ops, n)) x->failed = true;
}

static void x64_0(X64Emitter *x, AsmOp op)                             { x64_emit_op(x, op, -1, NULL, 0); }
static void x64_1(X64Emitter *x, AsmOp op, AsmOperand a)               { x64_emit_op(x, op, -1, &a, 1); }
static void x64_2(X64Emitter *x, AsmOp op, AsmOperand a, AsmOperand b) { AsmOperand ops[2] = { a, b }; x64_emit_op(x, op, -1, ops, 2); }
static void x64_setcc(X64Emitter *x, int cc, AsmOperand a)             { x64_emit_op(x, ASM_OP_SETCC, cc, &a, 1); }
static void x64_jmp(X64Emitter *x, int label)                          { AsmOperand a = x64_l(label); x64_emit_op(x, ASM_OP_JMP, -1, &a, 1); }
static void x64_jcc(X64Emitter *x, int cc, int label)                  { AsmOperand a = x64_l(label); x64_emit_op(x, ASM_OP_JCC, cc, &a, 1); }

// The symbol of a name, e.g __float3
static int x64_named_symbol(X64Emitter *x, const char *name) {
    return asm_symbol(x->obj, name);
}

// The symbol of an IR global, e.g a function or a string
static int x64_global_symbol(X64Emitter *x, int global) {
    if (x->global_symbols[global] < 0) x->global_symbols[global] = asm_symbol(x->obj, x->module->globals.items[global]->name);
    return x->global_symbols[global];
}

// A label of the code of the current function. It has a name, e.g 'main.L3' of block 3 (kind L, number 3), only with
// --dump, whose listing of the code shows it: the labels of a function aren't written to the program, and a symbol
// without a name is quicker to make (asm_unnamed_symbol)
static int x64_named_local_symbol(X64Emitter *x, const char *kind, int number);
static int x64_local_symbol(X64Emitter *x, const char *kind, int number) {
    if (!x->dump) return asm_unnamed_symbol(x->obj);
    return x64_named_local_symbol(x, kind, number);
}

// The label of a block of the current function, made the first time it is asked for
static int x64_block_symbol(X64Emitter *x, IrBlock *block) {
    if (x->block_symbols[block->id] < 0) x->block_symbols[block->id] = x64_local_symbol(x, "L", block->id);
    return x->block_symbols[block->id];
}

static int x64_named_local_symbol(X64Emitter *x, const char *kind, int number) {
    // Made by hand: snprintf took a tenth of the time of the backend, for the many labels of a big program
    char name[256];
    const char *function = x->module->globals.items[x->func->global]->name;
    size_t function_length = strlen(function), kind_length = strlen(kind);
    if (function_length + kind_length + 13 > sizeof(name)) {
        snprintf(name, sizeof(name), "%s.%s%d", function, kind, number);
        return asm_symbol(x->obj, name);
    }
    char *at = name;
    memcpy(at, function, function_length); at += function_length;
    *at++ = '.';
    memcpy(at, kind, kind_length); at += kind_length;
    char digits[12];
    int count = 0;
    unsigned int n = number < 0 ? (unsigned int) -(long long) number : (unsigned int) number;
    do { digits[count++] = (char) ('0' + n % 10); n /= 10; } while (n);
    if (number < 0) *at++ = '-';
    while (count) *at++ = digits[--count];
    *at = '\0';
    return asm_symbol(x->obj, name);
}

// Puts the label of the symbol here
static void x64_place(X64Emitter *x, int symbol) {
    if (x->dump) sb_append(&x->listing, "$%s:\n", x->obj->symbols[symbol].name);
    if (!x->failed && !asm_define_label(&x->as, symbol)) x->failed = true;
}

static int x64_float_constant(X64Emitter *x, double value, int size) {
    uint64_t bits = 0;
    if (size == 4) {
        float f = (float) value;
        uint32_t b32;
        memcpy(&b32, &f, 4);
        bits = b32;
    } else {
        memcpy(&bits, &value, 8);
    }
    for (int i = 0; i < x->float_constants.count; i++) {
        if (x->float_constants.items[i].bits == bits && x->float_constants.items[i].size == size) return x->float_constants.items[i].id;
    }
    X64FloatConstant c = { bits, size, x->float_constants.count };
    ir_array_push(x->float_constants, c);
    return c.id;
}

// The symbol of a float constant, __float<id>
static int x64_float_symbol(X64Emitter *x, int id) {
    char name[32];
    snprintf(name, sizeof(name), "__float%d", id);
    return x64_named_symbol(x, name);
}

//////////////////////////////////////////////////////////////////////////////////////////
// Operand access
//////////////////////////////////////////////////////////////////////////////////////////

static Location x64_loc(X64Emitter *x, int vreg) {
    return x->ra.locations[vreg];
}

static int x64_spill_offset(X64Emitter *x, int spill_slot) {
    return x->spill_base - spill_slot * 8;
}

static IrType x64_vtype(X64Emitter *x, int vreg) {
    return ir_vreg_type(x->func, vreg);
}

static int x64_width(IrType type) {
    int size = ir_type_size(type);
    return size > 0 ? size : 8;
}

// Returns the register holding 'vreg', loading it into 'scratch' if it is spilled
static int x64_use(X64Emitter *x, int vreg, int scratch) {
    Location loc = x64_loc(x, vreg);
    if (loc.kind == LOCATION_REG) return loc.reg;
    assert(loc.kind == LOCATION_SPILL);
    int offset = x64_spill_offset(x, loc.spill_slot);
    x64_2(x, x64_is_xmm(scratch) ? ASM_OP_MOVSD : ASM_OP_MOV, x64_r(scratch, 8), x64_m(X64_RBP, offset, 8));
    return scratch;
}

// Returns the register an instruction should write 'vreg' to. Call x64_finish_def afterwards
static int x64_def(X64Emitter *x, int vreg, int scratch) {
    Location loc = x64_loc(x, vreg);
    if (loc.kind == LOCATION_REG) return loc.reg;
    return scratch;
}

static void x64_finish_def(X64Emitter *x, int vreg, int reg) {
    Location loc = x64_loc(x, vreg);
    if (loc.kind != LOCATION_SPILL) return;
    int offset = x64_spill_offset(x, loc.spill_slot);
    x64_2(x, x64_is_xmm(reg) ? ASM_OP_MOVSD : ASM_OP_MOV, x64_m(X64_RBP, offset, 8), x64_r(reg, 8));
}

// Full register copy (upper bits of narrow values are don't-care)
static void x64_move_reg(X64Emitter *x, int dst, int src) {
    if (dst == src) return;
    if (x64_is_xmm(dst) && x64_is_xmm(src))     x64_2(x, ASM_OP_MOVAPS, x64_r(dst, 8), x64_r(src, 8));
    else if (x64_is_xmm(dst) || x64_is_xmm(src)) x64_2(x, ASM_OP_MOVQ, x64_r(dst, 8), x64_r(src, 8));
    else                                         x64_2(x, ASM_OP_MOV, x64_r(dst, 8), x64_r(src, 8));
}

// The memory operand of a LOAD / STORE, of 'width' bytes. 'scratch' is used if the base vreg is spilled
static AsmOperand x64_address(X64Emitter *x, IrAddr addr, int scratch, int width) {
    switch (addr.kind) {
    case IR_ADDR_SLOT:
        return x64_m(X64_RBP, x->slot_offsets[addr.base] + addr.offset, width);
    case IR_ADDR_GLOBAL:
        return x64_rip(x64_global_symbol(x, addr.base), addr.offset, width);
    case IR_ADDR_VREG:
        return x64_m(x64_use(x, addr.base, scratch), addr.offset, width);
    default:
        assert(false);
        return x64_i(0);
    }
}

//////////////////////////////////////////////////////////////////////////////////////////
// Parallel moves (parameters, call arguments, memcpy/memset arguments)
//////////////////////////////////////////////////////////////////////////////////////////

typedef enum MoveOperandKind {
    MOVE_REG,
    MOVE_MEM,   // [base + offset], base is rbp or rsp
    MOVE_IMM,
} MoveOperandKind;

typedef struct MoveOperand {
    MoveOperandKind kind;
    int             reg;      // MOVE_REG, or the base register for MOVE_MEM
    int             offset;
    int64_t         imm;
} MoveOperand;

typedef struct Move {
    MoveOperand dst;
    MoveOperand src;
    bool        done;
} Move;

static MoveOperand move_reg(int reg)                { return (MoveOperand){ MOVE_REG, reg, 0, 0 }; }
static MoveOperand move_mem(int base, int offset)   { return (MoveOperand){ MOVE_MEM, base, offset, 0 }; }
static MoveOperand move_imm(int64_t imm)            { return (MoveOperand){ MOVE_IMM, X64_NO_REG, 0, imm }; }

static MoveOperand move_vreg(X64Emitter *x, int vreg) {
    Location loc = x64_loc(x, vreg);
    if (loc.kind == LOCATION_REG) return move_reg(loc.reg);
    return move_mem(X64_RBP, x64_spill_offset(x, loc.spill_slot));
}

static void x64_emit_move(X64Emitter *x, MoveOperand dst, MoveOperand src) {
    if (dst.kind == MOVE_REG && src.kind == MOVE_REG) {
        x64_move_reg(x, dst.reg, src.reg);
        return;
    }
    if (dst.kind == MOVE_REG && src.kind == MOVE_MEM) {
        x64_2(x, x64_is_xmm(dst.reg) ? ASM_OP_MOVSD : ASM_OP_MOV, x64_r(dst.reg, 8), x64_m(src.reg, src.offset, 8));
        return;
    }
    if (dst.kind == MOVE_REG && src.kind == MOVE_IMM) {
        assert(!x64_is_xmm(dst.reg));
        x64_2(x, ASM_OP_MOV, x64_r(dst.reg, 8), x64_i(src.imm));
        return;
    }
    if (dst.kind == MOVE_MEM && src.kind == MOVE_REG) {
        x64_2(x, x64_is_xmm(src.reg) ? ASM_OP_MOVSD : ASM_OP_MOV, x64_m(dst.reg, dst.offset, 8), x64_r(src.reg, 8));
        return;
    }
    // memory/immediate -> memory goes through r11
    x64_emit_move(x, move_reg(X64_R11), src);
    x64_emit_move(x, dst, move_reg(X64_R11));
}

static bool move_reads_reg(MoveOperand src, int reg) {
    return src.kind == MOVE_REG && src.reg == reg;
}

// Performs all moves as if they happened at the same time
static void x64_parallel_move(X64Emitter *x, Move *moves, int count) {
    // 1. Moves into memory first: they only read registers, so no pending move can be clobbered
    for (int i = 0; i < count; i++) {
        if (moves[i].dst.kind == MOVE_MEM) {
            x64_emit_move(x, moves[i].dst, moves[i].src);
            moves[i].done = true;
        }
    }

    // 2. Register destinations. A move is ready once no other pending move reads its destination
    while (true) {
        bool pending = false, progress = false;
        for (int i = 0; i < count; i++) {
            if (moves[i].done) continue;
            if (moves[i].src.kind == MOVE_REG && moves[i].src.reg == moves[i].dst.reg) { moves[i].done = true; continue; }
            pending = true;

            bool blocked = false;
            for (int j = 0; j < count; j++) {
                if (j != i && !moves[j].done && move_reads_reg(moves[j].src, moves[i].dst.reg)) { blocked = true; break; }
            }
            if (!blocked) {
                x64_emit_move(x, moves[i].dst, moves[i].src);
                moves[i].done = true;
                progress = true;
            }
        }
        if (!pending) break;
        if (progress) continue;

        // Only cycles of register to register moves remain. Break one by saving a source in a scratch register
        for (int i = 0; i < count; i++) {
            if (moves[i].done) continue;
            int reg = moves[i].src.reg;
            int scratch = x64_is_xmm(reg) ? X64_XMM15 : X64_R11;
            x64_move_reg(x, scratch, reg);
            for (int j = 0; j < count; j++) {
                if (!moves[j].done && move_reads_reg(moves[j].src, reg)) moves[j].src = move_reg(scratch);
            }
            break;
        }
    }
}

//////////////////////////////////////////////////////////////////////////////////////////
// Calls
//////////////////////////////////////////////////////////////////////////////////////////

typedef struct X64CallArg {
    MoveOperand src;
    bool        is_float;
    bool        is_vararg;
} X64CallArg;

// Calls 'target': a symbol (a label operand), or rax for an indirect call
static void x64_emit_call_with_args(X64Emitter *x, X64CallArg *args, int count, AsmOperand target) {
    Move moves[64];
    int  move_count = 0;
    assert(count * 2 <= 64);

    for (int i = 0; i < count; i++) {
        if (i < 4) {
            if (args[i].is_float) {
                moves[move_count++] = (Move){ move_reg(X64_XMM0 + i), args[i].src, false };
                // Win64: floats passed through '...' are also passed in the matching integer register
                if (args[i].is_vararg) moves[move_count++] = (Move){ move_reg(x64_gpr_arg_regs[i]), args[i].src, false };
            } else {
                moves[move_count++] = (Move){ move_reg(x64_gpr_arg_regs[i]), args[i].src, false };
            }
        } else {
            moves[move_count++] = (Move){ move_mem(X64_RSP, 8 * i), args[i].src, false };
        }
    }

    x64_parallel_move(x, moves, move_count);
    x64_1(x, ASM_OP_CALL, target);
}

static void x64_emit_call(X64Emitter *x, IrInst *inst) {
    IrCall *call = inst->call;

    // An indirect callee goes into rax first: rax is never an argument register
    if (call->callee_kind == IR_CALLEE_VREG) {
        x64_emit_move(x, move_reg(X64_RAX), move_vreg(x, call->callee));
    }

    X64CallArg args[32];
    assert(call->arg_count <= 32);
    for (int i = 0; i < call->arg_count; i++) {
        int vreg = call->args[i];
        args[i].src       = move_vreg(x, vreg);
        args[i].is_float  = ir_type_is_float(x64_vtype(x, vreg));
        args[i].is_vararg = call->arg_is_vararg[i];
    }

    AsmOperand target = call->callee_kind == IR_CALLEE_VREG ? x64_r(X64_RAX, 8) : x64_l(x64_global_symbol(x, call->callee));
    x64_emit_call_with_args(x, args, call->arg_count, target);

    if (inst->dst != IR_NO_VREG) {
        int result = ir_type_is_float(call->return_type) ? X64_XMM0 : X64_RAX;
        x64_emit_move(x, move_vreg(x, inst->dst), move_reg(result));
    }
}

//////////////////////////////////////////////////////////////////////////////////////////
// Instructions
//////////////////////////////////////////////////////////////////////////////////////////

static int x64_icmp_cc(IrCmp cmp) {
    switch (cmp) {
    case IR_CMP_EQ:  return X64_CC_E;
    case IR_CMP_NE:  return X64_CC_NE;
    case IR_CMP_SLT: return X64_CC_L;
    case IR_CMP_SLE: return X64_CC_LE;
    case IR_CMP_SGT: return X64_CC_G;
    case IR_CMP_SGE: return X64_CC_GE;
    case IR_CMP_ULT: return X64_CC_B;
    case IR_CMP_ULE: return X64_CC_BE;
    case IR_CMP_UGT: return X64_CC_A;
    case IR_CMP_UGE: return X64_CC_AE;
    default: assert(false); return X64_CC_E;
    }
}

static void x64_emit_int_binop(X64Emitter *x, IrInst *inst) {
    int width = x64_width(inst->type);
    if (width < 4) width = 4; // Narrow ops run at 32 bits, only the low bits matter

    int a = x64_use(x, inst->a, X64_R10);
    int b = x64_use(x, inst->b, X64_R11);
    int d = x64_def(x, inst->dst, X64_R10);

    AsmOp op = ASM_OP_ADD;
    switch (inst->op) {
    case IR_ADD: op = ASM_OP_ADD;  break;
    case IR_SUB: op = ASM_OP_SUB;  break;
    case IR_MUL: op = ASM_OP_IMUL; break;
    case IR_AND: op = ASM_OP_AND;  break;
    case IR_OR:  op = ASM_OP_OR;   break;
    case IR_XOR: op = ASM_OP_XOR;  break;
    default: assert(false);
    }

    // d never shares a register with b (see the regalloc invariant), so this is safe
    if (d != a) x64_2(x, ASM_OP_MOV, x64_r(d, width), x64_r(a, width));
    x64_2(x, op, x64_r(d, width), x64_r(b, width));
    x64_finish_def(x, inst->dst, d);
}

// Moves 'src' into 'dst' extended to (at least) 32 bits
static void x64_extend_to_32(X64Emitter *x, int dst, int src, int width, bool is_signed) {
    if (width == 1 || width == 2) {
        x64_2(x, is_signed ? ASM_OP_MOVSX : ASM_OP_MOVZX, x64_r(dst, 4), x64_r(src, width));
    } else if (dst != src) {
        x64_2(x, ASM_OP_MOV, x64_r(dst, width), x64_r(src, width));
    }
}

static void x64_emit_divide(X64Emitter *x, IrInst *inst) {
    bool is_signed = inst->op == IR_SDIV || inst->op == IR_SREM;
    bool is_rem    = inst->op == IR_SREM || inst->op == IR_UREM;
    int  size      = x64_width(inst->type);
    int  width     = size < 4 ? 4 : size;

    int a = x64_use(x, inst->a, X64_R10);
    x64_extend_to_32(x, X64_RAX, a, size, is_signed);

    int b = x64_use(x, inst->b, X64_R11);
    if (size < 4) {
        x64_extend_to_32(x, X64_R11, b, size, is_signed);
        b = X64_R11;
    }

    if (is_signed) x64_0(x, width == 8 ? ASM_OP_CQO : ASM_OP_CDQ);
    else           x64_2(x, ASM_OP_XOR, x64_r(X64_RDX, 4), x64_r(X64_RDX, 4));
    x64_1(x, is_signed ? ASM_OP_IDIV : ASM_OP_DIV, x64_r(b, width));

    int d = x64_def(x, inst->dst, X64_R10);
    x64_2(x, ASM_OP_MOV, x64_r(d, width), x64_r(is_rem ? X64_RDX : X64_RAX, width));
    x64_finish_def(x, inst->dst, d);
}

static void x64_emit_shift(X64Emitter *x, IrInst *inst) {
    int size  = x64_width(inst->type);
    int width = size < 4 ? 4 : size;

    int b = x64_use(x, inst->b, X64_R11);
    x64_2(x, ASM_OP_MOV, x64_r(X64_RCX, 4), x64_r(b, 4));

    int a = x64_use(x, inst->a, X64_R10);
    int d = x64_def(x, inst->dst, X64_R10);

    AsmOp op = ASM_OP_SHL;
    if (inst->op == IR_LSHR) op = ASM_OP_SHR;
    if (inst->op == IR_ASHR) op = ASM_OP_SAR;

    if (inst->op == IR_SHL) {
        if (d != a) x64_2(x, ASM_OP_MOV, x64_r(d, width), x64_r(a, width));
    } else {
        // Right shifts read the upper bits, so narrow values are extended first
        x64_extend_to_32(x, d, a, size, inst->op == IR_ASHR);
    }
    x64_2(x, op, x64_r(d, width), x64_r(X64_RCX, 1));
    x64_finish_def(x, inst->dst, d);
}

static void x64_emit_float_binop(X64Emitter *x, IrInst *inst) {
    bool is_double = inst->type == IR_F64;
    int a = x64_use(x, inst->a, X64_XMM14);
    int b = x64_use(x, inst->b, X64_XMM15);
    int d = x64_def(x, inst->dst, X64_XMM14);

    AsmOp op = ASM_OP_ADDSD;
    switch (inst->op) {
    case IR_FADD: op = is_double ? ASM_OP_ADDSD : ASM_OP_ADDSS; break;
    case IR_FSUB: op = is_double ? ASM_OP_SUBSD : ASM_OP_SUBSS; break;
    case IR_FMUL: op = is_double ? ASM_OP_MULSD : ASM_OP_MULSS; break;
    case IR_FDIV: op = is_double ? ASM_OP_DIVSD : ASM_OP_DIVSS; break;
    default: assert(false);
    }

    x64_move_reg(x, d, a);
    x64_2(x, op, x64_r(d, 8), x64_r(b, 8));
    x64_finish_def(x, inst->dst, d);
}

static void x64_emit_fcmp(X64Emitter *x, IrInst *inst) {
    AsmOp ucomis = inst->type == IR_F64 ? ASM_OP_UCOMISD : ASM_OP_UCOMISS;
    int a = x64_use(x, inst->a, X64_XMM14);
    int b = x64_use(x, inst->b, X64_XMM15);
    int d = x64_def(x, inst->dst, X64_R10);
    AsmOperand d8 = x64_r(d, 1);
    AsmOperand al = x64_r(X64_RAX, 1);

    // ucomis sets ZF, PF and CF to 1 when the operands are unordered (NaN). The predicates below
    // are chosen so that the unordered case gives the right answer
    switch (inst->cmp) {
    case IR_CMP_OEQ:
        x64_2(x, ucomis, x64_r(a, 8), x64_r(b, 8));
        x64_setcc(x, X64_CC_E, d8);
        x64_setcc(x, X64_CC_NP, al);
        x64_2(x, ASM_OP_AND, d8, al);
        break;
    case IR_CMP_UNE:
        x64_2(x, ucomis, x64_r(a, 8), x64_r(b, 8));
        x64_setcc(x, X64_CC_NE, d8);
        x64_setcc(x, X64_CC_P, al);
        x64_2(x, ASM_OP_OR, d8, al);
        break;
    case IR_CMP_OGT: x64_2(x, ucomis, x64_r(a, 8), x64_r(b, 8)); x64_setcc(x, X64_CC_A,  d8); break;
    case IR_CMP_OGE: x64_2(x, ucomis, x64_r(a, 8), x64_r(b, 8)); x64_setcc(x, X64_CC_AE, d8); break;
    case IR_CMP_OLT: x64_2(x, ucomis, x64_r(b, 8), x64_r(a, 8)); x64_setcc(x, X64_CC_A,  d8); break;
    case IR_CMP_OLE: x64_2(x, ucomis, x64_r(b, 8), x64_r(a, 8)); x64_setcc(x, X64_CC_AE, d8); break;
    default: assert(false);
    }
    x64_finish_def(x, inst->dst, d);
}

static void x64_emit_conversion(X64Emitter *x, IrInst *inst) {
    IrType from = x64_vtype(x, inst->a);
    IrType to   = inst->type;
    int fs = x64_width(from), ts = x64_width(to);

    bool src_is_float = ir_type_is_float(from);
    bool dst_is_float = ir_type_is_float(to);

    int a = x64_use(x, inst->a, src_is_float ? X64_XMM14 : X64_R10);
    int d = x64_def(x, inst->dst, dst_is_float ? X64_XMM14 : X64_R10);

    switch (inst->op) {
    case IR_SEXT:
        if (fs == 4) x64_2(x, ASM_OP_MOVSXD, x64_r(d, 8), x64_r(a, 4));
        else         x64_2(x, ASM_OP_MOVSX, x64_r(d, ts < 4 ? 4 : ts), x64_r(a, fs));
        break;
    case IR_ZEXT:
        if (fs == 4) x64_2(x, ASM_OP_MOV, x64_r(d, 4), x64_r(a, 4)); // 32-bit writes zero the upper half
        else         x64_2(x, ASM_OP_MOVZX, x64_r(d, 4), x64_r(a, fs));
        break;
    case IR_TRUNC:
        // Only the low bits of narrow values are defined, so truncation is a plain copy
        if (d != a) x64_2(x, ASM_OP_MOV, x64_r(d, 4), x64_r(a, 4));
        break;
    case IR_SITOFP:
    case IR_UITOFP: {
        AsmOp cvt = to == IR_F64 ? ASM_OP_CVTSI2SD : ASM_OP_CVTSI2SS;
        bool is_signed = inst->op == IR_SITOFP;
        if (fs < 4) {
            x64_2(x, is_signed ? ASM_OP_MOVSX : ASM_OP_MOVZX, x64_r(X64_R11, 4), x64_r(a, fs));
            x64_2(x, cvt, x64_r(d, 8), x64_r(X64_R11, 4));
        } else if (fs == 4 && !is_signed) {
            x64_2(x, ASM_OP_MOV, x64_r(X64_R11, 4), x64_r(a, 4)); // zero extend, then convert as a (positive) 64-bit value
            x64_2(x, cvt, x64_r(d, 8), x64_r(X64_R11, 8));
        } else if (fs == 8 && !is_signed) {
            // u64 -> float: values >= 2^63 are halved (keeping the lowest bit for rounding), converted and doubled
            int big  = x64_local_symbol(x, "Lx", x->next_local_label++);
            int done = x64_local_symbol(x, "Lx", x->next_local_label++);
            x64_2(x, ASM_OP_TEST, x64_r(a, 8), x64_r(a, 8));
            x64_jcc(x, X64_CC_S, big);
            x64_2(x, cvt, x64_r(d, 8), x64_r(a, 8));
            x64_jmp(x, done);
            x64_place(x, big);
            x64_2(x, ASM_OP_MOV, x64_r(X64_R11, 8), x64_r(a, 8));
            x64_2(x, ASM_OP_SHR, x64_r(X64_R11, 8), x64_i(1));
            x64_2(x, ASM_OP_MOV, x64_r(X64_RAX, 8), x64_r(a, 8));
            x64_2(x, ASM_OP_AND, x64_r(X64_RAX, 4), x64_i(1));
            x64_2(x, ASM_OP_OR, x64_r(X64_R11, 8), x64_r(X64_RAX, 8));
            x64_2(x, cvt, x64_r(d, 8), x64_r(X64_R11, 8));
            x64_2(x, to == IR_F64 ? ASM_OP_ADDSD : ASM_OP_ADDSS, x64_r(d, 8), x64_r(d, 8));
            x64_place(x, done);
        } else {
            x64_2(x, cvt, x64_r(d, 8), x64_r(a, fs));
        }
        break;
    }
    case IR_FPTOSI:
    case IR_FPTOUI: {
        AsmOp cvt = from == IR_F64 ? ASM_OP_CVTTSD2SI : ASM_OP_CVTTSS2SI;
        if (inst->op == IR_FPTOUI && ts == 8) {
            // float -> u64: values >= 2^63 are shifted down by 2^63 before converting, then the top bit is set
            int limit = x64_float_symbol(x, x64_float_constant(x, 9223372036854775808.0, fs));
            int big  = x64_local_symbol(x, "Lx", x->next_local_label++);
            int done = x64_local_symbol(x, "Lx", x->next_local_label++);
            x64_2(x, from == IR_F64 ? ASM_OP_UCOMISD : ASM_OP_UCOMISS, x64_r(a, 8), x64_rip(limit, 0, 0));
            x64_jcc(x, X64_CC_AE, big);
            x64_2(x, cvt, x64_r(d, 8), x64_r(a, 8));
            x64_jmp(x, done);
            x64_place(x, big);
            x64_2(x, ASM_OP_MOVAPS, x64_r(X64_XMM15, 8), x64_r(a, 8));
            x64_2(x, from == IR_F64 ? ASM_OP_SUBSD : ASM_OP_SUBSS, x64_r(X64_XMM15, 8), x64_rip(limit, 0, 0));
            x64_2(x, cvt, x64_r(d, 8), x64_r(X64_XMM15, 8));
            x64_2(x, ASM_OP_BTC, x64_r(d, 8), x64_i(63));
            x64_place(x, done);
        } else {
            // Unsigned 32-bit results come from a 64-bit conversion so the full range is covered
            int width = (ts == 8 || inst->op == IR_FPTOUI) ? 8 : 4;
            x64_2(x, cvt, x64_r(d, width), x64_r(a, 8));
        }
        break;
    }
    case IR_FPEXT:
        x64_2(x, ASM_OP_CVTSS2SD, x64_r(d, 8), x64_r(a, 8));
        break;
    case IR_FPTRUNC:
        x64_2(x, ASM_OP_CVTSD2SS, x64_r(d, 8), x64_r(a, 8));
        break;
    case IR_BITCAST:
        if (src_is_float != dst_is_float) x64_2(x, ts == 8 ? ASM_OP_MOVQ : ASM_OP_MOVD, x64_r(d, ts), x64_r(a, fs));
        else                              x64_move_reg(x, d, a);
        break;
    default:
        assert(false);
    }
    x64_finish_def(x, inst->dst, d);
}

static void x64_emit_inst(X64Emitter *x, IrInst *inst) {
    switch (inst->op) {
    case IR_NOP:
        return;

    case IR_CONST: {
        int d = x64_def(x, inst->dst, X64_R10);
        int width = x64_width(inst->type);
        if (inst->imm == 0) {
            x64_2(x, ASM_OP_XOR, x64_r(d, 4), x64_r(d, 4));
        } else if (width < 8) {
            x64_2(x, ASM_OP_MOV, x64_r(d, 4), x64_i((int32_t) inst->imm));
        } else {
            x64_2(x, ASM_OP_MOV, x64_r(d, 8), x64_i(inst->imm));
        }
        x64_finish_def(x, inst->dst, d);
        return;
    }
    case IR_CONST_FLOAT: {
        int d = x64_def(x, inst->dst, X64_XMM14);
        if (inst->fimm == 0.0 && !signbit(inst->fimm)) {
            x64_2(x, ASM_OP_XORPS, x64_r(d, 8), x64_r(d, 8));
        } else {
            int id = x64_float_constant(x, inst->fimm, ir_type_size(inst->type));
            x64_2(x, inst->type == IR_F64 ? ASM_OP_MOVSD : ASM_OP_MOVSS, x64_r(d, 8), x64_rip(x64_float_symbol(x, id), 0, 0));
        }
        x64_finish_def(x, inst->dst, d);
        return;
    }
    case IR_COPY: {
        bool is_float = ir_type_is_float(inst->type);
        int a = x64_use(x, inst->a, is_float ? X64_XMM14 : X64_R10);
        int d = x64_def(x, inst->dst, is_float ? X64_XMM14 : X64_R10);
        x64_move_reg(x, d, a);
        x64_finish_def(x, inst->dst, d);
        return;
    }
    case IR_SLOT_ADDR: {
        int d = x64_def(x, inst->dst, X64_R10);
        x64_2(x, ASM_OP_LEA, x64_r(d, 8), x64_m(X64_RBP, x->slot_offsets[inst->imm], 0));
        x64_finish_def(x, inst->dst, d);
        return;
    }
    case IR_GLOBAL_ADDR: {
        int d = x64_def(x, inst->dst, X64_R10);
        x64_2(x, ASM_OP_LEA, x64_r(d, 8), x64_rip(x64_global_symbol(x, (int) inst->imm), 0, 0));
        x64_finish_def(x, inst->dst, d);
        return;
    }
    case IR_LOAD: {
        int width = x64_width(inst->type);
        AsmOperand addr = x64_address(x, inst->addr, X64_R11, width);
        if (ir_type_is_float(inst->type)) {
            int d = x64_def(x, inst->dst, X64_XMM14);
            x64_2(x, width == 8 ? ASM_OP_MOVSD : ASM_OP_MOVSS, x64_r(d, 8), addr);
            x64_finish_def(x, inst->dst, d);
        } else {
            int d = x64_def(x, inst->dst, X64_R10);
            if (width < 4) x64_2(x, ASM_OP_MOVZX, x64_r(d, 4), addr);
            else           x64_2(x, ASM_OP_MOV, x64_r(d, width), addr);
            x64_finish_def(x, inst->dst, d);
        }
        return;
    }
    case IR_STORE: {
        int width = x64_width(inst->type);
        bool is_float = ir_type_is_float(inst->type);
        int value = x64_use(x, inst->a, is_float ? X64_XMM14 : X64_R10);
        AsmOperand addr = x64_address(x, inst->addr, X64_R11, width);
        if (is_float) x64_2(x, width == 8 ? ASM_OP_MOVSD : ASM_OP_MOVSS, addr, x64_r(value, 8));
        else          x64_2(x, ASM_OP_MOV, addr, x64_r(value, width));
        return;
    }
    case IR_PTR_ADD: {
        int a = x64_use(x, inst->a, X64_R10);
        int b = x64_use(x, inst->b, X64_R11);
        int d = x64_def(x, inst->dst, X64_R10);
        x64_2(x, ASM_OP_LEA, x64_r(d, 8), x64_mi(a, b));
        x64_finish_def(x, inst->dst, d);
        return;
    }
    case IR_MEMCPY:
    case IR_MEMSET: {
        X64CallArg args[3] = {0};
        args[0].src = move_vreg(x, inst->a);
        args[1].src = inst->op == IR_MEMCPY ? move_vreg(x, inst->b) : move_imm(inst->imm2);
        args[2].src = move_imm(inst->imm);
        x64_emit_call_with_args(x, args, 3, x64_l(x64_named_symbol(x, inst->op == IR_MEMCPY ? "memcpy" : "memset")));
        return;
    }

    case IR_ADD: case IR_SUB: case IR_MUL:
    case IR_AND: case IR_OR:  case IR_XOR:
        x64_emit_int_binop(x, inst);
        return;
    case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM:
        x64_emit_divide(x, inst);
        return;
    case IR_SHL: case IR_LSHR: case IR_ASHR:
        x64_emit_shift(x, inst);
        return;
    case IR_NEG:
    case IR_NOT: {
        int width = x64_width(inst->type);
        if (width < 4) width = 4;
        int a = x64_use(x, inst->a, X64_R10);
        int d = x64_def(x, inst->dst, X64_R10);
        if (d != a) x64_2(x, ASM_OP_MOV, x64_r(d, width), x64_r(a, width));
        x64_1(x, inst->op == IR_NEG ? ASM_OP_NEG : ASM_OP_NOT, x64_r(d, width));
        x64_finish_def(x, inst->dst, d);
        return;
    }

    case IR_FADD: case IR_FSUB: case IR_FMUL: case IR_FDIV:
        x64_emit_float_binop(x, inst);
        return;
    case IR_FNEG: {
        int a = x64_use(x, inst->a, X64_XMM14);
        int d = x64_def(x, inst->dst, X64_XMM14);
        x64_move_reg(x, d, a);
        int mask = x64_named_symbol(x, inst->type == IR_F64 ? "__sign_mask_f64" : "__sign_mask_f32");
        x64_2(x, ASM_OP_XORPS, x64_r(d, 8), x64_rip(mask, 0, 0));
        x64_finish_def(x, inst->dst, d);
        return;
    }

    case IR_ICMP: {
        int width = x64_width(inst->type);
        int a = x64_use(x, inst->a, X64_R10);
        int b = x64_use(x, inst->b, X64_R11);
        int d = x64_def(x, inst->dst, X64_R10);
        x64_2(x, ASM_OP_CMP, x64_r(a, width), x64_r(b, width));
        x64_setcc(x, x64_icmp_cc(inst->cmp), x64_r(d, 1));
        x64_finish_def(x, inst->dst, d);
        return;
    }
    case IR_FCMP:
        x64_emit_fcmp(x, inst);
        return;

    case IR_SEXT: case IR_ZEXT: case IR_TRUNC:
    case IR_SITOFP: case IR_UITOFP: case IR_FPTOSI: case IR_FPTOUI:
    case IR_FPEXT: case IR_FPTRUNC: case IR_BITCAST:
        x64_emit_conversion(x, inst);
        return;

    case IR_CALL:
        x64_emit_call(x, inst);
        return;

    default:
        printf("Compiler Error: x64 backend can not emit '%s'\n", ir_op_name(inst->op));
        assert(false);
    }
}

//////////////////////////////////////////////////////////////////////////////////////////
// Functions
//////////////////////////////////////////////////////////////////////////////////////////

static int align_to(int value, int alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

static void x64_layout_frame(X64Emitter *x) {
    IrFunction *func = x->func;
    int depth = 0; // Bytes below rbp

    // Saved xmm registers (movaps needs 16 byte alignment, rbp is 16 byte aligned)
    for (int r = X64_XMM0; r <= X64_XMM15; r++) {
        if (!x->ra.used_callee_saved[r]) continue;
        depth = align_to(depth + 16, 16);
        x->saved_gpr_offset[r] = -depth;
    }
    // Saved gprs
    for (int r = 0; r < 16; r++) {
        if (!x->ra.used_callee_saved[r]) continue;
        depth += 8;
        x->saved_gpr_offset[r] = -depth;
    }
    // IR slots
    x->slot_offsets = calloc(func->slots.count > 0 ? func->slots.count : 1, sizeof(int));
    for (int i = 0; i < func->slots.count; i++) {
        IrSlot *slot = &func->slots.items[i];
        int align = slot->align > 16 ? 16 : slot->align;
        depth = align_to(depth + slot->size, align);
        x->slot_offsets[i] = -depth;
    }
    // Spill slots
    depth = align_to(depth, 8);
    x->spill_base = -(depth + 8);
    depth += 8 * x->ra.spill_slot_count;

    // Outgoing arguments: shadow space plus stack arguments of the biggest call
    int max_args = -1;
    for (int b = 0; b < func->blocks.count; b++) {
        IrBlock *block = func->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op == IR_CALL && inst->call->arg_count > max_args) max_args = inst->call->arg_count;
            if ((inst->op == IR_MEMCPY || inst->op == IR_MEMSET) && max_args < 3) max_args = 3;
        }
    }
    int outgoing = 0;
    if (max_args >= 0) outgoing = 32 + 8 * (max_args > 4 ? max_args - 4 : 0);

    x->frame_size = align_to(depth, 16) + align_to(outgoing, 16);
}

static void x64_emit_epilogue(X64Emitter *x) {
    for (int r = 0; r < X64_REG_COUNT; r++) {
        if (!x->ra.used_callee_saved[r]) continue;
        x64_2(x, x64_is_xmm(r) ? ASM_OP_MOVAPS : ASM_OP_MOV, x64_r(r, 8), x64_m(X64_RBP, x->saved_gpr_offset[r], 0));
    }
    x64_0(x, ASM_OP_LEAVE);
    x64_0(x, ASM_OP_RET);
}

static void x64_emit_terminator(X64Emitter *x, IrBlock *block) {
    IrTerm *term = &block->term;
    switch (term->kind) {
    case IR_TERM_JMP:
        if (term->target != x->next_block) x64_jmp(x, x64_block_symbol(x, term->target));
        return;
    case IR_TERM_BR: {
        int cond = x64_use(x, term->cond, X64_R10);
        x64_2(x, ASM_OP_TEST, x64_r(cond, 1), x64_r(cond, 1));
        if (term->target == x->next_block) {
            x64_jcc(x, X64_CC_E, x64_block_symbol(x, term->else_target));
        } else if (term->else_target == x->next_block) {
            x64_jcc(x, X64_CC_NE, x64_block_symbol(x, term->target));
        } else {
            x64_jcc(x, X64_CC_NE, x64_block_symbol(x, term->target));
            x64_jmp(x, x64_block_symbol(x, term->else_target));
        }
        return;
    }
    case IR_TERM_RET:
        if (term->value != IR_NO_VREG) {
            bool is_float = ir_type_is_float(x64_vtype(x, term->value));
            x64_emit_move(x, move_reg(is_float ? X64_XMM0 : X64_RAX), move_vreg(x, term->value));
        } else if (x->func->is_entry_point) {
            x64_2(x, ASM_OP_XOR, x64_r(X64_RAX, 4), x64_r(X64_RAX, 4)); // main returns 0 to the C runtime
        }
        x64_emit_epilogue(x);
        return;
    default:
        assert(false);
    }
}

// A label for the debug information, at the current place in the code
static int x64_debug_label(X64Emitter *x) {
    int label = x->next_debug_label++;
    x64_place(x, x64_named_local_symbol(x, "Ldbg", label));   // dwarf.c finds it by its name
    return label;
}

static void x64_emit_function(X64Emitter *x, IrFunction *func) {
    x->func = func;
    x->ra   = regalloc_function(func, &x->target);
    x->next_local_label = 0;
    x->block_symbols = realloc(x->block_symbols, sizeof(int) * (func->next_block_id + 1));
    for (int i = 0; i <= func->next_block_id; i++) x->block_symbols[i] = -1;
    for (int r = 0; r < X64_REG_COUNT; r++) x->saved_gpr_offset[r] = 0;

    if (x->dump) regalloc_dump(func, &x->ra, &x->target, &x->regalloc_dump);

    x64_layout_frame(x);

    if (x->dump) sb_append(&x->listing, "\n");
    asm_align_text(&x->as, 16);   // A function's address is even: an odd function value is a closure (docs/closures.md)
    x64_place(x, x64_global_symbol(x, func->global));

    // Prologue
    x64_1(x, ASM_OP_PUSH, x64_r(X64_RBP, 8));
    x64_2(x, ASM_OP_MOV, x64_r(X64_RBP, 8), x64_r(X64_RSP, 8));
    if (x->frame_size >= 4096) {
        // Windows commits the stack one guard page at a time, so big frames have to touch every page in order
        int probe = x64_local_symbol(x, "Lstack_probe", 0);
        x64_2(x, ASM_OP_MOV, x64_r(X64_R11, 4), x64_i(x->frame_size / 4096));
        x64_place(x, probe);
        x64_2(x, ASM_OP_SUB, x64_r(X64_RSP, 8), x64_i(4096));
        x64_2(x, ASM_OP_MOV, x64_m(X64_RSP, 0, 8), x64_i(0));
        x64_1(x, ASM_OP_DEC, x64_r(X64_R11, 4));
        x64_jcc(x, X64_CC_NE, probe);
        if (x->frame_size % 4096) x64_2(x, ASM_OP_SUB, x64_r(X64_RSP, 8), x64_i(x->frame_size % 4096));
    } else if (x->frame_size > 0) {
        x64_2(x, ASM_OP_SUB, x64_r(X64_RSP, 8), x64_i(x->frame_size));
    }
    for (int r = 0; r < X64_REG_COUNT; r++) {
        if (!x->ra.used_callee_saved[r]) continue;
        x64_2(x, x64_is_xmm(r) ? ASM_OP_MOVAPS : ASM_OP_MOV, x64_m(X64_RBP, x->saved_gpr_offset[r], 0), x64_r(r, 8));
    }

    // Incoming parameters -> their allocated locations
    {
        Move moves[64];
        int move_count = 0;
        for (int i = 0; i < func->params.count && move_count < 64; i++) {
            int vreg = func->params.items[i];
            if (x->ra.intervals[vreg].start > x->ra.intervals[vreg].end) continue; // Unused parameter
            MoveOperand src;
            if (i < 4) src = move_reg(ir_type_is_float(x64_vtype(x, vreg)) ? X64_XMM0 + i : x64_gpr_arg_regs[i]);
            else       src = move_mem(X64_RBP, 16 + 8 * i);
            moves[move_count++] = (Move){ move_vreg(x, vreg), src, false };
        }
        x64_parallel_move(x, moves, move_count);
    }

    X64DebugFunction *debug = NULL;
    if (x->debug) {
        X64DebugFunction entry = { func, x->slot_offsets, x64_debug_label(x), -1, {0} };
        ir_array_push(x->debug_functions, entry);
        debug = &x->debug_functions.items[x->debug_functions.count - 1];
    }
    int line = -1, scope = -1;

    for (int b = 0; b < func->blocks.count; b++) {
        IrBlock *block = func->blocks.items[b];
        x->next_block = b + 1 < func->blocks.count ? func->blocks.items[b + 1] : NULL;

        x64_place(x, x64_block_symbol(x, block));
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (debug && inst->line > 0 && (inst->line != line || inst->scope != scope)) {
                line = inst->line;
                scope = inst->scope;
                X64DebugMark mark = { x64_debug_label(x), line, scope };
                ir_array_push(debug->marks, mark);
            }
            x64_emit_inst(x, inst);
        }
        x64_emit_terminator(x, block);
    }

    if (debug) debug->end_label = x64_debug_label(x);   // The slot offsets are kept for the debug information
    else       free(x->slot_offsets);
}

//////////////////////////////////////////////////////////////////////////////////////////
// Module
//////////////////////////////////////////////////////////////////////////////////////////

static int x64_compare_relocs(const void *a, const void *b) {
    return ((const IrReloc *) a)->offset - ((const IrReloc *) b)->offset;
}

// ", 123" for each byte, without printf, as the data of a program is many bytes
static void x64_byte_list(StringBuilder *sb, const uint8_t *bytes, int count) {
    char line[16 * 5];
    int length = 0;
    for (int i = 0; i < count; i++) {
        if (i > 0) { line[length++] = ','; line[length++] = ' '; }
        uint8_t byte = bytes[i];
        if (byte >= 100) line[length++] = '0' + byte / 100;
        if (byte >= 10)  line[length++] = '0' + byte / 10 % 10;
        line[length++] = '0' + byte % 10;
    }
    sb_copy(sb, line, length);
}

// The data of a global into the current section: its bytes, and the addresses of the globals it points to. With dump,
// also as text in the listing
static void x64_emit_global_data(X64Emitter *x, IrGlobal *global) {
    StringBuilder *sb = &x->listing;
    asm_data_align(&x->as, global->align);
    if (x->dump) sb_append(sb, "\talign %d\n", global->align);
    x64_place(x, x64_global_symbol(x, global->index));

    // The relocations by offset, so the data is written in one pass
    IrReloc *relocs = NULL;
    int reloc_count = global->relocs.count;
    if (reloc_count > 0) {
        relocs = malloc(reloc_count * sizeof(IrReloc));
        memcpy(relocs, global->relocs.items, reloc_count * sizeof(IrReloc));
        qsort(relocs, reloc_count, sizeof(IrReloc), x64_compare_relocs);
    }
    int next_reloc = 0;

    int offset = 0;
    while (offset < global->size) {
        while (next_reloc < reloc_count && relocs[next_reloc].offset < offset) next_reloc++;

        // A relocation at this offset?
        if (next_reloc < reloc_count && relocs[next_reloc].offset == offset) {
            int target = x64_global_symbol(x, relocs[next_reloc].target);
            int64_t addend = relocs[next_reloc].addend;
            asm_data_address_plus(&x->as, target, addend);
            if (x->dump) {
                if (addend) sb_append(sb, "\tdq $%s+%lld\n", x->obj->symbols[target].name, (long long) addend);
                else        sb_append(sb, "\tdq $%s\n", x->obj->symbols[target].name);
            }
            offset += 8;
            continue;
        }

        // The bytes up to the next relocation
        int stop = next_reloc < reloc_count && relocs[next_reloc].offset < global->size ? relocs[next_reloc].offset : global->size;
        asm_data(&x->as, &global->data[offset], stop - offset);
        if (x->dump) {
            // Runs of zeros are compressed, and lines have up to 16 bytes
            int at = offset;
            while (at < stop) {
                int zeros = 0;
                while (at + zeros < stop && global->data[at + zeros] == 0) zeros++;
                if (zeros >= 8 || (zeros > 0 && at + zeros == stop)) {
                    sb_append(sb, "\ttimes %d db 0\n", zeros);
                    at += zeros;
                    continue;
                }
                int n = 0;
                while (at + n < stop && n < 16) {
                    if (n > 0 && global->data[at + n] == 0) {
                        int z = 0;
                        while (at + n + z < stop && global->data[at + n + z] == 0) z++;
                        if (z >= 8) break;
                    }
                    n++;
                }
                sb_copy(sb, "\tdb ", 4);
                x64_byte_list(sb, &global->data[at], n);
                sb_copy(sb, "\n", 1);
                at += n;
            }
        }
        offset = stop;
    }
    free(relocs);
    if (global->size == 0) {
        asm_data_zeros(&x->as, 1);
        if (x->dump) sb_append(sb, "\tdb 0\n");
    }
}

// Data of the emitter itself, e.g a float constant: the label, aligned, then the bytes
static void x64_emit_constant(X64Emitter *x, const char *name, int align, const void *bytes, int size) {
    asm_data_align(&x->as, align);
    if (x->dump) sb_append(&x->listing, "\talign %d\n", align);
    x64_place(x, x64_named_symbol(x, name));
    asm_data(&x->as, bytes, size);
    if (x->dump) {
        sb_copy(&x->listing, "\tdb ", 4);
        x64_byte_list(&x->listing, bytes, size);
        sb_copy(&x->listing, "\n", 1);
    }
}

//////////////////////////////////////////////////////////////////////////////////////////
// The runtime: functions the generated code calls, written here so no runtime library is linked. They are few and
// small, so they are written as text and read by the assembler (asm_text)
//////////////////////////////////////////////////////////////////////////////////////////

// int runtime_compare_strings(string *a, string *b): <0, 0 or >0, comparing the bytes as signed chars like C
static const char *x64_runtime_compare_strings =
    "\n$runtime_compare_strings:\n"
    "\tmov         r8, qword [rcx+8]\n"
    "\tmov         r9, qword [rdx+8]\n"
    "\tmov         r10, qword [rcx]\n"
    "\tmov         r11, qword [rdx]\n"
    "\txor         eax, eax\n"
    ".Lloop:\n"
    "\tcmp         rax, r8\n"
    "\tjge         .Lend\n"
    "\tcmp         rax, r9\n"
    "\tjge         .Lend\n"
    "\tmovsx       ecx, byte [r10 + rax]\n"
    "\tmovsx       edx, byte [r11 + rax]\n"
    "\tcmp         ecx, edx\n"
    "\tjne         .Ldiffer\n"
    "\tadd         rax, 1\n"
    "\tjmp         .Lloop\n"
    ".Ldiffer:\n"
    "\tmov         eax, 1\n"
    "\tjg          .Lreturn\n"
    "\tmov         eax, -1\n"
    ".Lreturn:\n"
    "\tret\n"
    ".Lend:\n"
    "\txor         eax, eax\n"
    "\tcmp         r8, r9\n"
    "\tje          .Lreturn\n"
    "\tmov         eax, -1\n"
    "\tjl          .Lreturn\n"
    "\tmov         eax, 1\n"
    "\tret\n";

// void runtime_builtin_assert(bool condition, string *file, u64 line): prints where and ends the program when false
static const char *x64_runtime_builtin_assert =
    "\n$runtime_builtin_assert:\n"
    "\ttest        cl, cl\n"
    "\tjz          .Lfailed\n"
    "\tret\n"
    ".Lfailed:\n"
    "\tpush        rbp\n"
    "\tmov         rbp, rsp\n"
    "\tsub         rsp, 32\n"
    "\tmov         rdx, qword [rdx]\n"
    "\tlea         rcx, [rel __assert_message]\n"
    "\tcall        $printf\n"
    "\tmov         ecx, 1\n"
    "\tcall        $exit\n";

static bool x64_is_runtime_function(const char *name) {
    return strcmp(name, "runtime_compare_strings") == 0 || strcmp(name, "runtime_builtin_assert") == 0;
}

static void x64_emit_runtime_function(X64Emitter *x, const char *text) {
    if (x->dump) sb_append(&x->listing, "%s", text);
    if (!x->failed && !asm_text(&x->as, text, (int) strlen(text))) x->failed = true;
}

typedef struct X64Output {
    AsmObject         obj;               // The machine code, data and symbols, for object_writer.c
    bool              ok;                // False when an instruction couldn't be made, which obj.error says
    StringBuilder     listing;           // With dump: the program as text in NASM's syntax, for build/out.asm
    StringBuilder     regalloc_dump;
    X64DebugFunction *debug_functions;   // With debug, for dwarf.c
    int               debug_function_count;
} X64Output;

// The machine code of the module. With debug, it has labels for the debug information, which the output describes.
// With dump, the output also has the registers that each function got, and the program as text
X64Output x64_emit_module(IrModule *module, bool debug, bool dump) {
    X64Output output = {0};
    X64Emitter *x = calloc(1, sizeof(X64Emitter));
    x->module = module;
    x->debug = debug;
    x->dump = dump;
    x->target = x64_target();
    x->obj = &output.obj;
    asm_begin(&x->as, x->obj);
    if (dump) x->listing = sb_init(1 << 16);
    x->regalloc_dump = sb_init(1 << 12);

    // memcpy/memset are used by IR_MEMCPY / IR_MEMSET
    ir_find_or_add_extern(module, "memcpy");
    ir_find_or_add_extern(module, "memset");

    // The runtime functions the program uses, and what they use
    bool uses_compare = false, uses_assert = false;
    for (int i = 0; i < module->globals.count; i++) {
        IrGlobal *global = module->globals.items[i];
        if (global->kind != IR_GLOBAL_EXTERN) continue;
        if (strcmp(global->name, "runtime_compare_strings") == 0) uses_compare = true;
        if (strcmp(global->name, "runtime_builtin_assert") == 0)  uses_assert = true;
    }
    if (uses_assert) {
        ir_find_or_add_extern(module, "printf");
        ir_find_or_add_extern(module, "exit");
    }

    x->global_symbols = malloc((module->globals.count + 1) * sizeof(int));
    for (int i = 0; i < module->globals.count; i++) x->global_symbols[i] = -1;

    StringBuilder header = {0};
    if (dump) {
        header = sb_init(1 << 12);
        sb_append(&header, "; Generated by the Saad compiler (IR backend, x64 Win64). The compiler makes the machine code\n");
        sb_append(&header, "; itself; this listing is for reading, and x64_assemble() can read it again\n");
        sb_append(&header, "bits 64\n");
        sb_append(&header, "default rel\n\n");
    }
    for (int i = 0; i < module->globals.count; i++) {
        IrGlobal *global = module->globals.items[i];
        if (global->kind == IR_GLOBAL_EXTERN && !x64_is_runtime_function(global->name)) {
            int symbol = x64_global_symbol(x, i);   // Before obj->symbols is read, as making a symbol can move it
            x->obj->symbols[symbol].is_extern = true;
            if (dump) sb_append(&header, "extern $%s\n", global->name);
        }
        if (global->kind == IR_GLOBAL_FUNCTION && global->function->is_entry_point) {
            int symbol = x64_global_symbol(x, i);
            x->obj->symbols[symbol].is_global = true;
            if (dump) sb_append(&header, "global $%s\n", global->name);
        }
    }

    // The code
    asm_set_section(&x->as, ASM_TEXT);
    if (dump) sb_append(&x->listing, "\nsection .text\n");
    for (int i = 0; i < module->functions.count; i++) {
        x64_emit_function(x, module->functions.items[i]);
    }
    if (uses_compare) x64_emit_runtime_function(x, x64_runtime_compare_strings);
    if (uses_assert)  x64_emit_runtime_function(x, x64_runtime_builtin_assert);

    // The data. The listing has it after the code, which nasm and x64_assemble() don't mind
    asm_set_section(&x->as, ASM_DATA);
    if (dump) sb_append(&x->listing, "\nsection .data\n");
    for (int i = 0; i < module->globals.count; i++) {
        IrGlobal *global = module->globals.items[i];
        if (global->kind == IR_GLOBAL_DATA && !global->readonly) x64_emit_global_data(x, global);
    }

    asm_set_section(&x->as, ASM_RDATA);
    if (dump) sb_append(&x->listing, "\nsection .rdata\n");
    static const uint32_t sign_mask_f32[4] = { 0x80000000u, 0, 0, 0 };
    static const uint64_t sign_mask_f64[2] = { 0x8000000000000000ull, 0 };
    x64_emit_constant(x, "__sign_mask_f32", 16, sign_mask_f32, 16);
    x64_emit_constant(x, "__sign_mask_f64", 16, sign_mask_f64, 16);
    if (uses_assert) {
        const char *message = "%s:%llu Assertion failed!\n";
        x64_emit_constant(x, "__assert_message", 1, message, (int) strlen(message) + 1);
    }
    for (int i = 0; i < x->float_constants.count; i++) {
        X64FloatConstant *c = &x->float_constants.items[i];
        char name[32];
        snprintf(name, sizeof(name), "__float%d", c->id);
        x64_emit_constant(x, name, c->size, &c->bits, c->size);   // Little endian: the low bytes of bits
    }
    for (int i = 0; i < module->globals.count; i++) {
        IrGlobal *global = module->globals.items[i];
        if (global->kind == IR_GLOBAL_DATA && global->readonly) x64_emit_global_data(x, global);
    }

    if (dump) {
        sb_copy(&header, x->listing.buffer, (int) x->listing.cursor);
        sb_free(&x->listing);
        output.listing = header;
    }
    output.ok = !x->failed && asm_end(&x->as);
    output.regalloc_dump = x->regalloc_dump;
    output.debug_functions = x->debug_functions.items;
    output.debug_function_count = x->debug_functions.count;
    free(x->global_symbols);
    return output;
}
