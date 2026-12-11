//
// The index of a program, for editors. See index.h and docs/lsp.md
//
// A symbol is known by where it is declared (its file and the offset of its name), so the copies the compiler makes of
// a declaration, e.g in each instance of a generic or for an import, are the same symbol. A use is known by its file and
// range, so a use that is checked more than once, e.g in each instance of a generic function, is only there once
//

#include "index.h"

Index program_index;

// Open addressing: the index + 1 of an entry, 0 for an empty slot
typedef struct IndexTable {
    int     *slots;
    int      capacity;
    int      count;
} IndexTable;

static IndexTable symbol_table;
static IndexTable reference_table;

static uint64_t index_key(AstFile *file, int a, int b) {
    uint64_t h = (uint64_t)(uintptr_t)file * 1099511628211ull;
    h ^= (uint64_t)(uint32_t)a * 2654435761ull;
    h ^= (uint64_t)(uint32_t)b * 40503ull;
    return h ^ (h >> 29);
}

static void table_grow(IndexTable *table, DynamicArray *entries, uint64_t (*key_of)(void *)) {
    int capacity = table->capacity == 0 ? 1024 : table->capacity * 2;
    free(table->slots);
    table->slots    = calloc(capacity, sizeof(int));
    table->capacity = capacity;
    for (int i = 0; i < entries->count; i++) {
        void *entry = (char *)entries->items + i * entries->item_size;
        uint64_t slot = key_of(entry) & (capacity - 1);
        while (table->slots[slot]) slot = (slot + 1) & (capacity - 1);
        table->slots[slot] = i + 1;
    }
}

static uint64_t symbol_key(void *entry) {
    IndexSymbol *s = entry;
    return index_key(s->file, s->name_start.input_idx, 0);
}

static uint64_t reference_key(void *entry) {
    IndexReference *r = entry;
    return index_key(r->file, r->start.input_idx, r->end.input_idx);
}

static int find_symbol(AstFile *file, int offset) {
    if (symbol_table.capacity == 0) return -1;
    uint64_t slot = index_key(file, offset, 0) & (symbol_table.capacity - 1);
    while (symbol_table.slots[slot]) {
        IndexSymbol *s = &((IndexSymbol *)program_index.symbols.items)[symbol_table.slots[slot] - 1];
        if (s->file == file && s->name_start.input_idx == offset) return symbol_table.slots[slot] - 1;
        slot = (slot + 1) & (symbol_table.capacity - 1);
    }
    return -1;
}

static int add_symbol(IndexSymbol symbol) {
    if (program_index.symbols.items == NULL) {
        program_index.symbols    = da_init(1024, sizeof(IndexSymbol));
        program_index.references = da_init(4096, sizeof(IndexReference));
    }
    da_append(&program_index.symbols, symbol);
    if ((program_index.symbols.count + 1) * 10 > symbol_table.capacity * 7) {
        table_grow(&symbol_table, &program_index.symbols, symbol_key);
    } else {
        uint64_t slot = symbol_key(&symbol) & (symbol_table.capacity - 1);
        while (symbol_table.slots[slot]) slot = (slot + 1) & (symbol_table.capacity - 1);
        symbol_table.slots[slot] = program_index.symbols.count;
    }
    return program_index.symbols.count - 1;
}

static bool has_position(Ast *ast) {
    return ast && ast->file && ast->start.line > 0 && !(ast->flags & AST_FLAG_COMPILER_GENERATED);
}

// True if the text from start to end is the name, or has it in it (e.g math.sqrt for sqrt). Declarations and uses that the
// compiler makes itself, e.g the 'self' of a method in a struct at the position of 'method', don't spell their name
static bool spells(AstFile *file, Pos start, Pos end, const char *name, bool exactly) {
    if (file->text == NULL || name == NULL || end.input_idx < start.input_idx) return false;
    int length = end.input_idx - start.input_idx;
    int name_length = (int)strlen(name);
    const char *text = file->text + start.input_idx;
    if (exactly) return length == name_length && strncmp(text, name, name_length) == 0;
    for (int i = 0; i + name_length <= length; i++) {
        if (strncmp(text + i, name, name_length) == 0) return true;
    }
    return false;
}

// The identifier that declares the name: the one an import or a namespace copied, and the generic struct of an instance
static AstIdentifier *declaration_of(AstIdentifier *ident) {
    while (ident->imported_from) ident = ident->imported_from;
    if ((ident->flags & IDENTIFIER_IS_NAME_OF_STRUCT) && ident->type && ident->type->kind == TYPE_STRUCT) {
        AstStruct *node = ((TypeStruct *)ident->type)->node;
        if (node->generic_struct) return node->generic_struct->identifier;
    }
    return ident;
}

static AstFunctionDefn *function_of(AstIdentifier *ident) {
    if (ident->type && ident->type->kind == TYPE_FUNCTION) return ((TypeFunction *)ident->type)->node;
    if (ident->decl && ident->decl->values.count > 0) {
        AstExpr *value = ((AstExpr **)ident->decl->values.items)[0];
        if (value->head.kind == AST_FUNCTION_DEFN) return (AstFunctionDefn *)value;
    }
    return NULL;
}

static AstStruct *struct_of_member(AstIdentifier *member) {
    if (member->scope && member->scope->belongs_to_struct) return member->scope->belongs_to_struct;
    return NULL;
}

