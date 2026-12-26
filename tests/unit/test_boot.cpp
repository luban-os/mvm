// luban.mvm: what a kernel finds in the machine's memory when its first processor starts (openhal §8).
// The memory here is the test's own; nothing runs.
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
constexpr std::size_t kRam = 32u << 20;

void put(Image& image, std::size_t at, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) image[at + i] = static_cast<std::byte>(value >> (8 * i));
}
std::uint64_t at(const Image& image, std::size_t where, std::size_t size = 4) {
    std::uint64_t value = 0;
    for (std::size_t i = size; i > 0; --i) value = value << 8 | std::to_integer<std::uint64_t>(image[where + i - 1]);
    return value;
}
std::string text(const Image& image, std::size_t where, std::size_t length) {
    return {reinterpret_cast<const char*>(image.data() + where), length};
}
unsigned sum(const Image& image, std::size_t where, std::size_t length) {
    unsigned total = 0;
    for (std::size_t i = 0; i < length; ++i) total += std::to_integer<unsigned>(image[where + i]);
    return total & 0xff;
}

// A bzImage of one setup sector whose protected-mode code is `code` bytes, to be placed at 16 MiB.
Image linux_kernel(std::size_t code = 4096) {
    Image image(1024 + code, std::byte{0x90});
    std::ranges::fill_n(image.begin(), 1024, std::byte{0});
    put(image, 0x1f1, 1, 1);                 // setup sectors
    put(image, 0x201, 0x6a, 1);              // the header ends at 0x26c
    put(image, 0x202, 0x53726448, 4);
    put(image, 0x206, 0x020f, 2);
    put(image, 0x22c, 0x7fffffff, 4);        // how high the initial files may lie
    put(image, 0x236, 1, 2);                 // a 64-bit entry
    put(image, 0x258, 16u << 20, 8);         // where it prefers to be
    put(image, 0x260, 0x10000, 4);           // how much it takes
    return image;
}

// A multiboot image loaded at 1 MiB, entered 0x20 bytes into it.
Image multiboot_kernel() {
    Image image(0x800, std::byte{0x90});
    const std::array<std::uint32_t, 8> header {0x1badb002, 0x10000, 0u - 0x1badb002u - 0x10000u,
                                               0x100000, 0x100000, 0x100800, 0x101000, 0x100020};
    for (std::size_t i = 0; i < header.size(); ++i) put(image, 4 * i, header[i], 4);
    return image;
}

struct Loaded {
    Image                                   ram = Image(kRam);
    std::expected<cpu::Start, std::string>  start;
};
Loaded loaded(const MachineSpec& spec, const Image& kernel, const Image& files = {}, std::span<const Slot> slots = {}) {
    Loaded l;
    l.start = load(spec, {kernel, files}, slots, openhal::machine::Memory{l.ram});
    return l;
}

const std::array<Slot, 2> kSlots {slot_of(0, 0x1000), slot_of(1, 0x200)};

}  // namespace

UTest Boot__ALinuxIsToldAboutTheMachine{"Boot.ALinuxIsToldAboutTheMachine", tag{"boot"}, clause{"MVM-BOOT-LINUX"}, [] {
    const Image files(5000, std::byte{7});
    MachineSpec spec{.processors = 3, .memory_bytes = kRam, .kernel = {.command_line = "console=hvc0 quiet", .initial_files = true}};
    const auto l = loaded(spec, linux_kernel(), files, kSlots);
    expect(fatal(l.start.has_value())) << l.start.error_or("");
    const auto& ram = l.ram;
    expect(l.start->mode == cpu::Mode::x86_64_long);
    expect(eq(l.start->instruction, (16u << 20) + 0x200u));
    expect(eq(l.start->argument0, 0x7000u));
    expect(eq(at(ram, 16u << 20, 1), 0x90u)) << "the protected-mode code is where the kernel prefers it";
    expect(eq(at(ram, 0x7000 + 0x202), 0x53726448u)) << "the setup header is in the boot parameters";
    expect(eq(at(ram, 0x7000 + 0x210, 1), 0xffu));
    const auto line = at(ram, 0x7000 + 0x228);
    expect(eq(text(ram, line, spec.kernel.command_line.size() + 1), spec.kernel.command_line + '\0'));
    const auto files_at = at(ram, 0x7000 + 0x218);
    expect(eq(at(ram, 0x7000 + 0x21c), files.size()));
    expect(files_at % 4096 == 0u && files_at + files.size() <= kRam);
    expect(std::ranges::equal(std::span(ram).subspan(files_at, files.size()), files));
    // The memory map: what is usable, and the hole the tables are in.
    const auto entries = at(ram, 0x7000 + 0x1e8, 1);
    std::uint64_t usable = 0, top = 0;
    for (std::size_t i = 0; i < entries; ++i) {
        const auto from = at(ram, 0x7000 + 0x2d0 + 20 * i, 8), size = at(ram, 0x7000 + 0x2d8 + 20 * i, 8);
        expect(from >= top) << "the entries are in order and apart";
        top = from + size;
        if (at(ram, 0x7000 + 0x2e0 + 20 * i) == 1) usable += size;
        else expect(from + size <= 0x100000u);
    }
    expect(eq(top, kRam));
    expect(eq(usable, 0x9fc00 + kRam - 0x100000));
    // Long mode: the pages map an address to itself.
    const auto first = at(ram, at(ram, l.start->page_table, 8) & ~0xfffull, 8) & ~0xfffull;
    expect(eq(at(ram, first + 8 * 9, 8), (9ull << 21) | 0x83));
    expect(eq(at(ram, l.start->descriptor_table + 16, 8), 0x00af9b000000ffffull));
}};

