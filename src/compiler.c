#include <time.h>
#include <stdio.h>
#include "typer.c"

// Backend: AST -> IR -> register allocation -> x64
#include <math.h>
#include "ir.c"
#include "ir_lower.c"
#include "ir_interp.c"
#include "ir_args.c"
#include "regalloc.c"
#include "x64_asm.c"
#include "x64_emit.c"
#include "llvm_emit.c"
#include "object_writer.c"
#include "dwarf.c"
#define THREADS_IMPLEMENTATION
#include "lib/threads.h"

#ifdef _WIN32
    #include <io.h>
#else
    #include <fcntl.h>
    #include <unistd.h>
#endif
#include <dirent.h>
#include <sys/stat.h>

//
// Namespaces
//
// A file declares its namespace with 'namespace game.physics;' at the top. Before parsing, the folder of the main file
// (and every folder below it) and the standard library are scanned for such files, so that 'import game.physics;' knows
// which files to load
//

// Returns the name in 'namespace a.b;' if the file starts with it (after comments), otherwise NULL
//
// Overlays: the text of a file that an editor has, which is not saved yet. 'saad index main.sd --overlay path=other' reads 'other'
// instead of 'path'
//

typedef struct Overlay {
    char *path;  // Absolute
    char *text_path;
} Overlay;

static Overlay overlays[64];
static int     overlay_count = 0;

bool add_overlay(const char *argument) {
    const char *equals = strchr(argument, '=');
    if (equals == NULL || overlay_count == 64) return false;

    char *path = calloc(equals - argument + 1, 1);
    memcpy(path, argument, equals - argument);
    char *absolute = get_absolute_path(path);
    overlays[overlay_count].path      = absolute ? absolute : path;
    overlays[overlay_count].text_path = strdup(equals + 1);
    overlay_count++;
    return true;
}

// Paths are not case sensitive on Windows, and an editor may write the drive letter in lowercase
static bool same_path(const char *a, const char *b) {
#ifdef _WIN32
    return _stricmp(a, b) == 0;
#else
    return strcmp(a, b) == 0;
#endif
}

// The file to read for a path: its overlay, or the path itself
static const char *source_path(const char *path) {
    if (overlay_count == 0) return path;
    char *absolute = get_absolute_path(path);
    if (absolute == NULL) return path;
    for (int i = 0; i < overlay_count; i++) {
        if (same_path(overlays[i].path, absolute)) return overlays[i].text_path;
    }
    return path;
}

char *repair_for_completion(const char *path, char *text); // complete.c

static char *read_source(const char *path) {
    return repair_for_completion(path, read_entire_file(source_path(path)));
}

static char *read_namespace_declaration(const char *path) {
    FILE *f = fopen(source_path(path), "rb");
    if (f == NULL) return NULL;

    char text[4096];
    size_t length = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[length] = '\0';

    char *c = text;
    while (*c) {
        if (*c == ' ' || *c == '\t' || *c == '\r' || *c == '\n') { c++; continue; }
        if (c[0] == '/' && c[1] == '/') { while (*c && *c != '\n') c++; continue; }
        if (c[0] == '/' && c[1] == '*') {
            c += 2;
            while (*c && !(c[0] == '*' && c[1] == '/')) c++;
            if (*c) c += 2;
            continue;
        }
        break;
    }

    if (strncmp(c, "namespace", 9) != 0 || !(c[9] == ' ' || c[9] == '\t')) return NULL;
    c += 9;
    while (*c == ' ' || *c == '\t') c++;

    char name[256];
    int n = 0;
    while (n < 255 && (starts_identifier(*c) || is_digit(*c) || *c == '.')) name[n++] = *c++;
    name[n] = '\0';
    if (n == 0) return NULL;
    return strdup(name);
}

static bool path_has_extension(const char *path, const char *extension) {
    size_t path_len = strlen(path), ext_len = strlen(extension);
    return path_len > ext_len + 1 && path[path_len - ext_len - 1] == '.' && strcmp(path + path_len - ext_len, extension) == 0;
}

// If the file is in the folder of the standard library
static bool is_in_stdlib(CompilerConfig *config, const char *path) {
    char *absolute = get_absolute_path(path);
    char *stdlib   = get_absolute_path(config->stdlib_path);
    if (!absolute || !stdlib) return false;
    size_t length = strlen(stdlib);
    return strncmp(absolute, stdlib, length) == 0 && (absolute[length] == '/' || absolute[length] == '\\');
}

static int compare_names(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void scan_namespaces(CompilerConfig *config, Parser *parser, const char *dir, bool is_standard, int depth) {
    if (depth > 16) return;

    DIR *d = opendir(dir);
    if (d == NULL) return;

    // In the order of their names, so a program is compiled the same on every system: readdir() gives the names in
    // any order on Linux, and in the order of their names on Windows
    char **names = NULL;
    int name_count = 0;
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        names = realloc(names, sizeof(char *) * (name_count + 1));
        names[name_count++] = strdup(entry->d_name);
    }
    closedir(d);
    qsort(names, name_count, sizeof(char *), compare_names);

    for (int i = 0; i < name_count; i++) {
        const char *name = names[i];
        if (name[0] == '.') continue;                 // ., .. and hidden folders like .git
        if (strcmp(name, "build") == 0) continue;     // Compiler output

        char *path = strcmp(dir, ".") == 0 ? strdup(name) : join_path(dir, name);

        struct stat info;
        if (stat(path, &info) != 0) continue;

        if (S_ISDIR(info.st_mode)) {
            // The standard library is scanned on its own, also when the project contains it
            char *absolute = get_absolute_path(path);
            char *stdlib   = get_absolute_path(config->stdlib_path);
            bool is_stdlib = !is_standard && absolute && stdlib && strcmp(absolute, stdlib) == 0;
            if (!is_stdlib) scan_namespaces(config, parser, path, is_standard, depth + 1);
            continue;
        }

        if (!path_has_extension(path, config->file_extension)) continue;

        char *ns_name = read_namespace_declaration(path);
        if (ns_name == NULL) continue;

        // The compiler later works from the folder of the main file, so the paths are made absolute now
        char *absolute = get_absolute_path(path);
        if (absolute == NULL) continue;

        Namespace *ns = add_namespace(parser, ns_name);
        if (is_standard) ns->is_standard = true;
        da_append(&ns->paths, absolute);
    }
    for (int i = 0; i < name_count; i++) free(names[i]);
    free(names);
}

static char *directory_of(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    if (backslash > slash) slash = backslash;
    if (slash == NULL) return strdup(".");

    size_t length = slash - path;
    char *dir = malloc(length + 1);
    memcpy(dir, path, length);
    dir[length] = '\0';
    return dir;
}

