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

static uint32_t ftb_hash_step(uint32_t h, const char* s)
{
    if (s) {
        for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
            h = (h ^ *p) * 16777619u;
        }
    }
    return (h ^ 0xffu) * 16777619u;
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

static size_t next_pow2_double(size_t n)
{
    size_t cap = 16;
    while (cap < 2 * n && cap <= SIZE_MAX / 2) {
        cap <<= 1;
    }
    return cap;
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

/*
 * Structured candidate record decoupling capture parsing, colorization,
 * deduplication, and brief detection from final display serialization.
 */
struct ftb_candidate {
    size_t capture_id;     /* 1-based index into _ftb_compcap (never renumbered) */
    size_t group_id;       /* 0 if ungrouped, else 1-based group index */
    char** compcap;        /* owns sepsplit(ftb_compcap[i], "\2") */
    char** info;           /* owns sepsplit(compcap[1], nul), may be NULL */
    const char* desc;      /* points into compcap[0] (or "") */
    const char* word;      /* raw word, points into info[] (or "") */
    const char* group_str; /* points into info[], or NULL */
    const char* insert_id; /* points into info[], or NULL if absent */
    const char* raw_cap;   /* ftb_compcap[i], fallback when insert_id == NULL */
    char* dpre;            /* owned; color prefix (reset + color) or NULL */
    char* dsuf;            /* owned; unified field-3 suffix (reset + type + link) or NULL */
    bool is_dir;           /* matches [[ -d filepath ]] regardless of LIST_TYPES */
};

struct word_group_entry {
    const char* word;
    size_t group_id;
};

static inline bool str_eq_opt(const char* a, const char* b)
{
    const char *sa = a ? a : "", *sb = b ? b : "";
    return sa == sb || !strcmp(sa, sb);
}

static bool insert_equal(const struct ftb_candidate* a, const struct ftb_candidate* b)
{
    if (a->is_dir != b->is_dir || (a->insert_id != NULL) != (b->insert_id != NULL)) {
        return false;
    }
    return a->insert_id
        ? (!strcmp(a->insert_id, b->insert_id) && !strcmp(a->word, b->word))
        : !strcmp(a->raw_cap, b->raw_cap);
}

static uint32_t dedup_hash(const struct ftb_candidate* c)
{
    uint32_t h = (2166136261u ^ (uint32_t)c->group_id ^ ((uint32_t)c->is_dir << 31)) * 16777619u;
    h = ftb_hash_step(h, c->desc);
    h = ftb_hash_step(h, c->dsuf);
    if (c->insert_id) {
        h = ftb_hash_step(h, c->insert_id);
        return ftb_hash_step(h, c->word);
    }
    return ftb_hash_step(h, c->raw_cap);
}

static bool dedup_equal(const struct ftb_candidate* a, const struct ftb_candidate* b)
{
    return a->group_id == b->group_id && !strcmp(a->desc, b->desc)
        && str_eq_opt(a->dsuf, b->dsuf) && insert_equal(a, b);
}

/*
 * Return the metafied byte length of the longest common character prefix of
 * a[0..a_len) and NUL-terminated b without splitting Meta pairs or UTF-8 chars.
 */
static size_t common_prefix_len(const char* a, size_t a_len, const char* b)
{
    size_t diff = 0;
    bool has_high = false;
    while (diff < a_len && b[diff] != '\0' && a[diff] == b[diff]) {
        if ((unsigned char)a[diff] >= 0x80) {
            has_high = true;
        }
        diff++;
    }
    if (diff == 0 || !has_high) {
        return diff;
    }
    if (diff == a_len && (b[diff] == '\0' || (unsigned char)b[diff] < 0x80)) {
        return a_len;
    }

    size_t pos = 0;
#ifdef MULTIBYTE_SUPPORT
    if (isset(MULTIBYTE) && MB_CUR_MAX > 1) {
        mbstate_t mbs_a, mbs_b;
        memset(&mbs_a, 0, sizeof(mbs_a));
        memset(&mbs_b, 0, sizeof(mbs_b));
        while (pos < diff) {
            int len_a = mb_metacharlenconv_r(a + pos, NULL, &mbs_a);
            int len_b = mb_metacharlenconv_r(b + pos, NULL, &mbs_b);
            if (len_a <= 0 || len_a != len_b || pos + (size_t)len_a > diff) {
                break;
            }
            pos += (size_t)len_a;
        }
        return pos;
    }
#endif
    while (pos < diff) {
        size_t clen = (a[pos] == Meta && pos + 1 < a_len) ? 2 : 1;
        if (pos + clen > diff) {
            break;
        }
        pos += clen;
    }
    return pos;
}

static void fzf_tab_colorize(const char* meta_file, struct ftb_candidate* rec, const char* reset)
{
    const char* raw_file = unmeta(meta_file);
    struct stat sb;
    if (lstat(raw_file, &sb) == -1) {
        return;
    }

    rec->is_dir = S_ISDIR(sb.st_mode);
    const char* color;
    char* link = NULL;

    if (S_ISLNK(sb.st_mode)) {
        struct stat target_sb;
        bool target_ok = (stat(raw_file, &target_sb) == 0);
        rec->is_dir = target_ok && S_ISDIR(target_sb.st_mode);

        if (has_list_colors) {
            bool follow_target = mode_color[COL_LN] && !strcmp(mode_color[COL_LN], "target");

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
                link = FTB_JOIN(mode_color[COL_LC], symcolor, mode_color[COL_RC], meta_link, reset);
                zsfree(meta_link);
            }
        } else {
            color = NULL;
        }
    } else {
        color = get_color(meta_file, &sb);
    }

    char suffix[2] = { 0, 0 };
    if (isset(opt_list_type)) {
        char s = file_type(sb.st_mode);
        if (s != ' ') {
            suffix[0] = s;
        }
    }
    const char* end = NULL;
    if (color != NULL) {
        rec->dpre = FTB_JOIN(reset, mode_color[COL_LC], color, mode_color[COL_RC]);
        end = reset;
    }
    const char* arrow = link ? " -> " : NULL;
    if (end || suffix[0] || link) {
        rec->dsuf = FTB_JOIN(end, suffix, arrow, link);
    }
    zsfree(link);
}

