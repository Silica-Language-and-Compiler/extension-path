# The extension-path Specification

## Related Documents

| Document | Purpose |
|----------|---------|
| [README.md](README.md) | What the extension is, how to build, test and release it |
| [silica.bom](silica.bom) | The bill of materials: name, version, supported compilers and targets, exported modules, dependencies |
| Silica language specification (`silica spec --path`) | The language itself. This document cites it as "Silica §N.M" |
| FFI wrapper specification (`silica_ffi_wrapper_specification.md` in `silica spec --path`) | `dangerous_*` modules, FFI workers, taint and `recreate`. Cited as "FFI §N.M" |

---

## How to Read This Document

- §1 says what the extension is for and what it needs. **Read §1.4 before building**: a project that installs this extension needs one symbolic link.
- §2 lists every module you may `use`. §3 describes the worker protocol and the shapes it passes around. §4 lists every function, with its exact signature, effects and failure behaviour. Code that calls a function not listed in §4 is wrong.
- §5 says which parts are foreign (C) code and what that means for your program's module names and handlers.
- §9 lists what must not be done. Check generated code against it.
- Signatures are written as Silica declares them. A call from another module is qualified with `@` (Silica §2.2.4, §19.3): `path@join("usr", "lib")`.

---

## 1. Introduction

### 1.1 Overview

`extension-path` gives Silica programs the operating-system path tools the language does not have yet:

- **`path`**: pure manipulation of path strings (join, basename, dirname, extension, normalize, components). No effects, no file-system access, usable anywhere.
- **`path_fs`** and **`dangerous_path_fs`**: questions about the file system: the contents of a directory, a file's or directory's metadata (kind, permissions, size, owner, times, inode, link target), whether a path exists, the real path, the current directory, the home directory, user and group names, and two facts about the process's surroundings that a file-listing tool needs: whether standard output is a terminal and how wide it is, and the local time zone's offset from UTC at given times. These go through a small C wrapper, because Silica has no built-in for reading directories or file metadata (Silica §5.2.4 is not implemented).

### 1.2 Design Principles

- **Pure where possible**: everything that can be done on text alone is in `path`, with no effects and no FFI.
- **One C entry point**: the C wrapper exposes two symbols (`silica_path_op`, `silica_path_take`). All file-system work is one worker arm, so the foreign surface is small and easy to audit.
- **Read-only**: no operation changes the file system. Nothing creates, removes, renames or writes.
- **One recreate per reply**: every reply is a single string, so the receiving handler re-creates exactly one value (§5.3) before decoding it with pure functions.
- **Binary safe**: file names are carried as their exact bytes. A name need not be UTF-8; nothing is escaped or decoded.
- **Fail soft, never fail silent**: an operating-system error is a reply with `ok: false`, the `errno` value and its text (§7). Nothing crashes the caller.

### 1.3 Supported Compilers and Targets

| Item | Value |
|------|-------|
| Oldest compiler release tested | 999888 |
| Host targets | `macos-applesilicon`, `linux-aarch64`, `linux-x86_64` |
| Board targets | `path` only. `path_fs`/`dangerous_path_fs` need a POSIX host (`opendir`, `lstat`, `getpwuid`) |
| C toolchain | The `silica` CLI compiles `silica_path.c` with the target's C compiler on the first build |
| Dependencies | None |

### 1.4 Installation

#### 1.4.1 Installing with the CLI

```bash
silica install path              # the latest release, into ./ext/path/ (the CLI drops the extension- prefix)
silica install path -v v0.1.0    # a given release
```

#### 1.4.2 The C wrapper

The C wrapper and its sidecar install with the modules, into `ext/path/dangerous_exposure_source/path/`. The `silica` CLI finds an installed extension's `dangerous_exposure_source/` in `ext/` by itself (FFI §14.1: a library keeps its sidecars beside its modules), builds `libsilica_path.a` from the C file and links it in. There is nothing to set up: `silica install path`, then `use dangerous_path_fs;`.

A file of the same path in the project's own `dangerous_exposure_source/` takes the place of the extension's, for example a patched `silica_path.c`.

A `silica` CLI from before it looked in `ext/` fails with `E4030 sidecar file not found: dangerous_exposure_source/path/silica_path_wrapper.meta`. Run `silica update`, or with that CLI add one link in the project root:

```bash
mkdir -p dangerous_exposure_source
ln -s ../ext/path/dangerous_exposure_source/path dangerous_exposure_source/path
```

Programs that use only `path` need neither.

#### 1.4.3 Module Resolution

A folder build compiles every `.silica` file under the project folder, `ext/` included, so after installation `use path;`, `use path_fs;` and `use dangerous_path_fs;` resolve with no further setup. Module names come from file names (Silica §19.1.1); a project must not have its own modules named `path`, `path_fs` or `dangerous_path_fs`.

---

## 2. Modules

### 2.1 Module Summary

| Module | Purpose | Effects inside | Section |
|--------|---------|----------------|---------|
| `path` | Pure path-string manipulation | `mem(normal)`, `transport` (internal) | §2.2, §4.1 |
| `path_fs` | Ask the worker, decode its replies, format metadata | `concurrency`, `mem(normal)`, `transport` (internal) | §2.3, §4.2 |
| `dangerous_path_fs` | The FFI worker that runs the C wrapper | `external_danger`, `concurrency` | §2.4, §6 |