// The folder of the main file, when its namespaces aren't found yet. A build looks for them only when the program needs
// one: scanning opens every file of the folder and its subfolders to read its namespace, and for a file in tests/ that is
// every test. 'saad check' and the editor scan it right away, as they also list the namespaces of the project
static char *unscanned_project_dir;

static void scan_project_if_needed(CompilerConfig *config, Parser *parser) {
    if (unscanned_project_dir == NULL) return;
    char *dir = unscanned_project_dir;
    unscanned_project_dir = NULL;
    scan_namespaces(config, parser, dir, false, 0);
}

// If the name is a namespace or a part of one, e.g game of game.physics
static bool is_namespace_root(Parser *parser, const char *root) {
    size_t length = strlen(root);
    for (int j = 0; j < parser->namespaces.count; j++) {
        Namespace *ns = ((Namespace **)parser->namespaces.items)[j];
        if (strncmp(ns->name, root, length) == 0 && (ns->name[length] == '\0' || ns->name[length] == '.')) return true;
    }
    return false;
}

// If an import of the file gives the name, e.g windows of 'import os.windows;', m of 'import math as m;' or sin of
// 'import math.sin;'
static bool is_imported_name(AstFile *file, const char *name) {
    for (int i = 0; i < file->imports.count; i++) {
        AstImport *import = ((AstImport **)file->imports.items)[i];
        if (import->alias && strcmp(import->alias, name) == 0) return true;
        if (import->name && strcmp(import->name, name) == 0) return true;
        if (import->path) {
            const char *last = strrchr(import->path, '.');
            if (strcmp(last ? last + 1 : import->path, name) == 0) return true;
        }
    }
    return false;
}

// Queues the namespaces of the qualified names of the file without an import e.g math.sin(x)
static void visit_referenced_roots(Parser *parser, AstFile *file, DynamicArray *paths_to_visit);

// Queues the files of a namespace to be parsed, once: every file that uses it would queue them again
static void visit_namespace(DynamicArray *paths_to_visit, Namespace *ns) {
    if (ns->queued) return;
    ns->queued = true;
    for (int i = 0; i < ns->paths.count; i++) {
        da_append(paths_to_visit, ((char **)ns->paths.items)[i]);
    }
}

// Finds the namespace of 'import a.b;' or 'use a.b;'. 'import math.sin;' is the declaration 'sin' of the namespace 'math'
static bool resolve_namespace_import(Parser *parser, AstImport *import) {
    Namespace *ns = find_namespace(parser, import->path);
    if (ns) {
        import->ns = ns;
        return true;
    }

    char *last_dot = strrchr(import->path, '.');
    if (import->kind == IMPORT_NAMESPACE && last_dot) {
        char *parent = strdup(import->path);
        parent[last_dot - import->path] = '\0';

        Namespace *parent_ns = find_namespace(parser, parent);
        if (parent_ns) {
            import->kind = IMPORT_NAME;
            import->ns   = parent_ns;
            import->name = strdup(last_dot + 1);
            return true;
        }
    }

    report_error_ast(parser, LABEL_ERROR, (Ast *)import, "Unknown namespace '%s'", import->path);
    report_error_ast(parser, LABEL_HINT, NULL, "A file is in a namespace when it starts with 'namespace %s;'", import->path);
    return false;
}

// The -O of LLVM: the one given, else -O2, or -O0 with --debug, as the code of each line is then where a debugger
// expects it
static int llvm_opt_level(CompilerConfig *config) {
    if (config->opt_level >= 0) return config->opt_level;
    return config->debug ? 0 : 2;
}

// Seconds since some moment, on the wall: what the user waits. clock() is the time of the processor on Linux, which
// adds up the threads that parse
static double wall_clock(void) {
#ifdef _WIN32
    return (double) clock() / CLOCKS_PER_SEC;   // The time on the wall on Windows
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec + now.tv_nsec / 1e9;
#endif
}

typedef struct CompilerReport {
    CompilerConfig *config;
    long long lines;           // Of all the files that were parsed, the standard library's included
    long long stdlib_lines;
    int       files;
    double lex_time_start;
    double lex_time_end;
    double parse_time_start;
    double parse_time_end;
    double typer_time_start;
    double typer_time_end;
    double ir_time_start;
    double ir_time_end;
    double codegen_time_start;
    double codegen_time_end;
    double asm_and_link_time_start;
    double asm_and_link_time_end;
} CompilerReport;


// Finds the root folder of the compiler (the folder containing std/prelude/runtime.sd).
// Uses the SAAD_ROOT environment variable if set, otherwise searches upwards from the executable's location
char *find_compiler_root() {
    char *env_root = getenv("SAAD_ROOT");
    if (env_root != NULL && env_root[0] != '\0') {
        return env_root;
    }

    char *exe_path = get_executable_path();
    if (exe_path != NULL) {
        char *dir = get_directory_from_path(exe_path);

        for (int depth = 0; depth < 4; depth++) {
            char *std_dir      = join_path(dir, "std");
            char *prelude_dir  = join_path(std_dir, "prelude");
            char *runtime_path = join_path(prelude_dir, "runtime.sd");
            bool found = check_file_exists(runtime_path);
            free(std_dir);
            free(prelude_dir);
            free(runtime_path);

            if (found) return dir;

            // Go one folder up
            char *last_slash = strrchr(dir, PATH_SEPARATOR);
            if (last_slash == NULL) break;
            *last_slash = '\0';
        }
    }

    return "C:\\Saad"; // Fallback to the default install location
}

CompilerConfig get_standard_compiler_config() {
    CompilerConfig config = {0};

    config.compiler_path  = find_compiler_root();
    config.stdlib_path    = join_path(config.compiler_path, "std");
    config.working_directory = get_current_directory();
    config.file_extension = "sd";
    config.backend = BACKEND_X64;
    config.optimization_level = OPTIMIZATION_LEVEL_O0;
    config.run_program = true;

    return config;
}

void dump_tokens(Lexer *lexer, int start_token_idx) {
    printf("\nTokens: \n");
    for (int i = start_token_idx; i < lexer->tokens.count; i++) {
        Token token = ((Token *)lexer->tokens.items)[i];
        printf("%s ", token_type_to_str(token.type));
    }
    printf("\n\n");
}

