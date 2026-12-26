# Minimal Unix — Normative Definition

> 這份文件是 `bsd.c`（NodeMCU PC mini-UNIX）的**規範來源（spec）**。
> 原則：**可以小，不可缺**。凡是本文標為 **MUST** 的，實作必須具備且語意相符；
> 標為 **MAY** 的可以省略。未列出的功能不在最小 Unix 的定義內。
>
> This document is the normative spec the firmware is measured against.
> Anything marked **MUST** must be present with the stated semantics; **MAY**
> items are optional. Anything not listed is outside the minimal definition.

---

## 0. 中文導讀

「最小 Unix」不是「功能少的 Unix」，而是**恰好保留那些界定 Unix 的東西**。
一個作業系統若具備本文 §3 全部 MUST 條目，就是一個（小的）完整 Unix；
若缺任何一條，就不是。

最常被誤判為「可以缺」、但其實**不可缺**的是：

1. **`fork()` 的真語意**：新程序是呼叫者的複本，在**同一點**返回，child 得 0、parent 得 pid。
   （把它塌縮成 `spawn` 就不是 fork。）
2. **`exec()` 從檔案載入程式映像**：程式是**檔案系統裡的檔案**，不是編譯進核心的函式。
3. **階層式檔案系統 + 路徑名**：`/`、目錄、`name` 對 `inode` 的映射、`.`/`..`、絕對/相對路徑。
4. **「裝置即檔案」**：tty 等裝置以檔案節點存在（如 `/dev/tty`），用同一組 `open/read/write/close`。
5. **`wait()` 回傳子程序 pid 與結束狀態**。
6. **shell 的 `>`、`<`、`|` 經由 `dup2` 完成**（不是內部緩衝搬移）。
7. **檔案是「帶中介資料的物件」**：每個檔案有型別、**權限位元**、**擁有者 (uid/gid)**、
   **連結計數**與大小，可用 `stat`/`fstat` 取得；`chmod`/`chown`/`umask` 可改變；
   `link` 可建立**硬連結**；`mknod` 可造裝置節點。
8. **`chdir`/`getcwd` 與 `getppid`**：程序有可變的當前目錄與父子關係。

以下的 MAY（特權模式、MMU/記憶體保護、時鐘搶佔、原生 a.out、多使用者/登入、
軟連結、網路）**不是**最小定義的一部分，缺了不算違規。
（注意：**權限位元**與**硬連結**屬於 §3.8，是 MUST，不在此列。）

---

## 1. Sources / authority

The normative content is derived from, and consistent with:

- D. M. Ritchie, K. Thompson, *The UNIX Time-Sharing System*, CACM 17(7):365–375, 1974.
- *UNIX Programmer's Manual*, 7th Ed. (Bell Labs, 1979), §2 (system calls).
- R. Cox, F. Kaashoek, R. Morris, *xv6: a simple, Unix-like teaching operating system*.
- IEEE Std 1003.1 (POSIX.1) — used only to borrow precise wording; the **required
  subset here is strictly smaller** than POSIX.

Where this document says MUST, it is asserting a property that these sources treat
as **defining** of Unix.

---

## 2. Scope

- **MUST**: §3.1–§3.6. These are the defining features of Unix.
- **MAY**: any natural extension (§4 lists common ones explicitly permitted to be absent).
- A conforming system **may be tiny**: a single CPU, a single user, one RAM filesystem,
  no protection, no networking — but the §3 interface and semantics must be exact.

---

## 3. Normative requirements

### 3.1 Processes

A process is the unit of execution. The kernel MUST maintain a process table.

- **fork()** MUST create a new process that is a copy of the calling process
  (same program, same open files, same working directory). After `fork()`:
  - the call MUST return **0 in the child** and the **child's pid in the parent**;
  - **both** continue execution at the instruction after `fork()`.
- **exec(path, argv)** MUST replace the calling process' image with the program
  **read from the file system at `path`**, supplying `argv`. On success it MUST NOT
  return; it MUST start the new program at its entry point with `argv` available.
- **exit(status)** MUST terminate the process; `status` MUST be delivered to the parent.
- **wait(&status)** MUST return the **pid** of a terminated child and store its exit
  status; it MUST block while there are unterminated children and no terminated one;
  it MUST return −1 when the caller has no children.
