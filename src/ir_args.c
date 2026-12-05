//////////////////////////////////////////////////////////////////////////////////////////
//
// Big arguments by reference
//
// An aggregate bigger than 8 bytes is passed as a pointer (see the calling convention in ir_lower.c). The lowering
// copies it twice: the caller passes a pointer to a copy ('argument copy'), and the callee copies what it is given
// into the home slot of the parameter. This pass, which runs on the IR of the whole program before the backends,
// takes the copies away where it can prove it changes nothing, for the aggregates bigger than 16 bytes:
//
//   * The callee. A parameter that the function never changes, and whose address it never keeps, is read where the
//     caller has it: its home slot is replaced by the pointer it is given. The parameter is then 'read only'.
//
//   * The caller. A direct call of a function of the program passes the place of the value itself, without the
//     argument copy, when
//       - the parameter is read only, and the value is a read only parameter of the caller, or a local variable (or a
//         temporary) whose address is never kept: only stored in local slots, and given to parameters that don't keep
//         it (they may write through it). Then only what is given the address can change it, so nothing between the
//         argument copy and the call may write it, and no other argument of the call may let the callee write it.
//       - or the callee copies the parameter on entry (it changes it), and nothing changes the value between the
//         argument copy and the call, e.g a later argument of the call.
//
// So a parameter that is only read is never copied, and one that is changed is copied once, by the callee.
// Calls through function pointers, interfaces and C functions keep the argument copy.
//
// What 'read only' is proven with: the pointers derived from the parameter (by ptradd and copy, and the address of
// its home slot) are only used to load, as the source of a memcpy, and as arguments of read only parameters of
// direct calls. Stored into a local slot (e.g the data of a for loop), what is loaded back from it is derived too.
// Anything else, e.g a store through it, returning it or storing it elsewhere, and the parameter isn't read only.
// A parameter 'keeps not' when the same holds without the rule against writing through it: e.g a method on a *T that
// changes it. A parameter is 'deep read only' when the pointers loaded from what it points to are only read as well: it is
// needed for the slot of e.g a slice into the value that is passed to another function. Recursion is solved by
// assuming every parameter read only, and taking it away from the ones that don't hold, until nothing changes.
//
// Only the functions that are asked about are worked out: those with a big parameter, those whose callers give them
// the address of a slot that a big argument is copied from, and what working those out asks about. The lowering marks
// the functions that copy big parameters and arguments (IrFunction.copies_big_params, copies_big_arguments), so a
// program without them costs nothing.
//
//////////////////////////////////////////////////////////////////////////////////////////

#define BIG_ARGUMENT_SIZE 16   // Aggregates bigger than this are passed by reference when they can be
#define ARGS_MAX_PARAMS   64   // The parameters of a function that are worked out, a bit each

typedef struct ArgsFunction {
    IrFunction *func;
    int         param_count;
    int        *home_slot;     // The slot the parameter is copied into on entry, or -1
    IrInst    **home_copy;     // The memcpy of it
    bool       *shallow;       // The bytes it points to are never changed, and the pointer is never kept
    bool       *deep;          // And neither are the bytes of the pointers that are loaded from them
    bool       *keeps_not;     // The pointer is never kept (stored, returned, ...), but what it points to may be written
    bool       *by_reference;  // The home slot is replaced by the pointer (it is shallow, with a home slot)
    bool        casts_to_pointer; // It makes pointers of integers, so it can't be reasoned about
    int        *slot_of;       // The slot_of of args_index, kept while the read only parameters are worked out
    uint8_t    *used_before;   // Per vreg: it is used before its definition in the layout of the blocks (e.g in a loop)
    int        *first_read;    // Per slot: the position in the layout of its first load, or use of its address
    bool        needed;        // Its read only parameters are asked about, so they are worked out
    bool        queued;        // On the worklist
    IrArray(int) askers;       // The functions that asked about its parameters, to look at again when they change
} ArgsFunction;

typedef struct ArgsPass {
    IrModule      *module;
    ArgsFunction **by_global;  // Indexed by the global of the function, NULL for globals that aren't functions
    ArgsFunction  *functions;
    int           *worklist;
    int            queue_count;
    int            asker;      // The function being looked at, or -1
    bool           settled;    // The read only parameters are worked out: what wasn't asked about isn't read only
    // The local slots of a caller that big arguments are copied from (a bit each), see args_kept_slots
    int            roots[64];
    int            root_count;
    int           *root_bit;   // Per slot: its bit, or -1
    uint64_t       kept;       // The roots whose address is kept
    // Scratch of one function, sized by its vregs and slots
    IrInst       **def;
    int           *uses;
    int           *slot_of;    // The local slot whose address a vreg is (slot_addr, ptradd, copy), or -1
    uint64_t      *derived;    // Per vreg: the parameters (a bit each) it is derived from
    uint64_t      *holds;      // Per slot: the parameters whose derived pointers have been stored into it
    uint64_t      *home_of;    // Per slot: the parameter it is the home slot of
    bool          *escapes;    // Per slot: its address is given away
    int            vreg_capacity;
    int            slot_capacity;
} ArgsPass;

static void args_scratch(ArgsPass *p, IrFunction *f) {
    int vregs = f->vreg_types.count + 1;
    int slots = f->slots.count + 1;
    if (vregs > p->vreg_capacity) {
        p->vreg_capacity = vregs * 2;
        p->def     = realloc(p->def, p->vreg_capacity * sizeof(*p->def));
        p->uses    = realloc(p->uses, p->vreg_capacity * sizeof(*p->uses));
        p->slot_of = realloc(p->slot_of, p->vreg_capacity * sizeof(*p->slot_of));
        p->derived = realloc(p->derived, p->vreg_capacity * sizeof(*p->derived));
    }
    if (slots > p->slot_capacity) {
        p->slot_capacity = slots * 2;
        p->holds   = realloc(p->holds, p->slot_capacity * sizeof(*p->holds));
        p->home_of = realloc(p->home_of, p->slot_capacity * sizeof(*p->home_of));
        p->escapes = realloc(p->escapes, p->slot_capacity * sizeof(*p->escapes));
    }
}

