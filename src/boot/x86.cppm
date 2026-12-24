// luban.mvm.boot.x86: a Linux for x86_64 (its Documentation/arch/x86/boot.rst) and a multiboot kernel, with
// what tells them about the machine: the boot parameters, the multiboot information and ACPI's tables
// (openhal 0.6 §8).
export module luban.mvm.boot.x86;

import std;
import luban.mvm.board;
import luban.mvm.boot.target;
import luban.mvm.spec;
import openhal.cpu;

export namespace luban::mvm::boot::x86 {

std::expected<openhal::cpu::Start, std::string> load(const MachineSpec& spec, const Images& images, std::span<const Slot> slots,
                                                     Target& target);

}  // namespace luban::mvm::boot::x86

module :private;

namespace luban::mvm::boot::x86 {

namespace {

using openhal::cpu::kHighMemoryStart;
using openhal::cpu::kLowMemoryEnd;

constexpr std::uint64_t kGdt = 0x500, kInformation = 0x7000, kStack = 0x8ff0, kPageTables = 0x9000, kCommandLine = 0x20000,
                        kAcpi = 0xe0000, kAcpiEnd = 0x100000, kMegabyte = 0x100000;

// ── ACPI ────────────────────────────────────────────────────────────

struct Bytes {
    std::vector<std::byte> out;