- **getpid()** MUST return the caller's pid; **getppid()** MUST return the parent's pid.
- The process table MUST be observable (e.g. via a `ps` view) and MUST NOT leak
  entries across create/terminate cycles.

### 3.2 File descriptors and I/O

Each process MUST have a file-descriptor table of small non-negative integers.
Descriptors 0, 1, 2 MUST initially refer to **stdin, stdout, stderr**.

- **open(path, flags)** MUST return the **lowest unused** descriptor referring to the
  named file; flags MUST include read-only / write-only / read-write and
  create / truncate.
- **creat(path)** MUST create (truncating if it exists) and open for writing.
- **close(fd)** MUST release the descriptor.
- **read(fd, buf, n)** MUST transfer up to `n` bytes to `buf`; at end-of-file it MUST
  return 0.
- **write(fd, buf, n)** MUST transfer `n` bytes from `buf`.
- **lseek(fd, off, whence)** MUST reposition a regular file's offset.
- **unlink(path)** MUST remove a name from its directory.
- **dup(fd)** MUST return a new descriptor for the **same open file**;
  **dup2(old, new)** MUST make `new` refer to the same open file as `old`.
- **pipe(fds[2])** MUST create a pipe and return its **read end** and **write end** as
  two descriptors. A pipe MUST be a **byte stream**:
  - bytes are read in the order written;
  - `read` on an empty pipe MUST block while a write end is open, and after all
    write ends are closed the empty pipe MUST signal **EOF**;
  - `write` MUST block while the pipe is full (bounded buffer).
- A descriptor MUST be usable uniformly regardless of whether it refers to a file,
  a pipe, or a device.

### 3.3 File system

- The file system MUST be **hierarchical**, with a single **root directory `/`**.
- A **directory** MUST map **names** to files/inodes (a name is a path component).
- **Path names** MUST be supported: components separated by `/`; absolute paths
  begin at `/`, relative paths begin at the process' current directory; **`.`** and
  **`..`** MUST resolve correctly.
- A file MUST be one of: **regular** (a byte sequence), **directory**, or **special
  (device)**.
- **mkdir(path)** MUST create a directory. **unlink/rmdir** MUST remove names.
- Names MUST be creatable/lookup-able with the same rules as regular files.

### 3.4 Devices — "everything is a file"

- At least the **console tty** MUST exist as a **special file** in the file system
  (e.g. `/dev/tty`).
- `open/read/write/close` on a device node MUST reach the device driver; there MUST
  be no separate API for devices.
- The console tty MUST provide a **canonical line discipline**: typed characters are
  echoed; a line erase (`^H`/`^?`) and line kill (`^U`) MUST work; `read` MUST return
  a completed line.

### 3.5 Signals

The original definition includes process signals; a conforming system MUST provide a
minimal signal facility:

- **signal(sig, handler)** and **kill(pid, sig)** MUST exist.
- At least **SIGINT**, **SIGTERM**, **SIGKILL** MUST be defined; the default action is
  to terminate the process.
- The **tty driver MUST generate SIGINT** when `^C` (0x03) is typed, delivered to the
  foreground process group.

### 3.6 The shell

- The shell MUST be a command interpreter: it reads a line, parses it, and executes
  commands by **fork + exec** of programs **from the file system**, then **wait**.
- It MUST implement, **using `dup2`** (no internal buffering plumbing):
  - output redirection `>`,
  - input redirection `<`,
  - pipelines `|` (each stage is a separate process connected by `pipe()`).
- A program invoked by the shell MUST be loaded from a file via `exec`.
- A shell MAY also provide built-ins (e.g. `cd`, `exit`).

### 3.7 Kernel invariants

- The kernel MUST maintain: an **inode table**, a **system-wide open-file table**,
  and a **per-process descriptor table**, with a **pipe object** per pipe.
- Every requirement above MUST be exercised by **real machine code executing on the
  strict CPU** — no host-side emulation of the semantics.

### 3.8 File metadata, ownership, permissions, and links

A file in Unix is a named object that carries **metadata**, not just bytes.

