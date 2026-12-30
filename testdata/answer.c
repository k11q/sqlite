// A small extension: `answer(x)` is `x * 2 + 2`. It does not start if there is a table named `busy`.
// It calls SQLite as others do, through the table that it gets. The macros of Apple's header would not.
#include <stddef.h>
#include <sqlite3ext.h>

static const sqlite3_api_routines *api;

static void answer(sqlite3_context *ctx, int n, sqlite3_value **v) {
    (void)n;
    api->result_int64(ctx, api->value_int64(v[0]) * 2 + 2);
}

int START(sqlite3 *db, char **why, const sqlite3_api_routines *given) {
    api = given;
    if (api->table_column_metadata(db, "main", "busy", NULL, NULL, NULL, NULL, NULL, NULL) == SQLITE_OK) {
        *why = api->mprintf("%s", "there is a table already");
        return SQLITE_ERROR;
    }
    return api->create_function(db, "answer", 1, SQLITE_UTF8, NULL, answer, NULL, NULL);
}
