/*
   Copyright 2026 extension-path contributors

   Licensed under the Apache License, Version 2.0 (the "License");
   you may not use this file except in compliance with the License.
   You may obtain a copy of the License at

       http://www.apache.org/licenses/LICENSE-2.0

   Unless required by applicable law or agreed to in writing, software
   distributed under the License is distributed on an "AS IS" BASIS,
   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   See the License for the specific language governing permissions and
   limitations under the License.
*/

/* The C wrapper of extension-path (the FFI wrapper specification's "Fifi" form).

   Silica reaches the operating system's file-system queries through two symbols:

     silica_path_op(op, path_ptr, path_len) -> { tag, value, error_code }
         runs one operation on one path and keeps its answer (the payload) in a buffer
         of the calling thread. tag 0 is ok, 1 is an error (errno in error_code).
     silica_path_take(id) -> string
         hands the reply to the last operation on this thread to Silica as a malloc'd
         span, which the Silica runtime copies, zeroes and frees: a header of six fields,
         then the payload.

   Every FFI worker actor runs on its own operating-system thread, so the thread-local
   payload belongs to exactly one worker.

   THE REPLY is a run of fields, each written <decimal length>:<bytes>. It is binary
   safe: a file name may hold any byte but '/' and NUL, and nothing in it is escaped.
   Numbers are written as decimal text. The pure Silica module path_fs decodes it.

   The header: id (the caller's request number, given to take), op (the op number), tag
   (0 ok, 1 error), value, error_code (errno, or a wrapper code below), error_text
   (strerror's text, or the wrapper code's; empty when tag is 0). The payload follows,
   by op:

     list         one field per entry: the name
     list_info    15 fields per entry (below), entries sorted by name (byte order)
     info         15 fields for the path itself, symbolic links not followed (lstat)
     info_follow  15 fields for what the path names, symbolic links followed (stat)
     exists       no payload; value 1 when stat succeeds, 0 when the path does not exist
     real_path    one field: the absolute path with every link and . / .. resolved
     read_link    one field: the target of a symbolic link
     cwd          one field: the current working directory (the path argument is unused)
     home         one field: $HOME, or the home directory of the current user
     user_name    one field: the login name of user id <path> ("" when unknown)
     group_name   one field: the name of group id <path> ("" when unknown)
     terminal     one field: the width in columns of the terminal on file descriptor <path>
                  (decimal; "" means 1, standard output): the window size when it is a
                  terminal, else $COLUMNS when that is a positive number, else 0. value is 1
                  when the descriptor is a terminal and 0 when not
     utc_offsets  one field per time in <path> (decimal seconds since the epoch, separated by
                  spaces): the local time zone's offset from UTC at that time, in seconds east
                  of UTC (daylight saving time included). value is the number of times

   The 15 fields of an entry, in order:
     name kind mode size links uid gid user group modified accessed changed inode blocks target
   kind is one letter: f file, d directory, l symbolic link, p fifo, s socket, c character
   device, b block device, u unknown. mode is the permission bits (st_mode & 07777). Times are
   whole seconds since the Unix epoch. blocks counts 512-byte blocks. target is the link
   target for a symbolic link and empty otherwise.

     stat         16 fields (below) for the path itself (lstat)
     stat_follow  16 fields for what the path names (stat)
     stat_both    16 fields as stat, then 16 as stat_follow
     list_stat    16 fields for the folder, then 16 per entry, entries sorted by name (lstat)
     list_stat_follow  the same with links followed; a link that leads nowhere is shown as itself
     list_kinds   one field, the folder's identity, then one per entry: its kind letter and its
                  name, sorted by name. Usually this needs no stat of the entries
     list_kinds_follow  the same with links followed; l is a link that leads nowhere
     writable     no payload; value 1 when this process may write to the path, 0 when not

   When one of these (stat and after) fails, its payload is one field: the errno's name ("ENOENT").

   The 16 fields, in order:
     name kind mode size links uid gid dev ino identity rdev modified accessed changed blocks error
   identity is "<dev>:<ino>". Times are in nanoseconds. When the path could not be examined
   (only in stat_both's second and in a listing), kind is ! and error the errno's name; else
   error is empty.

   The listings leave out "." and "..". value is the number of entries. */

