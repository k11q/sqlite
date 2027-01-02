// The parts of SQLite's C API that Blood cannot call directly: output pointers, borrowed text,
// and a progress callback. Every buffer arrives as a pointer and a length.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE // For `clock_gettime` on Linux.
#endif
#include <ctype.h>
#include <dlfcn.h>
#include <sqlite3.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "extension_api.h"

struct blood_sqlite {
    sqlite3 *db;
    uint64_t limit_ns;     // 0 means no limit
    uint64_t deadline_ns;
    atomic_int *stopper;      // may be NULL
};

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static int should_stop(void *ctx) {
    const struct blood_sqlite *h = ctx;
    if (h->stopper != NULL && atomic_load(h->stopper)) return 1;
    return h->limit_ns != 0 && now_ns() > h->deadline_ns;
}

static size_t copy_out(const void *from, size_t len, uint8_t *out, size_t cap) {
    if (from != NULL && len != 0 && cap != 0) memcpy(out, from, len < cap ? len : cap);
    return len;
}

// Never freed, so that no thread can be left with a dangling one. Returns zero when out of memory.
uint64_t blood_sqlite_stopper_new(void) {
    return (uintptr_t)calloc(1, sizeof(atomic_int));
}

void blood_sqlite_stopper_set(uint64_t stopper, int32_t on) {
    atomic_store((atomic_int *)(uintptr_t)stopper, on);
}

int32_t blood_sqlite_stopper_get(uint64_t stopper) {
    return atomic_load((atomic_int *)(uintptr_t)stopper);
}

// `path` must end with a zero byte. Returns NULL only when out of memory; check errcode.
struct blood_sqlite *blood_sqlite_open(const uint8_t *path, int32_t flags) {
    struct blood_sqlite *h = calloc(1, sizeof *h);
    if (h == NULL) return NULL;
    sqlite3_open_v2((const char *)path, &h->db, flags | SQLITE_OPEN_FULLMUTEX, NULL);
    if (h->db == NULL) { free(h); return NULL; }
    sqlite3_busy_timeout(h->db, 1000);
    sqlite3_progress_handler(h->db, 1000, should_stop, h);
    return h;
}

void blood_sqlite_close(struct blood_sqlite *h) {
    sqlite3_close_v2(h->db);
    free(h);
}

int32_t blood_sqlite_errcode(struct blood_sqlite *h) { return sqlite3_errcode(h->db); }

size_t blood_sqlite_errmsg(struct blood_sqlite *h, uint8_t *out, size_t cap) {
    const char *msg = sqlite3_errmsg(h->db);
    return copy_out(msg, strlen(msg), out, cap);
}

void blood_sqlite_limit(struct blood_sqlite *h, uint64_t ms) { h->limit_ns = ms * 1000000u; }

void blood_sqlite_use_stopper(struct blood_sqlite *h, uint64_t stopper) {
    h->stopper = (atomic_int *)(uintptr_t)stopper;
}

int32_t blood_sqlite_changes(struct blood_sqlite *h) { return sqlite3_changes(h->db); }

// Loads the extension at `path`, which must end with a zero byte. Returns the length of what went wrong, or zero.
// It stays loaded until the program ends, because it can have left something behind that is still called.
size_t blood_sqlite_load(struct blood_sqlite *h, const uint8_t *path, uint8_t *out, size_t cap) {
    typedef int (*start)(sqlite3 *, char **, const sqlite3_api_routines *);
    void *lib = dlopen((const char *)path, RTLD_NOW | RTLD_LOCAL);
    const char *why = lib == NULL ? dlerror() : "It is not an extension of SQLite.";
    if (lib != NULL) {
        start init = (start)dlsym(lib, "sqlite3_extension_init");
        if (init == NULL) {
            // The name that SQLite makes from the one of the file: its letters up to the first dot, without `lib`.
            const char *file = strrchr((const char *)path, '/');
            char name[256] = "sqlite3_";
            size_t n = strlen(name);
            file = file == NULL ? (const char *)path : file + 1;
            if (strncmp(file, "lib", 3) == 0) file += 3;
            for (; *file != 0 && *file != '.' && n < sizeof name - 6; file++)
                if (isalpha((unsigned char)*file)) name[n++] = (char)tolower((unsigned char)*file);
            strcpy(name + n, "_init");
            init = (start)dlsym(lib, name);
        }
        if (init != NULL) {
            char *said = NULL;
            int code = init(h->db, &said, &extension_api);
            size_t len = 0;
            if (code != SQLITE_OK && code != SQLITE_OK_LOAD_PERMANENTLY) {
                const char *text = said != NULL && *said != 0 ? said : sqlite3_errstr(code);
                len = copy_out(text, strlen(text), out, cap);
            }
            sqlite3_free(said);
            return len;
        }
        dlclose(lib);
    }
    return copy_out(why, strlen(why), out, cap);
}

