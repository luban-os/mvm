# The program `mvm`

One process holds one machine. Its processors are a provider's, in a process of their own
(openhal §9); the machine's memory, devices and boot are `mvm`'s.

## By hand

```text
mvm run --kernel <file> [--initrd <file>] [--append <text>] [--processors <n>] [--memory <size>]
        [--share <name>=<directory>[:ro|:steady]] [--owner <uid>:<gid>] [--provider <program>]
        [--net <host>[:<port>]|any|loopback:<port>] [--disk <file>[:qcow2][:ro|:keep=<file>]]
        [--card <program>|here] [--display <program>|here] [--sound <program>|here] [--microphone]
        [--clock <+|-><n><s|m|h|d>]
```

- The kernel is a Linux (`vmlinuz` for x86_64, `Image` for arm64), or an image with a multiboot header that
  says where it is loaded. It is one for the processor that is there.
- One processor and 512M unless said; a size takes `K`, `M` or `G`.
- Without `--append`, a Linux is given `console=hvc0 reboot=k panic=-1`.
- Where the processors' provider says how often a second the time stamp counter counts (the Windows one
  does), an x86_64 Linux whose line has no `tsc_early_khz=` is told it: it cannot measure the counter where
  each read of a timer chip leaves the guest.
- The console is the program's input and output: a Linux's virtio console, and the serial port for what a
  kernel writes before it has drivers. A multiboot kernel reads the serial port. On a terminal the keys go
  to the kernel as they are and `Ctrl-]` turns the machine off.
- The kernel has a console, a random source, a virtio-fs device for each `--share`, a disk for each `--disk`,
  a network card where there is a `--net`, a graphics card where there is a `--card`, a screen, a keyboard, a pointer and a
  touch screen where there is a `--display`, and a sound card where there is a `--sound`.

- Its clock says this computer's date, `--clock` as far ahead or behind as is said (`+40d`, `-90m`; forty years at most), so that
  what happens after some days can be seen today. A program of the machine cannot set it.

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
| 6 | failed: the processors, their provider or a disk |

The provider is `--provider`, else the one `MVM_PROVIDER` names, else `openhal-cpu` beside `mvm` or on `PATH`. It ends
with `mvm`.

## Disks

