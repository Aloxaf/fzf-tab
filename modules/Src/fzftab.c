#include "fzftab.mdh"
#include "fzftab.pro"
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Indices into the terminal string arrays. */
#define COL_NO 0
#define COL_FI 1
#define COL_DI 2
#define COL_LN 3
#define COL_PI 4
#define COL_SO 5
#define COL_BD 6
#define COL_CD 7
#define COL_OR 8
#define COL_MI 9
#define COL_SU 10
#define COL_SG 11
#define COL_TW 12
#define COL_OW 13
#define COL_ST 14
#define COL_EX 15
#define COL_LC 16
#define COL_RC 17
#define COL_EC 18
#define COL_TC 19
#define COL_SP 20
#define COL_MA 21
#define COL_HI 22
#define COL_DU 23
#define COL_SA 24

#define NUM_COLS 25

/* Names of the terminal strings. */
static const char* const colnames[NUM_COLS] = { "no", "fi", "di", "ln", "pi", "so", "bd", "cd",
    "or", "mi", "su", "sg", "tw", "ow", "st", "ex", "lc", "rc", "ec", "tc", "sp", "ma", "hi", "du",
    "sa" };

/* Default values. */
static const char* const defcols[NUM_COLS]
    = { "0", "0", "1;31", "1;36", "33", "1;35", "1;33", "1;33", NULL, NULL, "37;41", "30;43",
          "30;42", "34;42", "37;44", "1;32", "\033[", "m", NULL, "0", "0", "7", NULL, NULL, "0" };

static char* fzf_tab_module_version;

struct glob_pattern {
    size_t idx;
    Patprog pat;
    char* color;
};

struct ext_entry {
    size_t idx;
    char* ext;
    char* color;
};

static int opt_list_type = OPT_INVALID;
static bool has_list_colors = false;
static size_t glob_cnt = 0;
static size_t rule_count = 0;
static struct glob_pattern* glob_patterns = NULL;
static size_t ext_cap = 0;
static struct ext_entry* ext_table = NULL;
static char* mode_color[NUM_COLS];

static char* ftb_join(const char* const* parts, size_t n)
{
    size_t total = 0;
    for (size_t i = 0; i < n; i++) {
        if (parts[i]) {
            total += strlen(parts[i]);
        }
    }

    char* res = zalloc(total + 1);
    char* p = res;
    for (size_t i = 0; i < n; i++) {
        if (parts[i]) {
            size_t len = strlen(parts[i]);
            memcpy(p, parts[i], len);
            p += len;
        }
    }
    *p = '\0';
    return res;
}

#define FTB_JOIN(...)                                                                              \
    ftb_join((const char* const[]) { __VA_ARGS__ },                                                \
        sizeof((const char* const[]) { __VA_ARGS__ }) / sizeof(const char*))

static inline bool is_ascii_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_simple_ext(const char* pat)
{
    if (pat[0] != '*' || pat[1] != '.' || !pat[2]) {
        return false;
    }
    for (const char* p = pat + 2; *p; p++) {
        if (*p == Meta && p[1]) {
            p++;
        } else if (strchr("/*?[]<>()|#~^\\", *p)) {
            return false;
        }
    }
    return true;
}