static const char *kind_of(AstIdentifier *ident) {
    IdentifierFlags flags = ident->flags;
    Type *type = ident->type;

    if (flags & IDENTIFIER_IS_NAME_OF_STRUCT) {
        if (type && type->kind == TYPE_STRUCT && ((TypeStruct *)type)->node->is_interface) return "interface";
        return (type && type->kind == TYPE_STRUCT && ((TypeStruct *)type)->node->is_union) ? "union" : "struct";
    }
    if (flags & IDENTIFIER_IS_NAME_OF_ENUM) return "enum";

    AstFunctionDefn *func = (flags & IDENTIFIER_IS_CONSTANT) || (flags & IDENTIFIER_IS_STRUCT_METHOD) ? function_of(ident) : NULL;
    if (flags & IDENTIFIER_IS_STRUCT_METHOD) return "method";
    if (func && func->operator_token) return "operator";  // e.g operator + :: (a: Vec2, b: Vec2) -> Vec2
    if (func) return func->is_method ? "method" : "function";

    if (flags & IDENTIFIER_IS_TYPE_ALIAS) return ident->decl ? "typeAlias" : "typeParameter";
    if (flags & IDENTIFIER_IS_STRUCT_MEMBER) {
        AstStruct *owner = struct_of_member(ident);
        return owner && owner->is_union ? "variant" : "field";
    }
    // A member of a struct, which the parser doesn't flag, e.g radius of Circle :: struct { radius: f32; }
    AstStruct *owner = (flags & IDENTIFIER_IS_CONSTANT) ? NULL : struct_of_member(ident);
    if (owner) return owner->is_union ? "variant" : "field";
    if (flags & IDENTIFIER_IS_GLOBAL)   return "global";
    // A variable at the top of a file, e.g 'total := 0;'
    if (!(flags & IDENTIFIER_IS_CONSTANT) && ident->decl && !(ident->decl->flags & DECLARATION_IS_FUNCTION_PARAMETER) &&
        ident->head.file && ident->head.file->scope && find_identifier_in_scope(ident->head.file->scope, ident->name) == ident) {
        return "global";
    }
    if (flags & IDENTIFIER_IS_CONSTANT) return "constant";
    if (ident->decl && (ident->decl->flags & DECLARATION_IS_FUNCTION_PARAMETER)) return "parameter";
    return "variable";
}

// e.g "<T>(xs: []T, x: T) -> int"
// The text of a node as it is written in its file
static char *source_text(Ast *node) {
    if (!node || !node->file || !node->file->text) return NULL;
    int start = node->start.input_idx;
    int end   = node->end.input_idx;
    if (end <= start || end - start > 200) return NULL;
    char *text = calloc(end - start + 1, 1);
    memcpy(text, &node->file->text[start], end - start);
    return text;
}

// A parameter as it is written: 'by: f32', 'newline: bool = true', or 'options := Options{}' when its type comes from its
// default value and isn't known, e.g in a generic function, which is checked for each set of type arguments
char *parameter_text(AstIdentifier *param) {
    StringBuilder sb = sb_init(64);
    AstExpr *value = NULL;
    if (param->decl && param->decl->values.count > 0) value = ((AstExpr **)param->decl->values.items)[0];
    char *value_text = value ? source_text((Ast *)value) : NULL;

    bool known = param->type && param->type->kind != TYPE_NAME;
    if (known) {
        sb_append(&sb, "%s: %s", param->name, type_to_str(param->type));
        if (value_text) sb_append(&sb, " = %s", value_text);
    } else if (value_text) {
        sb_append(&sb, "%s := %s", param->name, value_text);
    } else if (param->decl && param->decl->type && param->decl->type->kind == TYPE_NAME) {
        sb_append(&sb, "%s: %s", param->name, type_to_str(param->decl->type)); // e.g a type parameter T
    } else {
        sb_append(&sb, "%s", param->name);
    }
    return sb_to_string(&sb);
}

static char *signature_of(AstFunctionDefn *func) {
    StringBuilder sb = sb_init(64);
    if (func->is_method) sb_append(&sb, "method ");
    if (func->type_params.count > 0) {
        sb_append(&sb, "<");
        for (int i = 0; i < func->type_params.count; i++) {
            if (i > 0) sb_append(&sb, ", ");
            sb_append(&sb, "%s", ((AstIdentifier **)func->type_params.items)[i]->name);
        }
        sb_append(&sb, ">");
    }
    sb_append(&sb, "(");
    for (int i = 0; i < func->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)func->parameters.items)[i];
        if (i > 0) sb_append(&sb, ", ");
        if (i == 0 && func->is_given_method) { sb_append(&sb, "self: *Self"); continue; }   // Of each type that implements it
        sb_append(&sb, "%s", parameter_text(param));
    }
    sb_append(&sb, ")");

    bool returns = false;
    for (int i = 0; i < func->return_types.count; i++) {
        Type *type = ((Type **)func->return_types.items)[i];
        if (type->kind == TYPE_VOID) continue;
        sb_append(&sb, returns ? ", %s" : " -> %s", type_to_str(type));
        returns = true;
    }
    return sb_to_string(&sb);
}