"Effects inside" are declared by sequence blocks inside the functions. A caller needs no effect of its own to call `path` or the decoders of `path_fs`; `path_fs@request` casts, so call it where a cast is allowed.

### 2.2 `path`

#### 2.2.1 Purpose

POSIX path strings, handled lexically: the separator is `/`, and no function looks at the file system.

#### 2.2.2 Exports

| Export | Signature | Can fail |
|--------|-----------|----------|
| `join/2` | `fn join(a: string, b: string) -> string` | no |
| `join_all/1` | `fn join_all(parts: List[string, mem(normal)]) -> string` | no |
| `basename/1` | `fn basename(p: string) -> string` | no |
| `dirname/1` | `fn dirname(p: string) -> string` | no |
| `extension/1` | `fn extension(p: string) -> string` | no |
| `stem/1` | `fn stem(p: string) -> string` | no |
| `with_extension/2` | `fn with_extension(p: string, ext: string) -> string` | no |
| `is_absolute/1` | `fn is_absolute(p: string) -> boolean` | no |
| `components/1` | `fn components(p: string) -> List[string, mem(normal)]` | no |
| `normalize/1` | `fn normalize(p: string) -> string` | no |

#### 2.2.3 Dependencies

None.

### 2.3 `path_fs`

#### 2.3.1 Purpose

The client side of the file-system queries: send a request to the worker, and decode the re-created reply into Silica values.

#### 2.3.2 Exports

| Export | Signature |
|--------|-----------|
| `request/4` | `fn request(op: atom, reply_to: actor_ref, id: int64, arg: string) -> boolean` |
| `decode/1` | `fn decode(raw: string) -> Reply` (§3.3) |
| `names/1` | `fn names(body: string) -> List[string, mem(normal)]` |
| `entries/1` | `fn entries(body: string) -> List[Entry, mem(normal)]` (§3.4) |
| `entry/1` | `fn entry(body: string) -> Entry` |
| `text/1` | `fn text(body: string) -> string` |
| `number/1` | `fn number(body: string) -> int64` |
| `numbers/1` | `fn numbers(body: string) -> List[int64, mem(normal)]` |
| `decimal/1` | `fn decimal(n: int64) -> string` |
| `times_arg/1` | `fn times_arg(times: List[int64, mem(normal)]) -> string` |
| `mode_string/2` | `fn mode_string(kind: atom, mode: int64) -> string` |
| `kind_letter/1` | `fn kind_letter(kind: atom) -> string` |
| `is_hidden/1` | `fn is_hidden(name: string) -> boolean` |
| `error_name/1` | `fn error_name(body: string) -> string` |
| `stat/1` | `fn stat(body: string) -> Stat` (§3.6) |
| `stats/1` | `fn stats(body: string) -> List[Stat, mem(normal)]` |
| `stat_at/2` | `fn stat_at(body: string, pos: int64) -> { stat: Stat, next: int64 }` |
| `identity/1` | `fn identity(body: string) -> string` |
| `kinds/1` | `fn kinds(body: string) -> List[{ name: string, kind: atom }, mem(normal)]` |
| `kinds_start/1` | `fn kinds_start(body: string) -> int64` |
| `kind_at/2` | `fn kind_at(body: string, pos: int64) -> { name: string, kind: atom, next: int64 }` |

`Reply`, `Entry` and `Stat` stand for the inline record types written out in §3.3, §3.4 and §3.6. Silica has no type aliases (Silica §3.4.2): write the full inline type in your code.

#### 2.3.3 Dependencies

None. It casts to the worker by its registered name (§3.1), so it never names `dangerous_actor_ref`, and it is not a `dangerous_*` module.

### 2.4 `dangerous_path_fs`

#### 2.4.1 Purpose

The FFI worker behaviour (FFI §4.4, §4.6 "Library workers"). Install it once; never call it.

#### 2.4.2 Exports

| Export | Signature |
|--------|-----------|
| `worker/2` | `fn worker(msg: (:path_request, atom, actor_ref, int64, string), state: int64) -> (:no_reply, int64)` |

#### 2.4.3 Foreign code

`dangerous_exposure_source/path/silica_path.c` and its sidecar `silica_path_wrapper.meta` (`link_library: "silica_path"`). The CLI builds `libsilica_path.a` from the C file for the build's target.

---

## 3. The Worker Protocol, Types and Shapes

### 3.1 Installing the Worker

Spawn the worker once, registered under the name `:dangerous_path_worker`; `path_fs@request` sends to that name:

```silica
_w: dangerous_actor_ref <- spawn_dangerous_registered(0, dangerous_path_fs@worker, :dangerous_path_worker, stack_policy(0, :release_on_return), state_policy(:keep_state_area));
```

The spawn site must declare `concurrency` and must not declare `external_danger` (FFI §4.4). The worker's state is the number of requests it has served. One worker serves any number of clients; requests are answered in the order they arrive.

### 3.2 Requests

```silica
path_fs@request(op, reply_to, id, arg)   // sends (:path_request, op, reply_to, id, arg)
```

`id` is yours: it comes back in the reply, so one handler can tell replies apart. `arg` is a path, except where the table says otherwise. A relative path is resolved against the process's current directory.

