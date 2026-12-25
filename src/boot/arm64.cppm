// luban.mvm.boot.arm64: a Linux for arm64 (its Documentation/arch/arm64/booting.rst) and the device tree that
// tells it about the machine (openhal 0.6 §8.3, §8.4).
export module luban.mvm.boot.arm64;

import std;
import luban.mvm.board;
import luban.mvm.boot.target;
import luban.mvm.spec;
import openhal.cpu;

export namespace luban::mvm::boot::arm64 {

std::expected<openhal::cpu::Start, std::string> load(const MachineSpec& spec, const Images& images, std::span<const Slot> slots,
                                                     Target& target);

}  // namespace luban::mvm::boot::arm64

module :private;

import luban.mvm.tree;

namespace luban::mvm::boot::arm64 {

namespace {

using openhal::cpu::kHighMemoryStart;
using openhal::cpu::kLowMemoryEnd;

// The tree lies in the memory's first 2 MiB; the kernel follows, from a multiple of them.
constexpr std::uint64_t kTree = 0x10000, kKernel = 0x200000;

// The interrupt controller, a GICv3.
constexpr std::uint64_t kDistributor = 0xff000000, kRedistributors = 0xfd000000, kRedistributor = 0x20000;
constexpr std::uint32_t kShared = 0, kPrivate = 1;    // which of its interrupts
constexpr std::uint32_t kEdge = 1, kLevel = 4;        // how one is raised

constexpr std::uint32_t kController = 1, kClockSource = 2;    // the nodes others name

std::vector<std::byte> tree_of(const MachineSpec& spec, std::span<const Slot> slots, std::uint64_t files_at, std::uint64_t files) {
    const std::uint64_t low = std::min(spec.memory_bytes, kLowMemoryEnd);
    const auto named = [](std::string_view what, std::uint64_t at) { return std::format("{}@{:x}", what, at); };
    const auto serial = named("serial", kSerialPage);

    Tree tree;
    tree.open("").text("compatible", {"linux,dummy-virt"}).text("model", {"luban mvm"});
    tree.cells("#address-cells", {2}).cells("#size-cells", {2}).cells("interrupt-parent", {kController});

    tree.open("chosen").text("bootargs", {spec.kernel.command_line}).text("stdout-path", {"/" + serial});
    if (files) tree.wide("linux,initrd-start", {files_at}).wide("linux,initrd-end", {files_at + files});
    tree.close();

    std::vector<std::uint64_t> memory {0, low};
    if (spec.memory_bytes > low) memory.append_range(std::array{kHighMemoryStart, spec.memory_bytes - low});
    tree.open("memory@0").text("device_type", {"memory"}).wide("reg", memory).close();

    tree.open("cpus").cells("#address-cells", {1}).cells("#size-cells", {0});
    for (std::uint32_t i = 0; i < spec.processors; ++i) {
        const std::uint32_t affinity = i / 16 << 8 | i % 16;
        tree.open(named("cpu", affinity)).text("device_type", {"cpu"}).text("compatible", {"arm,armv8"});
        tree.cells("reg", {affinity}).text("enable-method", {"psci"}).close();
    }
    tree.close();
    tree.open("psci").text("compatible", {"arm,psci-1.0", "arm,psci-0.2"}).text("method", {"hvc"}).close();
    tree.open("timer").text("compatible", {"arm,armv8-timer"}).flag("always-on");
    tree.cells("interrupts", {kPrivate, 13, kLevel, kPrivate, 14, kLevel, kPrivate, 11, kLevel, kPrivate, 10, kLevel}).close();
    tree.open(named("interrupt-controller", kDistributor)).text("compatible", {"arm,gic-v3"});
    tree.flag("interrupt-controller").cells("#interrupt-cells", {3}).cells("phandle", {kController});
    tree.wide("reg", {kDistributor, 0x10000, kRedistributors, kRedistributor * spec.processors}).close();

    for (const auto& slot : slots) {
        tree.open(named("virtio_mmio", slot.base)).text("compatible", {"virtio,mmio"}).flag("dma-coherent");
        tree.wide("reg", {slot.base, slot.window}).cells("interrupts", {kShared, slot.line, kEdge}).close();
    }

    // The machine's own registers. The serial port and the clock interrupt nobody.
    tree.open(serial).text("compatible", {"ns16550a"}).wide("reg", {kSerialPage, 8}).cells("clock-frequency", {1843200}).close();
    tree.open(named("pvpanic", kPanicPage)).text("compatible", {"qemu,pvpanic-mmio"}).wide("reg", {kPanicPage, 2}).close();
    tree.open(named("rtc", kClockPage)).text("compatible", {"arm,pl031", "arm,primecell"}).wide("reg", {kClockPage, kPage});
    tree.cells("clocks", {kClockSource}).text("clock-names", {"apb_pclk"}).close();
    tree.open("apb-pclk").text("compatible", {"fixed-clock"}).cells("#clock-cells", {0}).cells("clock-frequency", {24000000});
    tree.cells("phandle", {kClockSource}).close();
    return tree.close().bytes();
}

}  // namespace

std::expected<openhal::cpu::Start, std::string> load(const MachineSpec& spec, const Images& images, std::span<const Slot> slots,
                                                     Target& target) {
    const auto image = images.kernel;
    const std::uint64_t low = std::min(spec.memory_bytes, kLowMemoryEnd);
    const std::uint64_t offset = std::min(field(image, 8, 8), kLowMemoryEnd);    // from a multiple of 2 MiB
    const std::uint64_t at = kKernel + offset, room = std::max<std::uint64_t>(field(image, 16, 8), image.size());
    if (const auto lies = fits(at, room, low); !lies) return std::unexpected(lies.error());
    const auto files_at = target.below(low, at + room, images.initial_files);
    if (!files_at) return std::unexpected(files_at.error());

    const auto tree = tree_of(spec, slots, *files_at, images.initial_files.size());
    if (tree.size() > kKernel - kTree) return std::unexpected("the description of the machine is longer than a kernel reads");
    target.copy(kTree, tree);
    target.copy(at, image);
    return openhal::cpu::Start{.mode = openhal::cpu::Mode::arm64_el1, .instruction = at, .argument0 = kTree};
}

}  // namespace luban::mvm::boot::arm64