static char *detail_of(AstIdentifier *ident, const char *kind) {
    AstFunctionDefn *func = function_of(ident);
    if (func && (strcmp(kind, "function") == 0 || strcmp(kind, "method") == 0 || strcmp(kind, "operator") == 0)) return signature_of(func);
    if (strcmp(kind, "struct") == 0 || strcmp(kind, "union") == 0 || strcmp(kind, "interface") == 0 || strcmp(kind, "enum") == 0) return strdup(kind);
    // The declaration of a newtype, e.g 'newtype f64' for Meters, so a hover reads 'Meters :: newtype f64'
    if (ident->type && ident->type->newtype == ident && ident->type->newtype_base) {
        StringBuilder sb = sb_init(32);
        sb_append(&sb, "newtype %s", type_to_str(ident->type->newtype_base));
        return sb_to_string(&sb);
    }
    if (ident->type && ident->type->kind != TYPE_NAME) return type_to_str(ident->type);
    return strdup("");
}

int index_identifier(AstIdentifier *ident) {
    if (!program_index.enabled || ident == NULL) return -1;
    ident = declaration_of(ident);
    if (!has_position((Ast *)ident) || ident->name == NULL || ident->name[0] == '$') return -1;

    // The 'self' of a method written in a struct isn't written: the compiler declares it at 'method'. It is a symbol
    // with an empty name there, so 'self' has a hover and goes to its method
    bool implicit_self = strcmp(ident->name, "self") == 0 && ident->decl && (ident->decl->flags & DECLARATION_IS_COMPILER_GENERATED);
    if (!implicit_self && !spells(ident->head.file, ident->head.start, ident->head.end, ident->name, true)) return -1;
    if (ident->flags & (IDENTIFIER_IS_NAMESPACE | IDENTIFIER_IS_AMBIGUOUS)) return -1;

    int existing = find_symbol(ident->head.file, ident->head.start.input_idx);
    if (existing >= 0) return existing;

    IndexSymbol symbol = {0};
    symbol.file       = ident->head.file;
    symbol.name_start = ident->head.start;
    symbol.name_end   = ident->head.end;
    symbol.start      = ident->head.start;
    symbol.end        = ident->head.end;
    symbol.name       = ident->name;
    symbol.kind       = kind_of(ident);
    symbol.detail     = detail_of(ident, symbol.kind);
    symbol.container  = -1;
    if (implicit_self) {
        symbol.name_end = symbol.name_start;
        symbol.end      = symbol.start;
        symbol.kind     = "parameter";
        int id = add_symbol(symbol);
        return id;
    }

    // The whole declaration
    Ast *whole = NULL;
    if (ident->type && ident->type->kind == TYPE_STRUCT && (ident->flags & IDENTIFIER_IS_NAME_OF_STRUCT)) whole = (Ast *)((TypeStruct *)ident->type)->node;
    else if (ident->type && ident->type->kind == TYPE_ENUM && (ident->flags & IDENTIFIER_IS_NAME_OF_ENUM)) whole = (Ast *)((TypeEnum *)ident->type)->node;
    else if (ident->decl) whole = (Ast *)ident->decl;
    if (whole && whole->file == ident->head.file && whole->start.line > 0 && whole->end.input_idx >= ident->head.end.input_idx) {
        symbol.start = whole->start.input_idx <= ident->head.start.input_idx ? whole->start : ident->head.start;
        symbol.end   = whole->end;
    }

    // A function with its body
    AstFunctionDefn *defn = (ident->flags & (IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_STRUCT_METHOD)) ? function_of(ident) : NULL;
    if (defn && defn->body && ((Ast *)defn->body)->file == ident->head.file && ((Ast *)defn->body)->end.input_idx > symbol.end.input_idx) {
        symbol.end = ((Ast *)defn->body)->end;
    }

    int id = add_symbol(symbol);

    // What it is in: the struct of a member or of a method
    AstIdentifier *owner = NULL;
    if (ident->flags & IDENTIFIER_IS_STRUCT_MEMBER) {
        AstStruct *node = struct_of_member(ident);
        if (node) owner = node->generic_struct ? node->generic_struct->identifier : node->identifier;
    }
    AstFunctionDefn *func = function_of(ident);
    if (func && func->is_method && func->receiver_struct) owner = func->receiver_struct->identifier;
    // A method of an interface with a body is the interface's, whichever type it was made for
    if (func && func->is_given_method && func->self_struct) owner = func->self_struct->identifier;
    if (owner) {
        int container = index_identifier(owner);
        ((IndexSymbol *)program_index.symbols.items)[id].container = container;
    }
    return id;
}

// What comes after the name of a value of an enum, e.g " = 2", or ": Num = 0" for a value with a subtype, or
// ": Expr { num, add }" for a group with the values written in its braces
char *enumerator_detail(AstEnumerator *etor) {
    StringBuilder sb = sb_init(32);
    if (etor->subtype) sb_append(&sb, ": %s", type_to_str(etor->subtype));
    if (!etor->is_group) {
        sb_append(&sb, " = %lld", (long long)etor->value);
        return sb_to_string(&sb);
    }
    // A group: the values and the groups written in its braces
    sb_append(&sb, " {");
    int shown = 0;
    AstEnum *parent = etor->parent;
    for (int list = 0; parent && list < 2; list++) {
        DynamicArray items = list == 0 ? parent->enumerators : parent->groups;
        for (int i = 0; i < items.count; i++) {
            AstEnumerator *e = ((AstEnumerator **)items.items)[i];
            if (e->group != etor) continue;
            if (shown == 8) { sb_append(&sb, ", ..."); shown++; continue; }
            if (shown > 8) continue;
            sb_append(&sb, shown > 0 ? ", %s" : " %s", e->name);
            shown++;
        }
    }
    sb_append(&sb, " }");
    return sb_to_string(&sb);
}