// NULL with errcode SQLITE_OK means `sql` held no statement.
sqlite3_stmt *blood_sqlite_prepare(struct blood_sqlite *h, const uint8_t *sql, size_t len) {
    sqlite3_stmt *stmt = NULL;
    if (len > INT32_MAX) return NULL;
    sqlite3_prepare_v2(h->db, (const char *)sql, (int)len, &stmt, NULL);
    return stmt;
}

// The time limit covers one run of a statement, from its first step.
int32_t blood_sqlite_step(struct blood_sqlite *h, sqlite3_stmt *stmt) {
    if (!sqlite3_stmt_busy(stmt)) h->deadline_ns = now_ns() + h->limit_ns;
    return sqlite3_step(stmt);
}

void blood_sqlite_finalize(sqlite3_stmt *stmt) { sqlite3_finalize(stmt); }

int32_t blood_sqlite_bind_null(sqlite3_stmt *s, int32_t i) { return sqlite3_bind_null(s, i); }
int32_t blood_sqlite_bind_int(sqlite3_stmt *s, int32_t i, int64_t v) { return sqlite3_bind_int64(s, i, v); }
int32_t blood_sqlite_bind_real(sqlite3_stmt *s, int32_t i, double v) { return sqlite3_bind_double(s, i, v); }

// SQLite binds NULL for a NULL pointer, so empty values need an address.
int32_t blood_sqlite_bind_text(sqlite3_stmt *s, int32_t i, const uint8_t *v, size_t len) {
    return sqlite3_bind_text64(s, i, len ? (const char *)v : "", len, SQLITE_TRANSIENT, SQLITE_UTF8);
}
int32_t blood_sqlite_bind_blob(sqlite3_stmt *s, int32_t i, const uint8_t *v, size_t len) {
    return sqlite3_bind_blob64(s, i, len ? (const void *)v : "", len, SQLITE_TRANSIENT);
}

int32_t blood_sqlite_column_count(sqlite3_stmt *s) { return sqlite3_column_count(s); }
int32_t blood_sqlite_column_type(sqlite3_stmt *s, int32_t i) { return sqlite3_column_type(s, i); }
int64_t blood_sqlite_column_int(sqlite3_stmt *s, int32_t i) { return sqlite3_column_int64(s, i); }
double blood_sqlite_column_real(sqlite3_stmt *s, int32_t i) { return sqlite3_column_double(s, i); }

// These return the full length, which can be more than was copied.
size_t blood_sqlite_column_name(sqlite3_stmt *s, int32_t i, uint8_t *out, size_t cap) {
    const char *name = sqlite3_column_name(s, i);
    return name == NULL ? 0 : copy_out(name, strlen(name), out, cap);
}
// SQLite requires asking for the text or blob before its length.
size_t blood_sqlite_column_text(sqlite3_stmt *s, int32_t i, uint8_t *out, size_t cap) {
    const void *text = sqlite3_column_text(s, i);
    return copy_out(text, (size_t)sqlite3_column_bytes(s, i), out, cap);
}
size_t blood_sqlite_column_blob(sqlite3_stmt *s, int32_t i, uint8_t *out, size_t cap) {
    const void *blob = sqlite3_column_blob(s, i);
    return copy_out(blob, (size_t)sqlite3_column_bytes(s, i), out, cap);
}