#define _GNU_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <pwd.h>
#include <grp.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <time.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

enum {
    PATH_OP_LIST = 1,
    PATH_OP_LIST_INFO = 2,
    PATH_OP_INFO = 3,
    PATH_OP_INFO_FOLLOW = 4,
    PATH_OP_EXISTS = 5,
    PATH_OP_REAL_PATH = 6,
    PATH_OP_READ_LINK = 7,
    PATH_OP_CWD = 8,
    PATH_OP_HOME = 9,
    PATH_OP_USER_NAME = 10,
    PATH_OP_GROUP_NAME = 11,
    PATH_OP_TERMINAL = 12,
    PATH_OP_UTC_OFFSETS = 13,
    PATH_OP_STAT = 14,
    PATH_OP_STAT_FOLLOW = 15,
    PATH_OP_STAT_BOTH = 16,
    PATH_OP_LIST_STAT = 17,
    PATH_OP_LIST_STAT_FOLLOW = 18,
    PATH_OP_LIST_KINDS = 19,
    PATH_OP_LIST_KINDS_FOLLOW = 20,
    PATH_OP_WRITABLE = 21
};

/* Wrapper-local error codes, beside errno values (which are all positive and small). */
#define SILICA_PATH_EBADOP 100001     /* an op number this wrapper does not know */
#define SILICA_PATH_ENUL 100002       /* the path holds a NUL byte */
#define SILICA_PATH_ETOOBIG 100003    /* the payload would pass SILICA_PATH_MAX_PAYLOAD */

/* The largest payload one operation may build: 64 MiB. */
#define SILICA_PATH_MAX_PAYLOAD ((size_t)64 * 1024 * 1024)

typedef struct silica_path_tagged {
    int64_t tag;
    int64_t value;
    int64_t error_code;
} silica_path_tagged;

typedef struct silica_path_bytes {
    int64_t tag;
    const uint8_t *text_ptr;
    uint64_t text_len;
    int64_t error_code;
} silica_path_bytes;

/* The payload of the last operation on this thread. */
static __thread uint8_t *payload = 0;
static __thread size_t payload_len = 0;
static __thread size_t payload_cap = 0;
static __thread int payload_overflow = 0;

/* The outcome of the last operation on this thread, for the reply header. */
static __thread int64_t last_op = 0;
static __thread int64_t last_tag = 0;
static __thread int64_t last_value = 0;
static __thread int64_t last_error = 0;

static void payload_reset(void) {
    payload_len = 0;
    payload_overflow = 0;
}

static void payload_put(const void *bytes, size_t n) {
    size_t want;
    if (payload_overflow) return;
    if (n > SILICA_PATH_MAX_PAYLOAD - payload_len) { payload_overflow = 1; return; }
    want = payload_len + n;
    if (want > payload_cap) {
        size_t cap = payload_cap ? payload_cap : 4096;
        uint8_t *grown;
        while (cap < want) cap *= 2;
        if (cap > SILICA_PATH_MAX_PAYLOAD) cap = SILICA_PATH_MAX_PAYLOAD;
        grown = (uint8_t *)realloc(payload, cap);
        if (grown == 0) { payload_overflow = 1; return; }
        payload = grown;
        payload_cap = cap;
    }
    memcpy(payload + payload_len, bytes, n);
    payload_len = want;
}

static void field_bytes(const void *bytes, size_t n) {
    char head[32];
    int h = snprintf(head, sizeof head, "%zu:", n);
    payload_put(head, (size_t)h);
    payload_put(bytes, n);
}

static void field_str(const char *s) {
    field_bytes(s, strlen(s));
}

static void field_int(int64_t v) {
    char text[32];
    int n = snprintf(text, sizeof text, "%lld", (long long)v);
    field_bytes(text, (size_t)n);
}