// The definitions and uses of the vregs of the function, and the local slots that vregs are addresses in
static void args_index(ArgsPass *p, IrFunction *f) {
    args_scratch(p, f);
    int vregs = f->vreg_types.count;
    memset(p->def, 0, vregs * sizeof(*p->def));
    memset(p->uses, 0, vregs * sizeof(*p->uses));
    for (int v = 0; v < vregs; v++) p->slot_of[v] = -1;
    for (int b = 0; b < f->blocks.count; b++) {
        IrBlock *block = f->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->dst != IR_NO_VREG) p->def[inst->dst] = inst;
            for (int u = 0; u < ir_inst_use_count(inst); u++) p->uses[ir_inst_use(inst, u)]++;
        }
        for (int u = 0; u < ir_term_use_count(&block->term); u++) p->uses[ir_term_use(&block->term, u)]++;
    }
    // Addresses in a slot. A vreg is defined before its uses on every path, but the layout isn't in that order
    bool changed = true;
    while (changed) {
        changed = false;
        for (int v = 0; v < vregs; v++) {
            IrInst *def = p->def[v];
            if (!def || p->slot_of[v] >= 0) continue;
            int slot = -1;
            if (def->op == IR_SLOT_ADDR) slot = (int) def->imm;
            else if ((def->op == IR_PTR_ADD || def->op == IR_COPY) && def->a != IR_NO_VREG) slot = p->slot_of[def->a];
            if (slot >= 0) { p->slot_of[v] = slot; changed = true; }
        }
    }
}

static ArgsFunction *args_callee(ArgsPass *p, IrCall *call) {
    if (call->callee_kind != IR_CALLEE_DIRECT) return NULL;
    if (call->callee < 0 || call->callee >= p->module->globals.count) return NULL;
    ArgsFunction *callee = p->by_global[call->callee];
    if (!callee || callee->param_count != call->arg_count) return NULL;
    return callee;
}

// What a pointer given to a parameter may have done to it
typedef enum ArgsMode {
    ARGS_SHALLOW,     // Only read, and never kept
    ARGS_DEEP,        // Only read, and nothing loaded from it is written or kept
    ARGS_KEEPS_NOT,   // Never kept, but what it points to may be written
} ArgsMode;

// The read only parameters of a function are worked out once they are asked about
static void args_demand(ArgsPass *p, ArgsFunction *af) {
    int index = (int)(af - p->functions);
    if (p->asker >= 0 && (af->askers.count == 0 || af->askers.items[af->askers.count - 1] != p->asker)) {
        ir_array_push(af->askers, p->asker);
    }
    if (af->needed) return;
    af->needed = true;
    IrFunction *f = af->func;
    for (int i = 0; i < af->param_count; i++) {
        // Assumed until it is shown not to hold. The pointers of the results are written to
        bool pointer = ir_vreg_type(f, f->params.items[i]) == IR_PTR;
        bool result = i < f->result_params;
        af->shallow[i] = af->deep[i] = af->keeps_not[i] = pointer && !result && i < ARGS_MAX_PARAMS;   // casts_to_pointer is found later
    }
    af->queued = true;
    p->worklist[p->queue_count++] = index;
}

// Whether a pointer can be given to parameter 'i' of a call, by what the mode asks (see ArgsMode). A parameter that
// is copied on entry doesn't change or keep the bytes it is given
static bool args_param_allows(ArgsPass *p, IrCall *call, int i, ArgsMode mode) {
    if (call->arg_is_vararg && call->arg_is_vararg[i]) return false;
    ArgsFunction *callee = args_callee(p, call);
    if (!callee) return false;
    if (mode != ARGS_DEEP && callee->home_slot[i] >= 0) return true;
    if (p->settled && !callee->needed) return false;
    args_demand(p, callee);
    switch (mode) {
    case ARGS_SHALLOW:   return callee->shallow[i];
    case ARGS_DEEP:      return callee->deep[i];
    case ARGS_KEEPS_NOT: return callee->keeps_not[i] || callee->shallow[i];
    }
    return false;
}

