# Minimal Unix — bytecode program image (UNIX_VM)

`exec(path, argv)` loads a **program image** from the file system and runs it.
Because a native `a.out` loader is out of scope (UNIX_DEF §4), the image is a
small documented bytecode (this is the "interpreter" model; the *program* is the
file — swapping the file swaps the program).

## Image layout (a program file)

```
byte 0    : 0xE1            magic
byte 1    : 0x00            version
byte 2..3 : codelen (LE16)
byte 4..5 : datalen (LE16)
byte 6..  : code            (codelen bytes) — PC starts at 0
tail      : init data       (datalen bytes) — copied to data memory [0,datalen)
```

`exec` copies the code into the process' **code memory** (PC = 0), copies the init
data to the low end of its **256-byte data memory**, zeros the rest of data memory,
and runs.

## Memory map of a running process (256-byte data memory, 8-bit addresses)

| range | use |
|-------|-----|
| `0 .. 15`   | inline constants (strings from init data) |
| `16 .. 63`  | program locals |
| `64 .. 191` | kernel "read/name" buffer |
| `192 .. 255`| kernel "argv" buffer (syscall `argv` writes here) |

## Value stack

Separate from memory; 32-bit signed values; depth 48.

## Opcodes

| op | name | operand | effect |
|----|------|---------|--------|
| 0x00 | HALT | – | exit(0) |
| 0x01 | PUSHB | u8 | push imm |
| 0x02 | DROP | – | pop |
| 0x03 | DUP | – | `a`→`a a` |
| 0x04 | SWAP | – | `a b`→`b a` |
| 0x05 | OVER | – | `a b`→`a b a` |
| 0x06 | ADD | – | `a b`→`a+b` |
| 0x07 | SUB | – | `a b`→`a-b` |
| 0x08 | LT | – | `a b`→`(a<b)` (signed) |
| 0x09 | EQ | – | `a b`→`(a==b)` |
| 0x0A | LOAD | – | `addr`→`mem[addr]` |
| 0x0B | STORE | – | `val addr`→`mem[addr]=val` |
| 0x0C | JMP | i16 rel | jump |
| 0x0D | JZ | i16 rel | pop; jump if 0 |
| 0x0E | JNZ | i16 rel | pop; jump if ≠0 |
| 0x0F | SYS | u8 | system call |
| 0x10 | LDL | u8 | push `mem[b]` |
| 0x11 | STL | u8 | pop → `mem[b]` |

Relative jumps are signed, measured from the byte **after** the operand.

## System calls (SYS n)

Arguments are pushed in order (last argument on top); results are pushed.
`fd` 0/1/2 = stdin/stdout/stderr.

| n | name | args → result |
|---|------|---------------|
| 0 | exit | `status` → (never returns) |
| 1 | write | `fd addr len` → bytes |
| 2 | read | `fd addr len` → bytes (0 = EOF) |
| 3 | open | `addr flags` → fd |
| 4 | close | `fd` → 0 |
| 5 | argc | → count |
| 6 | argv | `i dest` → len (copies argv[i] to `mem[dest]`) |
| 7 | getdents | `i dest` → len of name i in cwd, or 0 at end |
| 8 | getpid | → pid |
| 9 | stat | `addr dest` → 0/-1; writes 12 bytes (mode,size,dev,uid,gid,nlink as LE16) to `mem[dest]` |
| 10 | chdir | `addr` → 0/-1 |
| 11 | getppid | → ppid |
| 12 | getcwd | `dest` → len (writes the absolute cwd path to `mem[dest]`) |
| 13 | fstat | `fd dest` → 0/-1; writes the same 12-byte struct as `stat` |
| 14 | access | `addr mode` → 0/-1 (permission check) |
| 15 | errno | → last error number (ENOENT=2, ESRCH=3, EINTR=4, ENOEXEC=8, EBADF=9, ECHILD=10, EACCES=13, EPIPE=32, …) |
| 16 | kill | `pid sig` → 0/-1 (pid 0 = own group, -1 = all, -pgid = group) |
| 17 | signal | `sig handler` → old handler (0=DFL, 1=IGN, ≥2=VM handler PC); SIGKILL→EINVAL |
| 18 | sigreturn | → restores PC/stack saved when a VM handler was entered |
| 19 | getpgrp | → process group id |
| 20 | setpgid | `pid pgid` → 0/-1 (0 means current pid) |
| 21 | fork | → child pid in parent, 0 in child, -1 on error (copies data mem + PC + value stack) |
| 22 | exec | `pathaddr` → (success never returns; starts new image with argc=1, argv[0]=basename) / -1 |
| 23 | wait | `dest` → pid or -1; writes 16-bit LE status to `mem[dest]` |
| 24 | pipe | `dest` → read fd (or -1); writes write fd to `mem[dest]` |
| 25 | dup | `fd` → new fd or -1 |
| 26 | dup2 | `old new` → new fd or -1 |
| 27 | lseek | `fd off whence` → new offset or -1 (ESPIPE on pipes/tty) |
| 28 | unlink | `addr` → 0/-1 |
| 29 | mkdir | `addr` → 0/-1 |
| 30 | rmdir | `addr` → 0/-1 |
| 31 | link | `oldaddr newaddr` → 0/-1 |
| 32 | chmod | `addr mode` → 0/-1 |
| 33 | seteuid | `uid` → 0/-1 (EPERM unless root or uid is real/effective) |
| 34 | geteuid | → effective uid |
| 35 | getuid | → real uid |

A handler is a **VM code offset** (`< codelen`); when a caught signal is pending
the VM delivers it on return to user code by pushing the saved PC/stack, setting
PC to the handler, and resuming execution there. The handler ends with SYS 18
(`sigreturn`). A blocking syscall interrupted by a caught signal returns −1 with
`errno = EINTR` (4). A VM image is validated on exec (`0xE1`, version 0, lengths).

## Included programs

`/bin/echo`, `/bin/cat`, `/bin/ls`, `/bin/pwd` are assembled from `asm_progs.py` into
`vmprogs.h`. They demonstrate: argv copying, staged read/write loops over fds
(so pipes work on them), directory enumeration, and `getcwd` — all as **files loaded
by exec**.