static silica_path_tagged result(int64_t tag, int64_t value, int64_t error_code) {
    silica_path_tagged r;
    r.tag = tag;
    r.value = value;
    r.error_code = error_code;
    return r;
}

static silica_path_tagged ok(int64_t value) {
    if (payload_overflow) {
        payload_reset();
        return result(1, 0, SILICA_PATH_ETOOBIG);
    }
    return result(0, value, 0);
}

static silica_path_tagged fail(int64_t error_code) {
    payload_reset();
    return result(1, 0, error_code);
}

/* The path as a NUL-terminated copy, or 0 (errno set) when it holds a NUL or does not fit. */
static char *c_path(const uint8_t *ptr, uint64_t len) {
    char *s;
    if (len > 0 && memchr(ptr, 0, (size_t)len) != 0) { errno = SILICA_PATH_ENUL; return 0; }
    s = (char *)malloc((size_t)len + 1);
    if (s == 0) { errno = ENOMEM; return 0; }
    if (len > 0) memcpy(s, ptr, (size_t)len);
    s[len] = 0;
    return s;
}

static char kind_letter(mode_t m) {
    if (S_ISREG(m)) return 'f';
    if (S_ISDIR(m)) return 'd';
    if (S_ISLNK(m)) return 'l';
    if (S_ISFIFO(m)) return 'p';
    if (S_ISSOCK(m)) return 's';
    if (S_ISCHR(m)) return 'c';
    if (S_ISBLK(m)) return 'b';
    return 'u';
}

#if defined(__APPLE__)
#define ST_ATIME(st) ((int64_t)(st)->st_atimespec.tv_sec)
#define ST_MTIME(st) ((int64_t)(st)->st_mtimespec.tv_sec)
#define ST_CTIME(st) ((int64_t)(st)->st_ctimespec.tv_sec)
#else
#define ST_ATIME(st) ((int64_t)(st)->st_atim.tv_sec)
#define ST_MTIME(st) ((int64_t)(st)->st_mtim.tv_sec)
#define ST_CTIME(st) ((int64_t)(st)->st_ctim.tv_sec)
#endif

static void field_user(uid_t uid) {
    struct passwd *pw = getpwuid(uid);
    field_str(pw && pw->pw_name ? pw->pw_name : "");
}

static void field_group(gid_t gid) {
    struct group *gr = getgrgid(gid);
    field_str(gr && gr->gr_name ? gr->gr_name : "");
}

/* The 15 fields of one entry. at is the path that was stat'ed (for readlink). */
static void put_entry(const char *name, size_t name_len, const char *at, const struct stat *st) {
    char kind = kind_letter(st->st_mode);
    char target[PATH_MAX];
    ssize_t tn = 0;
    field_bytes(name, name_len);
    field_bytes(&kind, 1);
    field_int((int64_t)(st->st_mode & 07777));
    field_int((int64_t)st->st_size);
    field_int((int64_t)st->st_nlink);
    field_int((int64_t)st->st_uid);
    field_int((int64_t)st->st_gid);
    field_user(st->st_uid);
    field_group(st->st_gid);
    field_int(ST_MTIME(st));
    field_int(ST_ATIME(st));
    field_int(ST_CTIME(st));
    field_int((int64_t)st->st_ino);
    field_int((int64_t)st->st_blocks);
    if (S_ISLNK(st->st_mode)) {
        tn = readlink(at, target, sizeof target);
        if (tn < 0) tn = 0;
    }
    field_bytes(target, (size_t)tn);
}