// The parameters of the function, of 'alive' (a bit each), that only read what they point to, and are never kept
// (see the top of the file), or with ARGS_KEEPS_NOT that are never kept. They are worked out together: a vreg is
// derived from a set of parameters. A parameter with a home slot isn't asked about for ARGS_KEEPS_NOT
static uint64_t args_read_only_params(ArgsPass *p, ArgsFunction *af, ArgsMode mode, uint64_t alive) {
    IrFunction *f = af->func;
    bool deep = mode == ARGS_DEEP;
    bool may_write = mode == ARGS_KEEPS_NOT;
    if (af->casts_to_pointer) return 0;
    int *slot_of = af->slot_of;
    uint8_t *used_before = af->used_before;
    int *first_read = af->first_read;

    uint64_t *derived = p->derived;
    uint64_t *holds   = p->holds;
    uint64_t *home_of = p->home_of;
    memset(derived, 0, f->vreg_types.count * sizeof(uint64_t));
    memset(holds, 0, f->slots.count * sizeof(uint64_t));
    memset(home_of, 0, f->slots.count * sizeof(uint64_t));
    for (int i = 0; i < af->param_count && i < ARGS_MAX_PARAMS; i++) {
        uint64_t bit = (uint64_t) 1 << i;
        if (!(alive & bit)) continue;
        derived[f->params.items[i]] |= bit;
        if (af->home_slot[i] >= 0) home_of[af->home_slot[i]] |= bit;
    }

    // The parameters a vreg is derived from, and those it is the address of a slot holding derived pointers of
    #define DERIVED(v)       ((v) != IR_NO_VREG ? derived[v] : 0)
    #define HOLDS_ADDRESS(v) ((v) != IR_NO_VREG && slot_of[v] >= 0 ? holds[slot_of[v]] & ~home_of[slot_of[v]] : 0)
    // A pass over the blocks sees a vreg after it is defined, unless it is used before. Then it takes another pass
    #define MARK(v, bits)    do { uint64_t m_ = (bits); if ((derived[v] | m_) != derived[v]) { derived[v] |= m_; if (used_before[v]) changed = true; } } while (0)
    #define HOLD(s, bits)    do { uint64_t m_ = (bits); if ((holds[s] | m_) != holds[s]) { holds[s] |= m_; if (first_read[s] < position) changed = true; } } while (0)
    #define FAIL(bits)       (alive &= ~(bits))

    bool changed = true;
    while (changed && alive) {
        changed = false;
        int position = 0;
        for (int b = 0; b < f->blocks.count; b++) {
            IrBlock *block = f->blocks.items[b];
            for (int i = 0; i < block->insts.count && alive; i++, position++) {
                IrInst *inst = &block->insts.items[i];
                switch (inst->op) {
                case IR_NOP: case IR_CONST: case IR_CONST_FLOAT: case IR_GLOBAL_ADDR: case IR_ICMP:
                    break;
                case IR_SLOT_ADDR:
                    if (home_of[inst->imm]) MARK(inst->dst, home_of[inst->imm]);
                    break;
                case IR_COPY:
                    MARK(inst->dst, DERIVED(inst->a));
                    break;
                case IR_PTR_ADD:
                    FAIL(DERIVED(inst->b) | HOLDS_ADDRESS(inst->b));
                    MARK(inst->dst, DERIVED(inst->a));
                    break;
                case IR_LOAD: {
                    if (inst->type != IR_PTR) break;
                    uint64_t from_value = 0, from_holder = 0;
                    if (inst->addr.kind == IR_ADDR_SLOT) {
                        from_value  = home_of[inst->addr.base];
                        from_holder = holds[inst->addr.base] & ~from_value;
                    } else if (inst->addr.kind == IR_ADDR_VREG) {
                        from_value  = DERIVED(inst->addr.base);
                        from_holder = HOLDS_ADDRESS(inst->addr.base);
                    }
                    MARK(inst->dst, from_holder | (deep ? from_value : 0));
                    break;
                }
                case IR_STORE: {
                    int into = -1;   // The local slot it stores into
                    if (inst->addr.kind == IR_ADDR_SLOT) {
                        into = inst->addr.base;
                    } else if (inst->addr.kind == IR_ADDR_VREG) {
                        if (!may_write) FAIL(DERIVED(inst->addr.base));
                        into = slot_of[inst->addr.base];
                    }
                    if (into >= 0) FAIL(home_of[into]);
                    FAIL(HOLDS_ADDRESS(inst->a));
                    uint64_t stored = DERIVED(inst->a);
                    if (into < 0) FAIL(stored);
                    else          HOLD(into, stored & ~home_of[into]);
                    break;
                }
                case IR_MEMCPY: {
                    // The copy into the home slot of a parameter is how the parameter arrives
                    bool arrives = false;
                    for (int k = 0; k < af->param_count; k++) {
                        if (af->home_copy[k] == inst) arrives = true;
                    }
                    if (arrives) break;
                    int into = slot_of[inst->a];
                    if (!may_write) FAIL(DERIVED(inst->a));
                    uint64_t copied = HOLDS_ADDRESS(inst->b) | (deep ? DERIVED(inst->b) : 0);
                    if (copied) {
                        if (into < 0) FAIL(copied);
                        else {
                            FAIL(copied & home_of[into]);
                            HOLD(into, copied & ~home_of[into]);
                        }
                    }
                    break;
                }
                case IR_MEMSET:
                    if (!may_write) FAIL(DERIVED(inst->a));
                    break;
                case IR_CALL: {
                    IrCall *call = inst->call;
                    if (call->callee_kind == IR_CALLEE_VREG) FAIL(DERIVED(call->callee));
                    for (int a = 0; a < call->arg_count; a++) {
                        int arg = call->args[a];
                        uint64_t held = HOLDS_ADDRESS(arg);
                        uint64_t direct = DERIVED(arg) & ~held;
                        if ((held & alive) && !args_param_allows(p, call, a, ARGS_DEEP)) FAIL(held);
                        if ((direct & alive) && !args_param_allows(p, call, a, mode)) FAIL(direct);
                    }
                    break;
                }
                default:
                    for (int u = 0; u < ir_inst_use_count(inst); u++) {
                        int use = ir_inst_use(inst, u);
                        FAIL(DERIVED(use) | HOLDS_ADDRESS(use));
                    }
                    break;
                }
            }
            if (block->term.kind == IR_TERM_RET) FAIL(DERIVED(block->term.value) | HOLDS_ADDRESS(block->term.value));
        }
    }
    #undef DERIVED
    #undef HOLDS_ADDRESS
    #undef MARK
    #undef HOLD
    #undef FAIL
    return alive;
}

