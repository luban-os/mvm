# mvm

A small virtual machine for every system: it gives a kernel the machine it runs on. The kernel can be Linux,
or one of your own.

A part of [Luban OS](https://github.com/luban-os/luban), and of use without it. C++23 modules over
[openkal](https://github.com/openkal-org/openkal) and [openhal](https://github.com/openlifa/openhal): one
image runs everywhere, and only the provider of the processors differs.

> **Status: in development.** A Linux and a multiboot kernel start on x86_64 with KVM, with a console, a
> random source and shared directories. There is no processors' provider yet for macOS or Windows.

| Form | For |
|---|---|
| `mvm` | the program: one machine, one process, [run by hand or told over openbus](docs/program.md) |
| `luban.mvm` | the library: a [machine in your own process](docs/library.md), for tests and tools |

```bash
mvm run --kernel vmlinuz --initrd initramfs.cpio --processors 2 --memory 1G --share work=$PWD
```

Inside, `mount -t virtiofs work /mnt` shows the shared directory.

The processors come from a provider, a small program built for its system:
[ohal](https://github.com/luban-os/ohal)'s `openhal-cpu-kvm`, beside `mvm`, on `PATH`, or `--provider`.

## What it is not

- It does not imitate other processors: a kernel runs on the processor that is there.
- It does not know environments, versions of files or agents.
- It is not an environment. [subos](https://github.com/luban-os/subos) describes one, and a machine is what
  supports it when another kernel is wanted.

## Build and test

```bash
xlings install                                  # the tools of .xlings.json
mcpp test --workspace                           # natively
mcpp test --workspace --target x86_64-openkal   # the same tests as an ok image
```

[With kernels](docs/build.md), on a Linux with `/dev/kvm`.

## License

Apache-2.0.