static int by_name(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static silica_path_tagged do_list(const char *dir, int with_info) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char **names = 0;
    size_t count = 0, cap = 0, i;
    size_t dir_len = strlen(dir);
    int err = 0;
    if (d == 0) return fail(errno);
    for (;;) {
        errno = 0;
        e = readdir(d);
        if (e == 0) { err = errno; break; }
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 64;
            char **grown = (char **)realloc(names, ncap * sizeof *names);
            if (grown == 0) { err = ENOMEM; break; }
            names = grown;
            cap = ncap;
        }
        names[count] = strdup(e->d_name);
        if (names[count] == 0) { err = ENOMEM; break; }
        count++;
    }
    closedir(d);
    if (err == 0 && count > 1) qsort(names, count, sizeof *names, by_name);
    if (err == 0) {
        for (i = 0; i < count; i++) {
            size_t n = strlen(names[i]);
            if (!with_info) {
                field_bytes(names[i], n);
            } else {
                struct stat st;
                char *full = (char *)malloc(dir_len + 1 + n + 1);
                if (full == 0) { err = ENOMEM; break; }
                memcpy(full, dir, dir_len);
                full[dir_len] = '/';
                memcpy(full + dir_len + 1, names[i], n + 1);
                if (lstat(full, &st) == 0) {
                    put_entry(names[i], n, full, &st);
                } else {
                    /* Gone between readdir and lstat, or unreadable: kind u, all numbers 0. */
                    memset(&st, 0, sizeof st);
                    put_entry(names[i], n, full, &st);
                }
                free(full);
            }
        }
    }
    for (i = 0; i < count; i++) free(names[i]);
    free(names);
    if (err != 0) return fail(err);
    return ok((int64_t)count);
}

static silica_path_tagged do_info(const char *p, int follow) {
    struct stat st;
    int r = follow ? stat(p, &st) : lstat(p, &st);
    if (r != 0) return fail(errno);
    put_entry(p, strlen(p), p, &st);
    return ok(1);
}

static int64_t parse_id(const char *s, int *good) {
    char *end = 0;
    long long v;
    errno = 0;
    v = strtoll(s, &end, 10);
    *good = (errno == 0 && end != s && *end == 0 && v >= 0);
    return (int64_t)v;
}

/* ---- stat and the operations after it ---- */

#if defined(__APPLE__)
#define ST_ATIM(st) ((st)->st_atimespec)
#define ST_MTIM(st) ((st)->st_mtimespec)
#define ST_CTIM(st) ((st)->st_ctimespec)
#else
#define ST_ATIM(st) ((st)->st_atim)
#define ST_MTIM(st) ((st)->st_mtim)
#define ST_CTIM(st) ((st)->st_ctim)
#endif

static int64_t nanos(struct timespec t) {
    return (int64_t)t.tv_sec * 1000000000 + (int64_t)t.tv_nsec;
}

/* errno values differ between systems; their names do not. */
static const char *errno_name(int64_t code) {
    switch (code) {
    case ENOENT: return "ENOENT";
    case ENOTDIR: return "ENOTDIR";
    case EISDIR: return "EISDIR";
    case EACCES: return "EACCES";
    case EPERM: return "EPERM";
    case EEXIST: return "EEXIST";
    case ENOTEMPTY: return "ENOTEMPTY";
    case ELOOP: return "ELOOP";
    case ENAMETOOLONG: return "ENAMETOOLONG";
    case EINVAL: return "EINVAL";
    case SILICA_PATH_ENUL: return "EINVAL";
    case EXDEV: return "EXDEV";
    case EROFS: return "EROFS";
    case ENOSPC: return "ENOSPC";
    case EDQUOT: return "EDQUOT";
    case EMLINK: return "EMLINK";
    case ETXTBSY: return "ETXTBSY";
    case EBUSY: return "EBUSY";
    case EIO: return "EIO";
    case ENOMEM: return "ENOMEM";
    case EMFILE: return "EMFILE";
    case ENFILE: return "ENFILE";
    case EBADF: return "EBADF";
    case EFBIG: return "EFBIG";
    case EOVERFLOW: return "EOVERFLOW";
    case ENOTSUP: return "ENOTSUP";
    case ENOSYS: return "ENOSYS";
    case ENXIO: return "ENXIO";
    case ENODEV: return "ENODEV";
    case ESTALE: return "ESTALE";
    case ETIMEDOUT: return "ETIMEDOUT";
    default: return "OTHER";
    }
}

static void field_identity(const struct stat *st) {
    char text[64];
    snprintf(text, sizeof text, "%lld:%llu", (long long)st->st_dev, (unsigned long long)st->st_ino);
    field_str(text);
}

