// luban.mvm.board: what a machine has where, besides its processors and memory (openhal 0.6 §8): the
// places of its devices, and the registers of its own -- a serial port for what a kernel says before it has
// drivers, a clock that knows the date, and the places at which a kernel powers off, resets and says that it
// panicked. Those are ports on x86_64; on arm64 they are in memory, and powering off and resetting are the
// processors' provider's (PSCI).
export module luban.mvm.board;

import std;
import openhal.cpu;

export namespace luban::mvm {

// A virtio-mmio device at its place.
struct Slot {
    std::uint64_t base { 0 };
    std::uint64_t window { 0x1000 };
    std::uint32_t line { 0 };
};
inline constexpr std::size_t   kMostDevices = 64;
inline constexpr std::uint64_t kDeviceRoom = 0x1000;
// The place of a machine's device number `number`, which is less than `kMostDevices`.
Slot slot_of(std::size_t number, std::uint64_t window);
// Where memory a device places while the machine runs begins: above the machine's own, on a round address. `before` is what
// devices before it were given there.
std::uint64_t shared_at(std::uint64_t memory_bytes, std::uint64_t before);

// The ports of an x86_64 machine. ACPI's sleep registers (hardware-reduced): the control byte is where
// openhal fixes it, for a kernel that reads no tables; S5 is sleep type 0.
inline constexpr std::uint16_t kSerialPort = 0x3f8, kKeyboardPort = 0x64, kClockPort = 0x70, kPanicPort = 0x505, kResetPort = 0x601,
                               kSleepStatusPort = 0x604, kSleepPort = 0x605;
inline constexpr std::uint8_t  kSleepType = 0, kResetValue = 0x52, kCenturyRegister = 0x32;

// The registers of an arm64 machine, each in a page of its own.
inline constexpr std::uint64_t kSerialPage = 0xd0100000, kPanicPage = 0xd0101000, kClockPage = 0xd0102000, kPage = 0x1000;

struct Ended {
    openhal::cpu::End how { openhal::cpu::End::fault };
    std::string       reason;
};

class Board {
public:
    using Serial = std::function<void(std::span<const std::byte>)>;
    using Now    = std::function<std::int64_t()>;    // seconds since 1970, UTC

    // `serial` is given what the kernel writes to the serial port; without `now` the date is the system's.
    explicit Board(Serial serial = {}, Now now = {});

    // What an access reads; 0 for a write.
    std::uint64_t port(const openhal::cpu::Access& access);
    std::uint64_t memory(const openhal::cpu::Access& access);

    // What a kernel reads from the serial port, which it asks after (no interrupt says it is there). What is
    // not read is kept up to 64 KiB, and what is beyond that is lost.
    void type(std::span<const std::byte> bytes);

    // How the kernel ended the machine, once it has.
    const std::optional<Ended>& ended() const { return ended_; }

private:
    void         end(openhal::cpu::End how, std::string_view why);
    std::uint8_t serial(std::uint64_t at);
    void         serial(std::uint64_t at, std::uint8_t value);
    std::uint8_t clock(std::uint8_t at) const;

    Serial                serial_;
    Now                   now_;
    std::deque<std::byte> typed_;                // what the kernel has not read yet
    bool                  divisor_ { false };    // the serial port's first two registers are the divisor's while set
    std::uint8_t          chosen_ { 0 };         // the clock's register that its second port is
    std::optional<Ended>  ended_;
};

// What is read where nothing is.
constexpr std::uint64_t nothing(std::uint32_t size) { return size >= 8 ? ~0ull : (1ull << (8 * size)) - 1; }

}  // namespace luban::mvm

module :private;

namespace luban::mvm {

namespace cpu = openhal::cpu;

namespace {

constexpr std::uint64_t kDevices = 0xd0000000;
// The interrupt lines a device may have: below them are those a kernel for x86_64 takes for what a PC has (the
// clock's is 8). Devices beyond their number share them: each is edge triggered and said to be shared, and a
// driver asks every device of a line.
constexpr std::uint32_t kFirstLine = 9, kLines = 24;

constexpr std::size_t kMostTyped = 65536;

}  // namespace

Slot slot_of(std::size_t number, std::uint64_t window) {
    return {kDevices + number * kDeviceRoom, window, kFirstLine + static_cast<std::uint32_t>(number % (kLines - kFirstLine))};
}

std::uint64_t shared_at(std::uint64_t memory_bytes, std::uint64_t before) {
    constexpr std::uint64_t kRound = 1ull << 30;
    const auto above = cpu::kHighMemoryStart + (memory_bytes - std::min(memory_bytes, cpu::kLowMemoryEnd));
    return (above + kRound - 1) / kRound * kRound + before;
}

Board::Board(Serial serial, Now now) : serial_(std::move(serial)), now_(std::move(now)) {
    if (!now_) now_ = [] { return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()).time_since_epoch().count(); };
}

void Board::end(cpu::End how, std::string_view why) {
    if (!ended_) ended_ = Ended{how, std::string(why)};
}

void Board::type(std::span<const std::byte> bytes) {
    typed_.append_range(bytes.first(std::min(bytes.size(), kMostTyped - std::min(typed_.size(), kMostTyped))));
}