void print_compiler_report(CompilerReport cr) {
    double dt_lex      = (cr.lex_time_end - cr.lex_time_start);
    double dt_parse    = (cr.parse_time_end - cr.parse_time_start);
    double dt_eval     = eval_times.seconds;   // The eval's run while typing, shown on their own
    double dt_typer    = (cr.typer_time_end - cr.typer_time_start) - dt_eval;
    double dt_ir       = (cr.ir_time_end - cr.ir_time_start);
    double dt_codegen  = (cr.codegen_time_end - cr.codegen_time_start);
    double dt_asm_link = (cr.asm_and_link_time_end - cr.asm_and_link_time_start);

    double dt_frontend = dt_lex + dt_parse + dt_typer + dt_eval;
    double dt_backend = dt_ir + dt_codegen + dt_asm_link;
    double dt_total = dt_frontend + dt_backend;

    printf("\nFront-end time:\n");
    printf("   Lexer:\t %.3lf s.\n", dt_lex);
    printf("   Parser:\t %.3lf s.\n", dt_parse);
    printf("   Typing:\t %.3lf s.\n", dt_typer);
    if (eval_times.runs > 0) {
        printf("   Eval:\t %.3lf s.\n", dt_eval);
    }
    printf("   Total:\t %.3lf s.\n", dt_frontend);

    printf("Backend-end time:\n");
    printf("   IR:\t\t %.3f s.\n", dt_ir);
    if (cr.config && cr.config->use_llvm) {
        printf("   LLVM -O%d:\t %.3f s.\n", llvm_opt_level(cr.config), dt_codegen + dt_asm_link);
    } else {
        printf("   x64 codegen:\t %.3f s.\n", dt_codegen);
        printf("   Asm + Link:\t %.3f s.\n", dt_asm_link);
    }
    printf("   Total:\t %.3lf s.\n", dt_backend);
    printf("Total time: %.3lf s.\n", dt_total);
    printf("Lines: %lld in %d files (%lld of the program, %lld of the standard library), %.0f lines/s.\n\n",
           cr.lines, cr.files, cr.lines - cr.stdlib_lines, cr.stdlib_lines, dt_total > 0 ? cr.lines / dt_total : 0.0);
}

int old_stdout = -1;
void reset_stdout(void) {
    dup2(old_stdout, 1);
} 

void cleanup() {
    reset_stdout();
}

bool resolve_import(CompilerConfig *config, Parser *parser, AstImport *import, AstFile *current_file) {

    // The imports of the prelude are resolved by the parser
    if (import->head.flags & AST_FLAG_COMPILER_GENERATED) return import->resolved_path != NULL;

    char *import_path = malloc(strlen(import->string) + 8);
    sprintf(import_path, "%s.%s", import->string, config->file_extension);

    if (strcmp(import_path, current_file->absolute_path) == 0) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)import, "Recursive import of '%s'", import->string);
        return false;
    }

    if (check_file_exists(import_path)) {
        import->resolved_path = import_path;
    } else {
        // Check in the stdlib folder
        change_directory(config->stdlib_path);
        if (check_file_exists(import_path)) {
            import->resolved_path = join_path(config->stdlib_path, import_path);
        }
        change_directory(config->working_directory);
    }

    // import "fmt"; of a namespace of the standard library is the same as use fmt;
    if (import->resolved_path == NULL) {
        Namespace *ns = find_namespace(parser, import->string);
        if (ns && ns->is_standard) {
            import->kind = IMPORT_USE;
            import->path = import->string;
            import->ns   = ns;
            return true;
        }
    }

    if (import->resolved_path == NULL) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)import, "Unable to resolve import '%s'", import->string);
        report_error_ast(parser, LABEL_NOTE, NULL, "Current working directory is: %s", config->working_directory);
        return false;
    }

    return true;
}

void write_text_file(const char *path, StringBuilder sb) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        printf("%s:%d: error: Failed to open file '%s'\n", __FILE__, __LINE__, path);
        exit(1);
    }
    fwrite(sb.buffer, 1, sb.cursor, f);
    fclose(f);
}

// An import that failed is reported, and taken out of the file, so the rest of the program is still checked and an editor
// still has an index. Its names are poisoned: using them fails without another error, e.g 'projec.Project' after
// 'import projec;'
static void drop_failed_import(Parser *parser, AstFile *file, int index) {
    AstImport *import = ((AstImport **)file->imports.items)[index];
    if (parser->poisoned_names.capacity == 0) parser->poisoned_names = da_init(16, sizeof(char *));
    if (import->alias) da_append(&parser->poisoned_names, import->alias);
    if (import->path) {
        char *path  = strdup(import->path);
        char *first = path;
        char *dot   = strchr(path, '.');
        char *last_dot = strrchr(path, '.');
        char *name  = last_dot ? strdup(last_dot + 1) : path;
        da_append(&parser->poisoned_names, name);
        if (dot) { *dot = '\0'; da_append(&parser->poisoned_names, first); }
    }
    import->failed = true;
    da_remove(&file->imports, index);
    file->has_syntax_errors = true;
}

//////////////////////////////////////////////////////////////////////////////////////////
// Parsing the files on several threads
//
// The files are parsed in waves. A wave is every file that is queued and not parsed yet: first the main file, then the
// files it imports, then the files those import, and so on. The files of a wave are parsed at the same time, each with
// a parser and a lexer of its own (a ParseJob), so the threads change nothing they share. Then the main thread takes
// the parsed files over one at a time, in the order they were queued (take_parsed_file): their diagnostics are
// reported, and their tokens, namespace and declarations join the main parser's. That is the order of parsing them one
// after the other, so the program and its errors are the same with any number of threads
//////////////////////////////////////////////////////////////////////////////////////////

int parse_thread_count = 0;   // saad build --threads N. 0 is as many as the computer has processors
static bool is_completing(void);   // 'saad complete', see complete.c

typedef struct ParseJob {
    char   *path;                    // The file to parse
    int     file_number;             // Its AstFile.number: its place in the order of the files
    Parser *main_parser;             // Only read while the jobs run
    Lexer   lexer;                   // The job's own lexer and parser
    Parser  parser;
    AstFile *file;                   // The parsed file, or NULL when it couldn't be parsed
    DeferredDiagnostics diagnostics; // Its errors, reported by the main thread
} ParseJob;

// A parser of its own for a file: the settings of the main parser, but nothing of what that has parsed
static Parser fork_parser(Parser *main, Lexer *lexer) {
    Parser parser = parser_init(lexer);
    parser.runtime_file_path          = main->runtime_file_path;
    parser.allocator_file_path        = main->allocator_file_path;
    parser.thread_blocks_file_path    = main->thread_blocks_file_path;
    parser.collections_path           = main->collections_path;
    parser.any_file_path              = main->any_file_path;
    parser.slices_file_path           = main->slices_file_path;
    parser.ast_file_path         = main->ast_file_path;
    parser.errors_file_path           = main->errors_file_path;
    parser.assert_file_path           = main->assert_file_path;
    parser.compiler_file_path         = main->compiler_file_path;
    parser.builtin_string_file_path   = main->builtin_string_file_path;
    parser.c_bindings_path            = main->c_bindings_path;
    parser.stdlib_path                = main->stdlib_path;
    parser.read_source                = main->read_source;
    return parser;
}