Each `--disk` is a virtio-blk device, and a Linux names them `vda`, `vdb` and on in the order they are said; each says its
place in that order as its identity too, `disk0`, `disk1` (`/sys/block/vda/serial`).
The file is the disk, byte for byte; it is written in place and keeps its size. With `:qcow2` it is a disk that takes the
room of what was written to it: which part of that format is ohal's
[disk format](https://github.com/luban-os/ohal/blob/main/docs/disk-format.md). The way a file is kept is said and never
guessed from what is in it, which the guest has written. With `:ro` a disk is only read. With `:keep=<file>` it is only
read too, and what is written goes to the second file, a qcow2 disk that lies upon the first and is made when it is not
there: so that many machines start from one image. It is refused upon another disk than the one it was made for, and upon
that one when it was written since. A file that cannot be opened, or is no such disk, is a reason before anything starts.
What a guest's flush was answered for is in the file; should the system fail to keep what was written, `mvm` says so and
ends as one that failed.

## A graphics card

`--card <program>` gives a Linux a graphics card without a screen (openhal §9.20), by a provider of this system's
cards: ohal's `openhal-gpu`, whose program is named, or `here` for the one `OPENHAL_GPU` names, else beside `mvm`
or on `PATH`. `OPENHAL_GPU` may also say `local:<path>`, a name one is connected to at. The provider is started
once for every program inside that uses the card, and once before the machine is made: where it finds no card
that is a reason.

Inside, the card is `/dev/dri/renderD128`, and Vulkan's programs use it by Mesa's driver for it, `venus`, which
distributions have (`mesa-vulkan-drivers`, `mesa-vulkan-virtio`). What a program maps of the card's memory is this
system's own, placed in the machine: nothing is copied. All of it together is at most as much as the machine's
memory, and at least 16 GiB. No file goes out of the machine: a program gives another no memory of the card's
(`VK_EXT_external_memory_dma_buf`), and there is no screen to show it on.

## A screen, input and sound

`--display <program>` shows a machine's screen upon a display of openhal's (§6), by ohal's `openhal-display` or what else gives
one: `here` is the one `OPENHAL_DISPLAY` names, else the one beside `mvm` or on `PATH`, and `local:<path>` a name one is
connected to at. On a desktop the display is a window. Inside they are a monitor and input devices like any other: a Linux
finds `/dev/dri/card*` and `/dev/input/event*`.

- What a person types, points at and touches goes to the guest as it is; a person's text by an input method does not.
- A window that is made larger is a monitor with another mode, which the guest is told.
- Closing the window presses the guest's power button. Closing it again turns the machine off.

`--sound <program>` gives it a sound card (openhal §9.19) whose sound is heard by a provider of sound (§5), ohal's `openhal-audio`;
`OPENHAL_AUDIO` and `local:` are as above. Nothing recorded here reaches the guest unless `--microphone` is said: it records silence.
A Linux needs the driver `virtio-snd`, which `linux-kernel-virt` has from 6.12.112-r4 on.

## The network

A machine with a network card sees a network of its own: itself at `10.0.2.15/24`, the gateway at `10.0.2.2`,
names at `10.0.2.3`. Behind the card is openhal's `net.user`, so what leaves it is a connection or a datagram of
this system, and needs no privilege. Where a Linux's command line names no `ip=`, `mvm` adds
`ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off:10.0.2.3`, which a Linux with `CONFIG_IP_PNP` takes without a
program inside. `mvm` writes no `/etc/resolv.conf`: that file is the caller's, and says
`nameserver 10.0.2.3` where a program inside looks names up.

By hand, each `--net` says one thing that may be reached; with none there is no card.

| `--net` | Reaches |
|---|---|
| `<host>[:<port>]` | the name or address the guest goes by, at the port, or at every port when none is said |
| `any` | every name and address |
| `loopback:<port>` | what listens on this computer's loopback at the port; the guest reaches it at `10.0.2.2` |

This computer is reached only by `loopback:<port>`: not by `any`, nor by a name that resolves to its loopback
(`localhost`) or to another of its own addresses, and `mvm` says so.

`mvm` asks this system's resolver for a name; as an image it asks the servers `/etc/resolv.conf` names. Under
`mvm serve` the caller connects, by name.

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

`mvm serve [--provider <program>] [--card <program>]` is a node of [openbus](https://github.com/luban-os/base) 0.2 on the
connection given as its standard input: a message connection that carries handles. The bytes of the
messages are openbus' frames; a long frame goes over several. The other end is the router: it welcomes the
node, which then offers:

| Path | Kind | |
|---|---|---|
| `machine/start` | call | makes and runs the machine; answered with a reply, or an error with every `reason`, after which nothing that was started for it is left |
| `machine/give` | call | `share`, `name`, and the handle of a directory: a share said to be `:several` holds it by that name from now on |
| `machine/withdraw` | call | `share`, `name`: it holds it no more, and nothing in the machine reaches into it when the reply comes |
| `network/open` | call | `from`, `port`, and the handle of a stream: a connection from that address to the guest's port. The reply comes when the guest took it, an error when it did not |
| `network/datagram` | event, both ways | a datagram: to the guest from `from`, `from-port` to its `port`; of the guest from its `from-port` to `to`, `port`. The value is its bytes |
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
| `device` (repeated) | `console`, `random`, `control`; all three unless said; `render` for a graphics card by a provider `mvm` finds, or `--card` names |
| (handle) | the kernel, a file |
| `initial-files` = `1` | then a handle: the files the kernel starts with |
| `share` (repeated) | `<name>[:ro\|:steady]`, and for each then a handle: the directory; or `<name>:several`, without one, whose directories are given while the machine runs |
| `owner` | `<uid>:<gid>`: whom the files of every share belong to inside; `0:0` unless said |
| `clock` | how many seconds the machine's clock is ahead of this computer's, a number below 0 where it is behind; 0 unless said, forty years at most |
| `disks` (repeated) | `rw`, `ro` or `keep`, then `:qcow2` where the file is one, and for each then a handle: the disk's file; after that of a `keep`, one for the file that keeps changes. A refusal names a disk by its place: `disk 1` |
| `provider` = `1` | then a handle: a connection to a processors' provider, instead of one `mvm` starts |
| `card` = `1` | then a handle: a connection to a provider of graphics cards nobody has spoken to (openhal §11), for the guest's first program that uses the card |
| `display` = `1` | then a handle: a connection to a provider of displays (openhal §6), as `--display` has one |
| `sound` = `1` | then a handle: a connection to a provider of sound (openhal §5), which was given `record` or not |
| `network` = `1` | a network card whose connections the other end opens; no handle |
| `datagrams` = `1` | with `network`: what the guest sends by UDP is the other end's too, also what it sends to all of its network |

With `network` and with `card`, `mvm` opens and starts nothing itself, and its process needs neither a network nor
the system's cards: for each connection the guest makes, and for each program of it that uses the card after the
first, it calls the other end, on the same connection:

| Path | Body | Answer |
|---|---|---|
| `network/connect` | `host`, `port` | a reply with a handle beside it, the stream the connection goes on; an error refuses it |
| `card/connect` | | a reply with a handle beside it, a connection to a provider of its own; an error, and that program finds no card |

`host` is the name the guest looked up: each name is answered, without asking a resolver, by an address of its
own out of `198.18.0.0/15`, so that a connection to that address is a connection to that name. A guest that goes
by number is asked about by the number, and the gateway as `127.0.0.1`. The questions for names are answered here, and no other
datagram leaves without `datagrams`. The calls are on channels from 256 on, and several may wait at once; the other
end decides, and writes down what it decides. Machines whose other end is one are on one network where it opens to one of them what another
asks for: nothing listens on this system for that, and no frame of one reaches another.

The process ends when its machine has, after `machine/ended`, with the status above; a connection that
closes turns the machine off.