static int index_enumerator(AstEnumerator *etor) {
    if (!program_index.enabled || !has_position((Ast *)etor)) return -1;

    int existing = find_symbol(etor->head.file, etor->head.start.input_idx);
    if (existing >= 0) return existing;

    IndexSymbol symbol = {0};
    symbol.file       = etor->head.file;
    symbol.name_start = etor->head.start;
    symbol.name_end   = etor->head.end;
    symbol.start      = etor->head.start;
    symbol.end        = etor->head.end;
    symbol.name       = etor->name;
    symbol.kind       = "enumMember";
    symbol.container  = -1;

    symbol.detail = enumerator_detail(etor);

    int id = add_symbol(symbol);
    if (etor->parent && !etor->parent->is_anonymous && etor->parent->identifier) {
        int container = index_identifier(etor->parent->identifier);
        ((IndexSymbol *)program_index.symbols.items)[id].container = container;
    }
    return id;
}

// 'spelled' is the name as it is written there, e.g the alias of an import
static void add_reference(AstFile *file, Pos start, Pos end, int symbol, const char *spelled) {
    if (symbol < 0 || file == NULL || start.line <= 0) return;
    if (!spells(file, start, end, spelled, false)) return;

    if (reference_table.capacity > 0) {
        uint64_t slot = index_key(file, start.input_idx, end.input_idx) & (reference_table.capacity - 1);
        while (reference_table.slots[slot]) {
            IndexReference *r = &((IndexReference *)program_index.references.items)[reference_table.slots[slot] - 1];
            if (r->file == file && r->start.input_idx == start.input_idx && r->end.input_idx == end.input_idx) return;
            slot = (slot + 1) & (reference_table.capacity - 1);
        }
    }

    IndexReference reference = { file, start, end, symbol };
    da_append(&program_index.references, reference);
    if ((program_index.references.count + 1) * 10 > reference_table.capacity * 7) {
        table_grow(&reference_table, &program_index.references, reference_key);
    } else {
        uint64_t slot = reference_key(&reference) & (reference_table.capacity - 1);
        while (reference_table.slots[slot]) slot = (slot + 1) & (reference_table.capacity - 1);
        reference_table.slots[slot] = program_index.references.count;
    }
}

static Pos pos_at(const char *text, int offset) {
    Pos pos = { offset, 1, 1 };
    for (int i = 0; i < offset; i++) {
        if (text[i] == '\n') { pos.line++; pos.col = 1; }
        else pos.col++;
    }
    return pos;
}

// The code of an insertcode, in build/generated.sd of the last build, from code_start to code_end: hover on the insertcode
// keyword shows it, and go to definition goes to it
void index_insert_piece(AstFile *file, Pos keyword, AstFile *generated, int code_start, int code_end) {
    if (!program_index.enabled || file == NULL || generated == NULL || generated->text == NULL) return;
    int length = code_end - code_start;
    char *code = malloc(length + 1);
    memcpy(code, generated->text + code_start, length);
    code[length] = '\0';
    Pos start = pos_at(generated->text, code_start);
    Pos end   = pos_at(generated->text, code_end);
    Pos name_end = start;
    while (name_end.input_idx < code_end && generated->text[name_end.input_idx] != '\n') { name_end.input_idx++; name_end.col++; }
    IndexSymbol symbol = { generated, start, name_end, start, end, "insertcode", "insertcode", code, -1 };
    int id = add_symbol(symbol);
    Pos keyword_end = keyword;
    keyword_end.input_idx += 10;   // insertcode
    keyword_end.col       += 10;
    add_reference(file, keyword, keyword_end, id, "insertcode");
}

void index_name_use(Ast *site, Pos start, Pos end, AstIdentifier *ident) {
    if (!program_index.enabled || !has_position(site) || ident == NULL) return;
    add_reference(site->file, start, end, index_identifier(ident), ident->name);
}

// An operator of the program that is used, e.g the + of 'a + b' of two Vec2, which goes to 'operator + :: (a: Vec2, b: Vec2)'. The
// operator is the first 'spelled' in the text from 'from' to 'to', e.g between the end of a and the start of b
void index_operator_use(AstFile *file, Pos from, Pos to, const char *spelled, AstIdentifier *op) {
    if (!program_index.enabled || file == NULL || file->text == NULL || op == NULL || from.line <= 0) return;
    int length = (int)strlen(spelled);
    Pos at = from;
    while (at.input_idx + length <= to.input_idx && file->text[at.input_idx]) {
        const char *text = file->text + at.input_idx;
        if (text[0] == '/' && text[1] == '/') return; // A comment, e.g between the operands on two lines
        if (strncmp(text, spelled, length) == 0) {
            Pos end = at;
            end.input_idx += length;
            end.col       += length;
            add_reference(file, at, end, index_identifier(op), spelled);
            return;
        }
        if (text[0] == '\n') { at.line += 1; at.col = 1; } else { at.col += 1; }
        at.input_idx += 1;
    }
}

