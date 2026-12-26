// luban.mvm: the registers a machine has of its own, asked as a guest asks them (openhal §8.5, §8.8). How the
// machine ends by them is in test_machine.cpp.
import std;
import luban.mvm;
import mcpplibs.mtest;
import openhal.cpu;

using namespace mcpplibs::mtest;
using namespace luban::mvm;
namespace cpu = openhal::cpu;

namespace {

struct Guest {
    std::string  said;
    std::int64_t date { 0 };
    Board        board{[this](std::span<const std::byte> bytes) { for (const auto b : bytes) said += static_cast<char>(b); },
                       [this] { return date; }};

    std::uint64_t in(std::uint16_t port, std::uint32_t size = 1) { return board.port({0, cpu::Space::port, port, size, false, 0}); }
    void out(std::uint16_t port, std::uint64_t value, std::uint32_t size = 1) { board.port({0, cpu::Space::port, port, size, true, value}); }
    std::uint64_t load(std::uint64_t at, std::uint32_t size = 4) { return board.memory({0, cpu::Space::memory, at, size, false, 0}); }
    void store(std::uint64_t at, std::uint64_t value, std::uint32_t size = 4) { board.memory({0, cpu::Space::memory, at, size, true, value}); }

    unsigned clock(std::uint8_t at) {    // a register of the PC's clock, its decimal digits read
        out(kClockPort, 0x80 | at);      // the top bit is not the register's
        const auto value = static_cast<unsigned>(in(kClockPort + 1));
        return (value >> 4) * 10 + (value & 15);
    }
};

}  // namespace

UTest Board__TheClockOfAPcTellsTheDate{"Board.TheClockOfAPcTellsTheDate", tag{"board"}, clause{"MVM-CLOCK"}, [] {
    using namespace std::chrono;
    using namespace std::literals;
    Guest guest;
    for (const auto& [date, weekday] : {std::pair{sys_days{2026y / December / 24} + 13h + 5min + 59s, 5u},
                                        std::pair{sys_days{2000y / February / 29} + 0h + 0min + 0s, 3u},
                                        std::pair{sys_days{2100y / January / 1} + 23h + 59min + 7s, 6u}}) {
        guest.date = date.time_since_epoch().count();
        const auto day = floor<days>(date);
        const year_month_day is{day};
        const hh_mm_ss time{date - day};
        expect(eq(guest.clock(0x32) * 100 + guest.clock(0x09), static_cast<unsigned>(static_cast<int>(is.year()))));
        expect(eq(guest.clock(0x08), static_cast<unsigned>(is.month())) && eq(guest.clock(0x07), static_cast<unsigned>(is.day())));
        expect(eq(guest.clock(0x06), weekday));
        expect(eq(guest.clock(0x04), time.hours().count()) && eq(guest.clock(0x02), time.minutes().count())
               && eq(guest.clock(0x00), time.seconds().count()));
    }
    // What a driver asks first: that the date is not being changed, how it is written, that the battery holds.
    guest.out(kClockPort, 0x0a);
    expect(eq(guest.in(kClockPort + 1) & 0x80, 0u));
    guest.out(kClockPort, 0x0b);
    expect(eq(guest.in(kClockPort + 1) & 0x06, 0x02u));
    guest.out(kClockPort, 0x0d);
    expect(eq(guest.in(kClockPort + 1), 0x80u));
    guest.out(kClockPort + 1, 0);    // it cannot be set
    expect(eq(guest.in(kClockPort + 1), 0x80u));
}};