    Bytes& number(std::uint64_t value, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) out.push_back(static_cast<std::byte>(i < 8 ? value >> (8 * i) : 0));
        return *this;
    }
    Bytes& text(std::string_view text) {
        for (const char c : text) out.push_back(static_cast<std::byte>(c));
        return *this;
    }
    Bytes& add(const Bytes& other) {
        out.insert(out.end(), other.out.begin(), other.out.end());
        return *this;
    }
    // AML's package: its opening, the length (which counts itself), its contents.
    Bytes& package(std::initializer_list<std::uint8_t> opening, const Bytes& contents) {
        for (const auto byte : opening) number(byte, 1);
        const std::size_t n = contents.out.size();
        if (n + 1 < 64) number(n + 1, 1);
        else {
            const std::size_t more = n + 2 < (1u << 12) ? 1 : 2;
            const std::size_t length = n + 1 + more;
            number(more << 6 | (length & 0xf), 1);
            number(length >> 4, more);
        }
        return add(contents);
    }
    // A named object: `Name (name, value)`.
    Bytes& named(std::string_view name) { return number(0x08, 1).text(name); }
    // `Device (name)` with its hardware's name and its resources, `extra` between them.
    Bytes& device(std::string_view name, std::string_view hardware, Bytes resources, const Bytes& extra = {}) {
        resources.number(0x79, 1).number(0, 1);
        Bytes buffer, device;
        buffer.number(0x0a, 1).number(resources.out.size(), 1).add(resources);
        device.text(name).named("_HID").number(0x0d, 1).text(hardware).number(0, 1).add(extra).named("_CRS").package({0x11}, buffer);
        return package({0x5b, 0x82}, device);
    }
    // `count` ports from `at`, as a device's resource.
    Bytes& ports(std::uint16_t at, std::uint8_t count) {
        return number(0x47, 1).number(1, 1).number(at, 2).number(at, 2).number(1, 1).number(count, 1);
    }
    // A generic address: a byte in I/O space.
    Bytes& port(std::uint16_t at) { return number(1, 1).number(8, 1).number(0, 1).number(1, 1).number(at, 8); }
};

std::byte checksum(std::span<const std::byte> bytes) {
    unsigned sum = 0;
    for (const auto b : bytes) sum += std::to_integer<unsigned>(b);
    return static_cast<std::byte>(0u - sum);
}

std::vector<std::byte> table(std::string_view signature, std::uint8_t revision, const Bytes& body) {
    Bytes t;
    t.text(signature).number(36 + body.out.size(), 4).number(revision, 1).number(0, 1);
    t.text("LUBAN ").text("MVM     ").number(1, 4).text("MVM ").number(1, 4).add(body);
    t.out[9] = checksum(t.out);
    return t.out;
}

Bytes dsdt_body(std::span<const Slot> slots) {
    Bytes devices;
    devices.text("\\_SB_");
    for (std::size_t i = 0; i < slots.size(); ++i) {
        Bytes resources, number;
        resources.number(0x86, 1).number(9, 2).number(1, 1).number(slots[i].base, 4).number(slots[i].window, 4);    // memory
        resources.number(0x89, 1).number(6, 2).number(0x0b, 1).number(1, 1).number(slots[i].line, 4);              // edge interrupt, shared
        number.named("_UID").number(0x0a, 1).number(i, 1);
        devices.device(std::format("V{:03X}", i), "LNRO0005", std::move(resources), number);
    }
    devices.device("PEVT", "QEMU0001", Bytes{}.ports(kPanicPort, 1));
    devices.device("RTC_", "PNP0B00", Bytes{}.ports(kClockPort, 2));    // the clock interrupts nobody

    Bytes body;
    body.package({0x10}, devices);    // Scope (\_SB)
    Bytes off;
    off.number(4, 1).number(0x0a, 1).number(kSleepType, 1).number(0x0a, 1).number(kSleepType, 1).number(0, 1).number(0, 1);
    body.named("\\_S5_").package({0x12}, off);    // how the machine is powered off
    return body;
}

// The RSDP at kAcpi and the tables behind it. False when they do not fit below the megabyte.
bool write_acpi(Target& target, std::uint32_t processors, std::span<const Slot> slots) {
    std::uint64_t at = kAcpi + 0x40;
    const auto place = [&](const std::vector<std::byte>& bytes) {
        const auto here = at;
        at += (bytes.size() + 15) & ~std::size_t{15};
        if (at <= kAcpiEnd) target.copy(here, bytes);
        return here;
    };
    const auto dsdt = place(table("DSDT", 2, dsdt_body(slots)));

    Bytes fadt;    // from offset 36
    fadt.number(0, 4).number(dsdt, 4).number(0, 108 - 44);
    fadt.number(kCenturyRegister, 1);
    fadt.number(0x1c, 2);                                  // no VGA, no MSI, no ASPM; the clock is a PC's
    fadt.number(0, 1).number(1u << 20 | 1u << 10, 4);      // hardware-reduced; the reset register works
    fadt.port(kResetPort).number(kResetValue, 1).number(0, 2).number(5, 1);
    fadt.number(0, 8).number(dsdt, 8);
    fadt.number(0, 244 - 148).port(kSleepPort).port(kSleepStatusPort).number(0, 8);
    const auto facp = place(table("FACP", 6, fadt));

    Bytes madt;
    madt.number(0xfee00000, 4).number(1, 4);
    for (std::uint32_t i = 0; i < processors; ++i) madt.number(0, 1).number(8, 1).number(i, 1).number(i, 1).number(1, 4);
    madt.number(1, 1).number(12, 1).number(processors, 1).number(0, 1).number(0xfec00000, 4).number(0, 4);
    const auto apic = place(table("APIC", 5, madt));

    Bytes xsdt_entries;
    xsdt_entries.number(facp, 8).number(apic, 8);
    const auto xsdt = place(table("XSDT", 1, xsdt_entries));

    Bytes rsdp;
    rsdp.text("RSD PTR ").number(0, 1).text("LUBAN ").number(2, 1).number(0, 4).number(36, 4).number(xsdt, 8).number(0, 4);
    rsdp.out[8] = checksum(std::span(rsdp.out).first(20));
    rsdp.out[32] = checksum(rsdp.out);
    target.copy(kAcpi, rsdp.out);
    return at <= kAcpiEnd;
}

// ── Linux ───────────────────────────────────────────────────────────

std::expected<openhal::cpu::Start, std::string> load_linux(const MachineSpec& spec, const Images& images, Target& target) {
    const auto image = images.kernel;
    const std::uint64_t low = std::min(spec.memory_bytes, kLowMemoryEnd);
    const auto sectors = field(image, 0x1f1, 1);
    const std::uint64_t code = (sectors ? sectors + 1 : 5) * 512;
    const std::uint64_t header_end = 0x202 + field(image, 0x201, 1);
    const std::uint64_t at = field(image, 0x258, 8), needs = field(image, 0x260, 4);
    if (code >= image.size() || header_end > image.size() || header_end > 0x2d0) return std::unexpected("the kernel's image is cut short");
    const std::uint64_t size = image.size() - code, room = std::max<std::uint64_t>(needs, size);
    if (at < kMegabyte) return std::unexpected("the kernel's image asks to lie in the first megabyte");
    if (const auto lies = fits(at, room, low); !lies) return std::unexpected(lies.error());

    // The initial files go to the top of the memory below 3 GiB, as far up as the kernel reads them.
    const std::uint64_t most = field(image, 0x22c, 4) + 1;
    const auto files_at = target.below(std::min(low, most > 1 ? most : low), at + room, images.initial_files);
    if (!files_at) return std::unexpected(files_at.error());
    target.copy(at, image.subspan(static_cast<std::size_t>(code)));

    // The boot parameters ("zero page"): the image's setup header and what the machine says.
    target.copy(kInformation + 0x1f1, image.subspan(0x1f1, static_cast<std::size_t>(header_end - 0x1f1)));
    target.put(kInformation + 0x210, 0xff, 1);                                   // a loader with no number
    target.put(kInformation + 0x211, field(image, 0x211, 1) | 0x81, 1);          // loaded high; the heap is given
    target.put(kInformation + 0x224, 0xfe00, 2);
    target.put(kInformation + 0x228, kCommandLine, 4);
    target.put(kInformation + 0x218, *files_at, 4);
    target.put(kInformation + 0x21c, images.initial_files.size(), 4);
    target.put(kInformation + 0x070, kAcpi, 8);
    struct Range { std::uint64_t at, size; std::uint32_t kind; };
    std::vector<Range> map{{0, 0x9fc00, 1}, {0x9fc00, 0x400, 2}, {kAcpi, kAcpiEnd - kAcpi, 2}, {kMegabyte, low - kMegabyte, 1}};
    if (spec.memory_bytes > low) map.push_back({kHighMemoryStart, spec.memory_bytes - low, 1});
    target.put(kInformation + 0x1e8, map.size(), 1);
    for (std::size_t i = 0; i < map.size(); ++i) {
        target.put(kInformation + 0x2d0 + 20 * i, map[i].at, 8);
        target.put(kInformation + 0x2d8 + 20 * i, map[i].size, 8);
        target.put(kInformation + 0x2e0 + 20 * i, map[i].kind, 4);
    }

    // Long mode: the first 4 GiB at their own addresses in pages of 2 MiB, and the two segments.
    target.put(kPageTables, (kPageTables + 0x1000) | 3, 8);
    for (std::uint64_t i = 0; i < 4; ++i) target.put(kPageTables + 0x1000 + 8 * i, (kPageTables + 0x2000 + 0x1000 * i) | 3, 8);
    for (std::uint64_t i = 0; i < 2048; ++i) target.put(kPageTables + 0x2000 + 8 * i, i << 21 | 0x83, 8);
    target.put(kGdt + 16, 0x00af9b000000ffffull, 8);
    target.put(kGdt + 24, 0x00cf93000000ffffull, 8);
    return openhal::cpu::Start{.mode = openhal::cpu::Mode::x86_64_long, .instruction = at + 0x200, .stack = kStack,
                               .argument0 = kInformation, .page_table = kPageTables, .descriptor_table = kGdt, .descriptor_limit = 31};
}

// ── multiboot ───────────────────────────────────────────────────────

std::expected<openhal::cpu::Start, std::string> load_multiboot(const MachineSpec& spec, const Images& images, Target& target) {
    const auto image = images.kernel;
    std::size_t header = 0;
    while (header + 32 <= image.size() && field(image, header, 4) != 0x1badb002) header += 4;
    const auto own = field(image, header + 12, 4), load = field(image, header + 16, 4), load_end = field(image, header + 20, 4),
               zero_end = field(image, header + 24, 4), entry = field(image, header + 28, 4);
    const std::uint64_t low = std::min(spec.memory_bytes, kLowMemoryEnd);
    // `recognize` has held the addresses to the image; here they are held to the machine.
    if (load < kMegabyte || std::max(load_end, zero_end) > low)
        return std::unexpected(std::format("the kernel asks to lie at {:#x} to {:#x}, outside what this machine gives it", load, std::max(load_end, zero_end)));
    target.copy(load, image.subspan(static_cast<std::size_t>(header - (own - load)), static_cast<std::size_t>(load_end - load)));
    target.put(kInformation, 1 | 4, 4);                                      // memory sizes and a command line
    target.put(kInformation + 4, 639, 4);
    target.put(kInformation + 8, (low - kMegabyte) >> 10, 4);
    target.put(kInformation + 16, kCommandLine, 4);
    return openhal::cpu::Start{.mode = openhal::cpu::Mode::x86_32_protected, .instruction = entry, .stack = kStack,
                               .argument0 = 0x2badb002, .argument1 = kInformation};
}

}  // namespace

std::expected<openhal::cpu::Start, std::string> load(const MachineSpec& spec, const Images& images, std::span<const Slot> slots,
                                                     Target& target) {
    target.copy(kCommandLine, std::as_bytes(std::span(spec.kernel.command_line)));
    if (!write_acpi(target, spec.processors, slots)) return std::unexpected("the machine's description does not fit below the first megabyte");
    return spec.kernel.boot == Boot::multiboot ? load_multiboot(spec, images, target) : load_linux(spec, images, target);
}

}  // namespace luban::mvm::boot::x86