/* The 16 fields. code is 0, or the errno that kept name from being examined. */
static void put_stat(const char *name, const struct stat *found, int code) {
    static const struct stat nothing;
    const struct stat *st = code == 0 ? found : &nothing;
    char kind = code == 0 ? kind_letter(st->st_mode) : '!';
    field_str(name);
    field_bytes(&kind, 1);
    field_int((int64_t)(st->st_mode & 07777));
    field_int((int64_t)st->st_size);
    field_int((int64_t)st->st_nlink);
    field_int((int64_t)st->st_uid);
    field_int((int64_t)st->st_gid);
    field_int((int64_t)st->st_dev);
    field_int((int64_t)st->st_ino);
    if (code == 0) field_identity(st); else field_str("");
    field_int((int64_t)st->st_rdev);
    field_int(nanos(ST_MTIM(st)));
    field_int(nanos(ST_ATIM(st)));
    field_int(nanos(ST_CTIM(st)));
    field_int((int64_t)st->st_blocks);
    field_str(code == 0 ? "" : errno_name(code));
}

static silica_path_tagged do_stat(const char *p, int follow) {
    struct stat st;
    if ((follow ? stat(p, &st) : lstat(p, &st)) != 0) return fail(errno);
    put_stat(p, &st, 0);
    return ok(1);
}

static silica_path_tagged do_stat_both(const char *p) {
    struct stat st;
    if (lstat(p, &st) != 0) return fail(errno);
    put_stat(p, &st, 0);
    put_stat(p, &st, stat(p, &st) == 0 ? 0 : errno);
    return ok(2);
}

/* The letter readdir gives for an entry, or 0 when it does not say (or a link must be followed). */
static char entry_letter(const struct dirent *e, int follow) {
    switch (e->d_type) {
    case DT_REG: return 'f';
    case DT_DIR: return 'd';
    case DT_LNK: return follow ? 0 : 'l';
    case DT_FIFO: return 'p';
    case DT_SOCK: return 's';
    case DT_CHR: return 'c';
    case DT_BLK: return 'b';
    default: return 0;
    }
}

/* Names are kept as "<letter><name>", the letter being a space until it is known. */
static int by_entry_name(const void *a, const void *b) {
    return strcmp(*(char *const *)a + 1, *(char *const *)b + 1);
}

static silica_path_tagged do_list_stat(const char *dir, int kinds_only, int follow) {
    struct stat st;
    struct dirent *e;
    char **names = 0;
    size_t count = 0, cap = 0, i;
    int err = 0;
    DIR *d = opendir(dir);
    if (d == 0) return fail(errno);
    if (fstat(dirfd(d), &st) != 0) { err = errno; closedir(d); return fail(err); }
    if (kinds_only) field_identity(&st); else put_stat(dir, &st, 0);
    for (;;) {
        size_t n;
        char letter;
        errno = 0;
        e = readdir(d);
        if (e == 0) { err = errno; break; }
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 64;
            char **grown = (char **)realloc(names, ncap * sizeof *names);
            if (grown == 0) { err = ENOMEM; break; }
            names = grown;
            cap = ncap;
        }
        n = strlen(e->d_name);
        names[count] = (char *)malloc(n + 2);
        if (names[count] == 0) { err = ENOMEM; break; }
        letter = entry_letter(e, follow);
        names[count][0] = letter ? letter : ' ';
        memcpy(names[count] + 1, e->d_name, n + 1);
        count++;
    }
    if (err == 0 && count > 1) qsort(names, count, sizeof *names, by_entry_name);
    for (i = 0; i < count; i++) {
        char *name = names[i] + 1;
        if (err == 0 && !(kinds_only && names[i][0] != ' ')) {
            int r = fstatat(dirfd(d), name, &st, follow ? 0 : AT_SYMLINK_NOFOLLOW);
            if (r != 0 && follow) r = fstatat(dirfd(d), name, &st, AT_SYMLINK_NOFOLLOW);
            names[i][0] = r == 0 ? kind_letter(st.st_mode) : 'u';
            if (!kinds_only) put_stat(name, &st, r == 0 ? 0 : errno);
        }
        if (err == 0 && kinds_only) field_str(names[i]);
        free(names[i]);
    }
    free(names);
    closedir(d);
    if (err != 0) return fail(err);
    return ok((int64_t)count);
}

