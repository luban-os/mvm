// luban.mvm: an arm64 kernel placed in a machine's memory, and what it reads in the device tree (openhal §8.2 to
// §8.5). The tree is read back here by the format's own rules (the Devicetree Specification 0.4, §5).
import std;
import luban.mvm;
import mcpplibs.mtest;
import openhal.cpu;
import openhal.machine;

using namespace mcpplibs::mtest;
using namespace luban::mvm;
namespace cpu = openhal::cpu;

namespace {

using Image = std::vector<std::byte>;
constexpr std::size_t kRam = 64u << 20;

void put(Image& image, std::size_t at, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) image[at + i] = static_cast<std::byte>(value >> (8 * i));
}

// An arm64 `Image` of `length` bytes that takes `room` bytes of memory, `offset` from a multiple of 2 MiB.
Image arm64_kernel(std::uint64_t offset = 0, std::uint64_t room = 0x20000, std::size_t length = 0x10000) {
    Image image(length, std::byte{0x1f});
    put(image, 8, offset, 8);
    put(image, 16, room, 8);
    put(image, 24, 0xa, 8);
    put(image, 56, 0x644d5241, 4);
    return image;
}

// ── a device tree read back ─────────────────────────────────────────

struct Node {
    std::map<std::string, std::string, std::less<>>           properties;    // their bytes
    std::map<std::string, std::unique_ptr<Node>, std::less<>> nodes;

    const Node* find(std::string_view name) const {
        const auto found = nodes.find(name);
        return found == nodes.end() ? nullptr : found->second.get();
    }
    std::vector<std::uint64_t> numbers(std::string_view name, std::size_t bytes) const {
        const auto found = properties.find(name);
        std::vector<std::uint64_t> out;
        if (found == properties.end() || found->second.size() % bytes) return out;
        for (std::size_t at = 0; at < found->second.size(); at += bytes) {
            std::uint64_t value = 0;
            for (std::size_t i = 0; i < bytes; ++i) value = value << 8 | static_cast<unsigned char>(found->second[at + i]);
            out.push_back(value);
        }
        return out;
    }
    std::string text(std::string_view name) const {    // its first string
        const auto found = properties.find(name);
        return found == properties.end() ? "(none)" : std::string(found->second.c_str());
    }
};

// The whole tree at `at`, or why it is none.
std::expected<std::unique_ptr<Node>, std::string> read_back(std::span<const std::byte> memory) {
    const auto word = [&](std::size_t at) {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < 4; ++i) value = value << 8 | std::to_integer<std::uint32_t>(memory[at + i]);
        return value;
    };
    const std::uint32_t total = word(4), structure = word(8), names = word(12), reserved = word(16), names_size = word(32), size = word(36);
    if (word(0) != 0xd00dfeed || word(20) != 17 || word(24) != 16) return std::unexpected("the header");
    if (reserved % 8 || structure % 4 || structure + size > names || names + names_size != total) return std::unexpected("the parts' places");
    for (std::size_t i = 0; i < 4; ++i)
        if (word(reserved + 4 * i)) return std::unexpected("a reservation");
    const auto string = [&](std::size_t at) { return std::string(reinterpret_cast<const char*>(memory.data() + at)); };
    auto root = std::make_unique<Node>();
    std::vector<Node*> open;
    std::size_t at = structure;
    for (;;) {
        const auto token = word(at);
        at += 4;
        if (token == 1) {
            const auto name = string(at);
            at = (at + name.size() + 1 + 3) / 4 * 4;
            if (open.empty()) {
                if (!name.empty()) return std::unexpected("the root has a name");
                open.push_back(root.get());
            } else {
                auto& place = open.back()->nodes[name];
                if (place) return std::unexpected("two nodes are called " + name);
                place = std::make_unique<Node>();
                open.push_back(place.get());
            }
        } else if (token == 2) {
            open.pop_back();
        } else if (token == 3) {
            const std::uint32_t length = word(at);
            if (!open.back()->nodes.empty()) return std::unexpected("a property after a node");
            open.back()->properties[string(names + word(at + 4))] = {reinterpret_cast<const char*>(memory.data() + at + 8), length};
            at = (at + 8 + length + 3) / 4 * 4;
        } else if (token == 9) {
            if (!open.empty() || at != structure + size) return std::unexpected("the end");
            return root;
        } else return std::unexpected("a token");
    }
}