// The slots of the function whose address is given away: anything else than loading, storing and copying through
// it, comparing it, or passing it to a parameter that only reads it
static void args_find_escapes(ArgsPass *p, IrFunction *f) {
    memset(p->escapes, 0, f->slots.count * sizeof(bool));
    for (int b = 0; b < f->blocks.count; b++) {
        IrBlock *block = f->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            switch (inst->op) {
            case IR_COPY: case IR_ICMP: case IR_MEMCPY: case IR_MEMSET:
                break;
            case IR_LOAD:
                break;
            case IR_PTR_ADD:
                if (inst->b != IR_NO_VREG && p->slot_of[inst->b] >= 0) p->escapes[p->slot_of[inst->b]] = true;
                break;
            case IR_STORE:
                if (inst->a != IR_NO_VREG && p->slot_of[inst->a] >= 0) p->escapes[p->slot_of[inst->a]] = true;
                break;
            case IR_CALL: {
                IrCall *call = inst->call;
                if (call->callee_kind == IR_CALLEE_VREG && p->slot_of[call->callee] >= 0) p->escapes[p->slot_of[call->callee]] = true;
                for (int a = 0; a < call->arg_count; a++) {
                    int slot = p->slot_of[call->args[a]];
                    if (slot >= 0 && !args_param_allows(p, call, a, ARGS_SHALLOW)) p->escapes[slot] = true;
                }
                break;
            }
            default:
                for (int u = 0; u < ir_inst_use_count(inst); u++) {
                    int slot = p->slot_of[ir_inst_use(inst, u)];
                    if (slot >= 0) p->escapes[slot] = true;
                }
                break;
            }
        }
        for (int u = 0; u < ir_term_use_count(&block->term); u++) {
            int slot = p->slot_of[ir_term_use(&block->term, u)];
            if (slot >= 0) p->escapes[slot] = true;
        }
    }
}

// The home slot of a read only parameter is replaced by the pointer it is given. The slot keeps the pointer, for
// the debug information
static void args_read_in_place(ArgsFunction *af, int param) {
    IrFunction *f = af->func;
    int vreg = f->params.items[param];
    int home = af->home_slot[param];
    IrInst *home_copy = af->home_copy[param];
    for (int b = 0; b < f->blocks.count; b++) {
        IrBlock *block = f->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst == home_copy) continue;
            if ((inst->op == IR_LOAD || inst->op == IR_STORE) && inst->addr.kind == IR_ADDR_SLOT && inst->addr.base == home) {
                inst->addr.kind = IR_ADDR_VREG;
                inst->addr.base = vreg;
            } else if (inst->op == IR_SLOT_ADDR && inst->imm == home) {
                if (inst->dst == home_copy->a) {
                    inst->op = IR_NOP;
                    inst->dst = IR_NO_VREG;
                } else {
                    inst->op = IR_COPY;
                    inst->a = vreg;
                }
                inst->imm = 0;
            }
        }
    }
    IrInst keep = {0};
    keep.op   = IR_STORE;
    keep.type = IR_PTR;
    keep.dst  = IR_NO_VREG;
    keep.a    = vreg;
    keep.b    = IR_NO_VREG;
    keep.addr = (IrAddr){ IR_ADDR_SLOT, home, 0 };
    keep.line = home_copy->line;
    keep.scope = home_copy->scope;
    *home_copy = keep;
    f->slots.items[home].size  = 8;
    f->slots.items[home].align = 8;
    for (int i = 0; i < f->locals.count; i++) {
        if (f->locals.items[i].slot == home) f->locals.items[i].by_reference = true;
    }
    af->by_reference[param] = true;
}

typedef enum ArgsRoot { ROOT_UNKNOWN, ROOT_SLOT, ROOT_PARAM } ArgsRoot;

// Where a pointer points: into a local slot, or into a parameter that is read in place
static ArgsRoot args_root(ArgsPass *p, ArgsFunction *af, int vreg, int *which) {
    for (int guard = 0; guard < 1000 && vreg != IR_NO_VREG; guard++) {
        IrInst *def = p->def[vreg];
        if (!def) {
            for (int i = 0; i < af->param_count; i++) {
                if (af->func->params.items[i] == vreg && af->by_reference[i]) { *which = i; return ROOT_PARAM; }
            }
            return ROOT_UNKNOWN;
        }
        if (def->op == IR_SLOT_ADDR) { *which = (int) def->imm; return ROOT_SLOT; }
        if (def->op != IR_COPY && def->op != IR_PTR_ADD) return ROOT_UNKNOWN;
        vreg = def->a;
    }
    return ROOT_UNKNOWN;
}

// Whether an instruction can change memory other than the slots whose address isn't given away
static bool args_may_write_memory(ArgsPass *p, IrInst *inst) {
    switch (inst->op) {
    case IR_STORE:
        if (inst->addr.kind == IR_ADDR_SLOT) return p->escapes[inst->addr.base];
        if (inst->addr.kind == IR_ADDR_VREG) {
            int into = p->slot_of[inst->addr.base];
            return into < 0 || p->escapes[into];
        }
        return true;
    case IR_MEMCPY: case IR_MEMSET: {
        int into = p->slot_of[inst->a];
        return into < 0 || p->escapes[into];
    }
    case IR_CALL:
        return true;
    default:
        return false;
    }
}