// Parses the file of one job. Runs on one of the threads
static void parse_job(int index, void *context) {
    ParseJob *job = &((ParseJob *)context)[index];
    job->lexer  = lexer_init();
    job->parser = fork_parser(job->main_parser, &job->lexer);
    job->parser.file_number = job->file_number;

    deferred_diagnostics = &job->diagnostics;
    job->file = parse_file(&job->parser, job->path);
    deferred_diagnostics = NULL;
}

// Makes the file of a job one of the main parser's. On the main thread, in the order of the files
static AstFile *take_parsed_file(Parser *main, ParseJob *job) {
    Parser *parsed = &job->parser;

    // Its errors, warnings and notes, in the order they were found
    for (int i = 0; i < job->diagnostics.count; i++) {
        DeferredDiagnostic d = job->diagnostics.items[i];
        report_diagnostic(d.file_path, d.file_text, d.label, d.start, d.end, d.message);
    }
    AstFile *file = job->file;
    if (file == NULL) return NULL;

    // A file sees its own declarations, those of its namespace, what it imports and the prelude: not the files that were
    // parsed before it
    file->scope->parent = NULL;

    // The main parser is at the end of the file, as if it had parsed it: what it reports next is about this file
    main->current_file  = file;
    main->current_scope = file->scope;

    // Its tokens go after those of the main lexer, where the instances of generics are parsed again from, so the token
    // indexes that the parse kept move by as much
    int offset = main->lexer->tokens.count;
    for (int i = 0; i < job->lexer.tokens.count; i++) _da_append(&main->lexer->tokens, &((Token *)job->lexer.tokens.items)[i]);
    for (int i = 0; i < parsed->token_index_fields.count; i++) *((int **)parsed->token_index_fields.items)[i] += offset;

    // Its namespace is the main parser's of that name
    if (file->ns) {
        Namespace *ns = add_namespace(main, file->ns->name);
        da_append(&ns->files, file);
        file->ns = ns;
    }

    // What the parse collected for the whole program
    for (int i = 0; i < parsed->thread_locals.count; i++)        _da_append(&main->thread_locals, &((AstIdentifier **)parsed->thread_locals.items)[i]);
    for (int i = 0; i < parsed->attributed_functions.count; i++) _da_append(&main->attributed_functions, &((AstIdentifier **)parsed->attributed_functions.items)[i]);
    for (int i = 0; i < parsed->operators.count; i++)            _da_append(&main->operators, &((AstFunctionDefn **)parsed->operators.items)[i]);
    for (int i = 0; i < parsed->implementing_extends.count; i++) _da_append(&main->implementing_extends, &((AstExtend **)parsed->implementing_extends.items)[i]);
    for (int i = 0; i < parsed->inserts.count; i++)              _da_append(&main->inserts, &((AstInsert **)parsed->inserts.items)[i]);
    for (int i = 0; i < parsed->poisoned_names.count; i++) {
        if (main->poisoned_names.capacity == 0) main->poisoned_names = da_init(16, sizeof(char *));
        _da_append(&main->poisoned_names, &((char **)parsed->poisoned_names.items)[i]);
    }
    for (int i = 0; i < parsed->declared_names_capacity; i++) {
        if (parsed->declared_names[i]) note_declared_name(main, parsed->declared_names[i]);
    }
    if (parsed->allocator_file)        main->allocator_file        = parsed->allocator_file;
    if (parsed->thread_blocks_file)    main->thread_blocks_file    = parsed->thread_blocks_file;
    if (parsed->any_file)              main->any_file              = parsed->any_file;
    if (parsed->ast_file)         main->ast_file         = parsed->ast_file;
    if (parsed->errors_file)           main->errors_file           = parsed->errors_file;
    if (parsed->assert_file)           main->assert_file           = parsed->assert_file;
    if (parsed->compiler_file)         main->compiler_file         = parsed->compiler_file;
    if (parsed->reported_error)        main->reported_error        = true;
    main->skipped_statements  += parsed->skipped_statements;
    main->lines_parsed        += parsed->lines_parsed;
    main->stdlib_lines_parsed += parsed->stdlib_lines_parsed;
    main->files_parsed        += parsed->files_parsed;
    return file;
}

// The jobs of the next wave: the queued files from the cursor on that aren't parsed yet, each once
static ParseJob *next_wave(Parser *parser, DynamicArray *paths_to_visit, int *cursor, DynamicArray *parsed_paths, int parsed_count, int *job_count) {
    ParseJob *jobs = calloc(paths_to_visit->count - *cursor + 1, sizeof(ParseJob));
    *job_count = 0;
    for (; *cursor < paths_to_visit->count; (*cursor)++) {
        char *path = ((char **)paths_to_visit->items)[*cursor];
        char *absolute = get_absolute_path(path);
        if (absolute == NULL) absolute = path;

        // Skip files that have already been parsed, or are in this wave already
        // @Speed: Optimize this O(N2) to a lookup
        bool is_visited = false;
        for (int i = 0; i < parsed_paths->count; i++) {
            if (strcmp(absolute, ((char **)parsed_paths->items)[i]) == 0) {
                is_visited = true;
                break;
            }
        }
        if (is_visited) continue;
        da_append(parsed_paths, absolute);

        jobs[*job_count] = (ParseJob) { .path = path, .file_number = parsed_count + *job_count, .main_parser = parser };
        (*job_count)++;
    }
    return jobs;
}

// Queues the files that a parsed file uses: the other files of its namespace, its imports and the namespaces of its
// qualified names. False when the program can't be compiled
static bool queue_files_it_uses(CompilerConfig *config, Parser *parser, AstFile *file, char *path, DynamicArray *paths_to_visit) {
    // A file of the project cannot join a namespace of the standard library
    if (file->ns && file->ns->is_standard) {
        char *absolute = get_absolute_path(path);
        char *stdlib   = get_absolute_path(config->stdlib_path);
        if (absolute && stdlib && strncmp(absolute, stdlib, strlen(stdlib)) != 0) {
            report_error_range(parser, (Pos){0, 1, 1}, (Pos){0, 1, 1}, "The namespace '%s' belongs to the standard library", file->ns->name);
            report_error_ast(parser, LABEL_HINT, NULL, "Give your namespace another name e.g mygame.%s", file->ns->name);
            return false;
        }
    }

    // The other files of the same namespace, which can be in the project
    if (file->ns && !file->ns->is_standard) scan_project_if_needed(config, parser);
    if (file->ns) visit_namespace(paths_to_visit, file->ns);

    // Visit the imported files next
    for (int i = 0; i < file->imports.count; i++) {
        AstImport *import = ((AstImport **)file->imports.items)[i];

        if (import->kind != IMPORT_FILE) {
            if (!find_namespace(parser, import->path)) scan_project_if_needed(config, parser);   // e.g import game.physics;
            if (!resolve_namespace_import(parser, import)) { drop_failed_import(parser, file, i); i--; continue; }
            visit_namespace(paths_to_visit, import->ns);
            continue;
        }

        // @Improve: These error messages when we get a proper module system
        if (!resolve_import(config, parser, import, file)) { drop_failed_import(parser, file, i); i--; continue; }
        if (import->kind != IMPORT_FILE) {
            visit_namespace(paths_to_visit, import->ns);
            continue;
        }

        da_append(paths_to_visit, import->resolved_path);
    }

    visit_referenced_roots(parser, file, paths_to_visit);
    return true;
}

