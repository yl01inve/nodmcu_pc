# Minimal Unix — bytecode program image (UNIX_VM)

`exec(path, argv)` loads a **program image** from the file system and runs it.
Because a native `a.out` loader is out of scope (UNIX_DEF §4), the image is a
small documented bytecode (this is the "interpreter" model; the *program* is the
file — swapping the file swaps the program).

## Image layout (a program file)

```
byte 0 : 0xE1           magic
byte 1 : 0x00           version
byte 2 : code ...        PC starts at address 2
      : data ...        inline constants (strings) live in [0,256)
```
`exec` copies the whole image into the process' 512-byte data memory at address 0,
zeros the scratch region [256,512), sets PC = 2, and runs.

## Memory map of a running process

| range | use |
|-------|-----|
| `0 .. 255` | program image (code + inline constants) |
| `256 .. 383` | kernel "read/name" buffer |
| `384 .. 447` | program locals |
| `448 .. 511` | kernel "argv" buffer |

## Value stack

Separate from memory; 32-bit signed values; depth 64.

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

## Included programs

`/bin/echo`, `/bin/cat`, `/bin/ls` are assembled from `asm_progs.py` into
`vmprogs.h`. They demonstrate: argv copying, staged read/write loops over fds
(so pipes work on them), and directory enumeration — all as **files loaded by exec**.
