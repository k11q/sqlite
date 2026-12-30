# sqlite

SQLite for [Blood](https://blood-lang.org), using the C library that comes with macOS
(`libsqlite3`), so it reads and writes the same files as every other SQLite program.

Early development: the API will change. Tested on macOS with Blood 0.0.25.

## Install

Add this to `package.blood`, then run `blood pkg lock`. `allow_ffi` is needed because the package
calls C.

```blood
deps: [
    Dep { name: "sqlite", source: .Git { url: "https://github.com/k11q/sqlite.git", tag: "v0.4.0" }, allow_ffi: true }
]
```

## Use

```blood
fn print_users(path: str) needs { sqlite.Sys, std.sys.Stdio } fails { sqlite.Error } {
    let db = sqlite.Db.open(path, .ReadOnly)?
    defer db.close()
    let users = db.prepare("select id, name from users where id > ?")?
    defer users.finalize()
    users.bind(1, .Int(10))?
    while users.step()? {
        std.sys.Stdio.eprintln("${users.preview(0, 100)}: ${users.preview(1, 100)}")
    }
}
```

- `Db.open` takes `.ReadOnly`, `.ReadWrite` or `.Create`, and fails if the file is not a database.
- `Stmt.value` reads a whole value. `Stmt.preview` reads only its first bytes, as text.
- `Db.set_time_limit` stops statements that run too long. A `Stopper` stops them from another
  thread.
- `Db.load_extension` loads an extension, although the SQLite of macOS cannot do that itself. It can do everything
  that your program can, so ask the user first. A signed app with the hardened runtime also needs the entitlement
  `com.apple.security.cs.disable-library-validation`.
- Databases can be used in `fork`ed tasks.
- `sqlite.quote_name` makes a table or column name safe to put in SQL.

## Test

```sh
blood test
```