struct Loaded {
    Image                                  ram = Image(kRam);
    std::expected<cpu::Start, std::string> start;
};
Loaded loaded(const MachineSpec& spec, const Image& kernel, const Image& files = {}, std::span<const Slot> slots = {}) {
    Loaded l;
    l.start = load(spec, {kernel, files}, slots, openhal::machine::Memory{l.ram});
    return l;
}

}  // namespace

UTest Tree__AnArm64LinuxIsToldAboutTheMachine{"Tree.AnArm64LinuxIsToldAboutTheMachine", tag{"boot"}, clause{"MVM-BOOT-LINUX-ARM64"}, [] {
    const Image files(5000, std::byte{7}), kernel = arm64_kernel(0x80000);
    const std::array<Slot, 2> slots {slot_of(0, 0x1000), slot_of(1, 0x200)};
    const MachineSpec spec {.processors = 18, .memory_bytes = kRam,
                            .kernel = {.boot = Boot::linux_arm64, .command_line = "console=hvc0 quiet", .initial_files = true}};
    const auto l = loaded(spec, kernel, files, slots);
    expect(fatal(l.start.has_value())) << l.start.error_or("");
    expect(l.start->mode == cpu::Mode::arm64_el1);
    expect(eq(l.start->instruction, 0x280000u)) << "a multiple of 2 MiB, and what the image asks for from it";
    expect(eq(l.start->argument1, 0u));
    expect(std::ranges::equal(std::span(l.ram).subspan(0x280000, kernel.size()), kernel));

    const auto at = l.start->argument0;
    expect(at % 8 == 0u && at < 0x200000u);
    const auto read = read_back(std::span(l.ram).subspan(at));
    expect(fatal(read.has_value())) << (read ? "" : read.error());
    const Node& root = **read;
    using Numbers = std::vector<std::uint64_t>;
    expect(root.numbers("#address-cells", 4) == Numbers{2} && root.numbers("#size-cells", 4) == Numbers{2});

    const auto* chosen = root.find("chosen");
    expect(fatal(chosen != nullptr));
    expect(eq(chosen->text("bootargs"), spec.kernel.command_line));
    const auto from = chosen->numbers("linux,initrd-start", 8), to = chosen->numbers("linux,initrd-end", 8);
    expect(fatal(from.size() == 1 && to.size() == 1));
    expect(eq(to[0] - from[0], files.size()) && from[0] % 4096 == 0u && to[0] <= kRam);
    expect(std::ranges::equal(std::span(l.ram).subspan(from[0], files.size()), files));
    const auto* said = root.find(chosen->text("stdout-path").substr(1));
    expect(said && said->text("compatible") == "ns16550a" && said->numbers("reg", 8) == Numbers{kSerialPage, 8});

    const auto* memory = root.find("memory@0");
    expect(memory && memory->numbers("reg", 8) == Numbers{0, kRam} && memory->text("device_type") == "memory");

    const auto* cpus = root.find("cpus");
    expect(fatal(cpus != nullptr));
    expect(eq(cpus->nodes.size(), 18uz));
    for (std::uint32_t i = 0; i < 18; ++i) {    // openhal §8.4: Aff1 = n / 16, Aff0 = n % 16
        const std::uint32_t affinity = i < 16 ? i : 0x100 + i - 16;
        const auto* processor = cpus->find(std::format("cpu@{:x}", affinity));
        expect(processor && processor->numbers("reg", 4) == Numbers{affinity} && processor->text("enable-method") == "psci") << i;
    }
    expect(root.find("psci") && root.find("psci")->text("method") == "hvc");

    // The interrupt controller, whom every interrupt is the business of.
    const auto* controller = root.find("interrupt-controller@ff000000");
    expect(fatal(controller != nullptr));
    expect(eq(controller->text("compatible"), "arm,gic-v3"));
    expect(controller->numbers("reg", 8) == Numbers{0xff000000, 0x10000, 0xfd000000, 18 * 0x20000});
    expect(controller->numbers("phandle", 4) == root.numbers("interrupt-parent", 4));
    const auto* timer = root.find("timer");
    expect(timer && timer->numbers("interrupts", 4).size() == 12u);
    expect(eq(timer->numbers("interrupts", 4)[7] + 16, 27u)) << "the virtual timer's";

    for (const auto& slot : slots) {
        const auto* device = root.find(std::format("virtio_mmio@{:x}", slot.base));
        expect(fatal(device != nullptr)) << slot.base;
        expect(eq(device->text("compatible"), "virtio,mmio"));
        expect(device->numbers("reg", 8) == Numbers{slot.base, slot.window});
        expect(device->numbers("interrupts", 4) == Numbers{0, slot.line, 1}) << "a shared one, raised as an edge";
    }
    const auto* panic = root.find(std::format("pvpanic@{:x}", kPanicPage));
    const auto* clock = root.find(std::format("rtc@{:x}", kClockPage));
    expect(panic && panic->text("compatible") == "qemu,pvpanic-mmio");
    expect(clock && clock->text("compatible") == "arm,pl031" && clock->text("clock-names") == "apb_pclk");
    expect(root.find("apb-pclk") && root.find("apb-pclk")->numbers("phandle", 4) == clock->numbers("clocks", 4));
}};