struct ftb_sort_item {
    size_t rec_idx;
    size_t group_id;
    size_t capture_id;
    const char* desc;
    const char* dsuf;
};

static const char* unmetafy_key(const char* s)
{
    if (!s || !*s) {
        return "";
    }
    if (!strchr(s, (unsigned char)Meta)) {
        return s;
    }
    return unmetafy(dupstring(s), NULL);
}

static int ftb_sort_cmp(const void* pa, const void* pb)
{
    const struct ftb_sort_item* a = (const struct ftb_sort_item*)pa;
    const struct ftb_sort_item* b = (const struct ftb_sort_item*)pb;

    if (a->group_id != b->group_id) {
        return a->group_id < b->group_id ? -1 : 1;
    }
    int cmp = strcoll(a->desc, b->desc);
    if (cmp != 0) {
        return cmp;
    }
    if (a->dsuf != b->dsuf) {
        cmp = strcoll(a->dsuf, b->dsuf);
        if (cmp != 0) {
            return cmp;
        }
    }
    return a->capture_id < b->capture_id ? -1 : (a->capture_id > b->capture_id ? 1 : 0);
}

/*
 * Sort surviving candidates by (group_id, strcoll(desc), strcoll(dsuf), capture_id).
 * Decode metafied keys on Zsh's temporary heap beforehand because unmeta() reuses
 * a shared static buffer and cannot be called inside a qsort comparator.
 */