| `op` | `arg` | `value` on success | Payload (`body`) | Decode with |
|------|-------|-------------------|------------------|-------------|
| `:list` | directory | number of entries | the names, sorted by byte order, without `.` and `..` | `names/1` |
| `:list_info` | directory | number of entries | one entry per name (§3.4), sorted by name, symbolic links not followed | `entries/1` |
| `:info` | path | 1 | the entry of the path itself, links not followed (`lstat`); `name` is `arg` | `entry/1` |
| `:info_follow` | path | 1 | the entry of what the path names, links followed (`stat`) | `entry/1` |
| `:exists` | path | 1 when it exists (links followed), 0 when not | empty | `value` |
| `:real_path` | path | 1 | the absolute path, every link, `.` and `..` resolved | `text/1` |
| `:read_link` | symbolic link | 1 | the link's target, as stored | `text/1` |
| `:cwd` | unused (`""`) | 1 | the current working directory | `text/1` |
| `:home` | unused (`""`) | 1 | `$HOME`, or the current user's home directory | `text/1` |
| `:user_name` | a uid in decimal | 1 | the login name, `""` when there is none | `text/1` |
| `:group_name` | a gid in decimal | 1 | the group name, `""` when there is none | `text/1` |
| `:terminal` | a file descriptor in decimal (`""` means 1, standard output) | 1 when it is a terminal, 0 when not | the width in columns: the terminal's window size, else `$COLUMNS` when it is a positive number, else 0 | `number/1` |
| `:utc_offsets` | times, in seconds since the Unix epoch, in decimal, separated by spaces (`times_arg/1`) | the number of times | one number per time, in order: the local time zone's offset from UTC at that time, in seconds east of UTC, daylight saving time included (`tm_gmtoff`) | `numbers/1` |
| `:stat` | path | 1 | the stat (§3.6) of the path itself, links not followed | `stat/1` |
| `:stat_follow` | path | 1 | the stat of what the path names, links followed | `stat/1` |
| `:stat_both` | path | 2 | the stat of `:stat`, then that of `:stat_follow`. The second has kind `:missing` when the path is a link that leads nowhere | `stat_at/2`, `stats/1` |
| `:list_stat` | directory | number of entries | the directory's own stat, then one per entry, sorted by name, links not followed | `stat_at/2`, `stats/1` |
| `:list_stat_follow` | directory | number of entries | the same, links followed; a link that leads nowhere is shown as itself, a `:symlink` | `stat_at/2`, `stats/1` |
| `:list_kinds` | directory | number of entries | the directory's identity, then each entry's name and kind, sorted by name, links not followed | `identity/1`, `kind_at/2`, `kinds/1` |
| `:list_kinds_follow` | directory | number of entries | the same, links followed; a `:symlink` is one that leads nowhere | `identity/1`, `kind_at/2`, `kinds/1` |
| `:writable` | path | 1 when the process's effective user may write to it, 0 when not (permission, a read-only file system, or a running program) | empty | `value` |

When `:stat` or an op after it in the table fails, `body` is not empty: it holds the name of the `errno`, read with `error_name/1` (§7.3).

Which listing to ask for: `:list` for names; `:list_kinds` to walk a tree, since it knows folders from files and gives the identity that detects loops, usually without examining each entry; `:list_stat` when every entry's size, mode or times are needed; `:list_info` for `ls -l`, which also wants owner names and link targets.

`:user_name` and `:group_name` take their id, and `:utc_offsets` its times, as decimal text: build it with `decimal/1` and `times_arg/1` (Silica has no `int_to_string` yet). A malformed number is answered with `ok: false` and `EINVAL`.