UTest Tree__MemoryBeyondThreeGibibytesContinuesAtFour{"Tree.MemoryBeyondThreeGibibytesContinuesAtFour", tag{"boot"},
                                                       clause{"MVM-BOOT-LINUX-ARM64"}, [] {
    const auto l = loaded({.memory_bytes = 4ull << 30, .kernel = {.boot = Boot::linux_arm64}}, arm64_kernel());
    expect(fatal(l.start.has_value())) << l.start.error_or("");
    const auto read = read_back(std::span(l.ram).subspan(l.start->argument0));
    expect(fatal(read.has_value())) << (read ? "" : read.error());
    expect((*read)->find("memory@0")->numbers("reg", 8) == std::vector<std::uint64_t>{0, 3ull << 30, 4ull << 30, 1ull << 30});
    expect(!(*read)->find("chosen")->properties.contains("linux,initrd-start")) << "none were given";
}};

UTest Tree__AnArm64KernelThatDoesNotFitSaysWhy{"Tree.AnArm64KernelThatDoesNotFitSaysWhy", tag{"boot"}, clause{"MVM-REFUSED-BEFORE-START"}, [] {
    const MachineSpec spec {.memory_bytes = 8u << 20, .kernel = {.boot = Boot::linux_arm64}};
    const auto why = [&](const Image& kernel, const Image& files = {}) {
        auto asked = spec;
        asked.kernel.initial_files = !files.empty();
        return loaded(asked, kernel, files).start.error_or("placed");
    };
    expect(eq(why(arm64_kernel()), "placed"));
    expect(eq(why(arm64_kernel(0, 6u << 20)), "placed")) << "to the last byte";
    expect(eq(why(arm64_kernel(0, (6u << 20) + 1)), "the kernel needs memory to 8388609 bytes, and this machine has 8388608"));
    expect(why(arm64_kernel(0, 6u << 20), Image(1)).starts_with("the kernel and its initial files"));
    expect(why(arm64_kernel(~0ull << 21, 0x20000)).starts_with("the kernel needs memory"));
    expect(why(arm64_kernel(0, ~0ull)).starts_with("the kernel's image asks for more memory"));
}};