static uint32_t ftb_hash(const char* s)
{
    uint32_t h = 2166136261u;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

/* The table is at most half full, so probing always finds a match or an empty slot. */
static struct ext_entry* ext_slot(const char* ext)
{
    size_t mask = ext_cap - 1;
    size_t slot = ftb_hash(ext) & mask;
    while (ext_table[slot].ext && strcmp(ext_table[slot].ext, ext)) {
        slot = (slot + 1) & mask;
    }
    return &ext_table[slot];
}

static void free_patterns(void)
{
    if (glob_patterns) {
        for (size_t i = 0; i < glob_cnt; i++) {
            freepatprog(glob_patterns[i].pat);
            zsfree(glob_patterns[i].color);
        }
        zfree(glob_patterns, rule_count * sizeof(*glob_patterns));
        glob_patterns = NULL;
        glob_cnt = 0;
    }
    if (ext_table) {
        for (size_t i = 0; i < ext_cap; i++) {
            zsfree(ext_table[i].ext);
            zsfree(ext_table[i].color);
        }
        zfree(ext_table, ext_cap * sizeof(*ext_table));
        ext_table = NULL;
        ext_cap = 0;
    }
    for (int i = 0; i < NUM_COLS; i++) {
        zsfree(mode_color[i]);
        mode_color[i] = NULL;
    }
    rule_count = 0;
    has_list_colors = false;
}

static void compile_glob(char* pat, const char* color, size_t idx)
{
    /* GNU dircolors uses a literal #, a repetition operator in extended globs. */
    char literal_hash[] = "*[#]";
    if (!strcmp(pat, "*#")) {
        pat = literal_hash;
    }
    tokenize(pat);
    remnulargs(pat);
    Patprog prog = patcompile(pat, PAT_ZDUP, NULL);
    if (prog) {
        if (!glob_patterns) {
            glob_patterns = zalloc(rule_count * sizeof(*glob_patterns));
        }
        glob_patterns[glob_cnt++] = (struct glob_pattern) { idx, prog, ztrdup(color) };
    }
}

static int compile_patterns(char** list_colors)
{
    free_patterns();
    if (!list_colors || !*list_colors) {
        return 0;
    }

    rule_count = arrlen(list_colors);
    /* zfree takes an int size. Rounding up the hash capacity uses < 4 slots per rule. */
    if (rule_count > INT_MAX / (4 * sizeof(*ext_table))) {
        return 1;
    }
    for (int i = 0; i < NUM_COLS; i++) {
        mode_color[i] = ztrdup(defcols[i]);
    }

    for (size_t i = 0; i < rule_count; i++) {
        char* pat = ztrdup(list_colors[i]);
        char* color = strrchr(pat, '=');
        if (color == NULL) {
            zsfree(pat);
            continue;
        }
        *color++ = '\0';
        has_list_colors = true;

        /* Even unknown two-letter capabilities are reserved for mode colors. */
        if (is_ascii_alpha(pat[0]) && is_ascii_alpha(pat[1]) && pat[2] == '\0') {
            for (int j = 0; j < NUM_COLS; j++) {
                if (!strcmp(pat, colnames[j])) {
                    zsfree(mode_color[j]);
                    mode_color[j] = ztrdup(color);
                    break;
                }
            }
        } else if (is_simple_ext(pat)) {
            if (!ext_table) {
                ext_cap = 2;
                while (ext_cap < 2 * rule_count) {
                    ext_cap *= 2;
                }
                ext_table = zshcalloc(ext_cap * sizeof(*ext_table));
            }
            struct ext_entry* entry = ext_slot(pat + 2);
            if (!entry->ext) {
                *entry = (struct ext_entry) { i, ztrdup(pat + 2), ztrdup(color) };
            }
        } else {
            compile_glob(pat, color, i);
        }
        zfree(pat, strlen(list_colors[i]) + 1);
    }

    return 0;
}

static const char* colorize_from_name(const char* file)
{
    size_t best_idx = SIZE_MAX;
    const char* best_color = NULL;

    if (ext_table != NULL) {
        const char* base = strrchr(file, '/');
        const char* p = base ? base + 1 : file;
        while ((p = strchr(p, '.')) != NULL) {
            p++;
            if (*p == '\0') {
                break;
            }
            const struct ext_entry* e = ext_slot(p);
            if (e->ext && e->idx < best_idx) {
                best_idx = e->idx;
                best_color = e->color;
            }
        }
    }

    /*
     * glob_patterns is in ascending idx order, so stopping at best_idx
     * preserves exact earliest-rule priority across extension and glob rules.
     */
    for (size_t i = 0; i < glob_cnt && glob_patterns[i].idx < best_idx; i++) {
        if (pattry(glob_patterns[i].pat, (char*)file)) {
            return glob_patterns[i].color;
        }
    }

    return best_color;
}

static const char* colorize_from_mode(const char* file, const struct stat* sb)
{
    switch (sb->st_mode & S_IFMT) {
    case S_IFDIR:
        if (sb->st_mode & S_IWOTH) {
            return (sb->st_mode & S_ISVTX) ? mode_color[COL_TW] : mode_color[COL_OW];
        }
        if (sb->st_mode & S_ISVTX) {
            return mode_color[COL_ST];
        }
        return mode_color[COL_DI];
    case S_IFIFO:
        return mode_color[COL_PI];
    case S_IFSOCK:
        return mode_color[COL_SO];
    case S_IFBLK:
        return mode_color[COL_BD];
    case S_IFCHR:
        return mode_color[COL_CD];
    default:
        break;
    }

    if (sb->st_mode & S_ISUID) {
        return mode_color[COL_SU];
    } else if (sb->st_mode & S_ISGID) {
        return mode_color[COL_SG];
    } else if (S_ISREG(sb->st_mode) && (sb->st_mode & (S_IXUSR | S_IXGRP | S_IXOTH))) {
        return mode_color[COL_EX];
    }

    /* Check for suffix alias on the basename (shortest valid form is a.b). */
    const char* base = strrchr(file, '/');
    base = base ? base + 1 : file;
    size_t len = strlen(base);
    if (len > 2) {
        const char* suf = base + len - 1;
        while (suf > base + 1) {
            if (suf[-1] == '.') {
                if (sufaliastab->getnode(sufaliastab, (char*)suf)) {
                    return mode_color[COL_SA];
                }
                break;
            }
            suf--;
        }
    }

    return NULL;
}

static const char* get_color(const char* file, const struct stat* sb)
{
    if (!has_list_colors) {
        return NULL;
    }
    const char* ret;
    if ((ret = colorize_from_mode(file, sb)) || (ret = colorize_from_name(file))) {
        return ret;
    }
    return mode_color[COL_FI];
}

struct {
    char** array;
    size_t len;
    size_t size;
} ftb_compcap;

static char* strip_newlines(const char* s)
{
    char* out = zalloc(strlen(s) + 1);
    char* dst = out;
    for (; *s; s++) {
        if (*s != '\n') {
            *dst++ = *s;
        }
    }
    *dst = '\0';
    return out;
}

// Usage:
// initialize               fzf-tab-compcap-generate -i
// output to _ftb_compcap   fzf-tab-compcap-generate -o
// add entries              fzf-tab-compcap-generate words dscrs opts
static int bin_fzf_tab_compcap_generate(char* nam, char** args, Options ops, UNUSED(int func))
{
    if (OPT_ISSET(ops, 'o')) {
        if (ftb_compcap.array == NULL) {
            ftb_compcap.array = zshcalloc(sizeof(char*));
        }
        setaparam("_ftb_compcap", ftb_compcap.array);
        ftb_compcap.array = NULL;
        ftb_compcap.len = 0;
        ftb_compcap.size = 0;
        return 0;
    } else if (OPT_ISSET(ops, 'i')) {
        if (ftb_compcap.array) {
            freearray(ftb_compcap.array);
        }
        ftb_compcap.array = zshcalloc(1024 * sizeof(char*));
        ftb_compcap.len = 0;
        ftb_compcap.size = 1024;
        return 0;
    }
    if (ftb_compcap.array == NULL) {
        zwarnnam(nam, "please initialize it first");
        return 1;
    }
    if (!args[0] || !args[1] || !args[2]) {
        zwarnnam(nam, "wrong argument");
        return 1;
    }

    char **words = getaparam(args[0]), **dscrs = getaparam(args[1]), *opts = getsparam(args[2]);
    if (!words || !dscrs || !opts) {
        zwarnnam(nam, "wrong argument");
        return 1;
    }

    static const char nul_word[] = { Meta, ' ', 'w', 'o', 'r', 'd', Meta, ' ', '\0' };
    size_t dscrs_cnt = arrlen(dscrs);

    for (size_t i = 0; words[i]; i++) {
        char* clean_dscr = NULL;
        const char* dscr = words[i];
        if (i < dscrs_cnt && *dscrs[i]) {
            dscr = dscrs[i];
            if (strchr(dscr, '\n')) {
                clean_dscr = strip_newlines(dscr);
                dscr = clean_dscr;
            }
        }

        ftb_compcap.array[ftb_compcap.len++] = FTB_JOIN(dscr, "\2", opts, nul_word, words[i]);
        if (clean_dscr) {
            zfree(clean_dscr, strlen(dscrs[i]) + 1);
        }

        if (ftb_compcap.len == ftb_compcap.size) {
            size_t new_size = ftb_compcap.size * 2;
            ftb_compcap.array = zrealloc(ftb_compcap.array, new_size * sizeof(char*));
            memset(ftb_compcap.array + ftb_compcap.size, 0,
                (new_size - ftb_compcap.size) * sizeof(char*));
            ftb_compcap.size = new_size;
        }
    }

    return 0;
}

struct file_color {
    char* begin;
    char* link;
    char suffix[2];
};

static void fzf_tab_colorize(const char* meta_file, struct file_color* fc, const char* reset)
{
    const char* raw_file = unmeta(meta_file);
    struct stat sb;
    if (lstat(raw_file, &sb) == -1) {
        return;
    }

    const char* color;
    if (has_list_colors && S_ISLNK(sb.st_mode)) {
        bool follow_target = mode_color[COL_LN] && !strcmp(mode_color[COL_LN], "target");
        struct stat target_sb;
        bool target_ok = (stat(raw_file, &target_sb) == 0);

        /* Consume raw_file before calling get_color() so unmeta()'s static buffer is never reused. */
        char linkbuf[PATH_MAX];
        ssize_t linklen = readlink(raw_file, linkbuf, sizeof(linkbuf) - 1);
        char resolved_buf[PATH_MAX];
        char* resolved = target_ok ? realpath(raw_file, resolved_buf) : NULL;

        const char* symcolor;
        if (!target_ok) {
            if (mode_color[COL_OR]) {
                color = mode_color[COL_OR];
            } else if (follow_target) {
                color = "";
            } else {
                color = mode_color[COL_LN];
            }
            symcolor = color;
        } else {
            if (resolved) {
                char* meta_target = metafy(resolved, -1, META_DUP);
                symcolor = get_color(meta_target, &target_sb);
                zsfree(meta_target);
            } else {
                symcolor = get_color(meta_file, &target_sb);
            }
            color = follow_target ? symcolor : mode_color[COL_LN];
            if (follow_target) {
                sb = target_sb;
            }
        }

        if (linklen >= 0) {
            linkbuf[linklen] = '\0';
            char* meta_link = metafy(linkbuf, (int)linklen, META_DUP);
            fc->link = FTB_JOIN(mode_color[COL_LC], symcolor, mode_color[COL_RC], meta_link, reset);
            zsfree(meta_link);
        }
    } else {
        color = get_color(meta_file, &sb);
    }

    if (isset(opt_list_type)) {
        char suffix = file_type(sb.st_mode);
        if (suffix != ' ') {
            fc->suffix[0] = suffix;
        }
    }
    if (color != NULL) {
        fc->begin = FTB_JOIN(mode_color[COL_LC], color, mode_color[COL_RC]);
    }
}

static int bin_fzf_tab_candidates_generate(char* nam, char** args, Options ops, UNUSED(int func))
{
    if (OPT_ISSET(ops, 'i')) {
        if (*args == NULL) {
            zwarnnam(nam, "please specify an array");
            return 1;
        }
        char** array = getaparam(*args);
        return compile_patterns(array);
    }

    char **ftb_compcap = getaparam("_ftb_compcap"), **group_colors = getaparam("group_colors"),
         *default_color = getsparam("default_color"), *prefix = getsparam("prefix");

    if (ftb_compcap == NULL) {
        setaparam("tcandidates", zshcalloc(sizeof(char*)));
        return 0;
    }

    size_t group_colors_len = group_colors ? arrlen(group_colors) : 0;
    size_t ftb_compcap_len = arrlen(ftb_compcap);
    int index_width = snprintf(NULL, 0, "%zu", ftb_compcap_len);

    static const char nul[] = { Meta, ' ', '\0' };

    char** candidates = zshcalloc(sizeof(char*) * (ftb_compcap_len + 1));
    char* reset = has_list_colors ? FTB_JOIN(mode_color[COL_LC], "0", mode_color[COL_RC]) : NULL;
    bool is_colorful = false;

    for (size_t i = 0; i < ftb_compcap_len; i++) {
        char *word = "", *group = NULL, *realdir = NULL;

        char** compcap = sepsplit(ftb_compcap[i], "\2", 1, 0);
        char* desc = compcap[0] ? compcap[0] : "";
        char** info = (compcap[0] && compcap[1]) ? sepsplit(compcap[1], (char*)nul, 1, 0) : NULL;

        if (info) {
            for (size_t j = 0; info[j] && info[j + 1]; j += 2) {
                if (!strcmp(info[j], "word")) {
                    word = info[j + 1];
                } else if (!strcmp(info[j], "group")) {
                    group = info[j + 1];
                } else if (!strcmp(info[j], "realdir")) {
                    realdir = info[j + 1];
                }
            }
        }

        struct file_color fc = { 0 };
        if (realdir) {
            if (*word) {
                int one = noerrs, oef = errflag;
                noerrs = 1;
                parse_subst_string(word);
                remnulargs(word);
                untokenize(word);
                noerrs = one;
                errflag = oef | (errflag & ERRFLAG_INT);
            }

            char* filepath = FTB_JOIN(realdir, word);
            fzf_tab_colorize(filepath, &fc, reset);
            zsfree(filepath);
            if (fc.begin) {
                is_colorful = true;
            }
        }

        char index[32];
        snprintf(index, sizeof(index), "%0*zu", index_width, i + 1);

        const char* end = fc.begin ? reset : NULL;
        const char* arrow = fc.link ? " -> " : NULL;
        if (group) {
            long group_index = strtol(group, NULL, 10);
            const char* color = (group_index > 0 && (size_t)group_index <= group_colors_len)
                ? group_colors[group_index - 1]
                : "";
            candidates[i] = FTB_JOIN(group, "\b", color, prefix, end, fc.begin, nul, group,
                "\b", desc, nul, end, fc.suffix, arrow, fc.link, nul, index);
        } else {
            candidates[i] = FTB_JOIN(default_color, end, fc.begin, nul, desc, nul,
                end, fc.suffix, arrow, fc.link, nul, index);
        }

        zsfree(fc.begin);
        zsfree(fc.link);
        if (info) {
            freearray(info);
        }
        freearray(compcap);
    }

    zsfree(reset);
    if (is_colorful) {
        setiparam("colorful", 1);
    }
    setaparam("tcandidates", candidates);

    return 0;
}

static struct builtin bintab[] = {
    BUILTIN("fzf-tab-compcap-generate", 0, bin_fzf_tab_compcap_generate, 0, -1, 0, "io", NULL),
    BUILTIN("fzf-tab-candidates-generate", 0, bin_fzf_tab_candidates_generate, 0, -1, 0, "i", NULL),
};

static struct paramdef patab[] = {
    STRPARAMDEF("FZF_TAB_MODULE_VERSION", &fzf_tab_module_version),
};

// clang-format off
static struct features module_features = {
    bintab, sizeof(bintab) / sizeof(*bintab),
    NULL, 0,
    NULL, 0,
    patab, sizeof(patab) / sizeof(*patab),
    0,
};
// clang-format on

int setup_(UNUSED(Module m)) { return 0; }

int features_(Module m, char*** features)
{
    *features = featuresarray(m, &module_features);
    return 0;
}

int enables_(Module m, int** enables) { return handlefeatures(m, &module_features, enables); }

int boot_(UNUSED(Module m))
{
    fzf_tab_module_version = ztrdup("0.2.3");
    // different zsh version may have different value of list_type's index
    // so query it dynamically
    opt_list_type = optlookup("list_types");
    return 0;
}

int cleanup_(UNUSED(Module m)) { return setfeatureenables(m, &module_features, NULL); }

int finish_(UNUSED(Module m))
{
    free_patterns();
    if (ftb_compcap.array) {
        freearray(ftb_compcap.array);
        ftb_compcap.array = NULL;
        ftb_compcap.len = 0;
        ftb_compcap.size = 0;
    }
    printf("fzf-tab module unloaded.\n");
    fflush(stdout);
    return 0;
}