static silica_path_tagged do_writable(const char *p) {
    if (faccessat(AT_FDCWD, p, W_OK, AT_EACCESS) == 0) return ok(1);
    if (errno == EACCES || errno == EPERM || errno == EROFS || errno == ETXTBSY) return ok(0);
    return fail(errno);
}

/* The width of the terminal on fd: the window size, else $COLUMNS, else 0. */
static int64_t terminal_columns(int fd, int is_tty) {
    const char *env;
    int good = 0;
    int64_t n;
    if (is_tty) {
        struct winsize ws;
        if (ioctl(fd, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) return (int64_t)ws.ws_col;
    }
    env = getenv("COLUMNS");
    if (env == 0 || env[0] == 0) return 0;
    n = parse_id(env, &good);
    return (good && n > 0) ? n : 0;
}

static silica_path_tagged do_terminal(const char *arg) {
    int good = 1;
    int64_t fd = arg[0] == 0 ? 1 : parse_id(arg, &good);
    int is_tty;
    if (!good || fd > INT_MAX) return fail(EINVAL);
    is_tty = isatty((int)fd) ? 1 : 0;
    field_int(terminal_columns((int)fd, is_tty));
    return ok(is_tty);
}

/* One offset per time in arg: decimal seconds (an optional '-') separated by spaces. */
static silica_path_tagged do_utc_offsets(const char *arg) {
    const char *s = arg;
    int64_t count = 0;
    tzset();
    for (;;) {
        char *end = 0;
        long long secs;
        time_t t;
        struct tm tm;
        while (*s == ' ') s++;
        if (*s == 0) break;
        errno = 0;
        secs = strtoll(s, &end, 10);
        if (errno != 0 || end == s || (*end != ' ' && *end != 0)) return fail(EINVAL);
        t = (time_t)secs;
        if (localtime_r(&t, &tm) == 0) return fail(errno ? errno : EINVAL);
        field_int((int64_t)tm.tm_gmtoff);
        count++;
        s = end;
    }
    return ok(count);
}

static silica_path_tagged remember(int64_t op, silica_path_tagged r) {
    if (r.tag != 0 && op >= PATH_OP_STAT && op <= PATH_OP_WRITABLE) {
        payload_reset();
        field_str(errno_name(r.error_code));
    }
    last_op = op;
    last_tag = r.tag;
    last_value = r.value;
    last_error = r.error_code;
    return r;
}

silica_path_tagged silica_path_op(int64_t op, const uint8_t *path_ptr, uint64_t path_len) {
    silica_path_tagged r;
    char *p;
    payload_reset();
    p = c_path(path_ptr, path_len);
    if (p == 0) return remember(op, fail(errno));
    switch (op) {
    case PATH_OP_LIST:
        r = do_list(p, 0);
        break;
    case PATH_OP_LIST_INFO:
        r = do_list(p, 1);
        break;
    case PATH_OP_INFO:
        r = do_info(p, 0);
        break;
    case PATH_OP_INFO_FOLLOW:
        r = do_info(p, 1);
        break;
    case PATH_OP_EXISTS: {
        struct stat st;
        if (stat(p, &st) == 0) r = ok(1);
        else if (errno == ENOENT || errno == ENOTDIR) r = ok(0);
        else r = fail(errno);
        break;
    }
    case PATH_OP_REAL_PATH: {
        char out[PATH_MAX];
        if (realpath(p, out) == 0) { r = fail(errno); break; }
        field_str(out);
        r = ok(1);
        break;
    }
    case PATH_OP_READ_LINK: {
        char out[PATH_MAX];
        ssize_t n = readlink(p, out, sizeof out);
        if (n < 0) { r = fail(errno); break; }
        field_bytes(out, (size_t)n);
        r = ok(1);
        break;
    }
    case PATH_OP_CWD: {
        char *out = getcwd(0, 0);   /* both systems allocate what it needs */
        if (out == 0) { r = fail(errno); break; }
        field_str(out);
        free(out);
        r = ok(1);
        break;
    }
    case PATH_OP_HOME: {
        const char *h = getenv("HOME");
        if (h == 0 || h[0] == 0) {
            struct passwd *pw = getpwuid(getuid());
            h = (pw && pw->pw_dir) ? pw->pw_dir : 0;
        }
        if (h == 0) { r = fail(ENOENT); break; }
        field_str(h);
        r = ok(1);
        break;
    }
    case PATH_OP_USER_NAME:
    case PATH_OP_GROUP_NAME: {
        int good = 0;
        int64_t id = parse_id(p, &good);
        if (!good) { r = fail(EINVAL); break; }
        if (op == PATH_OP_USER_NAME) field_user((uid_t)id);
        else field_group((gid_t)id);
        r = ok(1);
        break;
    }
    case PATH_OP_TERMINAL:
        r = do_terminal(p);
        break;
    case PATH_OP_UTC_OFFSETS:
        r = do_utc_offsets(p);
        break;
    case PATH_OP_STAT:
        r = do_stat(p, 0);
        break;
    case PATH_OP_STAT_FOLLOW:
        r = do_stat(p, 1);
        break;
    case PATH_OP_STAT_BOTH:
        r = do_stat_both(p);
        break;
    case PATH_OP_LIST_STAT:
    case PATH_OP_LIST_STAT_FOLLOW:
        r = do_list_stat(p, 0, op == PATH_OP_LIST_STAT_FOLLOW);
        break;
    case PATH_OP_LIST_KINDS:
    case PATH_OP_LIST_KINDS_FOLLOW:
        r = do_list_stat(p, 1, op == PATH_OP_LIST_KINDS_FOLLOW);
        break;
    case PATH_OP_WRITABLE:
        r = do_writable(p);
        break;
    default:
        r = fail(SILICA_PATH_EBADOP);
        break;
    }
    free(p);
    return remember(op, r);
}

static const char *error_text(int64_t code) {
    switch (code) {
    case 0: return "";
    case SILICA_PATH_EBADOP: return "unknown path operation";
    case SILICA_PATH_ENUL: return "path contains a NUL byte";
    case SILICA_PATH_ETOOBIG: return "reply larger than 64 MiB";
    default: return strerror((int)code);
    }
}

/* The reply to the last operation on this thread (header, then payload), as the compiler's
   pointer-plus-length string form: a malloc'd span, which the Silica runtime copies into a
   Silica string, zeroes and frees. The payload is consumed: a second take has an empty one. */
silica_path_bytes silica_path_take(int64_t id) {
    silica_path_bytes r;
    uint8_t *body = 0;
    size_t body_len = payload_len;
    uint8_t *span;
    r.tag = 0;
    r.text_ptr = 0;
    r.text_len = 0;
    r.error_code = 0;
    /* Move the payload aside, write the header into the (now empty) buffer, then append it. */
    if (body_len > 0) {
        body = (uint8_t *)malloc(body_len);
        if (body == 0) { r.tag = 1; r.error_code = ENOMEM; return r; }
        memcpy(body, payload, body_len);
    }
    payload_reset();
    field_int(id);
    field_int(last_op);
    field_int(last_tag);
    field_int(last_value);
    field_int(last_error);
    field_str(error_text(last_error));
    if (body_len > 0) payload_put(body, body_len);
    free(body);
    if (payload_overflow) { payload_reset(); r.tag = 1; r.error_code = SILICA_PATH_ETOOBIG; return r; }
    span = (uint8_t *)malloc(payload_len);
    if (span == 0) { payload_reset(); r.tag = 1; r.error_code = ENOMEM; return r; }
    memcpy(span, payload, payload_len);
    r.text_ptr = span;
    r.text_len = (uint64_t)payload_len;
    payload_reset();
    return r;
}