The local time of a file's `modified` time is `modified + offset`, with the offset `:utc_offsets` gives for that time. Ask once for every time you will show, in one request: offsets change at daylight-saving transitions, so one offset for a whole folder can be an hour off. The time zone is the process's (`TZ`, else the system's).

Any other atom is answered with `ok: false`, `op: :unknown`.

### 3.3 Replies

The worker answers every request with one cast to `reply_to`:

```silica
(:path_reply, string)
```

The string is external-danger-touched (§5.3). Re-create it in the handler, then decode it:

```silica
rc: (:ok, string) | (:rejected, atom) <- recreate(raw, { max_bytes: 16777216 });
```

`path_fs@decode` returns:

```silica
{ id: int64, op: atom, ok: boolean, error_code: int64, error_text: string, value: int64, body: string }
```

| Field | Meaning |
|-------|---------|
| `id` | the request's `id`; `-1` when the reply did not decode |
| `op` | the request's op, or `:unknown` |
| `ok` | `true` when the operation succeeded |
| `error_code` | `0`, an `errno` value (platform-specific numbers), or a wrapper code (§7.2) |
| `error_text` | the error's text (`strerror`), `""` when `ok` |
| `value` | per op (§3.2) |
| `body` | the payload, for the decoder named in §3.2 |

### 3.4 Entries

`entries/1` and `entry/1` return records of this shape (15 fields):

```silica
{ name: string, kind: atom, mode: int64, size: int64, links: int64, uid: int64, gid: int64, user: string, group: string, modified: int64, accessed: int64, changed: int64, inode: int64, blocks: int64, target: string }
```

| Field | Meaning |
|-------|---------|
| `name` | the entry's name (`:list_info`), or the path asked about (`:info`, `:info_follow`) |
| `kind` | `:file`, `:dir`, `:symlink`, `:fifo`, `:socket`, `:char_device`, `:block_device` or `:unknown` |
| `mode` | permission bits, `st_mode & 07777` (setuid 2048, setgid 1024, sticky 512, then rwx for owner, group, other) |
| `size` | size in bytes |
| `links` | number of hard links |
| `uid`, `gid` | owner and group ids |
| `user`, `group` | their names, `""` when the id has no name |
| `modified`, `accessed`, `changed` | `st_mtime`, `st_atime`, `st_ctime`: whole seconds since the Unix epoch |
| `inode` | inode number |
| `blocks` | allocated 512-byte blocks |
| `target` | the link target for a `:symlink`, else `""` |

An entry that vanished between `readdir` and `lstat`, or that could not be examined, has kind `:unknown` and every number 0.

### 3.5 Wire Format

For reference; use the decoders rather than parsing it yourself. A reply is a run of fields, each `<decimal length>:<bytes>`. The header has six fields: `id op tag value error_code error_text` (op as its number, tag 0 ok, 1 error). The payload follows: one field per name for `:list`; 15 fields per entry, in the order of §3.4, with `kind` as one letter (`f d l p s c b u`), for `:list_info`, `:info` and `:info_follow`; one field for the text ops; one decimal field for `:terminal`; one decimal field per time for `:utc_offsets`; nothing for `:exists` and `:writable`; 16 fields per stat, in the order of §3.6, for `:stat`, `:stat_follow`, `:stat_both`, `:list_stat` and `:list_stat_follow`, with `!` as the kind letter of `:missing`; for `:list_kinds` and `:list_kinds_follow`, a field for the identity and one per entry, its kind letter followed by its name. A failed `:stat` or later op has one field, the errno's name.

### 3.6 Stats

`stat/1`, `stats/1` and `stat_at/2` give records of this shape (16 fields):

```silica
{ name: string, kind: atom, mode: int64, size: int64, links: int64, uid: int64, gid: int64, dev: int64, ino: int64, identity: string, rdev: int64, modified_ns: int64, accessed_ns: int64, changed_ns: int64, blocks: int64, error: string }
```

| Field | Meaning |
|-------|---------|
| `name` | the path asked about; in a listing the entry's name, and for the directory itself the path asked about |
| `kind` | as in §3.4, or `:missing` when the path could not be examined |
| `mode`, `size`, `links`, `uid`, `gid`, `blocks` | as in §3.4 |
| `dev`, `ino` | device and inode numbers |
| `identity` | `"<dev>:<ino>"`. Two paths name the same file exactly when their identities are equal and not `""` |
| `rdev` | the device a device file stands for |
| `modified_ns`, `accessed_ns`, `changed_ns` | times in nanoseconds since the Unix epoch |
| `error` | `""`, or for `:missing` the errno's name (§7.3). The numbers are then 0 and `identity` is `""` |

Unlike an entry (§3.4), a stat has no owner names and no link target: ask `:user_name`, `:group_name` and `:read_link` for those.

---

## 4. Functions

### 4.1 `path`

#### 4.1.1 `path@join/2`

```silica
fn join(a: string, b: string) -> string
```

1. When `b` is absolute (starts with `/`), the result is `b`, as a shell resolves it.
2. When `a` is empty, the result is `b`.
3. When `a` ends with `/`, the result is `a` followed by `b`; otherwise `a`, `/`, `b`.

`join("usr", "lib")` is `"usr/lib"`; `join("/usr/", "lib")` is `"/usr/lib"`; `join("/usr", "/etc")` is `"/etc"`; `join("usr", "")` is `"usr/"`. Effects: none. Cannot fail.

#### 4.1.2 `path@join_all/1`

```silica
fn join_all(parts: List[string, mem(normal)]) -> string
```

The parts joined left to right with `join/2`, starting from `""`. An empty list gives `""`. Cannot fail.

#### 4.1.3 `path@basename/1`

```silica
fn basename(p: string) -> string
```

The last component, with trailing slashes ignored, as `basename(1)` gives it: `"/usr/lib/libc.so"` → `"libc.so"`, `"/usr/lib/"` → `"lib"`, `"/"` → `"/"`, `""` → `""`. Cannot fail.

#### 4.1.4 `path@dirname/1`

```silica
fn dirname(p: string) -> string
```

Everything before the last component, as `dirname(1)` gives it: `"/usr/lib"` → `"/usr"`, `"/usr"` → `"/"`, `"lib"` → `"."`, `"/"` → `"/"`, `"a/b/"` → `"a"`, `"a//b"` → `"a"`, `""` → `"."`. Cannot fail.

#### 4.1.5 `path@extension/1`

```silica
fn extension(p: string) -> string
```

The extension of `basename(p)`, dot included: from its last `.`, unless that dot is its first byte. `"a/report.tar.gz"` → `".gz"`; `".profile"`, `"Makefile"`, `"."` and `".."` → `""`. Cannot fail.

#### 4.1.6 `path@stem/1`

```silica
fn stem(p: string) -> string
```

`basename(p)` without `extension(p)`: `"a/report.tar.gz"` → `"report.tar"`, `".profile"` → `".profile"`. Cannot fail.

#### 4.1.7 `path@with_extension/2`

```silica
fn with_extension(p: string, ext: string) -> string
```

`p` with the extension of its last component replaced by `ext`. Give `ext` with its dot, or `""` to remove the extension. Trailing slashes are dropped. `("a/b.txt", ".md")` → `"a/b.md"`; `("b.txt", "")` → `"b"`; `("/x/notes", ".txt")` → `"/x/notes.txt"`. When the last component is empty, `/`, `.` or `..`, `p` is returned unchanged. Cannot fail.

#### 4.1.8 `path@is_absolute/1`

```silica
fn is_absolute(p: string) -> boolean
```

`true` when `p` starts with `/`. Cannot fail.

#### 4.1.9 `path@components/1`

```silica
fn components(p: string) -> List[string, mem(normal)]
```

The components in order. An absolute path's first component is `"/"`. Empty components and `.` are left out; `..` is kept as it is. `"/usr//./lib/"` → `["/", "usr", "lib"]`; `"a/../b"` → `["a", "..", "b"]`; `""` → `[]`. Cannot fail.

#### 4.1.10 `path@normalize/1`

```silica
fn normalize(p: string) -> string
```

1. Repeated slashes, `.` components and trailing slashes are removed.
2. Each `..` removes the component before it. This is lexical: symbolic links are not followed (use `:real_path`, §3.2, for that).
3. `..` at the root of an absolute path is dropped. Leading `..` of a relative path are kept.
4. An empty result is `"."` for a relative path and `"/"` for an absolute one.

`"/usr//lib/../bin/"` → `"/usr/bin"`; `"a/./b/../../.."` → `".."`; `"/../.."` → `"/"`; `""` → `"."`. Cannot fail.

### 4.2 `path_fs`

#### 4.2.1 `path_fs@request/4`

```silica
fn request(op: atom, reply_to: actor_ref, id: int64, arg: string) -> boolean
```

Casts `(:path_request, op, reply_to, id, arg)` to the worker registered as `:dangerous_path_worker` (§3.1). The result is `true` when the request was queued and `false` when no worker is registered. Effects: `concurrency`, declared inside. The reply arrives later as a cast (§3.3).

#### 4.2.2 `path_fs@decode/1`

```silica
fn decode(raw: string) -> { id: int64, op: atom, ok: boolean, error_code: int64, error_text: string, value: int64, body: string }
```

Decodes a **re-created** reply (§3.3). A string that is not a well-formed reply gives `id: -1`, `ok: false`, `error_code: -1`, `error_text: "malformed reply"`. Cannot crash.

#### 4.2.3 `path_fs@names/1`

```silica
fn names(body: string) -> List[string, mem(normal)]
```

The names of a `:list` body, in the order sent (byte order). It stops at the first malformed field. An empty body gives `[]`.

#### 4.2.4 `path_fs@entries/1`

```silica
fn entries(body: string) -> List[{ name: string, kind: atom, mode: int64, size: int64, links: int64, uid: int64, gid: int64, user: string, group: string, modified: int64, accessed: int64, changed: int64, inode: int64, blocks: int64, target: string }, mem(normal)]
```

The entries of a `:list_info` body (§3.4), sorted by name. It stops at the first malformed entry.

#### 4.2.5 `path_fs@entry/1`

```silica
fn entry(body: string) -> { name: string, kind: atom, mode: int64, size: int64, links: int64, uid: int64, gid: int64, user: string, group: string, modified: int64, accessed: int64, changed: int64, inode: int64, blocks: int64, target: string }
```

The one entry of an `:info` or `:info_follow` body. An empty or malformed body gives `kind: :unknown`, every number 0 and every string `""`. Check `ok` first.

#### 4.2.6 `path_fs@text/1`

```silica
fn text(body: string) -> string
```

The single field of a `:real_path`, `:read_link`, `:cwd`, `:home`, `:user_name` or `:group_name` body. An empty body gives `""`.

#### 4.2.7 `path_fs@number/1`

```silica
fn number(body: string) -> int64
```

The single decimal field of a `:terminal` body: the terminal's width in columns, 0 when it is not known. An empty body gives 0. Whether the descriptor is a terminal is the reply's `value`.

#### 4.2.8 `path_fs@numbers/1`

```silica
fn numbers(body: string) -> List[int64, mem(normal)]
```

The decimal fields of a `:utc_offsets` body, in the order of the times asked about. It stops at the first malformed field. An empty body gives `[]`.

#### 4.2.9 `path_fs@decimal/1`

```silica
fn decimal(n: int64) -> string
```

`n` in decimal, with a leading `-` when it is negative: `0` → `"0"`, `-42` → `"-42"`. The argument of `:user_name` and `:group_name`. The most negative `int64` gives `"0"`. Cannot fail.

#### 4.2.10 `path_fs@times_arg/1`

```silica
fn times_arg(times: List[int64, mem(normal)]) -> string
```

The argument of `:utc_offsets` for these times: each one in decimal, each preceded by a space. `[0, 1700000000]` → `" 0 1700000000"`; `[]` → `""` (which asks for no offsets). Cannot fail.

#### 4.2.11 `path_fs@mode_string/2`

```silica
fn mode_string(kind: atom, mode: int64) -> string
```

The ten letters `ls -l` shows: the kind letter (`kind_letter/1`), then `rwx` for owner, group and other. Setuid and setgid show as `s` (or `S` without execute), and sticky as `t` (or `T`). `(:dir, 493)` → `"drwxr-xr-x"`; `(:file, 2541)` → `"-rwsr-xr-x"`; `(:dir, 1023)` → `"drwxrwxrwt"`.

#### 4.2.12 `path_fs@kind_letter/1`

```silica
fn kind_letter(kind: atom) -> string
```

`-` for `:file`, `d` for `:dir`, `l` for `:symlink`, `p` for `:fifo`, `s` for `:socket`, `c` for `:char_device`, `b` for `:block_device`, and `?` for anything else.

#### 4.2.13 `path_fs@is_hidden/1`

```silica
fn is_hidden(name: string) -> boolean
```

`true` when `name` starts with `.`, the names `ls` leaves out without `-a`.

#### 4.2.14 `path_fs@error_name/1`

```silica
fn error_name(body: string) -> string
```

The errno's name from the body of a failed `:stat` or later op: `"ENOENT"`, `"EACCES"` and so on (§7.3). `""` for a body that is empty, as a failed older op's is. Call it only when `ok` is `false`.

#### 4.2.15 `path_fs@stat/1`

```silica
fn stat(body: string) -> Stat
```

The first stat (§3.6) of a body: the answer to `:stat` or `:stat_follow`, or the directory's own from `:list_stat`. Kind `:missing` with `error` `""` when the body does not hold one.

#### 4.2.16 `path_fs@stats/1`

```silica
fn stats(body: string) -> List[Stat, mem(normal)]
```

Every stat of a body, in order. For `:list_stat` the first is the directory's own. About 2.5 µs each.

#### 4.2.17 `path_fs@stat_at/2`

```silica
fn stat_at(body: string, pos: int64) -> { stat: Stat, next: int64 }
```

The stat at position `pos` of a body, and the position of the one after it. The first is at 0. `next` is `-1` when there is no stat at `pos`, so a loop is: get one, stop if `next < 0`, use it, go on from `next`. An actor that handles one entry at a time keeps the body and a position in its state instead of a list.

#### 4.2.18 `path_fs@identity/1`

```silica
fn identity(body: string) -> string
```

The identity (§3.6) of the directory itself, from a `:list_kinds` or `:list_kinds_follow` body.

#### 4.2.19 `path_fs@kinds/1`

```silica
fn kinds(body: string) -> List[{ name: string, kind: atom }, mem(normal)]
```

The entries of a `:list_kinds` or `:list_kinds_follow` body, sorted by name in byte order. `kind` is as in §3.4. 20,000 entries take about 4 ms.

#### 4.2.20 `path_fs@kinds_start/1`

```silica
fn kinds_start(body: string) -> int64
```

The position of the first entry of a `:list_kinds` body, where `kind_at/2` starts (0 holds the identity).

#### 4.2.21 `path_fs@kind_at/2`

```silica
fn kind_at(body: string, pos: int64) -> { name: string, kind: atom, next: int64 }
```

The entry at position `pos` of a `:list_kinds` body, and the position of the one after it, as `stat_at/2` does for stats. `next` is `-1` when there is none at `pos`.

### 4.3 `dangerous_path_fs`

#### 4.3.1 `dangerous_path_fs@worker/2`

```silica
fn worker(msg: (:path_request, atom, actor_ref, int64, string), state: int64) -> (:no_reply, int64)
```

The worker behaviour. Pass it to `spawn_dangerous_registered` (§3.1); never call it. For each request it runs the op in C, then casts `(:path_reply, raw)` to `reply_to`. Effects: `external_danger`, `concurrency`. A C fault inside the call ends the worker, and its failure goes to your registered failure reporter (Silica §15.4.13.4).

---

## 5. Effects and Capabilities

### 5.1 Foreign Code

`dangerous_path_fs` binds two C symbols from `libsilica_path.a`: `silica_path_op` and `silica_path_take` (FFI §3.2). The compiler prints warning `W4001` for each binding on every build that includes the module. This is expected: it marks the FFI boundary.

### 5.2 Module Names

A module that `use`s `dangerous_path_fs` must itself be named `dangerous_*` (FFI §3.1). So must every module that uses that one, up to the program's root module. A program that only uses `path` has no such rule. `path_fs` is not dangerous, but the program that spawns the worker is.

### 5.3 Taint and `recreate`

The reply string comes from C, so it is external-danger-touched (FFI §7.1). It must not reach `device_io` (printing), actor state or an ordinary cast until it is re-created, and `recreate` may be called only in the handler that receives the reply (FFI §7.6, §7.7). Re-create it once, at the top of the `(:path_reply, raw)` arm. After that the decoded values are ordinary pure Silica values.

`max_bytes` is required. A `:list_info` entry costs roughly 100 bytes plus its name and owner names, so 16 MiB covers more than 100,000 entries. A larger reply is rejected as `(:rejected, :too_large)`. The C wrapper itself refuses to build a reply over 64 MiB (§7.2). Do not pass `utf8: true`: file names need not be UTF-8.

### 5.4 Program Requirements

- Register a failure reporter before spawning the worker: `register_failure_reporter` (Silica §15.4.13.4).
- Receive replies in a cast-only behaviour (FFI §4.3).

---

## 6. Actors and Messages

| Actor | Behaviour | Registered as | Receives | Sends |
|-------|-----------|---------------|----------|-------|
| path worker | `dangerous_path_fs@worker` | `:dangerous_path_worker` | `(:path_request, atom, actor_ref, int64, string)` | `(:path_reply, string)` to the request's `reply_to` |

The worker is stateless apart from its request count. It handles one request at a time on its own operating-system thread. A slow file system (network mounts) delays only the worker. To run queries in parallel, spawn more workers under other `dangerous_` names and cast to them yourself with `cast_dangerous_registered`. `path_fs@request` uses `:dangerous_path_worker` only.

---

## 7. Error Handling

### 7.1 Failure Model

Operating-system failures are values: the reply has `ok: false` and carries `error_code` and `error_text`. Nothing in `path` or `path_fs` crashes the caller. A fault inside the C code ends the worker (FFI §15.4.13.5); later requests to the missing worker return `false` from `request`.

### 7.2 Failure Table

| Condition | Reply |
|-----------|-------|
| Path does not exist (except `:exists`) | `ok: false`, `ENOENT` |
| Permission denied | `ok: false`, `EACCES` |
| `:list`/`:list_info` on a file | `ok: false`, `ENOTDIR` |
| `:read_link` on something that is not a link | `ok: false`, `EINVAL` |
| `:user_name`/`:group_name` with a non-numeric `arg` | `ok: false`, `EINVAL` |
| Path contains a NUL byte | `ok: false`, `error_code` 100002 |
| Unknown op | `ok: false`, `op: :unknown`, `error_code` 100001 |
| Reply would exceed 64 MiB | `ok: false`, `error_code` 100003 |
| Reply larger than your `max_bytes` | `recreate` gives `(:rejected, :too_large)` |
| Re-created string is not a reply | `decode` gives `id: -1`, `ok: false` |

`errno` numbers differ between macOS and Linux. Compare `error_name/1` (§7.3) for the ops that give it, else `error_text`, or test `ok` only.

### 7.3 Error Names

A failed `:stat` or later op (§3.2) gives the `errno`'s name, which is the same on every system: `ENOENT ENOTDIR EISDIR EACCES EPERM EEXIST ENOTEMPTY ELOOP ENAMETOOLONG EINVAL EXDEV EROFS ENOSPC EDQUOT EMLINK ETXTBSY EBUSY EIO ENOMEM EMFILE ENFILE EBADF EFBIG EOVERFLOW ENOTSUP ENOSYS ENXIO ENODEV ESTALE ETIMEDOUT`, or `OTHER`. A path with a NUL byte is `EINVAL`. The same names are in the `error` field of a stat.

---

## 8. Examples

### 8.1 Pure Paths

```silica
use path;

fn main() -> atom {
    sequence proc[device_io]
        _: atom <- println(path@join(path@dirname("/srv/app/config.toml"), "data"));   // /srv/app/data
        _: atom <- println(path@normalize("/srv/app/../logs/./today/"))                // /srv/logs/today
    produces
        pure :ok
    end
}
```

### 8.2 Listing a Directory

```silica
module dangerous_listing;

use path_fs;
use dangerous_path_fs;

fn say(s: string) -> atom {
    sequence proc[device_io]
        o: atom <- println(s)
    produces
        pure o
    end
}

fn say_all(xs: List[string, mem(normal)]) -> atom {
    case xs of {
        []: List[string, mem(normal)] -> :ok;
        [h: string, t: List[string, mem(normal)]] -> {
            _: atom <- say(h);
            say_all(t)
        }
    }
}

fn finish(code: int64) -> boolean {
    sequence proc[concurrency]
        r: boolean <- cast_exit(code)
    produces
        pure r
    end
}

fn lister(msg: (:path_reply, string), state: int64) -> (:no_reply, int64) {
    case msg of {
        (:path_reply, raw: string) -> {
            sequence proc[transport]
                rc: (:ok, string) | (:rejected, atom) <- recreate(raw, { max_bytes: 16777216 });
                _: atom <- case rc of {
                    (:ok, text: string) -> say_all(path_fs@names(path_fs@decode(text).body));
                    (:rejected, _why: atom) -> say("reply too large")
                };
                _: boolean <- finish(0)
            produces
                pure (:no_reply, state)
            end
        }
    }
}

fn region_dump_limit() -> int64 {
    0
}

fn reporter(_report: string, state: int64) -> (:no_reply, int64) {
    (:no_reply, state)
}

fn main() -> int64 {
    sequence proc[concurrency, device_io]
        rep: actor_ref <- spawn(0, reporter, stack_policy(0, :release_on_return), state_policy(:keep_state_area));
        _: atom <- register_failure_reporter(rep);
        _w: dangerous_actor_ref <- spawn_dangerous_registered(0, dangerous_path_fs@worker, :dangerous_path_worker, stack_policy(0, :release_on_return), state_policy(:keep_state_area));
        me: actor_ref <- spawn(0, lister, stack_policy(0, :release_on_return), state_policy(:keep_state_area));
        _: boolean <- path_fs@request(:list, me, 1, ".");
        code: int64 <- wait_for_exit()
    produces
        pure code
    end
}
```

`examples/ls/` in this repository is a complete `ls -l` (permissions, owners, sizes, dates, `-a`) built the same way.

### 8.3 Testing Code That Uses the Extension

A test is a `*_test.silica` file whose `main` returns `:ok` (`silica test <folder>`); an actor test ends with `cast_exit(2)`, the status of `:ok`. This repository's tests are in `src/`: `path_test.silica`, `path_fs_test.silica` (pure decoding) and `dangerous_path_fs_test.silica` (the worker against the real file system).

---

## 9. Anti-Patterns (Must Not)

| Must not | Instead |
|----------|---------|
| Print, store or forward the `raw` string of a `(:path_reply, raw)` | `recreate(raw, { max_bytes: N })` first, in that handler (§5.3) |
| Call `recreate` in a helper function | Call it in the handler arm itself; helpers do not clear taint (FFI §7.4) |
| Use `dangerous_path_fs` from a module whose name does not start with `dangerous_` | Name the module `dangerous_<name>` (§5.2) |
| Call `dangerous_path_fs@worker` | Spawn it with `spawn_dangerous_registered(..., :dangerous_path_worker, ...)` (§3.1) |
| Register the worker under another name and use `path_fs@request` | `request` sends to `:dangerous_path_worker` only |
| Read `body` or `value` without checking `ok` | Branch on `ok`; on `false` use `error_text` |
| Compare `error_code` with a fixed errno number | errno numbers are platform-specific; use `error_name/1`, `error_text` or `ok` |
| Expect `path@normalize` to resolve symbolic links | Use the `:real_path` op |
| Pass `utf8: true` to `recreate` | File names may hold any bytes |
| Expect `.` and `..` in `:list` results | They are left out; add them yourself for `ls -a` |
| Copy a module from `ext/` into the project and edit it | Install a new release; a local edit is lost on `silica install` |

---

## 10. Versioning and Compatibility

### 10.1 Version Numbers

Releases are tagged `vMAJOR.MINOR.PATCH`. Every merge into `main` releases the next patch. A release that removes or changes an export, an op or a reply shape raises MAJOR; one that adds an export or an op raises MINOR. The version of an installed copy is in `ext/path/silica.bom`.

### 10.2 Stability of Exports

Every export in §2, every op in §3.2 and the shapes in §3.3 and §3.4 are stable within a major version.

### 10.3 Changelog

| Version | Change |
|---------|--------|
| 0.3.0 | Ops `:stat`, `:stat_follow`, `:stat_both`, `:list_stat`, `:list_stat_follow`, `:list_kinds`, `:list_kinds_follow` and `:writable`, §3.2, with device numbers and identities, nanosecond times (§3.6) and portable error names (§7.3); `path_fs@error_name/1`, `stat/1`, `stats/1`, `stat_at/2`, `identity/1`, `kinds/1`, `kinds_start/1` and `kind_at/2`, §4.2.14–§4.2.21. `:cwd` has no length limit. Earlier exports and ops are unchanged |
| 0.2.0 | Ops `:terminal` (is a descriptor a terminal, and its width) and `:utc_offsets` (the local time zone's offset at given times), §3.2; `path_fs@number/1`, `numbers/1`, `decimal/1` and `times_arg/1`, §4.2.7–§4.2.10. Earlier exports and ops are unchanged. The C wrapper no longer needs a link in the project (§1.4.2) |
| 0.1.0 | First release: `path` (§4.1), `path_fs` (§4.2) and the worker `dangerous_path_fs` (§4.3) with ops `:list :list_info :info :info_follow :exists :real_path :read_link :cwd :home :user_name :group_name` |

---

## Appendix A. Quick Reference

```silica
use path;                     // pure
path@join(a, b)               // -> string                §4.1.1
path@join_all(parts)          // -> string                §4.1.2
path@basename(p)              // -> string                §4.1.3
path@dirname(p)               // -> string                §4.1.4
path@extension(p)             // -> string, ".gz"         §4.1.5
path@stem(p)                  // -> string                §4.1.6
path@with_extension(p, ext)   // -> string                §4.1.7
path@is_absolute(p)           // -> boolean               §4.1.8
path@components(p)            // -> List[string, ...]     §4.1.9
path@normalize(p)             // -> string                §4.1.10

use path_fs;                  // client
use dangerous_path_fs;        // the worker (module must be dangerous_*)
spawn_dangerous_registered(0, dangerous_path_fs@worker, :dangerous_path_worker, ...)   §3.1
path_fs@request(op, me, id, arg)          // -> boolean    §4.2.1
// in the (:path_reply, raw) arm:
recreate(raw, { max_bytes: 16777216 })    //               §5.3
path_fs@decode(text)          // -> Reply                 §4.2.2
path_fs@names(body)           // :list                    §4.2.3
path_fs@entries(body)         // :list_info               §4.2.4
path_fs@entry(body)           // :info, :info_follow      §4.2.5
path_fs@text(body)            // :real_path :read_link :cwd :home :user_name :group_name   §4.2.6
path_fs@number(body)          // :terminal, columns       §4.2.7
path_fs@numbers(body)         // :utc_offsets             §4.2.8
path_fs@decimal(n)            // arg of :user_name :group_name   §4.2.9
path_fs@times_arg(times)      // arg of :utc_offsets      §4.2.10
path_fs@mode_string(kind, mode)   // "drwxr-xr-x"         §4.2.11
path_fs@stat(body)            // :stat :stat_follow       §4.2.15
path_fs@stats(body)           // :list_stat :stat_both    §4.2.16
path_fs@stat_at(body, pos)    // the same, one at a time  §4.2.17
path_fs@identity(body)        // :list_kinds, the folder  §4.2.18
path_fs@kinds(body)           // :list_kinds              §4.2.19
path_fs@kinds_start(body)     // where kind_at starts     §4.2.20
path_fs@kind_at(body, pos)    // the same, one at a time  §4.2.21
path_fs@error_name(body)      // "ENOENT", when not ok    §4.2.14
```