void index_narrowed_use(Ast *site, Type *type) {
    if (!program_index.narrowings || !has_position(site) || type == NULL) return;
    if (program_index.narrowed.item_size == 0) program_index.narrowed = da_init(64, sizeof(NarrowedUse));
    for (int i = program_index.narrowed.count - 1; i >= 0 && i >= program_index.narrowed.count - 8; i--) {   // Checked again, e.g in a loop
        NarrowedUse *use = &((NarrowedUse *)program_index.narrowed.items)[i];
        if (use->file == site->file && use->start == site->start.input_idx) { use->type = type; return; }
    }
    NarrowedUse use = { site->file, site->start.input_idx, site->end.input_idx, type };
    da_append(&program_index.narrowed, use);
}

// The type a name that starts at the offset is narrowed to there, or null
Type *narrowed_use_at(AstFile *file, int start) {
    for (int i = 0; i < program_index.narrowed.count; i++) {
        NarrowedUse *use = &((NarrowedUse *)program_index.narrowed.items)[i];
        if (use->file == file && use->start == start) return use->type;
    }
    return NULL;
}

void index_identifier_use(Ast *site, AstIdentifier *ident) {
    if (site == NULL) return;
    index_name_use(site, site->start, site->end, ident);
}

void index_spelled_use(Ast *site, AstIdentifier *ident, const char *spelled) {
    if (!program_index.enabled || !has_position(site) || ident == NULL) return;
    add_reference(site->file, site->start, site->end, index_identifier(ident), spelled);
}

void index_enumerator_use(Ast *site, AstEnumerator *etor) {
    if (!program_index.enabled || !has_position(site) || etor == NULL) return;
    add_reference(site->file, site->start, site->end, index_enumerator(etor), etor->name);
}

static int index_namespace(Namespace *ns);

// A type by its name. 'time.Time' is a use of the namespace time and of the struct Time, each with its own range
void index_type_name_use(Ast *site, AstIdentifier *ident) {
    if (!program_index.enabled || !has_position(site) || ident == NULL) return;
    AstFile *file = site->file;
    int start = site->start.input_idx;
    int end   = site->end.input_idx;
    int dot   = -1;
    if (file->text && site->start.line == site->end.line) {
        for (int p = start; p < end; p++) {
            if (file->text[p] == '.') dot = p;
            else if (!isalnum((unsigned char)file->text[p]) && file->text[p] != '_') { dot = -1; break; }
        }
    }
    if (dot < 0) {
        index_identifier_use(site, ident);
        return;
    }
    Pos name_start = site->start;
    name_start.input_idx = dot + 1;
    name_start.col      += dot + 1 - start;
    add_reference(file, name_start, site->end, index_identifier(ident), ident->name);

    AstIdentifier *declared = declaration_of(ident);
    Namespace *ns = declared->head.file ? declared->head.file->ns : NULL;
    if (ns) {
        Pos ns_end = site->start;
        ns_end.input_idx = dot;
        ns_end.col      += dot - start;
        char spelled[256];
        int length = dot - start < (int)sizeof(spelled) - 1 ? dot - start : (int)sizeof(spelled) - 1;
        memcpy(spelled, &file->text[start], length);
        spelled[length] = 0;
        add_reference(file, site->start, ns_end, index_namespace(ns), spelled);
    }
}

// A namespace is declared by the 'namespace a.b;' of its first file
static int index_namespace(Namespace *ns) {
    if (!program_index.enabled || ns == NULL) return -1;
    for (int i = 0; i < ns->files.count; i++) {
        AstFile *file = ((AstFile **)ns->files.items)[i];
        if (file->ns_name_start.line <= 0) continue;

        int existing = find_symbol(file, file->ns_name_start.input_idx);
        if (existing >= 0) return existing;

        IndexSymbol symbol = {0};
        symbol.file       = file;
        symbol.name_start = file->ns_name_start;
        symbol.name_end   = file->ns_name_end;
        symbol.start      = file->ns_name_start;
        symbol.end        = file->ns_name_end;
        symbol.name       = ns->name;
        symbol.kind       = "namespace";
        symbol.detail     = strdup("namespace");
        symbol.container  = -1;
        return add_symbol(symbol);
    }
    return -1;
}

void index_namespace_use(Ast *site, Pos start, Pos end, Namespace *ns, const char *spelled) {
    if (!program_index.enabled || site == NULL || site->file == NULL) return;
    add_reference(site->file, start, end, index_namespace(ns), spelled);
}

//
// The declarations of the files, also the ones that are not used, for the outline of a file
//

// The parameters of a function are parameters, not variables. The compiler doesn't mark their declarations, so it is done here
static void index_parameters(AstIdentifier *func_ident) {
    AstFunctionDefn *func = function_of(func_ident);
    if (func == NULL) return;
    for (int i = 0; i < func->parameters.count; i++) {
        int id = index_identifier(((AstIdentifier **)func->parameters.items)[i]);
        if (id >= 0) ((IndexSymbol *)program_index.symbols.items)[id].kind = "parameter";
    }
}

static void index_struct_declarations(AstIdentifier *struct_ident, AstStruct *node) {
    if (node == NULL) return;
    int owner = index_identifier(struct_ident);

    DynamicArray members = node->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        int id = index_identifier(((AstIdentifier **)members.items)[i]);
        if (id < 0) continue;
        IndexSymbol *member = &((IndexSymbol *)program_index.symbols.items)[id];
        member->kind      = node->is_union ? "variant" : "field";
        member->container = owner;
    }
    DynamicArray statics = node->static_members->identifiers;
    for (int i = 0; i < statics.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)statics.items)[i];
        if (ident == struct_ident || (ident->flags & IDENTIFIER_IS_NAME_OF_STRUCT)) continue;
        int id = index_identifier(ident);
        if (id >= 0) ((IndexSymbol *)program_index.symbols.items)[id].container = owner;
    }
    DynamicArray methods = node->methods->identifiers;
    for (int i = 0; i < methods.count; i++) {
        AstIdentifier *method = ((AstIdentifier **)methods.items)[i];
        int id = index_identifier(method);
        AstFunctionDefn *func = function_of(method);
        if (func && func->is_given_method) continue;   // Of the interface that gives it (index_identifier)
        if (id >= 0) ((IndexSymbol *)program_index.symbols.items)[id].container = owner;
        index_parameters(method);
    }
}