- **stat(path, &st)** and **fstat(fd, &st)** MUST return a file's metadata:
  **type** (regular / directory / special), **permission bits**, **size**,
  **owner (uid/gid)**, **link count (nlink)**, and **device number**.
- **chmod(path, mode)** MUST change the permission bits (type bits preserved);
  **chown(path, uid, gid)** MUST change the owner; **umask(mask)** MUST exist and
  MUST mask the mode of newly created files.
- The permission model MUST be **enforced**: `open` for read/write and `exec` MUST
  check the caller's read/write/execute bits against the owner / group / other
  triplets. Like Unix, a **superuser (uid 0) MAY bypass** the check.
- **link(old, new)** MUST create a **hard link** — a second directory entry for the
  same inode. The link count MUST increase; **unlink** MUST decrement it and reclaim
  the inode only when the count reaches **zero**.
- **mknod(path, mode, dev)** MUST create a **special (device)** node reachable through
  the ordinary `open/read/write/close` path.
- **chdir(path)** MUST set the process' current working directory, and
  **getcwd(buf)** MUST return its absolute path. These are kernel operations, not
  shell-only conveniences.

---

## 4. Explicitly out of scope (MAY be absent)

Absence of any of the following does **not** disqualify conformance:

- privilege separation (user vs kernel mode), protection, faults;
- an MMU / per-process virtual address spaces;
- preemptive (clock-interrupt) scheduling — cooperative switching is acceptable;
- native `a.out`/ELF loading, shared libraries, dynamic linking;
- multi-user logins, passwords, /etc/passwd authentication, setuid;
- symbolic (soft) links, and more than one file-system (mount);
- mount points, on-disk file systems, a buffer cache;
- networking, sockets, ttys beyond the console, job control;
- floating point, signals beyond §3.5.

---

## 5. Concrete instantiation in this firmware

| Requirement | How `bsd.c` satisfies it |
|---|---|
| §3.1 fork | `sys_fork` copies the caller's stack + register context; child returns 0 |
| §3.1 exec | `k_exec` loads a **bytecode program image** from a file (see below) |
| §3.1 wait/getpid | process table; `k_wait` returns pid + status; `ppid` per process |
| §3.2 fds | per-`Proc` `fd[]` table; system `ofile[]`; `open/close/read/write/lseek/dup/dup2/pipe` |
| §3.3 fs | `itab[]` inodes; directories store `{name, ino}` entries; `path_lookup` handles `/`, `.`, `..` |
| §3.4 devices | `/dev/tty` and `/dev/null` are `T_DEV` inodes → the device switch |
| §3.5 signals | `signal()/kill()`; tty `^C` → SIGINT |
| §3.6 shell | native shell; fork+exec+wait; `>`/`<`/`|` via `dup2` |
| §3.8 stat/fstat | `struct kstat`; `fill_stat`; `stat(1)` builtin; VM `SYS stat/fstat` |
| §3.8 chmod/chown/umask | `mode`/`uid`/`gid` in `Inode`; `perm_ok` enforced on open/read/write/exec, directory search, create/unlink/rename/link (root bypass); `S_IF*`; `seteuid`/`su`/`setuid` can drop privileges |
| §3.8 link | `path_link` adds a second dir entry; `nlink` in `Inode`; `unlink` frees at 0 |
| §3.8 mknod | `k_mknod` creates a `T_DEV` inode (e.g. `/dev/null`) |
| §3.8 chdir/getcwd | `k_chdir`/`k_getcwd`; `cd` calls `chdir`, `pwd` is `/bin/pwd` via `getcwd` |
| §3.7 invariants | all of the above run on the strict Xtensa CPU |

**Program image (bytecode).** Because a native `a.out` loader is explicitly out of
scope (§4), `exec` instantiates "program image" as a small, documented **bytecode**
stored in a file. `exec` reads the file, checks a magic header, and runs the process
under the interpreter with that image. The bytecode ISA and the included programs
(`/bin/echo`, `/bin/cat`, …) are defined in `UNIX_VM.md`.

> Conformance note: the interpreter is part of the kernel; the **program** is the
> file. Swapping a file for another changes the program, exactly as Unix intends.
