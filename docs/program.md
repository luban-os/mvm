# The program `mvm`

One process holds one machine. Its processors are a provider's, in a process of their own
(openhal §9); the machine's memory, devices and boot are `mvm`'s.

## By hand

```text
mvm run --kernel <file> [--initrd <file>] [--append <text>] [--processors <n>] [--memory <size>]
        [--share <name>=<directory>[:ro|:steady]] [--owner <uid>:<gid>] [--provider <program>]
```

- The kernel is a Linux (`vmlinuz` for x86_64, `Image` for arm64), or an image with a multiboot header that
  says where it is loaded. It is one for the processor that is there.
- One processor and 512M unless said; a size takes `K`, `M` or `G`.
- Without `--append`, a Linux is given `console=hvc0 reboot=k panic=-1`.
- The console is the program's input and output: a Linux's virtio console, and the serial port for what a
  kernel writes before it has drivers. A multiboot kernel reads the serial port. On a terminal the keys go
  to the kernel as they are and `Ctrl-]` turns the machine off.
- The kernel has a console, a random source and a virtio-fs device for each `--share`.

## Shared directories

`--share <name>=<directory>` gives the kernel the directory under a name of at most 36 bytes; a Linux mounts
it with `mount -t virtiofs <name> <where>`, or takes it as its root with
`root=<name> rootfstype=virtiofs`. The requests are answered by xfs's file service in `mvm`'s process, on
contexts that do not run the machine's loop: a slow one holds back neither the other devices nor `pause`,
`power-off` or `Ctrl-]`.

| Mode | The kernel | Another process changes the directory |
|---|---|---|
| (none) | reads and writes | seen inside |
| `:ro` | reads; a write is refused | seen inside |
| `:steady` | reads; keeps every answer | it does not: nothing changes it while the machine runs |

- Every file belongs to user and group 0, or to those `--owner <uid>:<gid>` names, for all the shares: a
  program inside that is not user 0 writes only what it owns.
- A directory has mode 755; a file 755 when it is executable, else 644. On a volume that knows no right to
  execute (a Windows host's), every regular file is 755, so that a program in it can be started. No other
  permission bit crosses, in either direction: a file only its owner reads outside is readable by every user
  inside.
- Links are shown as links and resolved by the kernel inside, in its own tree. A hard link counts as one name.

| Status | The machine |
|---|---|
| 0 | powered off |
| 1 | was not made; every reason is said |
| 2 | (the command line was not understood) |
| 3 | reset itself |
| 4 | crashed |
| 5 | was turned off from outside |
| 6 | failed: the processors or their provider |

The provider is `--provider`, else the one `MVM_PROVIDER` names, else this system's beside `mvm` or on `PATH`:
`openhal-cpu-kvm` on Linux, `openhal-cpu-hvf` on macOS, `openhal-cpu-whp` on Windows. It ends with `mvm`.

## A Linux with nothing but a loader

Initial files that hold a static `okrun` as `/init`, and nothing else, make a Linux whose first program is
the loader (openkal-linux). It takes what to start from the file `first` of the share named `first`, mounted
at `/.first`; the head of openkal-linux's `src/first.cpp` states the lines.

```bash
mkdir initial && cp okrun initial/init && (cd initial && echo init | cpio -o -H newc) > loader.cpio
mkdir first work && cp program.oke first/
cat > first/first <<'END'
place work rw /work
as 1000 1000
in /work
run /.first/program.oke
END
mvm run --kernel vmlinuz --initrd loader.cpio --share first=first:ro --share work=work --owner 1000:1000
```

The program has the machine's control port as its input and output where there is one (`serve`), else the
console (`run`). The console says `first: exit <n>` or `first: signal <n>` when it ends, and the machine is
powered off: the status of `mvm` is the machine's, not the program's.

## Over a connection

`mvm serve [--provider <program>]` is a node of [openbus](https://github.com/luban-os/base) 0.2 on the
connection given as its standard input: a message connection that carries handles. The bytes of the
messages are openbus' frames; a long frame goes over several. The other end is the router: it welcomes the
node, which then offers:

| Path | Kind | |
|---|---|---|
| `machine/start` | call | makes and runs the machine; answered with a reply, or an error with every `reason` |
| `machine/pause`, `resume`, `power-off` | call | the reply to `pause` comes when no processor runs |
| `machine/console` | stream | what the kernel writes; kept (the last 1 MiB) until the stream is open |
| `machine/control` | stream | the bytes of the guest's port `/dev/virtio-ports/org.openhal.control`, both ways |
| `machine/ended` | event | `how` and `reason` in the envelope; the value is openhal's number of the ending |

The fields of `machine/start`, and the handles that come with its frame, in this order:

| Field | |
|---|---|
| `processors`, `memory` | numbers; 1 and 512M unless said; the memory in bytes |
| `command-line` | |
| `boot` | `linux-x86_64`, `linux-arm64` or `multiboot`; read from the image unless said |
| `device` (repeated) | `console`, `random`, `control`; all three unless said |
| (handle) | the kernel, a file |
| `initial-files` = `1` | then a handle: the files the kernel starts with |
| `share` (repeated) | `<name>[:ro\|:steady]`, and for each then a handle: the directory |
| `owner` | `<uid>:<gid>`: whom the files of every share belong to inside; `0:0` unless said |
| `provider` = `1` | then a handle: a connection to a processors' provider, instead of one `mvm` starts |

The process ends when its machine has, after `machine/ended`, with the status above; a connection that
closes turns the machine off.