void index_declarations(DynamicArray files) {
    if (!program_index.enabled) return;
    if (files.count > 0) program_index.main_file = ((AstFile **)files.items)[0];
    for (int f = 0; f < files.count; f++) {
        AstFile *file = ((AstFile **)files.items)[f];
        if (file->ns) index_namespace(file->ns);

        // The operators, which are in no scope, see parse_operator_declaration()
        for (int i = 0; i < file->statements.count; i++) {
            Ast *stmt = ((Ast **)file->statements.items)[i];
            if (stmt->kind != AST_DECLARATION) continue;
            AstDeclaration *decl = (AstDeclaration *)stmt;
            if (decl->values.count != 1 || decl->idents.count != 1) continue;
            AstExpr *value = ((AstExpr **)decl->values.items)[0];
            if (value->head.kind != AST_FUNCTION_DEFN || !((AstFunctionDefn *)value)->operator_token) continue;
            AstIdentifier *op = ((AstIdentifier **)decl->idents.items)[0];
            index_identifier(op);
            index_parameters(op);
        }
        DynamicArray idents = file->scope->identifiers;
        for (int i = 0; i < idents.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)idents.items)[i];
            if (ident->head.file != file || ident->imported_from) continue;
            if (ident->flags & (IDENTIFIER_IS_NAMESPACE | IDENTIFIER_IS_IMPORTED_NAME | IDENTIFIER_IS_AMBIGUOUS)) continue;

            index_identifier(ident);
            index_parameters(ident);
            if ((ident->flags & IDENTIFIER_IS_NAME_OF_STRUCT) && ident->type && ident->type->kind == TYPE_STRUCT) {
                index_struct_declarations(ident, ((TypeStruct *)ident->type)->node);
            }
            if ((ident->flags & IDENTIFIER_IS_NAME_OF_ENUM) && ident->type && ident->type->kind == TYPE_ENUM) {
                AstEnum *node = ((TypeEnum *)ident->type)->node;
                for (int e = 0; node && e < node->enumerators.count; e++) index_enumerator(((AstEnumerator **)node->enumerators.items)[e]);
            }
        }
    }
}

//
// JSON
//

// Where each line of a file's text starts, counting lines from 1: line l starts at starts[l - 1]. Made once a file
static int *line_starts_of(AstFile *file, int *count) {
    if (file->line_starts == NULL) {
        int capacity = 256;
        int n = 0;
        int *starts = malloc(capacity * sizeof(int));
        starts[n++] = 0;
        for (int i = 0; file->text[i]; i++) {
            if (file->text[i] != '\n') continue;
            if (n == capacity) { capacity *= 2; starts = realloc(starts, capacity * sizeof(int)); }
            starts[n++] = i + 1;
        }
        file->line_starts = starts;
        file->line_count  = n;
    }
    *count = file->line_count;
    return file->line_starts;
}

// The '//' lines right above a line, without the slashes. Attributes between them and the declaration are skipped
static char *doc_comment(AstFile *file, int line) {
    if (file->text == NULL || line <= 1) return NULL;
    int line_count;
    int *starts = line_starts_of(file, &line_count);

    int first = line - 1; // The line above, counting from 1
    int last  = first;
    bool found = false;
    for (int l = line - 1; l >= 1 && l <= line_count; l--) {
        char *text = file->text + starts[l - 1];
        while (*text == ' ' || *text == '\t') text++;
        if (text[0] == '@' && !found) { last = l - 1; continue; }
        if (text[0] != '/' || text[1] != '/') break;
        first = l;
        found = true;
    }
    if (!found) return NULL;

    StringBuilder sb = sb_init(64);
    for (int l = first; l <= last; l++) {
        char *text = file->text + starts[l - 1];
        while (*text == ' ' || *text == '\t') text++;
        text += 2;
        if (*text == '/') continue; // e.g ////// separators
        if (*text == ' ') text++;
        char *end = text;
        while (*end && *end != '\n' && *end != '\r') end++;
        if (sb.cursor > 0) sb_append(&sb, "\n");
        sb_append(&sb, "%.*s", (int)(end - text), text);
    }
    if (sb.cursor == 0) return NULL;
    return sb_to_string(&sb);
}

