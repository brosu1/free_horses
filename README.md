# free_horses

An out-of-tree Linux kernel module. On load it prints

```
free_horses is now loaded: the horses are now free
```

and thereafter replaces characters passing through any tty or pty with a
Unicode horse (U+1F40E 🐎) at a 1-in-100 chance per eligible character.

Targets Linux **5.0 – 6.18**, x86_64.

## Status

**Never loaded on any kernel.** It builds warning-free against 6.18.46; every
runtime claim in this file is a design claim until something actually runs it.
See [Unverified](#unverified) before trusting any of it.

## How it works

A kretprobe on `tty_ldisc_receive_buf()`, which sits on the single path out of
the tty flip buffer into the line discipline — so it sees every tty driver and
every pty, and is upstream of echo and line editing, meaning a substituted
horse behaves like a real character.

The entry handler rolls per eligible byte, builds an expanded buffer (a horse is
4 bytes where the original was 1), and rewrites the argument registers. The
return handler maps the line discipline's byte count back to source bytes and
clamps it. The module dereferences no tty structures at all and includes no tty
headers.

A kretprobe rather than ftrace redirection because `kp.symbol_name` resolves the
target itself — no `kallsyms_lookup_name`, which stopped being exported at 5.7 —
and because we never call the original function, only rewrite its arguments,
which removes the recursion hazard an ftrace-redirect hook needs a guard for.
Manual text patching would be worse on both counts: `text_poke*` is unexported,
and CR0 write-protect has been pinned since 5.3.

## What it touches

The reach is wider than "characters you type".

| Carrier | Affected? |
| --- | --- |
| Pipes, FIFOs, sockets, regular files | **No** — different subsystem, no tty layer involved |
| `scp`, `sftp`, `ssh host cmd` | **No** — no pty allocated |
| Hardware tty / serial console / VT | Typed input only; output bypasses the flip buffer |
| Pty — what you type | Yes |
| Pty — **what programs print** | **Yes** |
| PPP, SLIP, N_GSM over a serial tty | Yes, and `printable_only` will not save them |

Pty **output** is the non-obvious one. `pty_write()` is the write op for both
ends of the pair, so a program writing to the slave inserts into the *master's*
flip buffer, which is flushed through `tty_ldisc_receive_buf()` and read by the
terminal emulator. Both directions of every pty pass through the hook.

Because output volume dwarfs typed input, this is far noisier than "1 in 100
characters" suggests. `chance=1` makes an interactive session unreadable in both
directions.

## What is eligible for substitution

A byte is replaced only if it is ordinary text. Three filters:

- **Not inside an escape sequence.** Only the `ESC` introducer of a sequence is
  outside printable ASCII — the `[` of a CSI, its numeric parameters, its final
  letter, an OSC payload are all in `0x20`–`0x7e`. Left arrow is `ESC [ D`: two
  of its three bytes look like ordinary text. Substituting one corrupts the
  sequence, and because the terminal is not decoding UTF-8 in that state, the
  horse's bytes get eaten as sequence bytes and the remainder is orphaned into
  replacement characters that readline then self-inserts into your command line.
  A small ECMA-48 parser (CSI, SS3, OSC/DCS strings, ESC intermediates) runs
  over each buffer and permits substitution only in GROUND state.
- **Never `ESC` itself, and never ≥ `0x80`**, regardless of `printable_only`.
  The first would destroy the introducer the parser exists to protect; the
  second would split a multi-byte character mid-sequence.
- **Printable ASCII `0x20`–`0x7e`** when `printable_only` is set, which
  additionally excludes the C0 controls that carry line editing and job control.

The parser is **buffer-local** — it restarts from GROUND on each call and keeps
no state between them. That is sufficient because a sequence is normally
delivered whole: a terminal writes `\e[D` in one `write()`, and `pty_write()`
inserts all of it into the flip buffer before pushing, so it arrives as a single
`count=3` call.

Known residual: a sequence that straddles a 256-byte flip-buffer chunk boundary
(~1% for a 3-byte sequence), or that arrives over hardware serial where each
byte is its own IRQ, is split across calls. Its tail is then parsed as ordinary
text and can be substituted. Combined with the 1-in-`chance` roll that lands
around 1 in 10⁴ keypresses, against 2 in 10² before the parser existed. Closing
it entirely would need per-tty state keyed on a pointer whose lifetime we are
never told about; not worth it here.

## Build

Requires `CONFIG_KPROBES`, `CONFIG_KRETPROBES` and `CONFIG_KALLSYMS` in the
target kernel. The build asserts all three and stops with a readable error if
any is missing.

```sh
make                        # against the running kernel
make KDIR=~/src/linux-5.4   # against any other kernel build tree
make clean
```

`KDIR` autodetects `/lib/modules/$(uname -r)/build`, then Debian's
`/usr/src/linux-headers-*`, then Fedora's `/usr/src/kernels/*`.

The Makefile builds and cleans. It does not load, unload, install or tail logs.

### NixOS

```sh
nix develop     # exports KDIR; first run downloads the kernel dev output
make
```

The flake is scoped to this machine only — one system, one kernel. Building for
other kernels is the Makefile's job.

### Ubuntu

```sh
apt install build-essential linux-headers-$(uname -r) libelf-dev socat
```

Check `mokutil --sb-state` first. With Secure Boot enabled, kernel lockdown
rejects unsigned modules outright (`Key was rejected by service`) regardless of
anything else. Ubuntu sets `CONFIG_MODULE_SIG=y` but not `MODULE_SIG_FORCE`, so
this is purely a Secure Boot question.

## Parameters

| Param | Perm | Default | Meaning |
| --- | --- | --- | --- |
| `chance` | 0644 | 100 | replace each eligible character with probability 1-in-N |
| `codepoint` | 0444 | 0x1F40E | the horse, encoded to UTF-8 at load |
| `printable_only` | 0644 | true | restrict eligibility to `0x20`–`0x7e`; off still excludes `ESC` and ≥ `0x80` |
| `enabled` | 0644 | true | disarm without `rmmod` |

`codepoint` is read-only because the encoded bytes are built once at load;
runtime writes would race with handlers reading them.

## Loading

This is on the input path of every tty including the console. **Test in a VM.**

Your SSH session is a pty, so the module rewrites the commands you type — at
`chance=100`, a 40-character command has roughly a 1-in-3 chance of picking up a
horse, which makes the sysfs disarm unreliable to type. Arm a dead-man switch
first; it runs from a background shell, not tty input, so it is unaffected:

```sh
( sleep 300; rmmod free_horses ) &
insmod ./free_horses.ko enabled=0
dmesg | tail
grep tty_ldisc_receive_buf /sys/kernel/debug/kprobes/list
echo 1 > /sys/module/free_horses/parameters/enabled
```

Loading with `enabled=0` separates "did the kretprobe register" from "does the
rewrite work". Check `/sys/kernel/debug/kprobes/blacklist` for the symbol first —
blacklisted means registration fails outright. `/sys/kernel/debug/kprobes/enabled`
is a global kill switch worth checking if the module seems inert.

For correctness testing use `chance=1`, which replaces every eligible character
and makes expansion and return-value accounting bugs immediate rather than
one-in-a-hundred.

`insmod` reporting only "invalid module format" almost always means a vermagic
mismatch. Compare `modinfo -F vermagic free_horses.ko` against
`/proc/sys/kernel/osrelease`.

## Portability

There is no version-conditional code. `tty_ldisc_receive_buf` keeps one symbol
name and one register layout `(rdi, rsi, rdx, rcx)` across the whole range; only
its C types widen at 6.5 (`int`→`size_t`, `unsigned char`→`u8`), which costs two
one-line details handled in `free_horses.c`.

The kretprobe API is likewise unchanged — but `struct kretprobe_instance` was
reworked three times in the range (5.11, 5.14, 5.17 rethook). Staying outside
that churn depends on a discipline rule stated at the struct in
`free_horses.c`: **touch only `ri->data`**.

Argument access is by raw register, so this is x86_64-only.

Verifying the range means `make KDIR=…` against each kernel; nothing automates
it. On Ubuntu you can compile-test 5.15 without another machine by `dpkg -x`-ing
a Jammy `linux-headers-5.15.*-generic` deb and pointing `KDIR` at it. Nothing
has exercised the 5.x half yet.

## Gotchas

**`uname -r` lies inside `nix develop`.** nixpkgs puts a shim `uname` on `PATH`
that reports the *target* kernel so kbuild resolves the right tree. Any
`uname`-based version check therefore compares a value against itself and passes
unconditionally. `/proc/sys/kernel/osrelease` cannot be shimmed; use it when you
need the truth. The dev shell prints both versions on entry.

**kbuild does not load the kernel `.config` on the clean path.** The config
assertions are wrapped in `ifdef CONFIG_MODULES` for this reason — without it
every `CONFIG_*` reads as empty during `make clean` and the assertions break it.

## Unverified

Cheap to prove, expensive to get wrong. Do these as an observe-only kretprobe
that changes nothing, before trusting the module:

- **Register writes in a kretprobe `entry_handler` propagate to the callee**
  under `CONFIG_KPROBES_ON_FTRACE`. This is the load-bearing assumption of the
  whole design. Test by rewriting `regs->cx` to `count - 1` and confirming one
  fewer character reaches the reader.
- The argument registers are as documented above — log `rdi/rsi/rdx/rcx` on
  entry and compare `(u32)rcx` against the byte count actually typed.
- `tty_ldisc_receive_buf` is reached for pty input, not just hardware ttys.
- Execution context, with a one-off `WARN_ON(in_atomic())`.
- That the same source really does compile unmodified against a 5.x tree and a
  6.x tree.
- That `KDIR` autodetection works on a non-NixOS layout. Only NixOS has been
  exercised.
- That escape sequences really do arrive whole. Hold an arrow key with
  `chance=2` — if the parser's assumption holds, the line stays empty and no
  replacement characters appear. That is the direct regression test for the
  bug this parser was written for.

## Scope

A prank module. It changes what every program reads from its terminal, and
corrupts anything that parses terminal output — expect scripts, log scrapers,
`script(1)` captures. Not something to leave loaded on a machine doing work that
matters.