static void sort_candidates(const struct ftb_candidate* recs, size_t* kept_indices, size_t kept_cnt)
{
    pushheap();
    struct ftb_sort_item* items = zhalloc(kept_cnt * sizeof(*items));
    for (size_t k = 0; k < kept_cnt; k++) {
        const struct ftb_candidate* rec = &recs[kept_indices[k]];
        items[k] = (struct ftb_sort_item) {
            .rec_idx = kept_indices[k],
            .group_id = rec->group_id,
            .capture_id = rec->capture_id,
            .desc = unmetafy_key(rec->desc),
            .dsuf = unmetafy_key(rec->dsuf),
        };
    }
    qsort(items, kept_cnt, sizeof(*items), ftb_sort_cmp);
    for (size_t k = 0; k < kept_cnt; k++) {
        kept_indices[k] = items[k].rec_idx;
    }
    popheap();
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

    bool compute_brief = OPT_ISSET(ops, 'b');
    bool do_sort = OPT_ISSET(ops, 's');

    char **ftb_compcap = getaparam("_ftb_compcap"), **group_colors = getaparam("group_colors"),
         *default_color = getsparam("default_color"), *prefix = getsparam("prefix");

    if (ftb_compcap == NULL || ftb_compcap[0] == NULL) {
        setaparam("tcandidates", zshcalloc(sizeof(char*)));
        setsparam("_ftb_desc_prefix", ztrdup(""));
        if (compute_brief) {
            setaparam("duplicate_groups", zshcalloc(sizeof(char*)));
        }
        return 0;
    }

    size_t group_colors_len = group_colors ? arrlen(group_colors) : 0;
    size_t ftb_compcap_len = arrlen(ftb_compcap);
    int index_width = snprintf(NULL, 0, "%zu", ftb_compcap_len);

    static const char nul[] = { Meta, ' ', '\0' };

    char* reset = has_list_colors ? FTB_JOIN(mode_color[COL_LC], "0", mode_color[COL_RC]) : NULL;
    struct ftb_candidate* recs = zshcalloc(ftb_compcap_len * sizeof(*recs));
    size_t* kept_indices = zalloc(ftb_compcap_len * sizeof(*kept_indices));
    size_t kept_cnt = 0;

    size_t dedup_cap = 0;
    size_t* dedup_table = NULL;
    if (ftb_compcap_len > 1) {
        dedup_cap = next_pow2_double(ftb_compcap_len);
        dedup_table = zshcalloc(dedup_cap * sizeof(*dedup_table));
    }

    char** ftb_groups = compute_brief ? getaparam("_ftb_groups") : NULL;
    size_t num_groups = ftb_groups ? arrlen(ftb_groups) : 0;
    bool* dup_groups = (compute_brief && num_groups > 0)
        ? zshcalloc((num_groups + 1) * sizeof(*dup_groups))
        : NULL;
    size_t dup_group_cnt = 0;
    size_t word_map_cap = 0;
    struct word_group_entry* word_map = NULL;

    const char* prefix_base = NULL;
    size_t prefix_len = 0;
    bool all_same_insert = true;

    /* Single pass: parse, colorize (+ is_dir), desc prefix, brief groups, #624 dedup. */
    for (size_t i = 0; i < ftb_compcap_len; i++) {
        struct ftb_candidate* rec = &recs[i];
        rec->capture_id = i + 1;
        rec->raw_cap = ftb_compcap[i];

        rec->compcap = sepsplit(ftb_compcap[i], "\2", 1, 0);
        rec->desc = rec->compcap[0] ? rec->compcap[0] : "";
        rec->info = (rec->compcap[0] && rec->compcap[1])
            ? sepsplit(rec->compcap[1], (char*)nul, 1, 0)
            : NULL;
        rec->word = "";

        const char* realdir = NULL;
        if (rec->info) {
            for (size_t j = 0; rec->info[j] && rec->info[j + 1]; j += 2) {
                if (!strcmp(rec->info[j], "word")) {
                    rec->word = rec->info[j + 1];
                } else if (!strcmp(rec->info[j], "group")) {
                    rec->group_str = rec->info[j + 1];
                } else if (!strcmp(rec->info[j], "realdir")) {
                    realdir = rec->info[j + 1];
                } else if (!strcmp(rec->info[j], "insert")) {
                    rec->insert_id = rec->info[j + 1];
                }
            }
        }

        if (rec->group_str) {
            char* endp = NULL;
            long group_index = strtol(rec->group_str, &endp, 10);
            if (group_index > 0 && endp && *endp == '\0') {
                rec->group_id = (size_t)group_index;
            }
        }

        if (i == 0) {
            prefix_base = rec->desc;
            prefix_len = strlen(rec->desc);
        } else if (prefix_len > 0) {
            prefix_len = common_prefix_len(prefix_base, prefix_len, rec->desc);
        }

        if (realdir) {
            /* Unquote a copy so rec->word keeps the raw capture value for dedup and brief. */
            char* uword = ztrdup(rec->word);
            if (*uword) {
                int one = noerrs, oef = errflag;
                noerrs = 1;
                parse_subst_string(uword);
                remnulargs(uword);
                untokenize(uword);
                noerrs = one;
                errflag = oef | (errflag & ERRFLAG_INT);
            }
            char* filepath = FTB_JOIN(realdir, uword);
            fzf_tab_colorize(filepath, rec, reset);
            zsfree(filepath);
            zsfree(uword);
        }

        if (dup_groups && rec->group_id > 0) {
            if (!word_map) {
                word_map_cap = next_pow2_double(ftb_compcap_len);
                word_map = zshcalloc(word_map_cap * sizeof(*word_map));
            }
            size_t mask = word_map_cap - 1;
            size_t slot = ftb_hash(rec->word) & mask;
            while (word_map[slot].word && strcmp(word_map[slot].word, rec->word)) {
                slot = (slot + 1) & mask;
            }
            if (!word_map[slot].word) {
                word_map[slot] = (struct word_group_entry) { rec->word, rec->group_id };
            } else if (word_map[slot].group_id != rec->group_id) {
                size_t prev_gid = word_map[slot].group_id;
                if (prev_gid <= num_groups && !dup_groups[prev_gid]) {
                    dup_groups[prev_gid] = true;
                    dup_group_cnt++;
                }
                if (rec->group_id <= num_groups && !dup_groups[rec->group_id]) {
                    dup_groups[rec->group_id] = true;
                    dup_group_cnt++;
                }
            }
        }

        if (i > 0 && all_same_insert && !insert_equal(&recs[0], rec)) {
            all_same_insert = false;
        }

        if (dedup_table) {
            size_t mask = dedup_cap - 1;
            size_t slot = dedup_hash(rec) & mask;
            while (dedup_table[slot] && !dedup_equal(&recs[dedup_table[slot] - 1], rec)) {
                slot = (slot + 1) & mask;
            }
            if (dedup_table[slot]) {
                continue;
            }
            dedup_table[slot] = i + 1;
        }

        kept_indices[kept_cnt++] = i;
    }

    /* Collapse to a single candidate if every entry shares the same effective insertion. */
    if (all_same_insert && kept_cnt > 1) {
        kept_cnt = 1;
    }

    if (do_sort && kept_cnt > 1) {
        sort_candidates(recs, kept_indices, kept_cnt);
    }

    char** candidates = zshcalloc(sizeof(char*) * (kept_cnt + 1));
    for (size_t k = 0; k < kept_cnt; k++) {
        const struct ftb_candidate* rec = &recs[kept_indices[k]];
        char index[32];
        snprintf(index, sizeof(index), "%0*zu", index_width, rec->capture_id);

        if (rec->group_str) {
            const char* color = (rec->group_id > 0 && rec->group_id <= group_colors_len)
                ? group_colors[rec->group_id - 1]
                : "";
            candidates[k]
                = FTB_JOIN(color, prefix, rec->dpre, nul, rec->desc, nul, rec->dsuf, nul, index);
        } else {
            candidates[k] = FTB_JOIN(
                default_color, rec->dpre, nul, rec->desc, nul, rec->dsuf, nul, index);
        }
    }

    char* desc_prefix = zalloc(prefix_len + 1);
    if (prefix_len > 0) {
        memcpy(desc_prefix, prefix_base, prefix_len);
    }
    desc_prefix[prefix_len] = '\0';

    setaparam("tcandidates", candidates);
    setsparam("_ftb_desc_prefix", desc_prefix);

    if (compute_brief) {
        char** dup_arr = zshcalloc((dup_group_cnt + 1) * sizeof(char*));
        size_t pos = 0;
        for (size_t g = 1; g <= num_groups; g++) {
            if (dup_groups && dup_groups[g]) {
                char buf[32];
                snprintf(buf, sizeof(buf), "%zu", g);
                dup_arr[pos++] = ztrdup(buf);
            }
        }
        setaparam("duplicate_groups", dup_arr);
    }

    zsfree(reset);
    if (dup_groups) {
        zfree(dup_groups, (num_groups + 1) * sizeof(*dup_groups));
    }
    if (word_map) {
        zfree(word_map, word_map_cap * sizeof(*word_map));
    }
    if (dedup_table) {
        zfree(dedup_table, dedup_cap * sizeof(*dedup_table));
    }
    zfree(kept_indices, ftb_compcap_len * sizeof(*kept_indices));
    for (size_t i = 0; i < ftb_compcap_len; i++) {
        zsfree(recs[i].dpre);
        zsfree(recs[i].dsuf);
        if (recs[i].info) {
            freearray(recs[i].info);
        }
        if (recs[i].compcap) {
            freearray(recs[i].compcap);
        }
    }
    zfree(recs, ftb_compcap_len * sizeof(*recs));

    return 0;
}

static struct builtin bintab[] = {
    BUILTIN("fzf-tab-compcap-generate", 0, bin_fzf_tab_compcap_generate, 0, -1, 0, "io", NULL),
    BUILTIN("fzf-tab-candidates-generate", 0, bin_fzf_tab_candidates_generate, 0, -1, 0, "ibs", NULL),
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
    fzf_tab_module_version = ztrdup("0.2.5");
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