// The local slots of a caller that big arguments are copied from are its 'roots', a bit each (at most 64, the others
// are taken as kept). Afterwards p->derived says which roots a vreg points into (through ptradd, copy, and pointers
// stored in local slots and loaded again), and p->holds which roots' pointers a slot holds
static void args_find_roots(ArgsPass *p, IrFunction *f) {
    p->root_count = 0;
    p->root_bit = realloc(p->root_bit, (f->slots.count + 1) * sizeof(int));
    for (int i = 0; i < f->slots.count; i++) p->root_bit[i] = -1;
    for (int b = 0; b < f->blocks.count; b++) {
        IrBlock *block = f->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op != IR_MEMCPY || inst->imm <= BIG_ARGUMENT_SIZE || p->slot_of[inst->a] < 0) continue;
            int slot = p->slot_of[inst->b];
            if (slot < 0 || p->root_bit[slot] >= 0 || p->root_count >= ARGS_MAX_PARAMS) continue;
            p->root_bit[slot] = p->root_count;
            p->roots[p->root_count++] = slot;
        }
    }
}

// The roots whose pointers can be loaded through a pointer: those the slots it points into hold
static uint64_t args_pointee_holds(ArgsPass *p, int vreg) {
    if (vreg == IR_NO_VREG) return 0;
    uint64_t bits = p->slot_of[vreg] >= 0 ? p->holds[p->slot_of[vreg]] : 0;
    for (uint64_t d = p->derived[vreg]; d; d &= d - 1) bits |= p->holds[p->roots[__builtin_ctzll(d)]];
    return bits;
}

// Which roots of the function have their address kept: stored anywhere but its local slots, returned, or given to a
// parameter that may keep it. The address may be given to functions that write through it and don't keep it. With
// it kept, anything could change the slot, else only what is given its address. It also asks about the functions
// that are given a root, so it is run before the read only parameters are worked out too
static uint64_t args_kept_slots(ArgsPass *p, IrFunction *f) {
    uint64_t *derived = p->derived;
    uint64_t *holds = p->holds;
    memset(derived, 0, f->vreg_types.count * sizeof(uint64_t));
    memset(holds, 0, f->slots.count * sizeof(uint64_t));
    uint64_t kept = 0;
    if (p->root_count == 0) return 0;

    #define DERIVED(v) ((v) != IR_NO_VREG ? derived[v] : 0)
    #define MARK(v, bits) do { uint64_t m_ = (bits); if ((derived[v] | m_) != derived[v]) { derived[v] |= m_; changed = true; } } while (0)
    #define HOLD(s, bits) do { uint64_t m_ = (bits); if ((holds[s] | m_) != holds[s]) { holds[s] |= m_; changed = true; } } while (0)
    // Stores into what a pointer points to: a local slot, or the roots it is derived from
    #define HOLD_THROUGH(v, bits) do {                                                                         \
            uint64_t b_ = (bits);                                                                              \
            if (!b_) break;                                                                                    \
            if (p->slot_of[v] >= 0) HOLD(p->slot_of[v], b_);                                                   \
            else if (derived[v]) { for (uint64_t d_ = derived[v]; d_; d_ &= d_ - 1) HOLD(p->roots[__builtin_ctzll(d_)], b_); } \
            else kept |= b_;                                                                                   \
        } while (0)

    bool changed = true;
    while (changed) {
        changed = false;
        for (int b = 0; b < f->blocks.count; b++) {
            IrBlock *block = f->blocks.items[b];
            for (int i = 0; i < block->insts.count; i++) {
                IrInst *inst = &block->insts.items[i];
                switch (inst->op) {
                case IR_NOP: case IR_CONST: case IR_CONST_FLOAT: case IR_GLOBAL_ADDR: case IR_ICMP: case IR_MEMSET:
                    break;
                case IR_SLOT_ADDR:
                    if (p->root_bit[inst->imm] >= 0) MARK(inst->dst, (uint64_t) 1 << p->root_bit[inst->imm]);
                    break;
                case IR_COPY:
                    MARK(inst->dst, DERIVED(inst->a));
                    break;
                case IR_PTR_ADD:
                    kept |= DERIVED(inst->b) | args_pointee_holds(p, inst->b);
                    MARK(inst->dst, DERIVED(inst->a));
                    break;
                case IR_LOAD:
                    if (inst->type != IR_PTR) break;
                    if (inst->addr.kind == IR_ADDR_SLOT)      MARK(inst->dst, holds[inst->addr.base]);
                    else if (inst->addr.kind == IR_ADDR_VREG) MARK(inst->dst, args_pointee_holds(p, inst->addr.base));
                    break;
                case IR_STORE: {
                    kept |= args_pointee_holds(p, inst->a);   // The address of a slot that holds a root's pointer
                    uint64_t stored = DERIVED(inst->a);
                    if (!stored) break;
                    if (inst->addr.kind == IR_ADDR_SLOT)      HOLD(inst->addr.base, stored);
                    else if (inst->addr.kind == IR_ADDR_VREG) HOLD_THROUGH(inst->addr.base, stored);
                    else                                      kept |= stored;
                    break;
                }
                case IR_MEMCPY:
                    HOLD_THROUGH(inst->a, args_pointee_holds(p, inst->b));
                    break;
                case IR_CALL: {
                    IrCall *call = inst->call;
                    if (call->callee_kind == IR_CALLEE_VREG) kept |= DERIVED(call->callee) | args_pointee_holds(p, call->callee);
                    for (int a = 0; a < call->arg_count; a++) {
                        int arg = call->args[a];
                        uint64_t direct = DERIVED(arg), held = args_pointee_holds(p, arg);
                        if (direct && !args_param_allows(p, call, a, ARGS_KEEPS_NOT)) kept |= direct;
                        if (held && !args_param_allows(p, call, a, ARGS_DEEP)) kept |= held;
                    }
                    break;
                }
                default:
                    for (int u = 0; u < ir_inst_use_count(inst); u++) {
                        int use = ir_inst_use(inst, u);
                        kept |= DERIVED(use) | args_pointee_holds(p, use);
                    }
                    break;
                }
            }
            for (int u = 0; u < ir_term_use_count(&block->term); u++) {
                int use = ir_term_use(&block->term, u);
                if (block->term.kind == IR_TERM_RET) kept |= DERIVED(use) | args_pointee_holds(p, use);
            }
        }
    }
    #undef DERIVED
    #undef MARK
    #undef HOLD
    #undef HOLD_THROUGH
    return kept;
}

