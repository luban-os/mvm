# mvm

A small virtual machine for every system: it gives a kernel the machine it runs on. The kernel can be Linux,
or one of your own.

A part of [Luban OS](https://github.com/luban-os/luban), and of use without it. C++23 modules over
[openkal](https://github.com/openkal-org/openkal) and [openhal](https://github.com/openlifa/openhal): one
image runs everywhere, and only the provider of the processors differs.

> **Status: in development.** Every change is run on x86_64 with KVM and with Windows' Hypervisor Platform: a
> Linux and a multiboot kernel, disks, a network, a screen, keys, a pointer and sound, shared directories (this
> system's `/` as one only with KVM); on arm64 with KVM, in an emulated machine, a Linux's start, a loader as
> its first program, disks and the network by hand. On macOS no machine has ever been started (hosted Macs give
> none): `tools/try-on-a-mac.sh`. Our Linux has no sound driver.

| Form | For |
|---|---|
| `mvm` | the program: one machine, one process, [run by hand or told over openbus](docs/program.md) |
| `luban.mvm` | the library: a [machine in your own process](docs/library.md), for tests and tools |

```bash
mvm run --kernel vmlinuz --initrd initramfs.cpio --processors 2 --memory 1G --share work=$PWD \
        --disk root.img --net example.org:443
```

Inside, `mount -t virtiofs work /mnt` shows the shared directory.

The processors come from a provider, a small program built for its system, from
[ohal](https://github.com/luban-os/ohal): `openhal-cpu-kvm`, `openhal-cpu-whp` or `openhal-cpu-hvf`, beside
`mvm`, on `PATH`, or `--provider`.

## What it is not

- It does not imitate other processors: a kernel runs on the processor that is there.
- It does not know environments, versions of files or agents.
  [subos](https://github.com/luban-os/subos) describes an environment; a machine supports one that wants a kernel.

## Build and test

```bash
xlings install                                  # the tools of .xlings.json
mcpp test --workspace                           # natively
mcpp test --workspace --target x86_64-openkal   # the same tests as an ok image
```

[With kernels](docs/build.md): on a Linux with `/dev/kvm`, on Windows, on arm64 and on a Mac.

## License

Apache-2.0.