// Parses the main file and every file it imports (directly or indirectly). The main file is parsed_files[0]
static bool parse_all_files(CompilerConfig *config, Parser *parser, const char *main_path, DynamicArray *parsed_files) {
    DynamicArray paths_to_visit = da_init(8, sizeof(char *));
    DynamicArray parsed_paths   = da_init(8, sizeof(char *)); // The absolute paths of the parsed files, as the same file can be reached by different paths
    da_append(&paths_to_visit, main_path);
    for (int i = 0; i < parser->namespaces.count; i++) ((Namespace **)parser->namespaces.items)[i]->queued = false;

    // 'saad index --all-std': every namespace of the standard library is part of the program
    if (program_index.all_std) {
        for (int i = 0; i < parser->namespaces.count; i++) {
            Namespace *ns = ((Namespace **)parser->namespaces.items)[i];
            if (ns->is_standard) visit_namespace(&paths_to_visit, ns);
        }
    }

    // 'saad index' and 'saad complete' parse on one thread: an editor asks about small changes, and they read overlays
    int threads = parse_thread_count > 0 ? parse_thread_count : processor_count();
    if (program_index.enabled || is_completing()) threads = 1;

    int cursor = 0;
    for (;;) {
    while (cursor < paths_to_visit.count) {
        // 1. The next wave: every queued file that isn't parsed yet
        int job_count = 0;
        ParseJob *jobs = next_wave(parser, &paths_to_visit, &cursor, &parsed_paths, parsed_files->count, &job_count);

        // 2. Parse them all at once, each on a thread with a parser of its own
        run_jobs_in_parallel(job_count, threads, parse_job, jobs);

        // 3. One after the other, in the order they were queued: take each file over, and queue the files it uses for
        //    the next wave
        for (int j = 0; j < job_count; j++) {
            AstFile *file = take_parsed_file(parser, &jobs[j]);
            if (file == NULL) return false;
            da_append(parsed_files, file);

            // The rest of the compiler works from the folder of the main file. Imports with a string are relative to
            // it and the output goes to its build folder
            if (parsed_files->count == 1) change_directory(config->working_directory);

            if (!queue_files_it_uses(config, parser, file, jobs[j].path, &paths_to_visit)) return false;
        }
        free(jobs);
    }

    // A qualified name whose first name is neither a namespace found so far nor declared anywhere, e.g game of
    // game.score() without an import, can be a namespace of the project. Then the project is scanned, and the qualified
    // names of all the files are looked at again. p of p.x is a local, so it doesn't need the scan
    if (unscanned_project_dir == NULL) break;
    bool unknown_root = false;
    for (int k = 0; k < parsed_files->count && !unknown_root; k++) {
        AstFile *parsed = ((AstFile **)parsed_files->items)[k];
        if (is_in_stdlib(config, parsed->absolute_path)) continue;   // The standard library doesn't use the project
        for (int i = 0; i < parsed->referenced_roots.count; i++) {
            char *root = ((char **)parsed->referenced_roots.items)[i];
            if (strcmp(root, "self") == 0 || is_namespace_root(parser, root) || is_declared_name(parser, root) || is_imported_name(parsed, root)) continue;
            unknown_root = true;
            break;
        }
    }
    if (!unknown_root) break;
    scan_project_if_needed(config, parser);
    for (int k = 0; k < parsed_files->count; k++) visit_referenced_roots(parser, ((AstFile **)parsed_files->items)[k], &paths_to_visit);
    }

    da_free(&paths_to_visit);
    return true;
}

static void visit_referenced_roots(Parser *parser, AstFile *file, DynamicArray *paths_to_visit) {
    for (int i = 0; i < file->referenced_roots.count; i++) {
        char  *root   = ((char **)file->referenced_roots.items)[i];
        size_t length = strlen(root);
        for (int j = 0; j < parser->namespaces.count; j++) {
            Namespace *ns = ((Namespace **)parser->namespaces.items)[j];
            if (strncmp(ns->name, root, length) == 0 && (ns->name[length] == '\0' || ns->name[length] == '.')) {
                visit_namespace(paths_to_visit, ns);
            }
        }
    }
}

// Points every import at the parsed file it refers to
static bool link_imports(Parser *parser, DynamicArray parsed_files) {
    // The absolute path of each parsed file, made once: realpath is slow
    char **absolutes = calloc(parsed_files.count + 1, sizeof(char *));
    for (int k = 0; k < parsed_files.count; k++) {
        absolutes[k] = get_absolute_path(((AstFile **)parsed_files.items)[k]->absolute_path);
    }

    for (int i = 0; i < parsed_files.count; i++) {
        AstFile *file = ((AstFile **)parsed_files.items)[i];

        for (int j = 0; j < file->imports.count; j++) {
            AstImport *import = ((AstImport **)file->imports.items)[j];
            if (import->kind != IMPORT_FILE) continue;

            char *a = get_absolute_path(import->resolved_path);
            for (int k = 0; k < parsed_files.count; k++) {
                AstFile *other_file = ((AstFile **)parsed_files.items)[k];
                char *b = absolutes[k];
                bool same = (a && b) ? strcmp(a, b) == 0 : strcmp(import->resolved_path, other_file->absolute_path) == 0;
                if (same) {
                    import->imported_file = other_file;
                    break;
                }
            }
            free(a);

            if (import->imported_file == NULL) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)import, "Compiler Error: Failed to link the following import");
                return false;
            }
        }
    }
    return true;
}

// Copies a library the program imports next to it, from the path of its extern, e.g std/vendor/raylib/lib/raylib.dll.
// One of the system, e.g extern "sys:kernel32.dll", has no path
static char *program_folder(CompilerConfig *config);