// The '//' comment at the end of a line, e.g of a struct member, without the slashes. NULL if the line has none
static char *trailing_comment(AstFile *file, int line) {
    if (file->text == NULL || line < 1) return NULL;
    int line_count;
    int *starts = line_starts_of(file, &line_count);
    if (line > line_count) return NULL;
    char *text = file->text + starts[line - 1];
    char quote = 0;
    for (char *c = text; *c && *c != '\n'; c++) {
        if (quote) {
            if (*c == '\\' && c[1]) c++;
            else if (*c == quote) quote = 0;
            continue;
        }
        if (*c == '"' || *c == '\'' || *c == '`') { quote = *c; continue; }
        if (c[0] != '/' || c[1] != '/') continue;
        c += 2;
        while (*c == '/') c++;
        while (*c == ' ' || *c == '\t') c++;
        char *end = c;
        while (*end && *end != '\n' && *end != '\r') end++;
        while (end > c && (end[-1] == ' ' || end[-1] == '\t')) end--;
        if (end == c) return NULL;
        StringBuilder sb = sb_init(64);
        sb_append(&sb, "%.*s", (int)(end - c), c);
        return sb_to_string(&sb);
    }
    return NULL;
}

// The attributes written on a declaration, as they are written, one per line: the lines that start with '@' right above
// it, e.g '@Route("/posts")', then the ones before its name on its own line, e.g '@json.Field(name: "id")' of
// '@json.Field(name: "id") id: int;'. NULL if it has none
static char *attributes_text(AstFile *file, Pos name) {
    if (file->text == NULL || name.line < 1) return NULL;
    int line_count;
    int *starts = line_starts_of(file, &line_count);
    if (name.line > line_count) return NULL;

    // Only a name that starts its line, or comes after attributes on it, has them. e.g not the field of
    // 'Route :: struct { path: string; }', whose line has the attributes of the struct above it
    char *line_start = file->text + starts[name.line - 1];
    char *name_at    = file->text + name.input_idx;
    char *before     = line_start;
    while (before < name_at && (*before == ' ' || *before == '\t')) before++;
    if (before < name_at && *before != '@') return NULL;

    // The lines above, from the first one that is an attribute
    int first = name.line;
    for (int l = name.line - 1; l >= 1; l--) {
        char *text = file->text + starts[l - 1];
        while (*text == ' ' || *text == '\t') text++;
        if (text[0] != '@') break;
        // A declaration with attributes on its line isn't attributes of the name below it, e.g '@embed base: Type;'
        char *end = text;
        while (*end && *end != '\n' && *end != '\r') end++;
        while (end > text && (end[-1] == ' ' || end[-1] == '\t')) end--;
        if (end > text && (end[-1] == ';' || end[-1] == '{' || end[-1] == '}')) break;
        first = l;
    }

    StringBuilder sb = sb_init(64);
    for (int l = first; l < name.line; l++) {
        char *text = file->text + starts[l - 1];
        while (*text == ' ' || *text == '\t') text++;
        char *end = text;
        while (*end && *end != '\n' && *end != '\r') end++;
        while (end > text && (end[-1] == ' ' || end[-1] == '\t')) end--;
        if (sb.cursor > 0) sb_append(&sb, "\n");
        sb_append(&sb, "%.*s", (int)(end - text), text);
    }

    // Before the name on its line
    char *text = before;
    if (text < name_at) {
        char *end = name_at;
        while (end > text && (end[-1] == ' ' || end[-1] == '\t')) end--;
        if (sb.cursor > 0) sb_append(&sb, "\n");
        sb_append(&sb, "%.*s", (int)(end - text), text);
    }

    if (sb.cursor == 0) {
        sb_free(&sb);
        return NULL;
    }
    return sb_to_string(&sb);
}

// The doc of a member of a struct, union or enum: the comment above it, or else the one at the end of its line
static char *member_doc_comment(AstFile *file, int line) {
    char *doc = doc_comment(file, line);
    return doc ? doc : trailing_comment(file, line);
}

static bool is_member_kind(const char *kind) {
    return strcmp(kind, "field") == 0 || strcmp(kind, "variant") == 0 || strcmp(kind, "enumMember") == 0;
}

static int file_id(DynamicArray *files, AstFile *file) {
    for (int i = 0; i < files->count; i++) {
        if (((AstFile **)files->items)[i] == file) return i;
    }
    da_append(files, file);
    return files->count - 1;
}

// A number, without printf, as the index has hundreds of thousands
static void sb_int(StringBuilder *sb, int n) {
    char digits[16];
    int at = sizeof(digits);
    unsigned int u = n < 0 ? (unsigned int)(-(long)n) : (unsigned int)n;
    do { digits[--at] = '0' + u % 10; u /= 10; } while (u > 0);
    if (n < 0) digits[--at] = '-';
    sb_copy(sb, digits + at, sizeof(digits) - at);
}

// A range as four numbers: the line and character of its start and of its end, from 0
static void write_compact_range(StringBuilder *sb, Pos start, Pos end) {
    sb_int(sb, start.line > 0 ? start.line - 1 : 0);
    sb_copy_string(sb, ",");
    sb_int(sb, start.col > 0 ? start.col - 1 : 0);
    sb_copy_string(sb, ",");
    sb_int(sb, end.line > 0 ? end.line - 1 : 0);
    sb_copy_string(sb, ",");
    sb_int(sb, end.col > 0 ? end.col - 1 : 0);
}

bool is_std_file(AstFile *file) {
    if (program_index.std_path == NULL) return false;
    // An editor asks about a file of the standard library: it and its namespace are the program
    AstFile *main = program_index.main_file;
    if (main && (file == main || (main->ns && file->ns == main->ns))) return false;
    // The path of a file doesn't change, so it is only made absolute once (realpath is slow, and this is asked for
    // every name of the index)
    if (file->std_state == 0) {
        char *absolute = get_absolute_path(file->absolute_path);
        size_t length  = strlen(program_index.std_path);
        bool is_std    = absolute && strncmp(absolute, program_index.std_path, length) == 0;
        free(absolute);
        file->std_state = is_std ? 1 : 2;
    }
    return file->std_state == 1;
}

