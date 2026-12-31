// clrhost: starts CoreCLR without hostfxr and hostpolicy (no JSON, no dependency manifest, no file probes).
//
//   clrhost [-a APPDIR] [-t TPADIR]... [-T LISTFILE] [-P PROPSFILE] [-p KEY=VALUE]... [-s STACKBYTES] [-c CORECLR] APP.dll [ARG...]
//
//   -a  application base: where libcoreclr.so and the native libraries are (default: the folder of APP.dll)
//   -t  a folder whose *.dll files go on the trusted platform assemblies list (default: APPDIR)
//   -T  a text file with one assembly path per line, instead of listing folders (relative paths start at APPDIR)
//   -P  the game's runtimeconfig.json, for its configProperties, or a text file with one KEY=VALUE per line
//   -s  run the runtime on its own pthread with this stack size (then glibc needs no /proc/self/maps for the main thread)
//
// build: aarch64-linux-gnu-gcc -O2 -Wall -o clrhost clrhost.c      (glibc 2.34 or newer: no -ldl, no -lpthread)
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef int (*initialize_fn)(const char *exe, const char *domain, int n, const char **keys, const char **values, void **host, unsigned *id);
typedef int (*execute_fn)(void *host, unsigned id, int argc, const char **argv, const char *assembly, unsigned *exit_code);
typedef int (*shutdown2_fn)(void *host, unsigned id, int *latched_exit_code);

enum { MAX_PROPS = 256 };
static const char *keys[MAX_PROPS], *values[MAX_PROPS];
static int nprops, verbose;
static char appdir[PATH_MAX], app[PATH_MAX];
static const char *coreclr_name;
static int app_argc;
static const char **app_argv;
static int exit_code = 125;

static void die(const char *what, const char *arg)
{
    fprintf(stderr, "clrhost: %s: %s\n", what, arg ? arg : "");
    exit(124);
}

static void prop(const char *key, const char *value)
{
    for (int i = 0; i < nprops; i++)
        if (!strcmp(keys[i], key)) { values[i] = value; return; }
    if (nprops == MAX_PROPS) die("too many properties", key);
    keys[nprops] = key;
    values[nprops++] = value;
}

static void prop_line(char *line)
{
    char *eq = strchr(line, '=');
    if (!eq) die("a property has no '='", line);
    *eq = 0;
    prop(line, eq + 1);
}

// The list: assemblies by path, separated by ':'. The runtime parses it once and takes the simple name from the file name.
static char *tpa;
static size_t tpa_len, tpa_cap;
static int tpa_count;

static void tpa_add(const char *dir, const char *name)
{
    size_t need = strlen(dir) + strlen(name) + 3;
    if (tpa_len + need > tpa_cap) {
        tpa_cap = (tpa_cap + need) * 2 + 65536;
        if (!(tpa = realloc(tpa, tpa_cap))) die("out of memory", 0);
    }
    if (name[0] == '/') dir = "";
    tpa_len += sprintf(tpa + tpa_len, "%s%s%s%s", tpa_len ? ":" : "", dir, *dir && dir[strlen(dir) - 1] != '/' ? "/" : "", name);
    tpa_count++;
}

static void tpa_dir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) die("cannot list", dir);
    for (struct dirent *e; (e = readdir(d));) {
        size_t n = strlen(e->d_name);
        if (n > 4 && !strcasecmp(e->d_name + n - 4, ".dll")) tpa_add(dir, e->d_name);
    }
    closedir(d);
}

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "re");
    if (!f) die("cannot open", path);
    char *text = NULL;
    size_t len = 0, cap = 0;
    do {
        if (len + 65536 > cap && !(text = realloc(text, cap = cap * 2 + 65537))) die("out of memory", path);
        len += fread(text + len, 1, 65536, f);
    } while (!feof(f) && !ferror(f));
    fclose(f);
    text[len] = 0;
    return text;
}

static char *json_string(char **p)   // *p is at the opening quote, and ends behind the closing one
{
    char *s = *p + 1, *r = strdup(s), *w = r;
    for (; *s && *s != '"'; s++) {
        unsigned c = *s;
        if (c == '\\' && *++s == 'u') { sscanf(s + 1, "%4x", &c); s += 4; }
        else c = *s;
        *w++ = c;
    }
    *w = 0;
    *p = s + (*s == '"');
    return r;
}