static void copy_library(CompilerConfig *config, const char *library, const char *path) {
    FILE *from = fopen(path, "rb");
    if (from) {
        char *folder = program_folder(config);
        char target[1024];
        snprintf(target, sizeof(target), "%s/%s", folder, library);
        free(folder);
        struct stat source_info, target_info;
        bool up_to_date = stat(path, &source_info) == 0 && stat(target, &target_info) == 0 && target_info.st_size == source_info.st_size && target_info.st_mtime >= source_info.st_mtime;
        if (!up_to_date) {
            FILE *to = fopen(target, "wb");
            if (to) {
                char buffer[65536];
                size_t n;
                while ((n = fread(buffer, 1, sizeof(buffer), from)) > 0) fwrite(buffer, 1, n, to);
                fclose(to);
            }
        }
        fclose(from);
    }
}

// Where the program is written: --out, or ./build/out.exe (./build/out.o with --elf)
static const char *program_path(CompilerConfig *config) {
    if (config->output_path) return config->output_path;
    return config->emit_elf ? "./build/out.o" : "./build/out.exe";
}

// The folder of the program, for the libraries that are copied next to it
static char *program_folder(CompilerConfig *config) {
    char *folder = strdup(program_path(config));
    char *slash = strrchr(folder, '/');
    char *backslash = strrchr(folder, '\\');
    if (backslash && (!slash || backslash > slash)) slash = backslash;
    if (slash) *slash = '\0';
    else       strcpy(folder, ".");
    return folder;
}

// Writes the program of the object: ./build/out.exe, which imports the libraries of the externs (copied next to it),
// or ./build/out.o with --elf. Or where --out says
static bool write_program(CompilerConfig *config, IrModule *module, AsmObject *obj) {
    // The libraries of the externs, e.g kernel32.dll. The others are in the C runtime
    for (int i = 0; i < module->globals.count; i++) {
        IrGlobal *global = module->globals.items[i];
        if (global->kind != IR_GLOBAL_EXTERN || !global->library) continue;
        obj->symbols[asm_symbol(obj, global->name)].library = global->library;
    }

    if (config->emit_elf) {
        if (!elf_write(obj, program_path(config), "ms_")) {
            printf("error: Couldn't write %s\n", program_path(config));
            return false;
        }
        return true;
    }

    char error[256];
    if (!pe_write(obj, program_path(config), error, sizeof(error))) {
        printf("error: %s\n", error);
        return false;
    }
    for (int i = 0; i < module->globals.count; i++) {
        IrGlobal *global = module->globals.items[i];
        if (global->kind != IR_GLOBAL_EXTERN || !global->library_path) continue;
        bool copied = false;
        for (int j = 0; j < i; j++) {
            IrGlobal *other = module->globals.items[j];
            if (other->kind == IR_GLOBAL_EXTERN && other->library_path && strcmp(other->library_path, global->library_path) == 0) copied = true;
        }
        if (!copied) copy_library(config, global->library, global->library_path);
    }
    return true;
}

// Makes ./build/out.exe from the machine code that x64_emit.c made with the compiler's assembler (x64_asm.c), and
// writes the program (object_writer.c), so nothing has to be installed. With --debug, it has debug information
// (dwarf.c). With --elf, it writes ./build/out.o for running it on Linux (tools/linux)
static bool link_program(CompilerConfig *config, IrModule *module, X64Output *x64) {
    if (!x64->ok) {
        printf("Compiler Error: The assembler couldn't make the code: %s\n", x64->obj.error);
        return false;
    }
    if (config->debug) dwarf_write(&x64->obj, module, x64->debug_functions, x64->debug_function_count, !config->emit_elf);
    return write_program(config, module, &x64->obj);
}

// Makes the program with LLVM (llvm_emit.c), optimized with -O2 or the -O that is given. For Windows, LLVM makes a COFF
// object in memory, which coff_read() reads and pe_write() makes ./build/out.exe of, so no linker is needed. With --elf,
// LLVM writes ./build/out.o for the Linux harness
static bool compile_with_llvm(CompilerConfig *config, IrModule *module) {
    int level = llvm_opt_level(config);
    if (config->emit_elf) return llvm_compile_module(module, true, level, config->debug, program_path(config), NULL, NULL);

    uint8_t *bytes = NULL;
    size_t size = 0;
    if (!llvm_compile_module(module, false, level, config->debug, NULL, &bytes, &size)) return false;
    AsmObject obj;
    bool ok = coff_read(bytes, size, &obj);
    free(bytes);
    if (!ok) {
        printf("Compiler Error: Couldn't read the object file of LLVM: %s\n", obj.error);
        return false;
    }
    return write_program(config, module, &obj);
}

#ifdef _WIN32
// An argument for cmd.exe, in quotes, e.g "host=localhost dbname=shop". A " in it is written \"
static void append_quoted_argument(StringBuilder *sb, const char *arg) {
    sb_append(sb, " \"");
    for (const char *c = arg; *c; c++) {
        if (*c == '"') sb_append(sb, "\\\"");
        else           sb_append(sb, "%c", *c);
    }
    sb_append(sb, "\"");
}

#endif

#ifdef _WIN32
// What a Windows exit code of a crash means, e.g 0xC0000005, or NULL for one of the program's own, e.g 1
static const char *exit_code_reason(unsigned int code) {
    switch (code) {
        case 0xC0000005: return "access violation, a read or a write of memory that isn't the program's";
        case 0xC00000FD: return "stack overflow, e.g a recursion that doesn't end, or a big array on the stack of a thread";
        case 0xC0000409: return "the program stopped itself (a fail-fast or a check of a C runtime)";
        case 0xC0000374: return "the heap is corrupt, e.g memory freed twice";
        case 0xC0000135: return "a DLL that the program needs wasn't found";
        case 0xC0000139: return "a function wasn't found in a DLL";
        case 0xC000001D: return "an instruction the processor doesn't have";
        case 0xC0000094: return "an integer division by zero";
        case 0xC0000096: return "a privileged instruction";
        case 0xC000013A: return "stopped with Ctrl+C";
        case 0x80000003: return "a breakpoint";
    }
    if ((code & 0xF0000000) == 0xC0000000) return "an exception of Windows";
    return NULL;
}
#endif

// Runs ./build/out.exe in the folder saad was started in, with the arguments after '--'. True if it exited with code 0
static bool run_executable(CompilerConfig *config, bool output_to_console) {
#ifdef _WIN32
    StringBuilder sb = sb_init(256);
    // cmd.exe takes away the first and the last quote of a command that starts with one, so the whole command is in quotes too
    if (config->output_path) sb_append(&sb, "\"\"%s\"", config->output_path);
    else                     sb_append(&sb, "\"\"%s\\build\\out.exe\"", config->working_directory);
    for (int i = 0; i < config->program_argc; i++) append_quoted_argument(&sb, config->program_argv[i]);
    if (!output_to_console) sb_append(&sb, " >nul");
    sb_append(&sb, "\"");

    if (config->caller_directory) change_directory(config->caller_directory);
    int exit_code = system(sb.buffer);
    change_directory(config->working_directory);
    if (exit_code != 0) {
        // The program was made, so it isn't an error of the compiler: say how the program ended, e.g a crash that
        // printed nothing, which Windows tells by its exit code
        config->program_failed = true;
        fflush(stdout);
        const char *reason = exit_code_reason((unsigned int) exit_code);
        if (reason) printf("\nThe program crashed: %s (exit code 0x%08X)\n\n", reason, (unsigned int) exit_code);
        else        printf("\nThe program ended with exit code %d\n\n", exit_code);
    }
    return exit_code == 0;
#else
    (void) config;
    (void) output_to_console;
    printf("error: Running programs is only supported on Windows. Use 'build' instead\n");
    return false;
#endif
}

