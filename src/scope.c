#include <stdlib.h>
#include <string.h>
#include "scope.h"

int global_scope_counter = 0; // Only for debug purposes

AstBlock *new_block(Parser *parser, BlockKind kind) {
    AstBlock *scope    = ast_allocate(parser, sizeof(AstBlock));
    scope->head.kind   = AST_BLOCK;
    scope->head.file   = parser->current_file;
    scope->parent      = parser->current_scope;
    scope->kind        = kind;
    scope->statements  = da_init(4, sizeof(Ast *));
    scope->identifiers = da_init(4, sizeof(AstIdentifier *));
    scope->enclosing_function = parser->enclosing_function;
    scope->belongs_to_struct  = NULL;
    scope->scope_number      = __atomic_fetch_add(&global_scope_counter, 1, __ATOMIC_RELAXED);   // Files are parsed on several threads
    if (parser->current_file && parser->current_file->blocks.item_size) da_append(&parser->current_file->blocks, scope);

    parser->current_scope = scope;
    return scope;
}

void close_block(Parser *parser) {
    parser->current_scope = parser->current_scope->parent;
}

// Scopes with fewer names than this are searched one name after another, which is quicker for so few
#define LOOKUP_MIN_NAMES 16

static unsigned int hash_name(const char *name) {
    unsigned int h = 2166136261u;   // FNV-1a
    for (const unsigned char *c = (const unsigned char *)name; *c; c++) h = (h ^ *c) * 16777619u;
    return h;
}

// Puts the identifier at index i in the table, unless a name before it is the same: the first one is the one found
static void lookup_insert(AstBlock *scope, int i) {
    AstIdentifier **items = (AstIdentifier **)scope->identifiers.items;
    char *name = items[i]->name;
    unsigned int mask = (unsigned int)scope->lookup_capacity - 1;
    for (unsigned int slot = hash_name(name) & mask; ; slot = (slot + 1) & mask) {
        int at = scope->lookup[slot];
        if (at == 0) { scope->lookup[slot] = i + 1; return; }
        if (strcmp(items[at - 1]->name, name) == 0) return;
    }
}

// Brings the table up to date with the identifiers: the new ones at the end are added, and it is made again when the
// array is another one, has fewer names than it had, or is getting full
static void lookup_update(AstBlock *scope) {
    int count = scope->identifiers.count;
    bool rebuild = scope->lookup == NULL || scope->lookup_items != scope->identifiers.items || count < scope->lookup_count;
    if (!rebuild && count * 2 > scope->lookup_capacity) rebuild = true;
    if (rebuild) {
        int capacity = 64;
        while (capacity < count * 4) capacity *= 2;
        if (capacity != scope->lookup_capacity) {
            free(scope->lookup);
            scope->lookup = malloc(capacity * sizeof(int));
            scope->lookup_capacity = capacity;
        }
        memset(scope->lookup, 0, capacity * sizeof(int));
        scope->lookup_count = 0;
        scope->lookup_items = scope->identifiers.items;
    }
    for (int i = scope->lookup_count; i < count; i++) lookup_insert(scope, i);
    scope->lookup_count = count;
}

// The scope's names were taken out or changed other than at the end, e.g by error recovery: the table is made again
void scope_identifiers_changed(AstBlock *scope) {
    scope->lookup_count = 0;
    scope->lookup_items = NULL;
}

AstIdentifier *find_identifier_in_scope(AstBlock *scope, char *ident_name) {
    if (scope->identifiers.count >= LOOKUP_MIN_NAMES) {
        lookup_update(scope);
        AstIdentifier **items = (AstIdentifier **)scope->identifiers.items;
        unsigned int mask = (unsigned int)scope->lookup_capacity - 1;
        for (unsigned int slot = hash_name(ident_name) & mask; ; slot = (slot + 1) & mask) {
            int at = scope->lookup[slot];
            if (at == 0) return NULL;
            if (strcmp(items[at - 1]->name, ident_name) == 0) return items[at - 1];
        }
    }
    for (int i = 0; i < scope->identifiers.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)scope->identifiers.items)[i];
        // The first letter before strcmp, as most names in a scope differ there and this runs for every name used
        if (ident->name[0] == ident_name[0] && strcmp(ident->name, ident_name) == 0) {
            return ident;
        }
    }
    return NULL;
}