// What asks for crash dumps is left out: no second process can write them here.
static void props_json(char *s)
{
    if (!(s = strstr(s, "\"configProperties\"")) || !(s = strchr(s, '{'))) return;
    while (*(s += strspn(s, "{, \t\r\n")) == '"') {
        char *key = json_string(&s), *value;
        s += strspn(s, ": \t\r\n");
        if (*s == '"') value = json_string(&s);
        else { size_t n = strcspn(s, ",} \t\r\n"); value = strndup(s, n); s += n; }
        if (strncmp(key, "System.Runtime.Dbg", 18) && strcmp(key, "System.Runtime.EnableCrashReport")) prop(key, value);
    }
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void *run(void *unused)
{
    (void)unused;
    char path[PATH_MAX + 32], self[PATH_MAX + 32];
    ssize_t n = readlink("/proc/self/exe", self, PATH_MAX);   // only a label for the runtime; any absolute path will do
    if (n > 0) self[n] = 0; else snprintf(self, sizeof self, "%s/clrhost", appdir);
    if (coreclr_name) snprintf(path, sizeof path, "%s", coreclr_name);
    else snprintf(path, sizeof path, "%s/libcoreclr.so", appdir);

    double t0 = now_ms();
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) die("dlopen", dlerror());
    initialize_fn initialize = (initialize_fn)dlsym(lib, "coreclr_initialize");
    execute_fn execute = (execute_fn)dlsym(lib, "coreclr_execute_assembly");
    shutdown2_fn shutdown2 = (shutdown2_fn)dlsym(lib, "coreclr_shutdown_2");
    if (!initialize || !execute || !shutdown2) die("missing export", dlerror());

    double t1 = now_ms();
    void *host;
    unsigned domain;
    int hr = initialize(self, "clrhost", nprops, keys, values, &host, &domain);
    if (hr < 0) { fprintf(stderr, "clrhost: coreclr_initialize: 0x%08x\n", hr); exit(123); }

    double t2 = now_ms();
    unsigned code = 0;
    hr = execute(host, domain, app_argc, app_argv, app, &code);
    double t3 = now_ms();
    if (hr < 0) { fprintf(stderr, "clrhost: coreclr_execute_assembly: 0x%08x\n", hr); code = 122; }
    int latched = 0;
    hr = shutdown2(host, domain, &latched);
    if (hr < 0) fprintf(stderr, "clrhost: coreclr_shutdown_2: 0x%08x\n", hr);
    exit_code = latched ? latched : (int)code;
    if (verbose)
        fprintf(stderr, "clrhost: dlopen %.1f ms, initialize %.1f ms, run %.1f ms, shutdown %.1f ms, exit code %d\n",
                t1 - t0, t2 - t1, t3 - t2, now_ms() - t3, exit_code);
    return NULL;
}

int main(int argc, char **argv)
{
    const char *tpadirs[16], *listfile = NULL, *basedir = NULL;
    int ntpa = 0, opt;
    size_t stack = 0;
    while ((opt = getopt(argc, argv, "+a:t:T:P:p:s:c:v")) != -1) {
        switch (opt) {
        case 'a': basedir = optarg; break;
        case 't': if (ntpa < 16) tpadirs[ntpa++] = optarg; break;
        case 'T': listfile = optarg; break;
        case 'P':
            if (strstr(optarg, ".json")) props_json(read_file(optarg));
            else for (char *s = NULL, *l = strtok_r(read_file(optarg), "\n", &s); l; l = strtok_r(NULL, "\n", &s)) if (*l && *l != '#') prop_line(l); break;
        case 'p': prop_line(strdup(optarg)); break;
        case 's': stack = strtoul(optarg, NULL, 0); break;
        case 'c': coreclr_name = optarg; break;
        case 'v': verbose = 1; break;
        default: die("usage: clrhost [-a APPDIR] [-t TPADIR] [-T LIST] [-P PROPS] [-p KEY=VALUE] [-s STACK] [-c CORECLR] [-v] APP.dll [ARG...]", "");
        }
    }
    if (optind == argc) die("no assembly given", "");
    if (!realpath(argv[optind], app)) die(strerror(errno), argv[optind]);
    if (basedir) { if (!realpath(basedir, appdir)) die(strerror(errno), basedir); }
    else { strcpy(appdir, app); *strrchr(appdir, '/') = 0; }
    app_argc = argc - optind - 1;
    app_argv = (const char **)argv + optind + 1;

    if (listfile) {
        char *s = NULL;
        for (char *l = strtok_r(read_file(listfile), "\r\n", &s); l; l = strtok_r(NULL, "\r\n", &s)) if (*l) tpa_add(appdir, l);
    } else if (ntpa) for (int i = 0; i < ntpa; i++) tpa_dir(tpadirs[i]);
    else tpa_dir(appdir);

    static char base[PATH_MAX + 2], native[PATH_MAX + 2];
    snprintf(base, sizeof base, "%s/", appdir);        // hostpolicy ends both with a separator, and so must we
    snprintf(native, sizeof native, "%s/:", appdir);
    prop("TRUSTED_PLATFORM_ASSEMBLIES", tpa ? tpa : "");
    prop("APP_CONTEXT_BASE_DIRECTORY", base);
    prop("NATIVE_DLL_SEARCH_DIRECTORIES", native);
    prop("RUNTIME_IDENTIFIER", "linux-arm64");
    if (verbose) fprintf(stderr, "clrhost: %d assemblies, %d properties\n", tpa_count, nprops);

    if (stack) {
        pthread_attr_t a;
        pthread_t t;
        pthread_attr_init(&a);
        if ((errno = pthread_attr_setstacksize(&a, stack))) die("stack size", strerror(errno));
        if ((errno = pthread_create(&t, &a, run, NULL))) die("pthread_create", strerror(errno));
        pthread_join(t, NULL);
    } else run(NULL);
    fflush(stdout);
    return exit_code;
}
