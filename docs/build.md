# Building and testing

`mcpp build` builds the library, `mcpp build -p apps/mvm` the program. `openhal`, ohal's devices, xfs's file
service and `openbus` are taken from their repositories at the commits the manifests name.

```bash
mcpp test --workspace                             # natively
mcpp test --workspace --target x86_64-openkal     # as ok images
mtest run --set full && mtest gate --set full     # what CI judges
python3 -I tools/lint.py --self-test
```

`tools/ci/images.sh <out>` builds the test programs and `mvm` as images for both processors, and
`tools/ci/run.sh <out>/<processor>` runs them with `okrun`.

## With kernels

Cases that need the processor itself are skipped, saying what is missing. They are met where there is a
processors' provider and `MVM_E2E_PROVIDER` names it, on a Linux with `/dev/kvm` so:

```bash
export MVM_E2E_PROVIDER=…/openhal-cpu           # ohal: mcpp build -p cpu
export MVM_E2E_KERNEL=…/vmlinuz                 # linux-kernel-virt's: virtio, its devices built in
export MVM_E2E_OPENARCH=…/switch                # openarch: examples/switch, --target x86_64-none-elf
export MVM_E2E_OKRUN=…/bin/okrun                # a static okrun over openkal-linux 0.28.7 or later
export MVM_E2E_IMAGE=…/e2e.oke                  # mcpp test --no-run -p apps/mvm --target x86_64-openkal
export MVM_E2E_CARD=…/openhal-gpu               # ohal: mcpp build -p gpu; VK_DRIVER_FILES names the card's driver
export MVM_E2E_GUEST=…/guest                    # openhal-display and openhal-audio of tests/guest, static programs of Linux
export MVM_E2E_SOUND=1                          # where the kernel has CONFIG_SND_VIRTIO
MTEST_HOST=linux-kvm mtest run --set full && MTEST_HOST=linux-kvm mtest gate --set full
```

The first program of the Linux cases is made by the test; no initramfs is needed. The cases of shared
directories give the machine this system's `/` as its root, read-only, and run its shell and its `gcc`
inside; those of the screen and of sound run openhal's own checks in the machine, over the providers that drive a
Linux's monitors, input devices and sound card, and are the person outside who sees, types, hears and speaks; that of the graphics card runs its `vulkaninfo` (`vulkan-tools`) over Mesa's driver for a machine's card
(`mesa-vulkan-drivers`). CI runs them on `ubuntu-24.04` (the job `kvm`, with `tools/ci/kvm.sh`) and fails when one is skipped.

On Windows the job `whp` runs the images' cases with `openhal-cpu` and the Windows Hypervisor Platform
(`tools/ci/whp.sh`): the same Linux, and the same static `okrun` of Linux as its first program. It fails when a
case is skipped, but for those of shared directories that take `/` as the machine's root.

`tools/ci/arm64.sh` starts a Linux for arm64: no hosted arm64 runner has KVM, so an emulated arm64 machine has
it (`qemu-system-aarch64`), and runs `mvm`'s arm64 image in a Linux of its own, then three of the program's
cases: a loader as the first program, disks, and the network by hand. The others, the devices' among them, run on
x86_64 only. It needs nothing of the above, and CI runs it as the job `arm64`.

`tools/try-on-a-mac.sh` is for a Mac with Apple silicon: it builds ohal's `openhal-cpu`, signs it and starts
our Linux for arm64 with `mvm`, and says what held. CI runs it as the job `hvf`, where a hosted Mac, itself a
virtual machine, gives none: the job reads the provider's refusal.