// ── the serial port ─────────────────────────────────────────────────

// A 16550's transmit and receive registers (openhal §8.5), polled: it has always sent everything, and says
// whether there is something to read.

void Board::serial(std::uint64_t at, std::uint8_t value) {
    if (at == 3) divisor_ = value & 0x80;
    const auto byte = static_cast<std::byte>(value);
    if (at == 0 && !divisor_ && serial_) serial_(std::span(&byte, 1));
}

std::uint8_t Board::serial(std::uint64_t at) {
    switch (at) {
        case 0: {
            if (divisor_ || typed_.empty()) return 0;
            const auto first = std::to_integer<std::uint8_t>(typed_.front());
            typed_.pop_front();
            return first;
        }
        case 2: return 0x01;    // no interrupt pends
        case 5: return typed_.empty() ? 0x60 : 0x61;    // ready for the next byte; one has arrived
        case 6: return 0xb0;    // the other end is there
        default: return 0;
    }
}

// ── the clock ───────────────────────────────────────────────────────

// A PC's: the date in UTC, in decimal digits. It is read only, its alarm never goes off.
std::uint8_t Board::clock(std::uint8_t at) const {
    using namespace std::chrono;
    const auto digits = [](auto value) { return static_cast<std::uint8_t>(static_cast<unsigned>(value) / 10 << 4 | static_cast<unsigned>(value) % 10); };
    const sys_seconds now{seconds{now_()}};
    const auto day = floor<days>(now);
    const year_month_day date{day};
    const hh_mm_ss time{now - day};
    const int year = static_cast<int>(date.year());
    switch (at) {
        case 0x00: return digits(time.seconds().count());
        case 0x02: return digits(time.minutes().count());
        case 0x04: return digits(time.hours().count());
        case 0x06: return digits(weekday{day}.c_encoding() + 1);
        case 0x07: return digits(static_cast<unsigned>(date.day()));
        case 0x08: return digits(static_cast<unsigned>(date.month()));
        case 0x09: return digits(year % 100);
        case kCenturyRegister: return digits(year / 100);
        case 0x0a: return 0x26;    // it is not being changed
        case 0x0b: return 0x02;    // decimal digits, 24 hours
        case 0x0d: return 0x80;    // its battery holds
        default: return 0;
    }
}

// ── ports ───────────────────────────────────────────────────────────

std::uint64_t Board::port(const cpu::Access& access) {
    const auto at = static_cast<std::uint16_t>(access.address);
    if (at >= kSerialPort && at < kSerialPort + 8) {
        if (!access.write) return serial(at - kSerialPort);
        serial(at - kSerialPort, static_cast<std::uint8_t>(access.value));
        return 0;
    }
    if (!access.write) {
        if (at == kKeyboardPort || at == kSleepPort || at == kSleepStatusPort) return 0;    // nothing pends
        if (at == kPanicPort) return 1;                                                     // a panic can be told
        if (at == kClockPort + 1) return clock(chosen_);
        return nothing(access.size);
    }
    // A write of several bytes puts each at the port after the one before (openhal §8.8).
    for (std::uint32_t i = 0; i < std::min(access.size, 4u); ++i) {
        const auto to = static_cast<std::uint16_t>(at + i);
        const auto byte = static_cast<std::uint8_t>(access.value >> (8 * i));
        if (to == kClockPort) chosen_ = byte & 0x7f;
        else if (to == kKeyboardPort && byte == 0xfe) end(cpu::End::reboot, "the kernel reset the machine at the keyboard controller");
        else if (to == kResetPort && byte == kResetValue) end(cpu::End::reboot, "the kernel reset the machine");
        else if (to == kSleepPort && (byte & 0x20) && ((byte >> 2) & 7) == kSleepType) end(cpu::End::power_off, "the kernel powered the machine off");
        else if (to == kPanicPort && (byte & 1)) end(cpu::End::crashed, "the kernel panicked");
    }
    return 0;
}

// ── registers in memory ─────────────────────────────────────────────

std::uint64_t Board::memory(const cpu::Access& access) {
    const std::uint64_t page = access.address & ~(kPage - 1), at = access.address & (kPage - 1);
    if (page == kSerialPage) {
        if (!access.write) return serial(at);
        serial(at, static_cast<std::uint8_t>(access.value));
        return 0;
    }
    if (page == kPanicPage) {
        if (!access.write) return at == 0 ? 1 : 0;
        if (at == 0 && (access.value & 1)) end(cpu::End::crashed, "the kernel panicked");
        return 0;
    }
    if (page == kClockPage) {
        // An ARM PL031: the date in seconds in its first register; the last eight say what it is.
        constexpr std::array<std::uint8_t, 8> kNumber {0x31, 0x10, 0x14, 0x00, 0x0d, 0xf0, 0x05, 0xb1};
        if (access.write) return 0;
        if (at == 0) return static_cast<std::uint32_t>(now_());
        if (at == 0x0c) return 1;    // it runs
        if (at >= 0xfe0) return kNumber[(at - 0xfe0) / 4];
        return 0;
    }
    return access.write ? 0 : nothing(access.size);
}

}  // namespace luban::mvm