// Where the processors' provider knows how fast the time stamp counter counts, an x86_64 Linux is told.
UTest Boot__ALinuxIsToldHowFastItsCounterCounts{"Boot.ALinuxIsToldHowFastItsCounterCounts", tag{"boot"}, clause{"MVM-BOOT-LINUX"}, [] {
    const auto told = [](std::string said) {
        Image ram(kRam);
        const MachineSpec spec{.memory_bytes = kRam, .kernel = {.command_line = std::move(said)}};
        const auto start = load(spec, {linux_kernel(), {}}, {}, openhal::machine::Memory{ram}, 2'500'000'999);
        expect(fatal(start.has_value())) << start.error_or("");
        return std::string(reinterpret_cast<const char*>(ram.data() + at(ram, 0x7000 + 0x228)));
    };
    expect(eq(told("console=hvc0"), std::string("console=hvc0 tsc_early_khz=2500000")));
    expect(eq(told("tsc_early_khz=1000 quiet"), std::string("tsc_early_khz=1000 quiet")));    // the caller's own
    expect(eq(told("quiet -- -v"), std::string("quiet tsc_early_khz=2500000 -- -v")));
    expect(eq(told(""), std::string("tsc_early_khz=2500000")));
}};

UTest Boot__ALinuxFindsItsDevicesInTheTables{"Boot.ALinuxFindsItsDevicesInTheTables", tag{"boot"}, clause{"MVM-BOOT-LINUX"}, [] {
    const auto l = loaded({.processors = 3, .memory_bytes = kRam}, linux_kernel(), {}, kSlots);
    expect(fatal(l.start.has_value()));
    const auto& ram = l.ram;
    const auto rsdp = at(ram, 0x7000 + 0x70, 8);
    expect(eq(text(ram, rsdp, 8), "RSD PTR "));
    expect(sum(ram, rsdp, 20) == 0u && sum(ram, rsdp, 36) == 0u);
    const auto whole = [&](std::uint64_t table, std::string_view name) {
        expect(eq(text(ram, table, 4), name));
        expect(eq(sum(ram, table, at(ram, table + 4)), 0u)) << name;
        return at(ram, table + 4);
    };
    const auto xsdt = at(ram, rsdp + 24, 8);
    expect(eq(whole(xsdt, "XSDT"), 36u + 2 * 8));
    const auto facp = at(ram, xsdt + 36, 8), madt = at(ram, xsdt + 44, 8);
    expect(eq(whole(facp, "FACP"), 276u));
    expect((at(ram, facp + 112) >> 20 & 1) == 1u) << "the machine is hardware-reduced";
    const auto madt_length = whole(madt, "APIC");
    std::size_t processors = 0;
    for (std::uint64_t entry = madt + 44; entry < madt + madt_length; entry += at(ram, entry + 1, 1))
        processors += at(ram, entry, 1) == 0;
    expect(eq(processors, 3u));
    const auto dsdt = at(ram, facp + 40);
    const auto length = whole(dsdt, "DSDT");
    const auto aml = text(ram, dsdt, length);
    std::size_t devices = 0;
    for (auto found = aml.find("LNRO0005"); found != std::string::npos; found = aml.find("LNRO0005", found + 1)) ++devices;
    expect(eq(devices, kSlots.size()));
    for (const auto& slot : kSlots) {
        std::string base(4, '\0');
        for (int i = 0; i < 4; ++i) base[i] = static_cast<char>(slot.base >> (8 * i));
        expect(aml.contains(base));
    }
    expect(aml.contains("QEMU0001") && aml.contains("_S5_") && aml.contains("PNP0B00"));
    expect(eq(at(ram, facp + 109, 2) & 0x20, 0u) && eq(at(ram, facp + 108, 1), 0x32u)) << "there is a PC's clock, and where its century is";
}};

UTest Boot__WhatDoesNotFitBelowThreeGibibytesContinuesAtFour{"Boot.WhatDoesNotFitBelowThreeGibibytesContinuesAtFour",
                                                              tag{"boot"}, clause{"MVM-BOOT-LINUX"}, [] {
    const auto l = loaded({.memory_bytes = 4ull << 30}, linux_kernel());    // only its low pages are looked at
    expect(fatal(l.start.has_value())) << l.start.error_or("");
    const auto last = 0x7000 + 0x2d0 + 20 * (at(l.ram, 0x7000 + 0x1e8, 1) - 1);
    expect(eq(at(l.ram, last, 8), 4ull << 30));
    expect(eq(at(l.ram, last + 8, 8), 1ull << 30));
}};

UTest Boot__AMultibootKernelIsEnteredInProtectedMode{"Boot.AMultibootKernelIsEnteredInProtectedMode", tag{"boot"},
                                                     clause{"MVM-BOOT-MULTIBOOT"}, [] {
    const auto l = loaded({.memory_bytes = kRam, .kernel = {.boot = Boot::multiboot, .command_line = "say"}}, multiboot_kernel());
    expect(fatal(l.start.has_value())) << l.start.error_or("");
    expect(l.start->mode == cpu::Mode::x86_32_protected);
    expect(eq(l.start->instruction, 0x100020u));
    expect(eq(l.start->argument0, 0x2badb002u));
    const auto information = l.start->argument1;
    expect(eq(at(l.ram, information), 5u)) << "memory sizes and a command line";
    expect(eq(at(l.ram, information + 8), (kRam - (1u << 20)) >> 10));
    expect(eq(text(l.ram, at(l.ram, information + 16), 4), std::string("say") + '\0'));
    expect(eq(at(l.ram, 0x100000), 0x1badb002u));
    expect(eq(at(l.ram, 0x1007ff, 1), 0x90u));
    expect(eq(at(l.ram, 0x100800, 1), 0u)) << "what the file does not hold stays zero";
}};

UTest Boot__TheMultibootHeaderWhoseSumIsRightIsUsed{"Boot.TheMultibootHeaderWhoseSumIsRightIsUsed", tag{"boot"},
                                                     clause{"MVM-BOOT-MULTIBOOT"}, [] {
    // What only looks like a header comes first, and says other addresses.
    Image image = multiboot_kernel();
    std::copy_n(image.begin(), 32, image.begin() + 0x40);
    put(image, 0x40 + 12, 0x100040, 4);    // where the second one lies
    put(image, 8, 1, 4);                   // the sum of the first
    put(image, 28, 0x100400, 4);           // where it is entered
    expect(recognize(image) == Boot::multiboot);
    const auto l = loaded({.memory_bytes = kRam, .kernel = {.boot = Boot::multiboot}}, image);
    expect(fatal(l.start.has_value())) << l.start.error_or("");
    expect(eq(l.start->instruction, 0x100020u));
}};

UTest Boot__AKernelThatDoesNotFitSaysWhy{"Boot.AKernelThatDoesNotFitSaysWhy", tag{"boot"}, clause{"MVM-REFUSED-BEFORE-START"}, [] {
    const auto why = [](const Loaded& l) { return l.start.error_or("placed"); };
    expect(why(loaded({.memory_bytes = 8u << 20}, linux_kernel())).starts_with("the kernel needs memory"));
    expect(why(loaded({.memory_bytes = kRam, .kernel = {.initial_files = true}}, linux_kernel(), Image(20u << 20)))
               .starts_with("the kernel and its initial files"));
    expect(eq(why(loaded({.memory_bytes = kRam, .kernel = {.command_line = std::string(4096, 'a')}}, linux_kernel())),
              std::string("the command line is longer than 4095 bytes")));
    expect(why(loaded({.memory_bytes = kRam}, multiboot_kernel())).starts_with("the kernel is started the way of multiboot"));
    Image low = multiboot_kernel();
    for (const auto [word, value] : {std::pair{3, 0x10000u}, {4, 0x10000u}, {5, 0x10800u}, {6, 0x11000u}, {7, 0x10020u}})
        put(low, 4 * word, value, 4);
    expect(why(loaded({.memory_bytes = kRam, .kernel = {.boot = Boot::multiboot}}, low)).starts_with("the kernel asks to lie"));
}};
