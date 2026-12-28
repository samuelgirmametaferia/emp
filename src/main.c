// The `emp` command: compiles, runs and tests programs on this machine.
#include "emp.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

void host_report(const char *s, size_t n) { fwrite(s, 1, n, stderr); }
void host_abandon(void) { exit(1); }

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    Buf b = {0};
    char part[4096];
    size_t n;
    while ((n = fread(part, 1, sizeof part, f))) put_bytes(&b, part, n);
    fclose(f);
    put_bytes(&b, "", 1);
    return b.at;
}
bool read_module(const char *from, const char *name, File *out) {
    const char *slash = strrchr(from, '/');
    int dir = slash ? (int)(slash - from) + 1 : 0;
    size_t n = strlen(name);
    bool ext = n > 3 && !strcmp(name + n - 3, ".em");
    out->name = fmt("%.*s%s%s", dir, from, name, ext ? "" : ".em");
    return (out->text = slurp(out->name));
}
static int run(char **argv) {
    fflush(0);
    pid_t p = fork();
    if (!p) { execvp(argv[0], argv); fprintf(stderr, "cannot start %s\n", argv[0]); _exit(127); }
    int status = 0;
    waitpid(p, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
static void save(const char *path, const char *s, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(s, 1, n, f) != n || fclose(f)) { fprintf(stderr, "cannot write %s\n", path); exit(1); }
}
extern const char rt_source[];

static const char *help =
    "emp - compiler for the EMP language\n\n"
    "  emp run FILE [args]     compile and run\n"
    "  emp build FILE [-o OUT] compile to a program\n"
    "  emp check FILE          report errors only\n"
    "  emp test FILE           run the @test functions\n\n"
    "  -O0 ... -O3             optimisation level (default -O2)\n"
    "  --sanitize              check every memory access while the program runs\n"
    "  --chaos-report          after the run, show how each chaos function did\n"
    "  --emit-llvm             print LLVM assembly\n"
    "  --emit-wasm OUT         write a WebAssembly module\n";

int main(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : "", *file = 0, *out = 0, *level = "-O2", *wasm = 0;
    bool sanitize = false, llvm = false, ledger = false;
    int rest = argc;
    bool runs = !strcmp(cmd, "run"), tests = !strcmp(cmd, "test"), builds = !strcmp(cmd, "build"), checks = !strcmp(cmd, "check");
    if (!runs && !tests && !builds && !checks) { fputs(help, stdout); return *cmd && strcmp(cmd, "help") && strcmp(cmd, "--help"); }
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "--emit-wasm") && i + 1 < argc) wasm = argv[++i];
        else if (!strncmp(argv[i], "-O", 2)) level = argv[i];
        else if (!strcmp(argv[i], "--sanitize")) sanitize = true;
        else if (!strcmp(argv[i], "--emit-llvm")) llvm = true;
        else if (!strcmp(argv[i], "--lifetimes")) ledger = true;
        else if (!strcmp(argv[i], "--chaos-report")) setenv("EMP_CHAOS_REPORT", "1", 1);
        else if (argv[i][0] == '-') { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
        else { file = argv[i]; rest = i + 1; if (runs) break; }
    }
    if (!file) { fputs("name a file to compile\n", stderr); return 2; }
    File *f = mem(sizeof *f);
    f->name = file;
    f->text = slurp(file);
    if (!f->text) { fprintf(stderr, "cannot read %s\n", file); return 2; }
    chaos = !sanitize && !wasm;
    compile(f, tests);
    if (sanitize) llvm_attr = "sanitize_address ";
    Buf code = {0};
    if (wasm) { emit_wasm(&code); save(wasm, code.at, code.n); return 0; }
    if (ledger) { fwrite(lifetimes.at, 1, lifetimes.n, stdout); return 0; }
    if (checks) { puts("ok"); return 0; }
    emit_llvm(&code);
    if (llvm) { fwrite(code.at, 1, code.n, stdout); return 0; }

    const char *base = getenv("TMPDIR");
    char *dir = fmt("%s/emp-XXXXXX", base ? base : "/tmp");
    if (!mkdtemp(dir)) { perror("temporary folder"); return 1; }
    char *ll = fmt("%s/program.ll", dir), *rt = fmt("%s/rt.c", dir), *exe = fmt("%s/program", dir);
    save(ll, code.at, code.n);
    save(rt, rt_source, strlen(rt_source));
    if (builds) {
        if (!out) { const char *s = strrchr(file, '/'); s = s ? s + 1 : file; const char *dot = strrchr(s, '.'); out = fmt("%.*s", dot ? (int)(dot - s) : (int)strlen(s), s); }
        exe = fmt("%s", out);
    }
    char *cc[] = {"clang", (char *)level, "-w", "-o", exe, ll, rt, "-lm", sanitize ? "-fsanitize=address,undefined" : 0, "-DEMP_COUNT", 0};
    int status = run(cc);
    unlink(ll);
    unlink(rt);
    if (!status && !builds) {
        char **args = mem(sizeof *args * (size_t)(argc - rest + 2));
        args[0] = exe;
        for (int i = rest; i < argc; ++i) args[i - rest + 1] = argv[i];
        status = run(args);
        unlink(exe);
    } else if (status) fprintf(stderr, "clang could not finish the build\n");
    rmdir(dir);
    return status;
}