//
// Diagnostics as JSON, for 'saad check --json'. The shape follows the Diagnostic of the Language Server Protocol:
//
//   {"version": 1, "success": false, "diagnostics": [
//       {"file": "/abs/main.sd", "severity": 1, "message": "...", "range": {"start": {"line": 3, "character": 4}, "end": {...}},
//        "related": [{"file": "...", "range": {...}, "message": "..."}]}]}
//
// Lines and characters count from 0, and a character is a byte of the UTF-8 text. Severity is 1 for errors and 2 for
// warnings. A note or a hint with a position is related information of the diagnostic before it, one without a position is
// added to its message
//

static void json_write_string(StringBuilder *sb, const char *text) {
    sb_copy(sb, "\"", 1);
    for (const char *c = text; c && *c; c++) {
        // A run of characters that are written as they are, at once
        const char *plain = c;
        while (*plain && *plain != '"' && *plain != '\\' && (unsigned char)*plain >= 32) plain++;
        if (plain > c) {
            sb_copy(sb, (char *)c, (int)(plain - c));
            c = plain - 1;
            continue;
        }
        // Colors of the terminal e.g \x1b[1m
        if (*c == '\x1b' && c[1] == '[') {
            while (*c && *c != 'm') c++;
            if (!*c) break;
            continue;
        }
        switch (*c) {
        case '"':  sb_append(sb, "\\\""); break;
        case '\\': sb_append(sb, "\\\\"); break;
        case '\n': sb_append(sb, "\\n"); break;
        case '\r': sb_append(sb, "\\r"); break;
        case '\t': sb_append(sb, "\\t"); break;
        default:
            if ((unsigned char)*c < 32) sb_append(sb, "\\u%04x", (unsigned char)*c);
            else                        sb_copy(sb, (char *)c, 1);
        }
    }
    sb_copy(sb, "\"", 1);
}

static void json_write_position(StringBuilder *sb, Pos pos) {
    int line = pos.line > 0 ? pos.line - 1 : 0;
    int col  = pos.col  > 0 ? pos.col  - 1 : 0;
    sb_append(sb, "{\"line\": %d, \"character\": %d}", line, col);
}

static void json_write_location(StringBuilder *sb, Diagnostic *d) {
    char *absolute = d->file_path ? get_absolute_path(d->file_path) : NULL;
    sb_append(sb, "\"file\": ");
    json_write_string(sb, absolute ? absolute : (d->file_path ? d->file_path : ""));
    sb_append(sb, ", \"range\": {\"start\": ");
    json_write_position(sb, d->start);
    sb_append(sb, ", \"end\": ");
    json_write_position(sb, d->start.line == -1 ? d->start : d->end);
    sb_append(sb, "}");
}

static bool is_main_diagnostic(Diagnostic *d) {
    return d->label == LABEL_ERROR || d->label == LABEL_WARNING;
}

static int severity_of(Diagnostic *d) {
    if (d->label == LABEL_ERROR)   return 1;
    if (d->label == LABEL_WARNING) return 2;
    if (d->label == LABEL_NOTE)    return 3;
    return 4;
}

// The diagnostics as a JSON array
// The errors that were reported, so far
static int error_count(void) {
    int count = 0;
    for (int i = 0; i < diagnostics.count; i++) {
        if (diagnostics.items[i].label == LABEL_ERROR) count++;
    }
    return count;
}

void write_diagnostics_array(StringBuilder *out) {
    StringBuilder sb = sb_init(1024);
    sb_append(&sb, "[");

    for (int i = 0; i < diagnostics.count;) {
        Diagnostic *d = &diagnostics.items[i];

        // The notes and hints after it
        int next = i + 1;
        while (next < diagnostics.count && !is_main_diagnostic(&diagnostics.items[next])) next++;
        if (!is_main_diagnostic(d)) next = i + 1; // A note on its own

        if (i > 0) sb_append(&sb, ",");
        sb_append(&sb, "\n  {");
        json_write_location(&sb, d);
        sb_append(&sb, ", \"severity\": %d, \"message\": ", severity_of(d));

        StringBuilder message = sb_init(128);
        sb_append(&message, "%s", d->message);
        for (int j = i + 1; j < next; j++) {
            Diagnostic *extra = &diagnostics.items[j];
            if (extra->start.line == -1) sb_append(&message, "\n%s: %s", extra->label == LABEL_HINT ? "hint" : "note", extra->message);
        }
        json_write_string(&sb, message.buffer);

        sb_append(&sb, ", \"related\": [");
        bool first = true;
        for (int j = i + 1; j < next; j++) {
            Diagnostic *extra = &diagnostics.items[j];
            if (extra->start.line == -1) continue;
            if (!first) sb_append(&sb, ", ");
            first = false;
            sb_append(&sb, "{");
            json_write_location(&sb, extra);
            sb_append(&sb, ", \"message\": ");
            json_write_string(&sb, extra->message);
            sb_append(&sb, "}");
        }
        sb_append(&sb, "]}");
        i = next;
    }

    sb_append(&sb, "\n]");
    sb_append(out, "%s", sb.buffer);
}

void write_diagnostics_json(FILE *out, bool success) {
    StringBuilder sb = sb_init(1024);
    sb_append(&sb, "{\"version\": 1, \"success\": %s, \"diagnostics\": ", success ? "true" : "false");
    write_diagnostics_array(&sb);
    sb_append(&sb, "}\n");
    fwrite(sb.buffer, 1, sb.cursor, out);
    fflush(out);
}

#include "index.c"
#include "complete.c"
static bool is_completing(void) { return program_completion.enabled; }
#include "format.c"