// Whether a call can change a root (a bit): it is given a pointer into it, or to what holds its pointers, that the
// parameter may write through. 'skip' is an argument that isn't looked at, or -1
static bool args_call_may_write_root(ArgsPass *p, IrInst *inst, uint64_t bit, int skip) {
    IrCall *call = inst->call;
    if (call->callee_kind == IR_CALLEE_VREG && ((p->derived[call->callee] | args_pointee_holds(p, call->callee)) & bit)) return true;
    for (int a = 0; a < call->arg_count; a++) {
        if (a == skip) continue;
        int arg = call->args[a];
        if ((p->derived[arg] & bit) && !args_param_allows(p, call, a, ARGS_SHALLOW)) return true;
        if ((args_pointee_holds(p, arg) & bit) && !args_param_allows(p, call, a, ARGS_DEEP)) return true;
    }
    return false;
}

// Whether an instruction can change a root (a bit) that isn't kept, so only what is given its address can change it
static bool args_may_write_root(ArgsPass *p, IrInst *inst, int slot, uint64_t bit) {
    switch (inst->op) {
    case IR_STORE:
        if (inst->addr.kind == IR_ADDR_SLOT) return inst->addr.base == slot;
        if (inst->addr.kind == IR_ADDR_VREG) return p->slot_of[inst->addr.base] == slot || (p->derived[inst->addr.base] & bit);
        return false;
    case IR_MEMCPY: case IR_MEMSET:
        return p->slot_of[inst->a] == slot || (p->derived[inst->a] & bit);
    case IR_CALL:
        return args_call_may_write_root(p, inst, bit, -1);
    default:
        return false;
    }
}

// The argument copies of direct calls that aren't needed (see the top of the file)
static void args_skip_copies(ArgsPass *p, ArgsFunction *af) {
    IrFunction *f = af->func;
    for (int b = 0; b < f->blocks.count; b++) {
        IrBlock *block = f->blocks.items[b];
        for (int k = 0; k < block->insts.count; k++) {
            IrInst *inst = &block->insts.items[k];
            if (inst->op != IR_CALL) continue;
            IrCall *call = inst->call;
            ArgsFunction *callee = args_callee(p, call);
            if (!callee) continue;
            for (int a = 0; a < call->arg_count; a++) {
                if (callee->home_slot[a] < 0) continue;
                int arg = call->args[a];
                IrInst *arg_def = p->def[arg];
                if (!arg_def || arg_def->op != IR_SLOT_ADDR || p->uses[arg] != 1) continue;
                int copy_slot = (int) arg_def->imm;
                if (p->escapes[copy_slot]) continue;

                // The memcpy into the argument copy: earlier in the block, or in the blocks before it that are the only way
                // into the next one (e.g the check of an integer overflow ends a block), and nothing else uses the slot
                IrBlock *chain[16];
                int chain_count = 0, m = -1;
                for (IrBlock *at = block; at && chain_count < 16; ) {
                    chain[chain_count++] = at;
                    int from = at == block ? k - 1 : at->insts.count - 1;
                    for (int i = from; i >= 0; i--) {
                        IrInst *before = &at->insts.items[i];
                        if (before->op == IR_MEMCPY && before->a != IR_NO_VREG && p->slot_of[before->a] == copy_slot) { m = i; break; }
                    }
                    if (m >= 0 || at->preds.count != 1) break;
                    at = at->preds.items[0];
                    if (at == block) break;
                }
                if (m < 0) continue;
                IrBlock *copy_block = chain[chain_count - 1];
                IrInst *copy = &copy_block->insts.items[m];
                IrInst *copy_def = p->def[copy->a];
                if (!copy_def || copy_def->op != IR_SLOT_ADDR || p->uses[copy->a] != 1) continue;
                if (copy->imm <= BIG_ARGUMENT_SIZE || copy->imm != f->slots.items[copy_slot].size) continue;
                bool only_use = true;
                for (int bb = 0; bb < f->blocks.count && only_use; bb++) {
                    IrBlock *other = f->blocks.items[bb];
                    for (int i = 0; i < other->insts.count; i++) {
                        IrInst *use = &other->insts.items[i];
                        if (use == copy_def || use == arg_def) continue;
                        bool uses_slot = (use->op == IR_SLOT_ADDR && use->imm == copy_slot) ||
                                         ((use->op == IR_LOAD || use->op == IR_STORE) && use->addr.kind == IR_ADDR_SLOT && use->addr.base == copy_slot);
                        if (uses_slot) { only_use = false; break; }
                    }
                }
                if (!only_use) continue;

                int source = copy->b;
                int which = -1;
                ArgsRoot root = args_root(p, af, source, &which);
                bool read_in_place = callee->by_reference[a];
                if (read_in_place && root == ROOT_UNKNOWN) continue;
                uint64_t bit = 0;   // The root of the slot
                if (root == ROOT_SLOT) {
                    if (p->root_bit[which] >= 0) bit = (uint64_t) 1 << p->root_bit[which];
                    if (!bit || (p->kept & bit)) {
                        if (read_in_place) continue;
                        root = ROOT_UNKNOWN;
                    }
                }
                // Read in place, the other arguments of the call mustn't change it while the call runs
                if (root == ROOT_SLOT && read_in_place && args_call_may_write_root(p, inst, bit, a)) continue;

                // Nothing between the copy and the call changes the value
                bool unchanged = true;
                for (int c = chain_count - 1; c >= 0 && unchanged; c--) {
                    IrBlock *at = chain[c];
                    int from = at == copy_block ? m + 1 : 0;
                    int to   = at == block ? k : at->insts.count;
                    for (int i = from; i < to && unchanged; i++) {
                        IrInst *between = &at->insts.items[i];
                        if (root == ROOT_SLOT) {
                            unchanged = !args_may_write_root(p, between, which, bit);
                        } else if (root == ROOT_UNKNOWN) {
                            unchanged = !args_may_write_memory(p, between);
                            // It may point into roots that aren't kept, through a pointer stored in a local slot
                            for (uint64_t d = p->derived[source]; d && unchanged; d &= d - 1) {
                                int r = __builtin_ctzll(d);
                                unchanged = !args_may_write_root(p, between, p->roots[r], (uint64_t) 1 << r);
                            }
                        }
                    }
                }
                if (!unchanged) continue;

                call->args[a] = source;
                copy->op = IR_NOP;
                copy->a = copy->b = IR_NO_VREG;
                copy->imm = 0;
                copy_def->op = IR_NOP;
                copy_def->dst = IR_NO_VREG;
                arg_def->op = IR_NOP;
                arg_def->dst = IR_NO_VREG;
                p->uses[source]++;
                f->slots.items[copy_slot].size = 0;
            }
        }
    }
}

