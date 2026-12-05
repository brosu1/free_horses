# free_horses

An out-of-tree Linux kernel module. On load it prints

```
free_horses is now loaded: the horses are now free
```

characters on ptys get overwritten with 🐎 at a random chance

Targets Linux **5.0 – 6.18**, x86_64

| Carrier | Affected? |
| --- | --- |
| Pipes, FIFOs, sockets, regular files | **No** — different subsystem, no tty layer involved |
| `scp`, `sftp`, `ssh host cmd` | **No** — no pty allocated |
| Hardware tty / serial console / VT | Typed input only; output bypasses the flip buffer |
| Pty — what you type | Yes |
| Pty — **what programs print** | **Yes** |
| PPP, SLIP, N_GSM over a serial tty | Yes, and `printable_only` will not save them |

## Build

Requires `CONFIG_KPROBES`, `CONFIG_KRETPROBES` and `CONFIG_KALLSYMS` in the
target kernel.

```sh
make                        # against the running kernel
make KDIR=~/src/linux-5.4   # against any other kernel build tree
make clean
```

### NixOS

```sh
nix develop     # exports KDIR; first run downloads the kernel dev output
make
```

### Ubuntu

```sh
apt install build-essential linux-headers-$(uname -r) libelf-dev socat
```

## Parameters

| Param | Perm | Default | Meaning |
| --- | --- | --- | --- |
| `chance` | 0644 | 100 | replace each eligible character with probability 1-in-N |
| `codepoint` | 0444 | 0x1F40E | the horse, encoded to UTF-8 at load |
| `printable_only` | 0644 | true | restrict eligibility to `0x20`–`0x7e`; off still excludes `ESC` and ≥ `0x80` |
| `enabled` | 0644 | true | disarm without `rmmod` |

`codepoint` is read-only because the encoded bytes are built once at load;
runtime writes would race with handlers reading them.