bool compile_program(CompilerConfig *config, const char *main_path, bool output_to_console) {
    CompilerReport report = {
        .config = config
    };

    old_stdout = dup(1);
    if (!output_to_console) {
        if (freopen(NULL_DEVICE, "w", stdout) == NULL) { /* The output then goes to the console, which is fine */ }
    }
    
    Lexer lexer           = lexer_init();
    Parser parser         = parser_init(&lexer);
    char *prelude_path              = join_path(config->stdlib_path, "prelude");
    char *c_bindings_path           = join_path(config->stdlib_path, "c");
    parser.runtime_file_path        = join_path(prelude_path, "runtime.sd");
    parser.builtin_string_file_path = join_path(prelude_path, "string.sd");
    parser.collections_path         = get_absolute_path(join_path(prelude_path, "collections"));
    parser.slices_file_path         = join_path(prelude_path, "slices.sd");
    parser.any_file_path            = join_path(prelude_path, "any.sd");
    parser.ast_file_path       = join_path(prelude_path, "ast.sd");
    parser.errors_file_path         = join_path(prelude_path, "errors.sd");
    parser.assert_file_path         = join_path(prelude_path, "assert.sd");
    parser.compiler_file_path       = join_path(prelude_path, "compiler.sd");
    parser.allocator_file_path      = join_path(prelude_path, "allocator.sd");
    parser.thread_blocks_file_path  = join_path(prelude_path, "thread_blocks.sd");
    parser.c_bindings_path          = get_absolute_path(c_bindings_path);
    parser.stdlib_path              = get_absolute_path(config->stdlib_path);
    parser.read_source              = read_source;
    ConstEvaluator ce     = const_evaluator_init(&parser);
    Typer typer           = typer_init(&parser, &ce);

    // ----------- Parse -----------
    report.parse_time_start = wall_clock();
    DynamicArray parsed_files = da_init(8, sizeof(AstFile *));
    scan_namespaces(config, &parser, config->stdlib_path, true, 0);
    // The folder of the main file is the project, unless the main file is in the standard library, e.g when an editor
    // asks about a file of it. That folder was scanned above
    unscanned_project_dir = NULL;
    if (!is_in_stdlib(config, main_path)) {
        char *project = config->project_path ? config->project_path : get_absolute_path(directory_of(main_path));   // The compiler changes its folder while parsing
        bool lazy = !config->check_only && !program_index.enabled;
        if (lazy) unscanned_project_dir = project;
        else      scan_namespaces(config, &parser, project, false, 0);
    }
    if (!parse_all_files(config, &parser, main_path, &parsed_files) || !link_imports(&parser, parsed_files)) {
        cleanup();
        return false;
    }
    AstFile *main_file = ((AstFile **)parsed_files.items)[0];
    parser.collections_ns = find_namespace(&parser, "collections");
    report.parse_time_end = wall_clock();

    // ----------- Typecheck -----------
    report.typer_time_start = wall_clock();
    if (program_index.enabled || program_completion.enabled) {
        program_index.narrowings = true;
        // An editor doesn't run the insertcode's, which would be slow: their code is that of the last build
        FILE *last = fopen("build/generated.sd", "rb");
        parser.last_generated_text = "";
        if (last) {
            fseek(last, 0, SEEK_END);
            long length = ftell(last);
            fseek(last, 0, SEEK_SET);
            char *text = malloc(length + 1);
            text[fread(text, 1, length, last)] = '\0';
            fclose(last);
            parser.last_generated_text = text;
        }
    } else {
        remove("build/generated.sd");   // The insertcode's of this build write it again
    }
    bool prepared = prepare_program(&typer, parsed_files);
    if (!run_inserts_early(&typer)) prepared = false;   // Before the rest, so their code is in generated.sd by file and line
    bool typed = check_file(&typer, main_file) && prepared;
    if (program_index.all_std) {
        for (int i = 0; i < parser.namespaces.count; i++) {
            Namespace *ns = ((Namespace **)parser.namespaces.items)[i];
            if (ns->is_standard) check_namespace_files(&typer, ns);
        }
    }
    typed = typed && error_count() == 0; // Statements with errors were skipped, so the others were still checked
    index_unused_generics(&typer, parsed_files); // For 'saad index': the names in the generics that nothing instantiates
    index_declarations(parsed_files); // For 'saad index', also when there are errors, so an editor can still find what was checked
    if (program_completion.enabled) complete_program(&typer, parsed_files); // For 'saad complete', also when there are errors
    if (!typed) {
        cleanup();
        return false;
    }
    report.typer_time_end = wall_clock();

    if (config->check_only) {
        reset_stdout();
        return true;
    }

    make_directory("build");

    // ----------- IR -----------
    report.ir_time_start = wall_clock();
    IrModule *module = lower_program(&parser, main_file);
    if (module == NULL) {
        cleanup();
        return false;
    }

    ir_pass_big_arguments(module);   // Big arguments that are only read are not copied

    // The IR as text is only for reading, so it is written when asked or when it is wrong
    bool ir_valid = ir_verify_module(module);
    if (!config->dump) {
        // Not the dumps of an earlier build, which would be mistaken for this one
        remove("./build/out.ir");
        remove("./build/out.regalloc.txt");
    }
    if (config->dump || !ir_valid) {
        StringBuilder ir_text = sb_init(1 << 14);
        ir_dump_module(module, &ir_text);
        write_text_file("./build/out.ir", ir_text);
    }
    if (!ir_valid) {
        printf("Compiler Error: The generated IR is invalid. See ./build/out.ir\n");
        cleanup();
        return false;
    }
    report.ir_time_end = wall_clock();

    // ----------- LLVM -----------
    if (config->use_llvm) {
        report.codegen_time_start = wall_clock();
        if (!compile_with_llvm(config, module)) {
            cleanup();
            return false;
        }
        report.codegen_time_end = wall_clock();
        report.asm_and_link_time_start = report.asm_and_link_time_end = wall_clock();
        report.lines = parser.lines_parsed; report.stdlib_lines = parser.stdlib_lines_parsed; report.files = parser.files_parsed;
        if (output_to_console) print_compiler_report(report);
        if (config->run_program && !run_executable(config, output_to_console)) {
            cleanup();
            return false;
        }
        reset_stdout();
        return true;
    }

    // ----------- x64 -----------
    report.codegen_time_start = wall_clock();
    X64Output x64 = x64_emit_module(module, config->debug, config->dump);
    if (config->dump) {
        write_text_file("./build/out.regalloc.txt", x64.regalloc_dump);
        write_text_file("./build/out.asm", x64.listing);
    }
    report.codegen_time_end = wall_clock();

    // ----------- Assemble + link -----------
    report.asm_and_link_time_start = wall_clock();
    if (!link_program(config, module, &x64)) {
        cleanup();
        return false;
    }
    report.asm_and_link_time_end = wall_clock();

    if (output_to_console) {
        report.lines = parser.lines_parsed; report.stdlib_lines = parser.stdlib_lines_parsed; report.files = parser.files_parsed;
        print_compiler_report(report);
    }

    if (config->run_program && !run_executable(config, output_to_console)) {
        cleanup();
        return false;
    }

    reset_stdout();
    return true;
}
