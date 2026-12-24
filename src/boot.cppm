// luban.mvm.boot: a kernel placed in a machine's memory with what it is told about the machine, by its boot
// convention (openhal 0.6 §8.2): boot/x86.cppm and boot/arm64.cppm.
export module luban.mvm.boot;

import std;
import luban.mvm.board;
import luban.mvm.spec;
import openhal.cpu;
import openhal.device;

export namespace luban::mvm {

// Writes the kernel, its initial files and the description of a machine of `spec` with `slots` into the
// memory, which is zero; how the first processor is to start. The error says why this kernel cannot be
// placed in this machine.
std::expected<openhal::cpu::Start, std::string> load(const MachineSpec& spec, const Images& images,
                                                     std::span<const Slot> slots, const openhal::device::Memory& memory);

}  // namespace luban::mvm

module :private;

import luban.mvm.boot.arm64;
import luban.mvm.boot.target;
import luban.mvm.boot.x86;

namespace luban::mvm {

namespace {

constexpr std::size_t kMostCommandLine = 4095;

}  // namespace

std::expected<openhal::cpu::Start, std::string> load(const MachineSpec& spec, const Images& images, std::span<const Slot> slots,
                                                     const openhal::device::Memory& memory) {
    const auto boot = recognize(images.kernel);
    if (!boot) return std::unexpected(boot.error());
    if (*boot != spec.kernel.boot) return std::unexpected(std::format("the kernel is started the way of {}, not of {}", name_of(*boot), name_of(spec.kernel.boot)));
    if (spec.kernel.command_line.size() > kMostCommandLine) return std::unexpected(std::format("the command line is longer than {} bytes", kMostCommandLine));
    boot::Target target{memory};
    auto start = *boot == Boot::linux_arm64 ? boot::arm64::load(spec, images, slots, target) : boot::x86::load(spec, images, slots, target);
    if (start && !target.good) return std::unexpected("the machine's memory is too small for a kernel and its tables");
    return start;
}

}  // namespace luban::mvm