// What the read only parameters are worked out with: where the vregs point, which are used before they are defined,
// and where the slots are first read
static void args_prepare(ArgsPass *p, ArgsFunction *af) {
    IrFunction *f = af->func;
    args_index(p, f);
    int vregs = f->vreg_types.count;
    af->slot_of = malloc((vregs + 1) * sizeof(int));
    memcpy(af->slot_of, p->slot_of, vregs * sizeof(int));
    af->used_before = calloc(vregs + 1, 1);
    af->first_read = malloc((f->slots.count + 1) * sizeof(int));
    for (int i = 0; i < f->slots.count; i++) af->first_read[i] = INT32_MAX;

    uint8_t *defined = calloc(vregs + 1, 1);
    for (int i = 0; i < f->params.count; i++) defined[f->params.items[i]] = 1;
    int position = 0;
    for (int b = 0; b < f->blocks.count; b++) {
        IrBlock *block = f->blocks.items[b];
        for (int i = 0; i < block->insts.count; i++, position++) {
            IrInst *inst = &block->insts.items[i];
            if (inst->op == IR_BITCAST && inst->type == IR_PTR) af->casts_to_pointer = true;
            if (inst->op == IR_LOAD && inst->addr.kind == IR_ADDR_SLOT && af->first_read[inst->addr.base] > position) {
                af->first_read[inst->addr.base] = position;
            }
            for (int u = 0; u < ir_inst_use_count(inst); u++) {
                int use = ir_inst_use(inst, u);
                if (!defined[use]) af->used_before[use] = 1;
                int slot = af->slot_of[use];
                if (slot >= 0 && af->first_read[slot] > position) af->first_read[slot] = position;
            }
            if (inst->dst != IR_NO_VREG) defined[inst->dst] = 1;
        }
        for (int u = 0; u < ir_term_use_count(&block->term); u++) {
            int use = ir_term_use(&block->term, u);
            if (!defined[use]) af->used_before[use] = 1;
            int slot = af->slot_of[use];
            if (slot >= 0 && af->first_read[slot] > position) af->first_read[slot] = position;
        }
    }
    free(defined);
}