bool is_a_before_b (Ast *a, Ast *b) {
    if (a->file != b->file) {
        // Consider them not to be equivalent and therefore none of them is "before" the other
        return false;
    }
    if (a->start.input_idx < b->start.input_idx) return true;
    return false;
}

bool is_declared_before_used(Ast *declared_at, Ast *used_at) {
    if (used_at == NULL || used_at->kind == AST_ERR) {
        return false;
    }

    if (is_a_before_b(used_at, declared_at)) {
        return false;
    }

    return true;
}

AstIdentifier *lookup_from_scope(Parser *parser, AstBlock *scope, char *ident_name) {
    (void)parser;

    AstBlock *searching_scope = scope;
    while (true) {
        if (searching_scope == NULL) return NULL;

        AstIdentifier *found = find_identifier_in_scope(searching_scope, ident_name);
        if (found) {
            return found;
        }

        searching_scope = searching_scope->parent;
    }
}

// Remembers that the name is declared somewhere, see Parser.declared_names
void note_declared_name(Parser *parser, char *name) {
    if (name == NULL) return;
    if ((parser->declared_names_count + 1) * 2 > parser->declared_names_capacity) {
        int capacity = parser->declared_names_capacity ? parser->declared_names_capacity * 2 : 1024;
        char **names = calloc(capacity, sizeof(char *));
        for (int i = 0; i < parser->declared_names_capacity; i++) {
            char *old = parser->declared_names[i];
            if (old == NULL) continue;
            unsigned int at = hash_name(old) & (capacity - 1);
            while (names[at]) at = (at + 1) & (capacity - 1);
            names[at] = old;
        }
        free(parser->declared_names);
        parser->declared_names = names;
        parser->declared_names_capacity = capacity;
    }
    unsigned int at = hash_name(name) & (parser->declared_names_capacity - 1);
    while (parser->declared_names[at]) {
        if (strcmp(parser->declared_names[at], name) == 0) return;
        at = (at + 1) & (parser->declared_names_capacity - 1);
    }
    parser->declared_names[at] = name;
    parser->declared_names_count++;
}

bool is_declared_name(Parser *parser, const char *name) {
    if (parser->declared_names_capacity == 0) return false;
    unsigned int at = hash_name(name) & (parser->declared_names_capacity - 1);
    while (parser->declared_names[at]) {
        if (strcmp(parser->declared_names[at], name) == 0) return true;
        at = (at + 1) & (parser->declared_names_capacity - 1);
    }
    return false;
}

AstIdentifier *add_identifier_to_scope(Parser *parser, AstBlock *scope, AstIdentifier *ident) {
    note_declared_name(parser, ident->name);
    AstIdentifier *existing = find_identifier_in_scope(scope, ident->name);
    if (existing) {
        if (!is_declared_before_used((Ast *)existing, (Ast *)ident)) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)ident, "Identifier '%s' is being used before its being declared", ident->name);
            report_error_ast(parser, LABEL_NOTE, (Ast *)existing, "... first being declared here");
            return existing;
        }
        return existing;
    }

    if (scope->belongs_to_struct) {
        ident->member_index = scope->identifiers.count;
    }

    da_append(&scope->identifiers, ident);

    return NULL;
}

AstIdentifier *add_declaration_to_scope(Parser *parser, AstBlock *scope, AstDeclaration *decl) {
    for (int i = 0; i < decl->idents.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];

        if (ident->flags & (IDENTIFIER_IS_STRUCT_METHOD | IDENTIFIER_IS_EXTEND_STATIC)) {
            // Skip, as the identifier will be added to the receiving struct scope in typechecking
            continue;
        }

        // '_' discards a value, so it can be declared any number of times e.g _, count, _ := f();
        if (strcmp(ident->name, "_") == 0 && find_identifier_in_scope(scope, "_")) continue;

        AstIdentifier *existing = add_identifier_to_scope(parser, scope, ident);
        if (existing) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)ident, "Redeclaration of identifier '%s'", ident->name);
            report_error_ast(parser, LABEL_NOTE, (Ast *)existing, "Here is the previous declaration");
            return existing;
        }
    }

    return NULL;
}