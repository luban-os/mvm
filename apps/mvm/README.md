# mvm, the program

One machine in one process, run by hand or told what to do over a connection. It puts together what others hold: the
library `luban.mvm`, openhal's devices, xfs's file service for a shared directory, and a processors' provider.

```bash
mvm run --kernel vmlinuz --initrd initramfs.cpio --share work=$PWD:ro --disk root.img:keep=changes.img
mvm serve        # over openbus on its input, for a program that runs machines
```

| In `src/` | What it holds |
|---|---|
| `options.cppm` | the command line, as data |
| `parts.cppm` | what both ways need: files, the provider, shared directories, the devices, the statuses |
| `disks.cppm`, `net.cppm` | the disks, on contexts of their own; the network card, and who decides what leaves by it |
| `run.cppm` | `mvm run`: a machine by hand, its console on this terminal |
| `control.cppm` | `mvm serve`: a machine told over openbus, with its files as handles beside the call |

- The machine ends with the process, and the provider with the machine. Nothing is kept but what a disk keeps.
- The network reaches what `--net` names, or what whoever started `mvm serve` connects; without either there is none.
- It knows no environments, versions or agents.

`mcpp test --workspace` runs its cases; those that start a kernel are skipped where there are no processors to use. All
options, statuses and the calls of `mvm serve`: [the program](../../docs/program.md).