static void ir_pass_big_arguments(IrModule *module) {
    ArgsPass pass = {0};
    ArgsPass *p = &pass;
    p->module = module;
    p->by_global = calloc(module->globals.count + 1, sizeof(ArgsFunction *));
    int count = module->functions.count;
    ArgsFunction *functions = calloc(count + 1, sizeof(ArgsFunction));
    bool *has_home = calloc(count + 1, sizeof(bool));

    for (int fi = 0; fi < count; fi++) {
        IrFunction *f = module->functions.items[fi];
        ArgsFunction *af = &functions[fi];
        int n = f->params.count;
        af->func = f;
        af->param_count  = n;
        af->home_slot    = malloc((n + 1) * sizeof(int));
        af->home_copy    = calloc(n + 1, sizeof(IrInst *));
        af->shallow      = calloc(n + 1, sizeof(bool));
        af->deep         = calloc(n + 1, sizeof(bool));
        af->keeps_not    = calloc(n + 1, sizeof(bool));
        af->by_reference = calloc(n + 1, sizeof(bool));
        for (int i = 0; i < n; i++) af->home_slot[i] = -1;
        if (f->global >= 0 && f->global < module->globals.count) p->by_global[f->global] = af;
    }

    // The parameters that are copied into a home slot on entry. The lowering marks the functions that have them
    for (int fi = 0; fi < count; fi++) {
        ArgsFunction *af = &functions[fi];
        IrFunction *f = af->func;
        if (!f->copies_big_params) continue;
        args_scratch(p, f);
        int vregs = f->vreg_types.count;
        memset(p->def, 0, vregs * sizeof(*p->def));
        memset(p->uses, 0, vregs * sizeof(*p->uses));
        for (int b = 0; b < f->blocks.count; b++) {
            IrBlock *block = f->blocks.items[b];
            for (int i = 0; i < block->insts.count; i++) {
                IrInst *inst = &block->insts.items[i];
                if (inst->dst != IR_NO_VREG) p->def[inst->dst] = inst;
                for (int u = 0; u < ir_inst_use_count(inst); u++) p->uses[ir_inst_use(inst, u)]++;
            }
            for (int u = 0; u < ir_term_use_count(&block->term); u++) p->uses[ir_term_use(&block->term, u)]++;
        }
        for (int b = 0; b < f->blocks.count; b++) {
            IrBlock *block = f->blocks.items[b];
            for (int i = 0; i < block->insts.count; i++) {
                IrInst *inst = &block->insts.items[i];
                if (inst->op != IR_MEMCPY || inst->imm <= BIG_ARGUMENT_SIZE) continue;
                for (int k = 0; k < af->param_count; k++) {
                    if (f->params.items[k] != inst->b || af->home_slot[k] >= 0) continue;
                    if (ir_vreg_type(f, inst->b) != IR_PTR || p->uses[inst->b] != 1) continue;
                    IrInst *dst = inst->a != IR_NO_VREG ? p->def[inst->a] : NULL;
                    if (!dst || dst->op != IR_SLOT_ADDR || p->uses[inst->a] != 1) continue;
                    if (inst->imm != f->slots.items[dst->imm].size) continue;
                    af->home_slot[k] = (int) dst->imm;
                    af->home_copy[k] = inst;
                    has_home[fi] = true;
                }
            }
        }
    }

    // The read only parameters are worked out for the functions they are asked about: the ones with a home slot, the
    // ones whose callers give them the address of a local slot (which tells if the slot escapes), and what the
    // working out asks about, until nothing changes. A function is looked at again when what it asked about changes
    p->functions = functions;
    p->worklist = malloc((count + 1) * sizeof(int));
    p->asker = -1;
    for (int fi = count - 1; fi >= 0; fi--) {
        if (has_home[fi]) args_demand(p, &functions[fi]);
    }
    for (int fi = 0; fi < count; fi++) {
        IrFunction *f = functions[fi].func;
        if (!f->copies_big_arguments) continue;
        args_index(p, f);
        args_find_roots(p, f);
        args_kept_slots(p, f);   // Asks about the functions the roots are given to
    }
    while (p->queue_count > 0) {
        int fi = p->worklist[--p->queue_count];
        ArgsFunction *af = &functions[fi];
        af->queued = false;
        if (!af->slot_of) args_prepare(p, af);
        uint64_t shallow = 0, deep = 0, keeps_not = 0, homes = 0;
        for (int i = 0; i < af->param_count && i < ARGS_MAX_PARAMS; i++) {
            if (af->shallow[i])        shallow   |= (uint64_t) 1 << i;
            if (af->deep[i])           deep      |= (uint64_t) 1 << i;
            if (af->keeps_not[i])      keeps_not |= (uint64_t) 1 << i;
            if (af->home_slot[i] >= 0) homes     |= (uint64_t) 1 << i;
        }
        if (!shallow && !deep && !keeps_not) continue;
        args_scratch(p, af->func);
        p->asker = fi;
        uint64_t still_shallow = shallow ? args_read_only_params(p, af, ARGS_SHALLOW, shallow) : 0;
        uint64_t still_deep    = (deep & still_shallow) ? args_read_only_params(p, af, ARGS_DEEP, deep & still_shallow) : 0;
        // Read only is never kept either, so only the others are worked out
        uint64_t ask_keeps_not = keeps_not & ~still_shallow & ~homes;
        uint64_t still_keeps_not = (keeps_not & still_shallow) | (ask_keeps_not ? args_read_only_params(p, af, ARGS_KEEPS_NOT, ask_keeps_not) : 0);
        p->asker = -1;
        if (still_shallow == shallow && still_deep == deep && still_keeps_not == keeps_not) continue;
        for (int i = 0; i < af->param_count && i < ARGS_MAX_PARAMS; i++) {
            af->shallow[i]   = (still_shallow >> i) & 1;
            af->deep[i]      = (still_deep >> i) & 1;
            af->keeps_not[i] = (still_keeps_not >> i) & 1;
        }
        for (int c = 0; c < af->askers.count; c++) {
            ArgsFunction *asker = &functions[af->askers.items[c]];
            if (!asker->queued) { asker->queued = true; p->worklist[p->queue_count++] = af->askers.items[c]; }
        }
    }

    p->settled = true;

    // The callees read their read only parameters in place
    for (int fi = 0; fi < count; fi++) {
        ArgsFunction *af = &functions[fi];
        for (int i = 0; i < af->param_count; i++) {
            if (af->home_slot[i] >= 0 && af->shallow[i]) args_read_in_place(af, i);
        }
    }

    // The callers pass the value itself where they can
    for (int fi = 0; fi < count; fi++) {
        ArgsFunction *af = &functions[fi];
        if (!af->func->copies_big_arguments) continue;
        args_index(p, af->func);
        args_find_escapes(p, af->func);
        args_find_roots(p, af->func);
        p->kept = args_kept_slots(p, af->func);
        for (int r = 0; r < p->root_count; r++) p->escapes[p->roots[r]] = (p->kept >> r) & 1;
        args_skip_copies(p, af);
    }

    for (int fi = 0; fi < count; fi++) {
        ArgsFunction *af = &functions[fi];
        free(af->home_slot); free(af->home_copy); free(af->shallow); free(af->deep); free(af->keeps_not); free(af->by_reference);
        free(af->slot_of); free(af->used_before); free(af->first_read);
        free(af->askers.items);
    }
    free(functions); free(has_home); free(p->worklist);
    free(p->by_global);
    free(p->def); free(p->uses); free(p->slot_of); free(p->derived); free(p->holds); free(p->home_of); free(p->escapes); free(p->root_bit);
}