UTest Board__TheClockInMemoryTellsTheDate{"Board.TheClockInMemoryTellsTheDate", tag{"board"}, clause{"MVM-CLOCK"}, [] {
    Guest guest;
    guest.date = 1'798'117'559;
    expect(eq(guest.load(kClockPage), 1'798'117'559u));
    guest.store(kClockPage + 0x08, 5);    // it cannot be set
    expect(eq(guest.load(kClockPage), 1'798'117'559u));
    guest.date = 5'000'000'000;           // the register has 32 bits
    expect(eq(guest.load(kClockPage), 5'000'000'000u - (1ull << 32)));
    std::vector<std::uint64_t> number;    // by which a kernel knows an ARM PL031
    for (std::uint64_t at = 0xfe0; at < 0x1000; at += 4) number.push_back(guest.load(kClockPage + at));
    expect(number == std::vector<std::uint64_t>{0x31, 0x10, 0x14, 0, 0x0d, 0xf0, 0x05, 0xb1});
    expect(eq(guest.load(kClockPage + 0x0c), 1u));
}};

UTest Board__TheClockIsTheSystemsUnlessGiven{"Board.TheClockIsTheSystemsUnlessGiven", tag{"board"}, clause{"MVM-CLOCK"}, [] {
    Board board;
    const auto date = [] { return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()).time_since_epoch().count(); };
    const auto before = date();
    const auto told = static_cast<std::int64_t>(board.memory({0, cpu::Space::memory, kClockPage, 4, false, 0}));
    expect(before <= told && told <= date());
}};

UTest Board__TheSerialPortIsTheSameInMemory{"Board.TheSerialPortIsTheSameInMemory", tag{"board"}, clause{"MVM-SERIAL"}, [] {
    Guest guest;
    guest.board.type(std::as_bytes(std::span(std::string_view("ok"))));
    expect(eq(guest.load(kSerialPage + 5, 1), 0x61u)) << "one has arrived, and there is room for the next";
    expect(eq(guest.load(kSerialPage, 1), std::uint64_t{'o'}) && eq(guest.in(kSerialPort), std::uint64_t{'k'}));
    expect(eq(guest.load(kSerialPage + 5, 1), 0x60u));
    guest.store(kSerialPage + 3, 0x80, 1);    // the divisor, which is not what is said
    guest.store(kSerialPage, 'x', 1);
    guest.store(kSerialPage + 3, 0x03, 1);
    for (const char c : std::string_view("hello")) guest.store(kSerialPage, static_cast<unsigned char>(c), 1);
    expect(eq(guest.said, std::string("hello")));
    // What nobody reads is kept, but not without end.
    guest.board.type(std::vector<std::byte>(70'000, std::byte{'x'}));
    std::size_t kept = 0;
    while (guest.load(kSerialPage + 5, 1) & 1) kept += guest.load(kSerialPage, 1) == 'x';
    expect(eq(kept, 65'536uz));
}};

UTest Board__MemoryADevicePlacesIsAboveTheMachines{"Board.MemoryADevicePlacesIsAboveTheMachines", tag{"board"}, clause{"MVM-DEVICES"}, [] {
    constexpr std::uint64_t kGiB = 1ull << 30;
    expect(eq(shared_at(kGiB, 0), cpu::kHighMemoryStart) and eq(shared_at(cpu::kLowMemoryEnd, kGiB), cpu::kHighMemoryStart + kGiB));
    for (const std::uint64_t memory : {cpu::kLowMemoryEnd + 4096, 5 * kGiB, 64 * kGiB, 64 * kGiB + 4096}) {
        const auto at = shared_at(memory, 0);
        expect(at % kGiB == 0u and at >= cpu::kHighMemoryStart + memory - cpu::kLowMemoryEnd) << memory;
    }
}};

UTest Board__APanicIsToldInMemoryToo{"Board.APanicIsToldInMemoryToo", tag{"board"}, clause{"MVM-ENDINGS"}, [] {
    Guest guest;
    expect(eq(guest.load(kPanicPage, 1), 1u)) << "a panic can be told";
    guest.store(kPanicPage, 2, 1);
    expect(!guest.board.ended()) << "a kernel that is loading its crash dump's";
    guest.store(kPanicPage, 1, 1);
    expect(fatal(guest.board.ended().has_value()));
    expect(guest.board.ended()->how == cpu::End::crashed);
    guest.out(kResetPort, kResetValue);
    expect(guest.board.ended()->how == cpu::End::crashed) << "the first counts";
}};

// Whatever a guest asks, wherever: an answer of the size asked for, and no register beyond a page.
UTest Board__EveryPlaceAnswers{"Board.EveryPlaceAnswers", tag{"board"}, clause{"MVM-DEVICES"}, [] {
    Guest guest;
    std::mt19937_64 random {20261224};
    for (int round = 0; round < 50'000; ++round) {
        const std::uint32_t size = 1u << random() % 4;
        const std::uint64_t mask = nothing(size);
        const auto at = random() % 2 ? kSerialPage + random() % 0x4000 : random();
        const auto port = static_cast<std::uint16_t>(random());
        if (random() % 3 == 0) guest.store(at, random(), size), guest.out(port, random(), size);
        expect(guest.load(at, size) <= std::max<std::uint64_t>(mask, 0xffffffff) && guest.in(port, size) <= mask);
    }
    expect(eq(guest.load(kClockPage + 0x1000), 0xffffffffu) && eq(guest.in(0x1234, 2), 0xffffu)) << "nothing is there";
}};