// A symbol is written when it is declared in the program, or used by it. Then so is what it is in
static void keep_symbol(int *keep, int id) {
    while (id >= 0 && !keep[id]) {
        keep[id] = 1;
        id = ((IndexSymbol *)program_index.symbols.items)[id].container;
    }
}

void write_index_json(FILE *out, bool success) {
    StringBuilder sb = sb_init(1 << 16);
    DynamicArray files = da_init(16, sizeof(AstFile *));

    int symbol_count = program_index.symbols.count;
    int *keep   = calloc(symbol_count + 1, sizeof(int));
    int *new_id = calloc(symbol_count + 1, sizeof(int));
    bool *in_std = calloc(symbol_count + 1, sizeof(bool));
    for (int i = 0; i < symbol_count; i++) {
        IndexSymbol *s = &((IndexSymbol *)program_index.symbols.items)[i];
        in_std[i] = !program_index.with_std && is_std_file(s->file);
        if (!in_std[i]) keep_symbol(keep, i);
    }
    DynamicArray kept_references = da_init(1024, sizeof(IndexReference));
    for (int i = 0; i < program_index.references.count; i++) {
        IndexReference r = ((IndexReference *)program_index.references.items)[i];
        if (!program_index.with_std && is_std_file(r.file)) continue;
        keep_symbol(keep, r.symbol);
        da_append(&kept_references, r);
    }
    int next_id = 0;
    for (int i = 0; i < symbol_count; i++) new_id[i] = keep[i] ? next_id++ : -1;

    // Version 2: a symbol is an array and the references are one array of numbers, so the index is small and quick to
    // read (docs/lsp.md)
    sb_append(&sb, "{\"version\": 2, \"success\": %s,\n\"symbols\": [", success ? "true" : "false");
    bool first_symbol = true;
    for (int i = 0; i < symbol_count; i++) {
        if (!keep[i]) continue;
        IndexSymbol *s = &((IndexSymbol *)program_index.symbols.items)[i];
        sb_copy_string(&sb, first_symbol ? "\n[" : ",\n[");
        first_symbol = false;
        json_write_string(&sb, s->name);
        sb_append(&sb, ",\"%s\",", s->kind);
        sb_int(&sb, file_id(&files, s->file));
        sb_copy_string(&sb, ",");
        write_compact_range(&sb, s->name_start, s->name_end);
        sb_copy_string(&sb, ",");
        write_compact_range(&sb, s->start, s->end);
        sb_copy_string(&sb, ",");
        json_write_string(&sb, s->detail ? s->detail : "");
        sb_copy_string(&sb, ",");
        sb_int(&sb, s->container >= 0 ? new_id[s->container] : -1);
        bool can_have_doc = strcmp(s->kind, "variable") != 0 && strcmp(s->kind, "parameter") != 0;
        char *doc = !can_have_doc ? NULL : is_member_kind(s->kind) ? member_doc_comment(s->file, s->start.line) : doc_comment(s->file, s->start.line);
        char *attributes = !can_have_doc ? NULL : attributes_text(s->file, s->name_start);
        if (doc || attributes) {
            sb_copy_string(&sb, ",");
            json_write_string(&sb, doc ? doc : "");
        }
        if (attributes) {
            sb_copy_string(&sb, ",");
            json_write_string(&sb, attributes);
        }
        sb_copy_string(&sb, "]");
    }

    sb_append(&sb, "\n],\n\"references\": [");
    for (int i = 0; i < kept_references.count; i++) {
        IndexReference *r = &((IndexReference *)kept_references.items)[i];
        sb_copy_string(&sb, i > 0 ? ",\n" : "\n");
        sb_int(&sb, file_id(&files, r->file));
        sb_copy_string(&sb, ",");
        write_compact_range(&sb, r->start, r->end);
        sb_copy_string(&sb, ",");
        sb_int(&sb, new_id[r->symbol]);
    }
    (void)in_std;

    // The references that are of a narrowed type there: the place of the reference, and the type
    sb_append(&sb, "\n],\n\"narrowed\": [");
    bool first_narrowed = true;
    for (int i = 0; i < kept_references.count; i++) {
        IndexReference *r = &((IndexReference *)kept_references.items)[i];
        Type *type = narrowed_use_at(r->file, r->start.input_idx);
        if (!type) continue;
        sb_copy_string(&sb, first_narrowed ? "\n" : ",\n");
        first_narrowed = false;
        sb_int(&sb, i);
        sb_copy_string(&sb, ",");
        json_write_string(&sb, (char *)type_to_str(type));
    }

    sb_append(&sb, "\n],\n\"files\": [");
    for (int i = 0; i < files.count; i++) {
        AstFile *file = ((AstFile **)files.items)[i];
        char *absolute = get_absolute_path(file->absolute_path);
        if (i > 0) sb_append(&sb, ",");
        sb_append(&sb, "\n  ");
        json_write_string(&sb, absolute ? absolute : file->absolute_path);
    }

    sb_append(&sb, "\n],\n\"diagnostics\": ");
    write_diagnostics_array(&sb);
    sb_append(&sb, "\n}\n");

    fwrite(sb.buffer, 1, sb.cursor, out);
    fflush(out);
}
