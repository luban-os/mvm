// mvm the program: told what to do over openbus, the test being the router; and run by hand. A pretended
// provider shows the conversation on every system. With processors (MVM_E2E_PROVIDER, MVM_E2E_KERNEL as for the
// library's cases) a Linux is run by hand, its console typed at; and one whose initial files are the loader
// alone (MVM_E2E_OKRUN, a static okrun of this system) runs this test image (MVM_E2E_IMAGE, built for
// x86_64-openkal) as its first program.
import std;
import mcpplibs.mtest;
import mcpplibs.os.channel;
import mcpplibs.os.env;
import mcpplibs.os.file;
import mcpplibs.os.fs;
import mcpplibs.os.net;
import mcpplibs.os.process;
import mcpplibs.os.random;
import openbus;
import openhal.cpu;
import openhal.gpu;
import openhal.machine;
import openhal.disk.formats;
import openhal.virtio;
import openhal.virtio.gpu;
import openhal.virtio.input;
import openhal.virtio.sound;
import openkal.conn;
import openkal.datagram;
import openkal.fs;
import openkal.map;
import openkal.process;
import openkal.stream;
import openkal.types;
import luban.mvm;
import luban.mvm.program.options;
import luban.mvm.program.parts;
import openhal.provider;

using namespace mcpplibs::mtest;
namespace os = mcpplibs::os;
namespace cpu = openhal::cpu;
namespace gpu = openhal::gpu;
using openbus::Fields;
using openbus::Frame;
using openbus::Kind;

namespace {

// Starts `mvm` with `arguments`: itself, or, in an ok image, the loader and the image of it.
void set_program(os::process::spawn_options& options, std::vector<std::string> arguments) {
    const auto* given = std::getenv("MCPP_BIN_MVM");
    if (!given) skip("the program is given by `mcpp test`");
    if (const auto loader = os::env::loader()) {
        options.program = *loader;
        arguments.insert(arguments.begin(), given);
    } else {
        options.program = given;
    }
    options.args = std::move(arguments);
}

// ── a processors' provider that only says what one says ──────────────

// Makes what is asked for, and once running writes `line` to the serial port.
void pretend(kal_conn connection, std::string line) {
    const auto say = [&](const cpu::Message& message, const kal_handle* handle = nullptr) {
        auto bytes = cpu::encode(message);
        kal_handle carried = handle ? *handle : kal_handle{};
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), &carried, handle ? 1u : 0u};
        kal_uintptr sent = 0;
        kal_conn_send(connection, &out, &sent);
    };
    std::vector<kal_stream> kept;
    const auto event = [&](bool machine_reads) {
        kal_stream reads{}, writes{};
        kal_process_pipe(&reads, &writes);
        const kal_handle given{kal::kind::stream, machine_reads ? reads.h : writes.h};
        say(cpu::Event{}, &given);
        kal_close(kal_handle{kal::kind::stream_owned, given.h});
        kept.push_back(machine_reads ? writes : reads);
    };
    say(cpu::Hello{.backend = "pretended", .processors = 4, .memory_bytes = 1ull << 30, .modes = {cpu::Mode::x86_32_protected}});
    std::size_t written = 0;
    bool running = false;
    for (;;) {
        std::array<std::byte, cpu::kMaxMessage> bytes;
        std::array<kal_handle, 4> handles;
        kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        if (kal_conn_recv(connection, &in) != kal_ok) break;
        const auto message = cpu::decode(std::span(bytes).first(in.len));
        if (!message) break;
        for (std::size_t i = 0; i < in.count; ++i) kal_close(handles[i]);
        if (std::holds_alternative<cpu::Create>(*message)) say(cpu::Created{});
        else if (std::holds_alternative<cpu::Notify>(*message)) event(true);
        else if (std::holds_alternative<cpu::Interrupt>(*message)) event(false);
        else if (std::holds_alternative<cpu::Register>(*message)) say(cpu::Done{});
        else if (std::holds_alternative<cpu::Pause>(*message)) say(cpu::Paused{});
        else if (std::holds_alternative<cpu::Stop>(*message)) say(cpu::Ended{cpu::End::stopped, "asked to stop"});
        if (std::holds_alternative<cpu::Run>(*message)) running = true;
        // One byte of the line for each message from here on: the run, then each answer.
        if (running && (std::holds_alternative<cpu::Run>(*message) || std::holds_alternative<cpu::Answer>(*message)) && written < line.size())
            say(cpu::Access{0, cpu::Space::port, 0x3f8, 1, true, static_cast<std::uint8_t>(line[written++])});
    }
    for (const auto s : kept) kal_close(kal_handle{kal::kind::stream_owned, s.h});
    kal_close(kal_handle{kal::kind::conn, connection.h});
}

// ── the router's side of the control connection ──────────────────────

struct Router {
    os::process::process program;
    kal_conn             connection{};
    openbus::Decoder     decoder;
    std::string          console, control;    // what has come on the streams opened as 7 and 8
    std::vector<std::string> offered;

    explicit Router(std::vector<std::string> arguments, os::process::stdio err = os::process::stdio::inherit) {
        kal_conn mine{}, theirs{};
        expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) == kal_ok));
        connection = mine;
        auto given = os::channel::endpoint::adopt(theirs.h);
        os::process::spawn_options options;
        set_program(options, std::move(arguments));
        options.input_channel = &given;
        options.out = os::process::stdio::inherit;
        options.err = err;
        options.bound_lifetime = true;
        auto started = os::process::process::spawn(options);
        expect(fatal(started.has_value()));
        program = std::move(*started);
    }
    ~Router() {
        if (connection.h) kal_close(kal_handle{kal::kind::conn, connection.h});
    }
    // More handles than one message carries go over several, each with a part of the frame.
    // Whether all of it went.
    bool send(Kind kind, std::uint32_t channel, std::string payload, std::span<kal_handle> handles = {}, std::uint16_t codec = 2) {
        Frame f;
        f.kind = static_cast<std::uint8_t>(kind);
        f.channel = channel;
        f.codec = codec;
        f.flags = handles.empty() ? 0 : openbus::flag::descriptors;
        f.payload = std::move(payload);
        std::string bytes = openbus::encode(f);
        constexpr std::size_t kPiece = 4096, kBeside = 16;
        std::size_t pieces = std::max((bytes.size() + kPiece - 1) / kPiece, (handles.size() + kBeside - 1) / kBeside);
        for (std::size_t at = 0, first = 0; pieces > 0; --pieces) {
            const auto length = (bytes.size() - at + pieces - 1) / pieces, count = std::min(kBeside, handles.size() - first);
            const kal_message out{sizeof(kal_message), bytes.data() + at, length, handles.data() + first, count};
            kal_uintptr sent = 0;
            if (kal_conn_send(connection, &out, &sent) != kal_ok) return false;
            at += length;
            first += count;
        }
        return true;
    }
    void call(std::uint32_t channel, std::string_view path, const Fields& body = {}, std::span<kal_handle> handles = {}) {
        expect(send(Kind::call, channel, openbus::address(Fields{{"path", std::string("host/h/") + std::string(path)}}, body.encode()), handles));
    }
    void open(std::uint32_t channel, std::string_view path) {
        expect(send(Kind::stream_open, channel, openbus::address(Fields{{"path", std::string(path)}, {"credit", "65536"}}, {})));
    }
    std::optional<Frame> next() {
        for (;;) {
            auto decoded = decoder.next();
            if (!decoded) return std::nullopt;
            if (*decoded) return std::move(**decoded);
            std::array<char, 65536> bytes;
            std::array<kal_handle, 4> handles;
            kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
            if (kal_conn_recv(connection, &in) != kal_ok) return std::nullopt;
            decoder.feed({bytes.data(), in.len});
        }
    }
    // The next frame of `kind` on `channel`; what the streams say meanwhile is kept.
    std::optional<Frame> await(Kind kind, std::uint32_t channel) {
        while (auto f = next()) {
            if (f->is(Kind::stream_data) && f->channel == 7) console += f->payload;
            if (f->is(Kind::stream_data) && f->channel == 8) control += f->payload;
            if (f->is(Kind::offer)) offered.push_back(Fields::decode(f->payload)->value("path"));
            if (f->is(kind) && f->channel == channel) return f;
            if (f->is(Kind::error)) return f;
        }
        return std::nullopt;
    }
    void welcome() {
        const auto hello = next();
        expect(fatal(hello && hello->is(Kind::hello)));
        expect(eq(Fields::decode(hello->payload)->value("openbus"), std::string(openbus::kVersion)));
        expect(send(Kind::welcome, hello->channel, Fields{{"router", "test"}}.encode()));
    }
};

// A file that holds `bytes`, to be sent.
os::file kept(const std::filesystem::path& at, std::span<const std::byte> bytes) {
    {
        std::ofstream out(at, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto file = os::file::open(at);
    expect(fatal(file.has_value()));
    return std::move(*file);
}

std::vector<std::byte> multiboot_kernel() {
    std::vector<std::byte> image(512, std::byte{0xf4});
    const std::array<std::uint32_t, 8> header {0x1badb002, 0x10000, 0u - 0x1badb002u - 0x10000u,
                                               0x100000, 0x100000, 0x100200, 0x100200, 0x100020};
    for (std::size_t i = 0; i < header.size(); ++i)
        for (std::size_t b = 0; b < 4; ++b) image[4 * i + b] = static_cast<std::byte>(header[i] >> (8 * b));
    return image;
}

// How many programs `parent` started and has not waited for, by Linux' /proc.
std::size_t started_by(std::uint64_t parent) {
    std::size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator("/proc")) {
        std::ifstream in(entry.path() / "stat");
        std::string line, state;
        std::getline(in, line);
        std::istringstream after(line.substr(line.rfind(')') + 1));    // the name before it may hold anything
        std::uint64_t by = 0;
        if (after >> state >> by && by == parent) ++count;
    }
    return count;
}

std::string reason_of(const std::optional<Frame>& f) {
    if (!f) return "no answer";
    if (!f->is(Kind::error)) return std::string(openbus::name_of(f->known()));
    const auto fields = Fields::decode(f->payload);
    return fields->value("code") + ": " + fields->value("message");
}

// ── a Linux's first program, which reads a line of the console ───────

void put(std::vector<std::byte>& out, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) out.push_back(static_cast<std::byte>(value >> (8 * i)));
}

// A static x86_64 program of Linux made of `code`, which its data follows.
std::vector<std::byte> linux_program(std::span<const std::byte> code) {
    constexpr std::uint64_t kAt = 0x400000, kHeaders = 64 + 56;
    std::vector<std::byte> elf;
    put(elf, 0x00010102464c457full, 8); put(elf, 0, 8);
    put(elf, 2, 2); put(elf, 62, 2); put(elf, 1, 4); put(elf, kAt + kHeaders, 8); put(elf, 64, 8); put(elf, 0, 8);
    put(elf, 0, 4); put(elf, 64, 2); put(elf, 56, 2); put(elf, 1, 2); put(elf, 0, 2); put(elf, 0, 2); put(elf, 0, 2);
    put(elf, 1, 4); put(elf, 5, 4); put(elf, 0, 8); put(elf, kAt, 8); put(elf, kAt, 8);
    put(elf, kHeaders + code.size(), 8); put(elf, kHeaders + code.size(), 8); put(elf, 0x1000, 8);
    elf.append_range(code);
    return elf;
}

// Says `tick` every 10 ms, for as long as it runs.
std::vector<std::byte> ticking_program() {
    std::vector<std::byte> code;
    const auto bytes = [&](std::initializer_list<int> list) {
        for (const int b : list) code.push_back(static_cast<std::byte>(b));
    };
    const auto set = [&](int opcode, std::uint32_t value) {
        bytes({opcode});
        put(code, value, 4);
    };
    constexpr int eax = 0xb8, edx = 0xba, esi = 0xbe, edi = 0xbf;
    bytes({0x48, 0x81, 0xec, 0x80, 0, 0, 0});                                   // sub rsp, 128
    bytes({0x48, 0xc7, 0x04, 0x24, 0, 0, 0, 0});                                // mov qword [rsp], 0 (seconds)
    bytes({0x48, 0xc7, 0x44, 0x24, 0x08});                                      // mov qword [rsp + 8], 10'000'000 (ns)
    put(code, 10'000'000, 4);
    const auto loop = code.size();
    set(eax, 1); set(edi, 1);
    bytes({0x48, 0x8d, 0x35});                                                  // lea rsi, [rip + text]
    put(code, 0, 4);
    const auto from = code.size();
    set(edx, 5); bytes({0x0f, 0x05});                                           // write(1, "tick\n", 5)
    set(eax, 35); bytes({0x48, 0x89, 0xe7}); set(esi, 0); bytes({0x0f, 0x05});   // nanosleep(rsp, 0)
    bytes({0xe9});                                                              // jmp loop
    put(code, static_cast<std::uint32_t>(loop - (code.size() + 4)), 4);
    const auto distance = static_cast<std::uint32_t>(code.size() - from);
    for (std::size_t i = 0; i < 4; ++i) code[from - 4 + i] = static_cast<std::byte>(distance >> (8 * i));
    for (const char c : std::string_view("tick\n")) code.push_back(static_cast<std::byte>(c));
    return linux_program(code);
}

// A static x86_64 program of Linux: says it is ready, reads a line, says it back, powers off.
std::vector<std::byte> first_program() {
    std::vector<std::byte> code;
    const auto bytes = [&](std::initializer_list<int> list) {
        for (const int b : list) code.push_back(static_cast<std::byte>(b));
    };
    const auto set = [&](int opcode, std::uint32_t value) {
        bytes({opcode});
        put(code, value, 4);
    };
    constexpr int eax = 0xb8, edx = 0xba, esi = 0xbe, edi = 0xbf;
    std::vector<std::pair<std::size_t, std::string_view>> texts;
    const auto say = [&](std::string_view text) {    // write(1, text)
        set(eax, 1); set(edi, 1);
        bytes({0x48, 0x8d, 0x35});
        put(code, 0, 4);
        texts.emplace_back(code.size(), text);
        set(edx, static_cast<std::uint32_t>(text.size()));
        bytes({0x0f, 0x05});
    };
    bytes({0x48, 0x81, 0xec, 0x80, 0, 0, 0});                                            // sub rsp, 128
    say("first: ready\n");
    set(eax, 0); set(edi, 0); bytes({0x48, 0x89, 0xe6}); set(edx, 64); bytes({0x0f, 0x05});    // read(0, rsp, 64)
    bytes({0x49, 0x89, 0xc4});                                                           // mov r12, rax
    say("first: got ");
    set(eax, 1); set(edi, 1); bytes({0x48, 0x89, 0xe6, 0x4c, 0x89, 0xe2, 0x0f, 0x05});   // write(1, rsp, r12)
    set(eax, 16); set(edi, 1); set(esi, 0x5409); set(edx, 1); bytes({0x0f, 0x05});       // ioctl TCSBRK: drain
    set(eax, 169); set(edi, 0xfee1dead); set(esi, 0x28121969); set(edx, 0x4321fedc); bytes({0x45, 0x31, 0xd2, 0x0f, 0x05});
    bytes({0xeb, 0xfe});
    for (const auto& [from, text] : texts) {
        // The distance is the four bytes before `from`'s instruction ended: `from` counts from there.
        const auto distance = static_cast<std::uint32_t>(code.size() - from);
        for (std::size_t i = 0; i < 4; ++i) code[from - 4 + i] = static_cast<std::byte>(distance >> (8 * i));
        for (const char c : text) code.push_back(static_cast<std::byte>(c));
    }
    return linux_program(code);
}

// An initramfs (cpio, "newc") that holds `init`.
std::vector<std::byte> initramfs(std::span<const std::byte> init) {
    std::vector<std::byte> out;
    const auto entry = [&](std::string_view name, std::uint32_t mode, std::span<const std::byte> data) {
        const std::string header = std::format("070701{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}", 1,
                                               mode, 0, 0, 1, 0, data.size(), 0, 0, 0, 0, name.size() + 1, 0);
        for (const char c : header + std::string(name) + '\0') out.push_back(static_cast<std::byte>(c));
        out.resize((out.size() + 3) / 4 * 4);
        out.append_range(data);
        out.resize((out.size() + 3) / 4 * 4);
    };
    entry("init", 0100755, init);
    entry("TRAILER!!!", 0, {});
    return out;
}

// A directory of the case's own, removed with it.
struct Scratch {
    std::filesystem::path at = std::filesystem::temp_directory_path() / ("mvm-test-" + mcpplibs::os::random::hex(8).value_or("x"));
    Scratch() { std::filesystem::create_directories(at); }
    ~Scratch() {
        std::error_code ignored;
        std::filesystem::remove_all(at, ignored);
    }
};

// ── a machine's first program, run by the loader ─────────────────────

// Whether a file of the name can be made, with something in it.
bool writes(const char* name) {
    std::ofstream out(name);
    out << "from inside\n";
    out.close();
    return !out.fail();
}

// What a program on the other end of the loopback sends back.
std::string over_loopback(std::string_view sent) {
    auto listener = os::net::loopback_listener::listen();
    if (!listener) return "no listener: " + listener.error().message();
    std::thread echo([&] {
        if (auto taken = listener->accept())
            if (const auto read = taken->read()) std::ignore = taken->write(*read);
    });
    std::string back;
    if (auto there = os::net::connect_loopback(listener->port())) {
        std::ignore = there->write(sent);
        back = there->read().value_or("");
    }
    echo.join();
    return back;
}

constexpr int kFiles = 1000;
constexpr std::size_t kLarge = 64u << 20;

// How long `what` takes, in milliseconds.
long long timed(const std::function<void()>& what) {
    const auto from = std::chrono::steady_clock::now();
    what();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
}

// Reads what was put into the directory given, and writes as much into the one it works in.
std::string speed() {
    std::string block(1u << 20, 'x');
    std::size_t read_small = 0, read_large = 0;
    const auto small_in = timed([&] {
        for (int i = 0; i < kFiles; ++i) read_small += static_cast<std::size_t>(std::ifstream(std::format("/data/many/{}", i)).read(block.data(), 4096).gcount());
    });
    const auto large_in = timed([&] {
        std::ifstream in("/data/large", std::ios::binary);
        while (in.read(block.data(), static_cast<std::streamsize>(block.size())) || in.gcount()) read_large += static_cast<std::size_t>(in.gcount());
    });
    std::error_code ignored;
    std::filesystem::create_directory("/work/many", ignored);
    const auto small_out = timed([&] {
        for (int i = 0; i < kFiles; ++i) std::ofstream(std::format("/work/many/{}", i)) << std::string_view(block).substr(0, 4096);
    });
    const auto large_out = timed([&] {
        std::ofstream out("/work/large", std::ios::binary);
        for (std::size_t written = 0; written < kLarge; written += block.size()) out << block;
    });
    return std::format("speed: {} files of 4 KiB read in {} ms and written in {} ms, {} MiB read in {} ms and written in {} ms; {}",
                       kFiles, small_in, small_out, kLarge >> 20, large_in, large_out,
                       read_small == 4096u * kFiles && read_large == kLarge ? "whole" : "short");
}

// This test image as the first program of a machine: it says what it finds over its standard output, which is the
// control port there, reads a line of it and ends with status 7.
child first_guest{"first-guest", [](std::vector<std::string>) {
    const auto say = [](const std::string& line) { std::cout << line << '\n' << std::flush; };
    std::cerr << "first-guest: begins\n";
    say("ready");
    std::string typed;
    std::getline(std::cin, typed);
    say("typed " + typed);
    say("cwd " + std::filesystem::current_path().string());
    for (const auto& variable : os::env::variables()) say("variable " + variable);
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);)
        if (line.starts_with("Uid:") || line.starts_with("Gid:")) say(line.substr(0, line.find('\t', 5)));
    std::string note, group;
    std::getline(std::ifstream("/data/note"), note);
    std::getline(std::ifstream("/proc/self/cgroup"), group);
    say("note " + note);
    say("group " + group);
    std::string date;    // as the machine's clock says it, whatever the kernel made of that
    std::getline(std::ifstream("/sys/class/rtc/rtc0/since_epoch"), date);
    say("date " + date);
    // A shared tree written by a user that is not 0: its files are said to be that user's (`owner`).
    say(std::format("writes {} {} {} {}", writes("/data/new"), writes("/work/made"), writes("/scratch/new"), writes("/.first/new")));
    say("loopback " + over_loopback("there and back"));
    // Where units are kept: a group of this user's, beside its own, with controllers handed down.
    const std::filesystem::path unit {"/sys/fs/cgroup/first/probe"};
    std::error_code ignored;
    std::string controllers;
    if (std::filesystem::create_directory(unit, ignored)) std::getline(std::ifstream(unit / "cgroup.controllers"), controllers);
    std::filesystem::remove(unit, ignored);
    say(std::format("unit {}", controllers.contains("pids")));
    // The root is a mount that can be moved from under a program, as confining one does.
    std::ifstream mounts("/proc/self/mounts");
    for (std::string line; std::getline(mounts, line);)
        if (line.contains(" / ")) say("root " + line.substr(0, line.find(' ', line.find(" / ") + 3)));
    say(speed());
    say("done");
    return 7;
}};

std::vector<std::byte> whole(const char* path) {
    std::ifstream in(path, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in), {}};
    const auto view = std::as_bytes(std::span(bytes));
    return {view.begin(), view.end()};
}

// ── what the network cases fetch, and how ────────────────────────────

constexpr std::size_t kDownload = 200u << 20;    // the bytes of `/large`, in blocks of kBlock
constexpr std::size_t kBlock = 1u << 20;

// FNV-1a over 64-bit words, the last one filled with zeroes: enough to tell that bytes arrived as sent.
struct Digest {
    std::uint64_t value{14695981039346656037ull}, word{0};
    std::size_t   size{0};
    void add(std::span<const std::byte> bytes) {
        std::size_t i = 0;
        for (; i < bytes.size() && (size % 8 || bytes.size() - i < 8); ++i) put_byte(bytes[i]);
        for (; bytes.size() - i >= 8; i += 8, size += 8) {
            std::uint64_t whole = 0;
            std::memcpy(&whole, bytes.data() + i, 8);
            mix(whole);
        }
        for (; i < bytes.size(); ++i) put_byte(bytes[i]);
    }
    std::uint64_t finished() const { return size % 8 ? (value ^ word) * 1099511628211ull : value; }

private:
    void mix(std::uint64_t whole) { value = (value ^ whole) * 1099511628211ull; }
    void put_byte(std::byte b) {
        word |= std::to_integer<std::uint64_t>(b) << (8 * (size % 8));
        if (++size % 8 == 0) mix(std::exchange(word, 0));
    }
};

// The block of `/large` that starts `at` bytes into it.
std::vector<std::byte> block_of(std::size_t at) {
    std::vector<std::byte> block(kBlock);
    for (std::size_t i = 0; i < kBlock; i += 8) {
        const std::uint64_t word = (at + i) / 8 * 0x9e3779b97f4a7c15ull;
        std::memcpy(block.data() + i, &word, 8);
    }
    return block;
}

kal_endpoint endpoint_of(std::string_view address, std::uint16_t port) {
    kal_endpoint e{};
    e.addr_len = 4;
    e.port = port;
    int i = 0;
    for (const auto part : std::views::split(address, '.'))
        if (i < 4) std::from_chars(part.data(), part.data() + part.size(), e.addr[i++]);
    return e;
}

void send_all(kal_conn connection, std::span<const std::byte> bytes) {
    while (!bytes.empty()) {
        const auto sent = kal_stream_write(kal::conn::stream_of(connection), bytes.data(), bytes.size());
        if (sent <= 0) return;
        bytes = bytes.subspan(static_cast<std::size_t>(sent));
    }
}

void send_all(kal_conn connection, std::string_view text) { send_all(connection, std::as_bytes(std::span(text))); }

// One request answered and the connection closed: `/large` is kDownload bytes, any other path a line that says it.
// The path asked for.
std::string answer_one(kal_conn connection) {
    std::string request;
    std::array<char, 1024> part;
    while (!request.contains("\r\n\r\n")) {
        const auto got = kal_stream_read(kal::conn::stream_of(connection), part.data(), part.size());
        if (got <= 0) break;
        request.append(part.data(), static_cast<std::size_t>(got));
    }
    const auto from = request.find(' '), to = request.find(' ', from + 1);
    const std::string path = to == std::string::npos ? std::string() : request.substr(from + 1, to - from - 1);
    send_all(connection, "HTTP/1.0 200 OK\r\n\r\n");
    if (path == "/large")
        for (std::size_t at = 0; at < kDownload; at += kBlock) send_all(connection, block_of(at));
    else
        send_all(connection, std::format("the content of {}\n", path));
    kal::conn::shutdown(connection, kal::conn::shut::write);
    while (kal_stream_read(kal::conn::stream_of(connection), part.data(), part.size()) > 0) {}
    kal::conn::close(connection);
    return path;
}

struct Fetched {
    std::string   start;    // of the body, its first bytes
    std::uint64_t digest{0};
    std::size_t   size{0};
};

// The body of `path` at `address`; nothing when no connection is made.
std::optional<Fetched> fetch(std::string_view address, std::uint16_t port, std::string_view path) {
    const kal_endpoint to = endpoint_of(address, port);
    const auto made = kal::conn::open(kal::conn::stream, kal::conn::at(to));
    if (made.e != kal_ok) return std::nullopt;
    send_all(made.c, std::format("GET {} HTTP/1.0\r\n\r\n", path));
    Fetched fetched;
    Digest digest;
    std::string head;
    std::vector<std::byte> part(1u << 16);
    bool headed = false;
    for (;;) {
        const auto got = kal_stream_read(kal::conn::stream_of(made.c), part.data(), part.size());
        if (got <= 0) break;
        std::span<const std::byte> body(part.data(), static_cast<std::size_t>(got));
        if (!headed) {
            const auto before = head.size();
            head.append(reinterpret_cast<const char*>(body.data()), body.size());
            const auto blank = head.find("\r\n\r\n");
            if (blank == std::string::npos) continue;
            headed = true;
            body = body.subspan(blank + 4 - before);
        }
        for (std::size_t i = 0; i < body.size() && fetched.start.size() < 64; ++i) fetched.start += static_cast<char>(body[i]);
        digest.add(body);
    }
    kal::conn::close(made.c);
    fetched.digest = digest.finished();
    fetched.size = digest.size;
    return fetched;
}

// The address the machine's name server gives `name`; empty where it gives none.
std::string looked_up(std::string_view name) {
    const auto opened = kal::datagram::open();
    if (opened.e != kal_ok) return {};
    std::string query("\x12\x34\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00", 12);
    for (const auto label : std::views::split(name, '.')) {
        query += static_cast<char>(std::ranges::distance(label));
        query.append(std::string_view(label));
    }
    query.append("\x00\x00\x01\x00\x01", 5);
    const auto server = endpoint_of("10.0.2.3", 53);
    kal::datagram::send_to(opened.d, query.data(), query.size(), server);
    std::array<unsigned char, 512> answer{};
    const auto got = kal::datagram::recv_from(opened.d, answer.data(), answer.size()).n;
    kal::datagram::close(opened.d);
    // One question and one address: the answer's last four bytes are it.
    if (got < 16 || (answer[3] & 0x0f) != 0 || answer[7] == 0) return {};
    const auto n = static_cast<std::size_t>(got);
    return std::format("{}.{}.{}.{}", answer[n - 4], answer[n - 3], answer[n - 2], answer[n - 1]);
}

void say_line(const std::string& line) { std::cout << line << '\n' << std::flush; }

std::string started(const std::optional<Fetched>& fetched) { return fetched ? fetched->start : std::string("refused\n"); }

// The first program of a machine with a screen, keys, a pointer and a sound device: it colours the screen and
// says what is typed and pointed at it.
child devices_guest{"devices-guest", [](std::vector<std::string>) {
    const auto word = [](const std::string& path) {
        std::string value;
        std::getline(std::ifstream(path), value);
        return value;
    };
    std::vector<std::string> ids;
    for (const auto& device : std::filesystem::directory_iterator("/sys/bus/virtio/devices")) ids.push_back(word(device.path().string() + "/device"));
    std::ranges::sort(ids);
    say_line("virtio " + std::ranges::to<std::string>(std::views::join_with(ids, ' ')));
    say_line("screen " + word("/sys/class/drm/card0-Virtual-1/modes"));
    std::map<std::string, os::file> events;
    for (const auto& input : std::filesystem::directory_iterator("/sys/class/input")) {
        const std::string name = input.path().filename().string();
        if (!name.starts_with("event")) continue;
        auto file = os::file::open("/dev/input/" + name);
        if (file) events.emplace(word(input.path().string() + "/device/name"), std::move(*file));
    }
    for (const auto& [name, file] : events) say_line("input " + name);
    // The whole screen red: the kernel's console on it is told to clear it with a red background.
    say_line(std::format("drawn {}", static_cast<bool>(std::ofstream("/dev/tty0") << "\x1b[41m\x1b[2J" << std::flush)));
    // The next `n` events that are not the end of a report: a struct input_event is 24 bytes, its type, code and
    // value the last 8 of them.
    const auto heard = [&](const std::string& name, int n) {
        const auto at = events.find(name);
        if (at == events.end()) return std::string(" nothing");
        std::string out;
        while (n > 0) {
            std::array<std::byte, 24> event{};
            if (kal_stream_read(kal::fs::stream_of(kal_file{at->second.handle()}), event.data(), event.size()) != 24) break;
            std::uint16_t type = 0, code = 0;
            std::int32_t value = 0;
            std::memcpy(&type, event.data() + 16, 2);
            std::memcpy(&code, event.data() + 18, 2);
            std::memcpy(&value, event.data() + 20, 4);
            if (type == 0) continue;
            out += std::format(" {} {} {}", type, code, value);
            --n;
        }
        return out;
    };
    say_line("keys" + heard("openhal keyboard", 2));
    say_line("pointer" + heard("openhal pointer", 2));
    say_line("done");
    return 0;
}};

// The first program of a machine with three disks: `vda`, with a partition; `vdb`, only read; `vdc`, whose file
// is only read and keeps what is written apart.
child disk_guest{"disk-guest", [](std::vector<std::string>) {
    const auto word = [](const std::string& path) {
        std::string value;
        std::ifstream(path) >> value;
        return value;
    };
    const auto first_bytes = [](const char* path) {
        std::array<char, 8> bytes{};
        std::ifstream(path, std::ios::binary).read(bytes.data(), bytes.size());
        return std::string(bytes.data(), bytes.size());
    };
    // Whether `text` was written at the start of `path` and is durable.
    const auto wrote = [](const char* path, std::string_view text) {
        const auto file = os::file::open(path, {.write = true});
        if (!file) return false;
        const kal_file disk{file->handle()};
        return kal_fs_write_at(disk, text.data(), text.size(), 0) == static_cast<kal_intptr>(text.size())
               && kal_stream_flush(kal::fs::stream_of(disk)) == kal_ok;
    };
    for (const std::string_view name : {"vda", "vdb", "vdc"})
        say_line(std::format("{} {} sectors, read-only {}", name, word(std::format("/sys/block/{}/size", name)),
                             word(std::format("/sys/block/{}/ro", name))));
    say_line("vda1 " + word("/sys/block/vda/vda1/start"));
    say_line(std::format("vdb holds {}, written {}", first_bytes("/dev/vdb"), wrote("/dev/vdb", "over it\n")));
    say_line(std::format("vdc holds {}", first_bytes("/dev/vdc")));
    say_line(std::format("vda1 written {}", wrote("/dev/vda1", "written inside\n")));
    say_line(std::format("vdc written {}", wrote("/dev/vdc", "kept apart\n")));
    say_line("done");
    return 0;
}};

// The first program of a machine one of whose shares is given directories while it runs: for each line it says what is there.
child given_guest{"given-guest", [](std::vector<std::string>) {
    for (std::string line; std::getline(std::cin, line);) {
        std::set<std::string> names;
        std::error_code error;
        for (const auto& one : std::filesystem::directory_iterator("/given", error)) names.insert(one.path().filename().string());
        std::string note;
        std::getline(std::ifstream("/given/one/note"), note);
        std::ofstream("/given/one/made") << line << '\n' << std::flush;
        say_line(std::format("there: {}; note: {}", std::ranges::to<std::string>(std::views::join_with(names, ' ')), note));
        if (line == "last") break;
    }
    return 0;
}};

// The first program of a machine whose connections are asked of who started it.
child net_guest{"net-guest", [](std::vector<std::string>) {
    const std::string named = looked_up("files.test"), other = looked_up("other.test");
    say_line(std::format("names {}", named.starts_with("198.18.") && other.starts_with("198.18.") && named != other));
    std::cout << "by name " << started(fetch(named, 80, "/file")) << std::flush;
    say_line(std::format("other name {}", fetch(other, 80, "/file") ? "reached" : "refused"));
    say_line(std::format("number {}", fetch("192.0.2.1", 80, "/file") ? "reached" : "refused"));
    say_line(std::format("gateway {}", fetch("10.0.2.2", 80, "/file") ? "reached" : "refused"));
    say_line(std::format("address of no name {}", fetch("198.19.200.1", 80, "/file") ? "reached" : "refused"));
    std::atomic<int> right{0};
    {
        std::vector<std::jthread> at_once;
        for (int i = 0; i < 10; ++i)
            at_once.emplace_back([&, i] {
                const auto fetched = fetch(named, 81, std::format("/small/{}", i));
                if (fetched && fetched->start == std::format("the content of /small/{}\n", i)) ++right;
            });
    }
    say_line(std::format("at once {}", right.load()));
    std::optional<Fetched> large;
    const auto taken = timed([&] { large = fetch(named, 80, "/large"); });
    say_line(large ? std::format("large {} {:016x} in {} ms", large->size, large->digest, taken) : std::string("large refused"));
    say_line("done");
    return 0;
}};

// The first program of a machine that others come to: it says by a datagram that it is there, answers one connection to
// port 80, and answers a datagram.
child joined_guest{"joined-guest", [](std::vector<std::string>) {
    const auto made = kal::conn::listen(kal::conn::stream, kal::conn::at(endpoint_of("0.0.0.0", 80)));
    const auto opened = kal::datagram::open(endpoint_of("0.0.0.0", 7412));
    if (made.e != kal_ok || opened.e != kal_ok) return 1;
    const std::string_view here = "here";
    say_line(std::format("told {}", kal::datagram::send_to(opened.d, here.data(), here.size(), endpoint_of("10.77.0.9", 7412))));
    const auto came = kal::conn::accept(made.l);
    const auto from = kal::conn::peer(came.c).ep;
    say_line(std::format("from {}.{}.{}.{} for {}", from.addr[0], from.addr[1], from.addr[2], from.addr[3], answer_one(came.c)));
    std::array<char, 64> bytes;
    const auto got = kal::datagram::recv_from(opened.d, bytes.data(), bytes.size());
    say_line(std::format("sent {}", std::string_view(bytes.data(), got.n)));
    kal::datagram::send_to(opened.d, bytes.data(), got.n, got.from);
    say_line("done");
    return 0;
}};

// The first program of a machine started by hand with `--net loopback:<first> --net localhost:<second>`.
child net_guest_by_hand{"net-guest-by-hand", [](std::vector<std::string>) {
    std::uint16_t first = 0, second = 0;
    std::istringstream(std::getenv("NET_PORTS")) >> first >> second;
    std::cout << "said port " << started(fetch("10.0.2.2", first, "/file")) << std::flush;
    say_line(std::format("other port {}", fetch("10.0.2.2", second, "/file") ? "reached" : "refused"));
    const std::string local = looked_up("localhost");
    say_line("localhost " + local);
    say_line(std::format("by its name {}", fetch(local, second, "/file") ? "reached" : "refused"));
    say_line("done");
    return 0;
}};

// A server on this computer's loopback that answers until it goes; `asked` counts what others asked of it.
class Local {
public:
    Local() {
        const kal_endpoint any_port = endpoint_of("127.0.0.1", 0);
        const auto made = kal::conn::listen(kal::conn::stream, kal::conn::at(any_port));
        expect(fatal(made.e == kal_ok));
        listener_ = made.l;
        port = static_cast<std::uint16_t>(kal::conn::local(listener_).ep.port);
        thread_ = std::jthread([this] {
            for (;;) {
                const auto taken = kal::conn::accept(listener_);
                if (taken.e != kal_ok || answer_one(taken.c) == "/stop") return;
                ++asked;
            }
        });
    }
    ~Local() {
        std::ignore = fetch("127.0.0.1", port, "/stop");
        thread_.join();
        kal::conn::close(listener_);
    }
    std::uint16_t    port{0};
    std::atomic<int> asked{0};

private:
    kal_listener listener_{};
    std::jthread thread_;
};

// What the loader is to run: this test image as the child `name`, after `lines` of its own. A share `first`
// beneath `at` holds both; the initial files that are the loader alone are given back.
os::file loader_for(const std::filesystem::path& at, std::string_view lines, std::string_view name) {
    std::filesystem::create_directory(at / "first");
    std::filesystem::copy_file(std::getenv("MVM_E2E_IMAGE"), at / "first" / "image.oke");
    std::ofstream(at / "first" / "first") << lines << "run /.first/image.oke\nrun --mtest-child\nrun " << name << '\n';
    const auto loader = whole(std::getenv("MVM_E2E_OKRUN"));
    const std::array<luban::mvm::InitialFile, 1> files {luban::mvm::InitialFile{"init", loader, true}};
    const auto archive = luban::mvm::initial_archive(files);
    expect(fatal(archive.has_value()));
    return kept(at / "initrd", *archive);
}

// Set where this system has processors to give: KVM, or the Windows Hypervisor Platform.
const capability provider{"processors", {.env = {{"MVM_E2E_PROVIDER", "*"}}}};
const capability a_linux{"linux-kernel", {.env = {{"MVM_E2E_KERNEL", "*"}}}};
const capability a_loader{"okrun", {.env = {{"MVM_E2E_OKRUN", "*"}}}};
const capability an_image{"ok-image", {.env = {{"MVM_E2E_IMAGE", "*"}}}};

// A directory of this system, to be given to a machine.
kal_dir directory(const std::filesystem::path& at) {
    const auto there = os::fs::locate(at);
    expect(fatal(there.has_value()));
    kal_dir opened{};
    expect(fatal(kal_fs_open_dir(kal_dir{static_cast<kal_uintptr>(there->directory)}, there->relative.data(), there->relative.size(),
                                 &opened) == kal_ok));
    return opened;
}

}  // namespace

UTest Program__ItIsToldWhatToDoOverOpenbus{"Program.ItIsToldWhatToDoOverOpenbus", tag{"program"}, clause{"MVM-PROGRAM-CONTROL"}, [] {
    const Scratch scratch;
    auto kernel = kept(scratch.at / "kernel", multiboot_kernel());
    Router router{{"serve"}};
    router.welcome();
    router.open(7, "machine/console");
    router.call(1, "machine/pause");
    expect(eq(reason_of(router.await(Kind::reply, 1)), std::string("not-found: no machine is started")));
    router.call(2, "machine/nothing");
    expect(reason_of(router.await(Kind::reply, 2)).starts_with("not-found"));

    const auto start = [&](std::uint32_t channel, Fields fields) {
        kal_conn mine{}, theirs{};
        expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) == kal_ok));
        std::thread other(pretend, theirs, std::string("hello from inside\n"));
        fields.add("provider", "1");
        std::array<kal_handle, 2> handles {kal_handle{kal::kind::file, kernel.handle()}, kal_handle{kal::kind::conn, mine.h}};
        router.call(channel, "machine/start", fields, handles);
        kal_close(handles[1]);
        return other;
    };
    auto refused = start(3, Fields{{"processors", "9"}});
    expect(eq(reason_of(router.await(Kind::reply, 3)), std::string("denied: 9 processors are asked for, and 4 can be given")));
    refused.join();

    // A shared directory comes as a handle: what is not one is refused.
    kal_conn mine{}, theirs{};
    expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) == kal_ok));
    std::thread other(pretend, theirs, std::string());
    std::array<kal_handle, 3> handles {kal_handle{kal::kind::file, kernel.handle()}, kal_handle{kal::kind::file, kernel.handle()},
                                             kal_handle{kal::kind::conn, mine.h}};
    router.call(9, "machine/start", Fields{{"share", "app:ro"}, {"provider", "1"}}, handles);
    kal_close(handles[2]);
    expect(eq(reason_of(router.await(Kind::reply, 9)), std::string("denied: what was given to share as `app` is not a directory")));
    other.join();

    // Fewer handles than the call says it brings: refused, and what did come is closed, so the next call's
    // handles are its own.
    kal_conn kept{}, dropped{};
    expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &kept, &dropped) == kal_ok));
    std::array<kal_handle, 2> too_few {kal_handle{kal::kind::file, kernel.handle()}, kal_handle{kal::kind::conn, dropped.h}};
    router.call(10, "machine/start", Fields{{"share", "app"}, {"provider", "1"}}, too_few);
    kal_close(too_few[1]);
    expect(reason_of(router.await(Kind::reply, 10)).starts_with("malformed: the call did not bring its handles"));
    std::array<std::byte, 64> nothing;
    std::array<kal_handle, 1> none;
    kal_message ending{sizeof(kal_message), nothing.data(), nothing.size(), none.data(), none.size()};
    expect(kal_conn_recv(kept, &ending) != kal_ok || ending.len == 0) << "the connection that came with it was closed";
    kal_close(kal_handle{kal::kind::conn, kept.h});

    auto running = start(4, Fields{{"memory", "33554432"}});
    expect(eq(reason_of(router.await(Kind::reply, 4)), std::string("reply")));
    while (router.console.size() < 18) {
        const auto f = router.await(Kind::stream_data, 7);
        if (!f || !f->is(Kind::stream_data)) break;
    }
    expect(eq(router.console, std::string("hello from inside\n")));
    router.call(5, "machine/pause");
    expect(eq(reason_of(router.await(Kind::reply, 5)), std::string("reply")));
    router.call(6, "machine/resume");
    expect(eq(reason_of(router.await(Kind::reply, 6)), std::string("reply")));
    router.call(8, "machine/power-off");
    expect(eq(reason_of(router.await(Kind::reply, 8)), std::string("reply")));
    const auto ended = router.await(Kind::event, 0);
    expect(fatal(ended.has_value()));
    const auto envelope = openbus::open_envelope(ended->payload);
    expect(eq(envelope->fields.value("path"), std::string("machine/ended")));
    expect(eq(envelope->fields.value("how"), std::string("stopped")));
    running.join();
    const auto status = router.program.wait();
    expect(fatal(status.has_value()));
    expect(eq(status->code, 5));
    for (const std::string_view path : {"machine/start", "machine/control", "machine/ended"})
        expect(std::ranges::contains(router.offered, path)) << path;
}};

// As many devices as a machine has places for: the shares, and the three every machine has.
UTest Program__AMachineSharesManyDirectories{"Program.AMachineSharesManyDirectories", tag{"program"}, clause{"MVM-PROGRAM-CONTROL"}, [] {
    const Scratch scratch;
    auto kernel = kept(scratch.at / "kernel", multiboot_kernel());
    for (const std::size_t count : {15, 16, 31, 32, 33, 48, 61, 62}) {
        Router router{{"serve"}};
        router.welcome();
        kal_conn mine{}, theirs{};
        expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) == kal_ok));
        std::thread provider(pretend, theirs, std::string("x"));
        Fields fields{{"memory", "33554432"}, {"provider", "1"}};
        std::vector<kal_handle> handles {kal_handle{kal::kind::file, kernel.handle()}};
        for (std::size_t i = 0; i < count; ++i) {
            fields.add("share", std::format("p{}:ro", i));
            handles.push_back(kal_handle{kal::kind::dir, directory(scratch.at).h});
        }
        handles.push_back(kal_handle{kal::kind::conn, mine.h});
        router.call(1, "machine/start", fields, handles);
        for (std::size_t i = 1; i < handles.size(); ++i) kal_close(handles[i]);
        const auto why = reason_of(router.await(Kind::reply, 1));
        if (count <= 61) expect(eq(why, std::string("reply"))) << count;
        else expect(eq(why, std::string("denied: 65 devices are asked for, and at most 64 can be had")));
        router.call(2, "machine/power-off");
        static_cast<void>(router.await(Kind::event, 0));
        provider.join();
    }
}};

// A program holds only so many directories that are told not to change (openkal: 64), and one it is given so
// is one of them. What it cannot take ends it, and is said.
UTest Program__WhatCannotBeReceivedIsSaid{"Program.WhatCannotBeReceivedIsSaid", tag{"program"}, clause{"MVM-PROGRAM-CONTROL"}, [] {
    const Scratch scratch;
    auto kernel = kept(scratch.at / "kernel", multiboot_kernel());
    Router router{{"serve"}, os::process::stdio::pipe};
    router.welcome();
    const kal_dir whole = directory(scratch.at);
    kal_dir_rights rights{};
    rights.self_size = sizeof rights;
    rights.flags = (kal::fs::dir_read_only | kal::fs::dir_unchanging).bits;
    kal_dir read{};
    expect(fatal(kal_fs_dir_attenuate(whole, &rights, &read) == kal_ok));
    Fields fields;
    std::vector<kal_handle> handles {kal_handle{kal::kind::file, kernel.handle()}};
    for (std::size_t i = 0; i < 80; ++i) {
        fields.add("share", std::format("p{}:ro", i));
        handles.push_back(kal_handle{kal::kind::dir, read.h});
    }
    static_cast<void>(router.send(Kind::call, 1, openbus::address(Fields{{"path", "machine/start"}}, fields.encode()), handles));
    std::string said;
    while (const auto part = router.program.read_error()) {
        if (part->empty()) break;
        said += *part;
    }
    expect(said.starts_with("mvm: what the other end said cannot be received")) << said;
    expect(eq(router.program.wait()->code, 1));
    for (const auto d : {whole, read}) kal_close(kal_handle{kal::kind::dir, d.h});
}};

// What was given in the place of something else is released with the refusal: the other end of a connection hears that.
UTest Program__ARefusedStartKeepsNothing{"Program.ARefusedStartKeepsNothing", tag{"program"}, clause{"MVM-PROGRAM-CONTROL"}, [] {
    auto router = std::make_optional<Router>(std::vector<std::string>{"serve"});
    router->welcome();
    std::array<kal_conn, 3> mine{};
    std::array<kal_handle, 3> handles;    // for the kernel, for the files it starts with and for a directory
    for (std::size_t i = 0; i < mine.size(); ++i) {
        kal_conn theirs{};
        expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &mine[i], &theirs) == kal_ok));
        handles[i] = {kal::kind::conn, theirs.h};
    }
    router->call(1, "machine/start", Fields{{"initial-files", "1"}, {"share", "work"}}, handles);
    for (const auto& h : handles) kal_close(h);
    const auto why = reason_of(router->await(Kind::reply, 1));
    expect(why.contains("is not a file") && why.contains("is not a directory")) << why;
    std::atomic<int> heard { 0 };
    std::vector<std::jthread> ends;
    for (const auto connection : mine)
        ends.emplace_back([&heard, connection] {
            std::array<char, 16> bytes;
            kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), nullptr, 0};
            if (kal_conn_recv(connection, &in) == kal_err_closed) ++heard;
            kal_close(kal_handle{kal::kind::conn, connection.h});
        });
    for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{10}; heard < 3 && std::chrono::steady_clock::now() < until;)
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    expect(eq(heard.load(), 3)) << "while the program that refused is there still";
    router.reset();    // with its end all of them end
}};

UTest Program__ARefusedStartLeavesNoProvider{"Program.ARefusedStartLeavesNoProvider", tag{"program"}, clause{"MVM-PROGRAM-CONTROL"}, [] {
    const std::string provider {"/bin/true"};    // a program that ends at once is a provider that says nothing
    if (!std::filesystem::exists("/proc/self/stat") || !std::filesystem::exists(provider))
        skip("what a program started is read from Linux' /proc");
    const Scratch scratch;
    auto kernel = kept(scratch.at / "kernel", multiboot_kernel());
    Router router{{"serve", "--provider", provider}};
    router.welcome();
    std::uint32_t channel = 0;
    for (const std::string owner : {"nobody", "0:0", "nobody", "0:0"}) {    // refused by what is asked, and by the provider
        std::array<kal_handle, 1> handles {kal_handle{kal::kind::file, kernel.handle()}};
        router.call(++channel, "machine/start", Fields{{"owner", owner}}, handles);
        const auto why = reason_of(router.await(Kind::reply, channel));
        expect(why.starts_with("denied: ")) << why;
        expect(eq(why.contains("is not <uid>:<gid>"), owner == "nobody")) << why;
        expect(eq(started_by(router.program.id()), std::size_t{0})) << "after refusal " << channel;
    }
}};

UTest Program__AGraphicsCardComesOverAConnection{"Program.AGraphicsCardComesOverAConnection", tag{"program"}, clause{"MVM-PROGRAM-CONTROL"}, [] {
    const Scratch scratch;
    auto kernel = kept(scratch.at / "kernel", multiboot_kernel());
    Router router{{"serve"}};
    router.welcome();
    const auto say = [](kal_conn to, const gpu::Message& message) {
        auto bytes = gpu::encode(message);
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), nullptr, 0};
        kal_uintptr sent = 0;
        kal_conn_send(to, &out, &sent);
    };
    const auto pair = [] {
        std::pair<kal_conn, kal_conn> ends;
        expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &ends.first, &ends.second) == kal_ok));
        return ends;
    };
    const auto gone = [](kal_conn from) {
        std::array<char, 64> bytes;
        kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), nullptr, 0};
        return kal_conn_recv(from, &in) == kal_err_closed;
    };
    // A provider that has no card is a reason, as every other: the machine is not made without one.
    const auto start = [&](std::uint32_t channel, std::initializer_list<gpu::Message> first, bool with_processors) {
        const auto [processors, machine] = pair();
        const auto [card, theirs] = pair();
        for (const auto& message : first) say(card, message);
        std::thread pretended([end = processors] { pretend(end, ""); });
        std::array<kal_handle, 3> handles{kal_handle{kal::kind::file, kernel.handle()}, {kal::kind::conn, machine.h}, {kal::kind::conn, theirs.h}};
        router.call(channel, "machine/start", Fields{{"provider", "1"}, {"card", "1"}, {"owner", with_processors ? "0:0" : "nobody"}}, handles);
        kal_close(handles[1]), kal_close(handles[2]);
        const auto why = reason_of(router.await(Kind::reply, channel));
        return std::tuple{why, card, std::move(pretended)};
    };
    namespace provider = openhal::provider;
    const provider::Hello hello{.interfaces = {std::string(gpu::kInterface)}, .parts = {"render"}};
    struct Said { std::initializer_list<gpu::Message> first; std::string reason; };
    for (const auto& [first, reason] : {Said{{provider::Refused{{"no driver", "no card"}}}, "denied: no driver; no card"},
                                        Said{{provider::Ended{"x"}}, "denied: the graphics cards' provider does not speak this protocol"},
                                        Said{{provider::Hello{.interfaces = {"openhal.audio@0.7"}}}, "denied: the graphics cards' provider does not speak this protocol"},
                                        Said{{hello, gpu::Takes{.commands = "virgl"}}, "denied: the graphics cards' provider takes no commands a machine has"}}) {
        auto [why, card, pretended] = start(1, first, true);
        expect(eq(why, reason));
        expect(gone(card));
        pretended.join();
        kal::conn::close(card);
    }
    auto [why, card, pretended] = start(2, {hello, gpu::Takes{.format = 1, .registry = 0x404165, .extensions = {1}}}, true);
    expect(eq(why, std::string("reply")));
    router.call(3, "machine/power-off");
    expect(router.await(Kind::reply, 3).has_value());
    expect(gone(card)) << "it ends with the machine";
    pretended.join();
    kal::conn::close(card);
}};

UTest Program__WhatCannotBeRunIsSaid{"Program.WhatCannotBeRunIsSaid", tag{"program"}, clause{"MVM-PROGRAM-RUN"}, [] {
    const auto ran = [](std::vector<std::string> arguments) {
        os::process::spawn_options options;
        set_program(options, std::move(arguments));
        options.out = options.err = os::process::stdio::pipe;
        auto started = os::process::process::spawn(options);
        expect(fatal(started.has_value()));
        std::string said;
        while (const auto part = started->read_error()) {
            if (part->empty()) break;
            said += *part;
        }
        const auto status = started->wait();
        return std::pair{status ? status->code : -1, said};
    };
    const auto [usage, how] = ran({"run"});
    expect(eq(usage, 2)) << how;
    expect(how.contains("`mvm run` needs `--kernel`"));
    const auto [missing, why] = ran({"run", "--kernel", "no-such-kernel"});
    expect(eq(missing, 1)) << why;
    expect(why.contains("`no-such-kernel`"));
}};

UTest Program__ALinuxIsRunByHand{"Program.ALinuxIsRunByHand", tag{"program"}, clause{"MVM-PROGRAM-LINUX"}, provider, a_linux, [] {
    const Scratch scratch;
    kept(scratch.at / "initrd", initramfs(first_program()));
    os::process::spawn_options options;
    set_program(options, {"run", "--kernel", std::getenv("MVM_E2E_KERNEL"), "--initrd", (scratch.at / "initrd").string(), "--memory",
                          "256M", "--provider", std::getenv("MVM_E2E_PROVIDER")});
    options.in = options.out = os::process::stdio::pipe;
    options.err = os::process::stdio::inherit;
    options.bound_lifetime = true;
    const auto since = std::chrono::steady_clock::now();
    auto started = os::process::process::spawn(options);
    expect(fatal(started.has_value()));
    std::string said;
    bool typed = false;
    double ready = 0;
    const auto until = since + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < until) {
        const auto part = started->read_output_for(std::chrono::seconds(1));
        if (!part) break;
        if (!*part) continue;
        if ((*part)->empty()) break;
        said += **part;
        if (!typed && said.contains("first: ready")) {
            ready = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
            expect(started->write("typed at it\n").has_value());
            typed = true;
        }
    }
    const auto status = started->wait_for(std::chrono::seconds(5));
    const auto last = said.substr(said.size() - std::min<std::size_t>(said.size(), 2000));
    expect(fatal(status && *status)) << last;
    expect(eq((*status)->code, 0)) << last;
    expect(said.contains("first: got typed at it")) << last;
    std::println("first program ready after {:.0f} ms", ready);
}};

UTest Program__ALinuxsFirstProgramIsTheLoader{"Program.ALinuxsFirstProgramIsTheLoader", tag{"program"}, clause{"MVM-FIRST-PROGRAM"}, clause{"MVM-CLOCK"},
                                               provider, a_linux, a_loader, an_image, [] {
    const Scratch scratch;
    for (const std::string_view name : {"given", "work"}) std::filesystem::create_directory(scratch.at / name);
    std::ofstream(scratch.at / "given" / "note") << "given to the machine\n";
    std::filesystem::create_directory(scratch.at / "given" / "many");
    for (int i = 0; i < kFiles; ++i) std::ofstream(scratch.at / "given" / "many" / std::to_string(i)) << std::string(4096, 'x');
    std::ofstream(scratch.at / "given" / "large", std::ios::binary) << std::string(kLarge, 'x');
    auto initrd = loader_for(scratch.at, "place given ro /data\n"
                                         "place work rw /work\n"
                                         "memory 16777216 /scratch\n"
                                         "as 1000 1000\n"
                                         "in /work\n"
                                         "with GREETING=hello there\n",
                             "first-guest");
    auto kernel = os::file::open(std::getenv("MVM_E2E_KERNEL"));
    expect(fatal(kernel.has_value()));

    Router router{{"serve", "--provider", std::getenv("MVM_E2E_PROVIDER")}};
    router.welcome();
    router.open(7, "machine/console");
    router.open(8, "machine/control");
    std::array<kal_handle, 5> handles {kal_handle{kal::kind::file, kernel->handle()}, kal_handle{kal::kind::file, initrd.handle()},
                                       kal_handle{kal::kind::dir, directory(scratch.at / "first").h},
                                       kal_handle{kal::kind::dir, directory(scratch.at / "given").h},
                                       kal_handle{kal::kind::dir, directory(scratch.at / "work").h}};
    Fields asked {{"memory", "536870912"}, {"command-line", "console=hvc0 reboot=k panic=-1 quiet"}, {"initial-files", "1"},
                  {"owner", "1000:1000"}};
    constexpr std::chrono::seconds kAhead = std::chrono::days{40};
    asked.add("share", "first:ro").add("share", "given:ro").add("share", "work").add("clock", std::to_string(kAhead.count()));
    const auto now   = [] { return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()).time_since_epoch(); };
    const auto began = now();
    const auto since = std::chrono::steady_clock::now();
    router.call(1, "machine/start", asked, handles);
    for (std::size_t i = 2; i < handles.size(); ++i) kal_close(handles[i]);
    const auto reply = router.await(Kind::reply, 1);
    expect(fatal(eq(reason_of(reply), std::string("reply"))));
    const auto until = [&](const std::string& said, std::string_view word) {
        while (!said.contains(word))
            if (const auto f = router.next(); !f) return false;
            else if (f->is(Kind::stream_data)) (f->channel == 7 ? router.console : router.control) += f->payload;
            else if (f->is(Kind::event)) return false;
        return true;
    };
    expect(fatal(until(router.control, "ready\n"))) << router.console;
    std::println("the first program's first line {} ms after the machine was asked for",
                 std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - since).count());
    router.send(Kind::stream_data, 8, "typed at it\n", {}, 1);
    const auto ended = router.await(Kind::event, 0);
    expect(fatal(ended.has_value())) << router.console;
    expect(eq(openbus::open_envelope(ended->payload)->fields.value("how"), std::string("powered off")));
    const auto status = router.program.wait();
    expect(fatal(status.has_value()));
    expect(eq(status->code, 0));

    const auto said = router.control;
    if (const auto at = said.find("speed: "); at != std::string::npos) std::println("{}", said.substr(at, said.find('\n', at) - at));
    expect(said.contains("; whole\n")) << said;
    for (const std::string_view line : {"typed typed at it", "cwd /work", "variable GREETING=hello there", "Uid:\t1000", "Gid:\t1000",
                                        "note given to the machine", "group 0::/first/openkal.program",
                                        "writes false true true false", "loopback there and back", "unit true",
                                        "root root / tmpfs", "done"})
        expect(said.contains(std::format("{}\n", line))) << line << "\nof:\n" << said << router.console;
    expect(eq(std::ranges::distance(std::views::split(std::string_view(said), std::string_view("\nvariable "))), 2z)) << said;
    expect(router.console.contains("first: exit 7")) << router.console;
    // Its clock is as far apart from this system's as was asked.
    const auto date = std::chrono::seconds{std::strtoll(said.c_str() + std::min(said.find("date "), said.size() - 5) + 5, nullptr, 10)} - kAhead;
    expect(date >= began - std::chrono::seconds{2} && date <= now() + std::chrono::seconds{2}) << date << " and " << began << " to " << now();
    std::string made;
    std::getline(std::ifstream(scratch.at / "work" / "made"), made);
    expect(eq(made, std::string("from inside")));
}};

UTest Program__ARunningLinuxIsGivenDirectoriesAndLosesThem{"Program.ARunningLinuxIsGivenDirectoriesAndLosesThem", tag{"program"}, clause{"MVM-GIVEN"}, provider, a_linux, a_loader, an_image, [] {
    const Scratch scratch;
    for (const std::string_view name : {"a", "b"}) {
        std::filesystem::create_directory(scratch.at / name);
        std::ofstream(scratch.at / name / "note") << "in " << name << '\n';
    }
    auto initrd = loader_for(scratch.at, "place given rw /given\n", "given-guest");
    auto kernel = os::file::open(std::getenv("MVM_E2E_KERNEL"));
    expect(fatal(kernel.has_value()));
    Router router{{"serve", "--provider", std::getenv("MVM_E2E_PROVIDER")}};
    router.welcome();
    router.open(7, "machine/console");
    router.open(8, "machine/control");
    std::array<kal_handle, 3> handles {kal_handle{kal::kind::file, kernel->handle()}, kal_handle{kal::kind::file, initrd.handle()},
                                       kal_handle{kal::kind::dir, directory(scratch.at / "first").h}};
    Fields asked {{"memory", "268435456"}, {"command-line", "console=hvc0 reboot=k panic=-1 quiet"}, {"initial-files", "1"}};
    asked.add("share", "first:ro").add("share", "given:several");    // which has no handle of its own
    router.call(1, "machine/start", asked, handles);
    kal_close(handles[2]);
    expect(fatal(eq(reason_of(router.await(Kind::reply, 1)), std::string("reply"))));
    std::uint32_t channel = 1;
    const auto give = [&](std::string_view share, std::string_view name, std::string_view what) {
        std::array<kal_handle, 1> with{kal_handle{kal::kind::dir, directory(scratch.at / what).h}};
        router.call(++channel, "machine/give", Fields{{"share", std::string(share)}, {"name", std::string(name)}}, with);
        kal_close(with[0]);
        return reason_of(router.await(Kind::reply, channel));
    };
    const auto withdraw = [&](std::string_view name) {
        router.call(++channel, "machine/withdraw", Fields{{"share", "given"}, {"name", std::string(name)}});
        return reason_of(router.await(Kind::reply, channel));
    };
    const auto looks = [&](std::string_view word) {
        router.control.clear();
        router.send(Kind::stream_data, 8, std::format("{}\n", word), {}, 1);
        while (!router.control.contains('\n')) {
            const auto f = router.next();
            if (!f || f->is(Kind::event)) break;
            if (f->is(Kind::stream_data)) (f->channel == 7 ? router.console : router.control) += f->payload;
        }
        return router.control;
    };
    expect(eq(looks("first"), std::string("there: ; note: \n"))) << router.console;
    expect(eq(give("given", "one", "a"), std::string("reply")));
    expect(eq(give("given", "two", "b"), std::string("reply")));
    expect(eq(looks("second"), std::string("there: one two; note: in a\n"))) << router.console;
    expect(give("given", "one", "b").starts_with("taken: ")) << "a name is of one directory";
    expect(give("given", "a/b", "b").starts_with("taken: ")) << "and is one";
    expect(give("first", "three", "b").starts_with("not-found: ")) << "a share that is a directory is given none";
    // One is taken back, and its name is another's.
    expect(eq(withdraw("one"), std::string("reply")));
    expect(withdraw("one").starts_with("not-found: "));
    expect(eq(looks("third"), std::string("there: two; note: \n"))) << router.console;
    expect(eq(give("given", "one", "b"), std::string("reply")));
    expect(eq(looks("last"), std::string("there: one two; note: in b\n"))) << router.console;
    expect(router.await(Kind::event, 0).has_value());
    // What was written went to what the name was of then, and to nothing afterwards.
    const auto made = [&](std::string_view what) {
        std::string line;
        std::getline(std::ifstream(scratch.at / what / "made"), line);
        return line;
    };
    expect(eq(made("a"), std::string("second")) && eq(made("b"), std::string("last")));
}};

UTest Program__ALinuxIsPausedResumedAndTurnedOff{"Program.ALinuxIsPausedResumedAndTurnedOff", tag{"program"}, clause{"MVM-LINUX-PAUSE"},
                                                  provider, a_linux, [] {
    const Scratch scratch;
    auto initrd = kept(scratch.at / "initrd", initramfs(ticking_program()));
    auto kernel = os::file::open(std::getenv("MVM_E2E_KERNEL"));
    expect(fatal(kernel.has_value()));
    Router router{{"serve", "--provider", std::getenv("MVM_E2E_PROVIDER")}};
    router.welcome();
    router.open(7, "machine/console");
    std::array<kal_handle, 2> handles {kal_handle{kal::kind::file, kernel->handle()}, kal_handle{kal::kind::file, initrd.handle()}};
    router.call(1, "machine/start", Fields{{"memory", "268435456"}, {"command-line", "console=hvc0 reboot=k panic=-1 quiet"},
                                           {"initial-files", "1"}}, handles);
    expect(fatal(eq(reason_of(router.await(Kind::reply, 1)), std::string("reply"))));
    const auto ticks = [&] {
        std::size_t n = 0;
        for (auto at = router.console.find("tick"); at != std::string::npos; at = router.console.find("tick", at + 1)) ++n;
        return n;
    };
    // Reads until the console has said `tick` so often; false when the machine ended first.
    const auto ticked = [&](std::size_t n) {
        while (ticks() < n)
            if (const auto f = router.next(); !f || f->is(Kind::event)) return false;
            else if (f->is(Kind::stream_data)) router.console += f->payload;
        return true;
    };
    expect(fatal(ticked(3))) << router.console;
    router.call(2, "machine/pause");
    expect(eq(reason_of(router.await(Kind::reply, 2)), std::string("reply")));
    const auto at_pause = ticks();
    // A second in which a running machine says about a hundred; then a call that is answered at once, so that
    // whatever was said before the answer has arrived.
    std::this_thread::sleep_for(std::chrono::seconds(1));
    router.call(3, "machine/nothing");
    expect(reason_of(router.await(Kind::reply, 3)).starts_with("not-found"));
    expect(le(ticks() - at_pause, 2u)) << "said while paused";
    router.call(4, "machine/resume");
    expect(eq(reason_of(router.await(Kind::reply, 4)), std::string("reply")));
    expect(ticked(at_pause + 10)) << router.console;
    router.call(5, "machine/power-off");
    expect(eq(reason_of(router.await(Kind::reply, 5)), std::string("reply")));
    const auto ended = router.await(Kind::event, 0);
    expect(fatal(ended.has_value()));
    expect(eq(openbus::open_envelope(ended->payload)->fields.value("how"), std::string("stopped")));
    const auto status = router.program.wait();
    expect(fatal(status.has_value()));
    expect(eq(status->code, 5));
}};

UTest Program__ALinuxsConnectionsAreAskedOfWhoStartedIt{"Program.ALinuxsConnectionsAreAskedOfWhoStartedIt", tag{"program"},
                                                         clause{"MVM-LINUX-NETWORK"}, provider, a_linux, a_loader, an_image, [] {
    const Scratch scratch;
    auto initrd = loader_for(scratch.at, "", "net-guest");
    auto kernel = os::file::open(std::getenv("MVM_E2E_KERNEL"));
    expect(fatal(kernel.has_value()));
    Router router{{"serve", "--provider", std::getenv("MVM_E2E_PROVIDER")}};
    router.welcome();
    router.open(7, "machine/console");
    router.open(8, "machine/control");
    std::array<kal_handle, 3> handles {kal_handle{kal::kind::file, kernel->handle()}, kal_handle{kal::kind::file, initrd.handle()},
                                       kal_handle{kal::kind::dir, directory(scratch.at / "first").h}};
    Fields asked {{"memory", "536870912"}, {"command-line", "console=hvc0 reboot=k panic=-1 quiet"}, {"initial-files", "1"},
                  {"network", "1"}};
    asked.add("share", "first:ro");
    router.call(1, "machine/start", asked, handles);
    kal_close(handles[2]);
    expect(fatal(eq(reason_of(router.await(Kind::reply, 1)), std::string("reply"))));

    // The router: every connection of the machine is asked of it. It gives a stream for `files.test`, at ports 80
    // and 81, and holds the ones for 81 until all ten are asked, so that they are open at once.
    std::vector<std::jthread> servers;
    std::vector<std::string> wanted;
    std::vector<std::uint32_t> held;
    const auto give = [&](std::uint32_t channel) {
        const auto pair = kal::conn::pair(kal::conn::stream);
        expect(fatal(pair.e == kal_ok));
        servers.emplace_back([mine = pair.a] { answer_one(mine); });
        std::array<kal_handle, 1> theirs {kal_handle{kal::kind::stream, kal::conn::stream_of(pair.b).h}};
        router.send(Kind::reply, channel, {}, theirs);
        router.send(Kind::reply_end, channel, {});
        kal::conn::close(pair.b);
    };
    bool ended = false;
    std::string how;
    while (!ended) {
        const auto f = router.next();
        if (!f) break;
        if (f->is(Kind::stream_data)) (f->channel == 7 ? router.console : router.control) += f->payload;
        if (f->is(Kind::event)) {
            ended = true;
            how = openbus::open_envelope(f->payload)->fields.value("how");
        }
        if (!f->is(Kind::call)) continue;
        const auto envelope = openbus::open_envelope(f->payload);
        expect(fatal(envelope && envelope->fields.value("path") == "network/connect"));
        const auto body = Fields::decode(envelope->body);
        const std::string host = body->value("host");
        const auto port = body->number("port");
        wanted.push_back(std::format("{}:{}", host, port));
        if (host != "files.test" || (port != 80 && port != 81))
            router.send(Kind::error, f->channel, Fields{{"code", "denied"}, {"message", "not here"}}.encode());
        else if (port == 80) give(f->channel);
        else if (held.push_back(f->channel); held.size() == 10)
            for (const auto channel : held) give(channel);
    }
    expect(fatal(ended)) << router.console;
    expect(eq(how, std::string("powered off"))) << router.console;
    const auto status = router.program.wait();
    expect(fatal(status.has_value()));
    expect(eq(status->code, 0));
    servers.clear();

    const std::string& said = router.control;
    Digest sent;
    for (std::size_t at = 0; at < kDownload; at += kBlock) sent.add(block_of(at));
    for (const std::string_view line : {"names true", "by name the content of /file", "other name refused", "number refused",
                                        "gateway refused", "address of no name refused", "at once 10", "done"})
        expect(said.contains(std::format("{}\n", line))) << line << "\nof:\n" << said << router.console;
    const std::string large = std::format("large {} {:016x} in ", kDownload, sent.finished());
    const auto at = said.find(large);
    expect(fatal(at != std::string::npos)) << large << "\nof:\n" << said;
    const auto ms = std::stoll(said.substr(at + large.size()));
    std::println("{} MiB over one connection in {} ms: {:.0f} MiB/s", kDownload >> 20, ms,
                 static_cast<double>(kDownload >> 20) * 1000 / static_cast<double>(std::max<long long>(ms, 1)));
    // Nothing but these was asked: an address that no name was given is refused before anybody is asked.
    std::vector<std::string> expected {"127.0.0.1:80", "192.0.2.1:80", "files.test:80", "files.test:80", "other.test:80"};
    expected.insert(expected.end(), 10, "files.test:81");
    std::ranges::sort(expected);
    std::ranges::sort(wanted);
    expect(wanted == expected) << std::ranges::to<std::string>(std::views::join_with(wanted, ' '));
}};

UTest Program__WhoeverStartedALinuxBringsItConnections{"Program.WhoeverStartedALinuxBringsItConnections", tag{"program"},
                                                        clause{"MVM-LINUX-JOINED"}, provider, a_linux, a_loader, an_image, [] {
    const Scratch scratch;
    auto initrd = loader_for(scratch.at, "", "joined-guest");
    auto kernel = os::file::open(std::getenv("MVM_E2E_KERNEL"));
    expect(fatal(kernel.has_value()));
    Router router{{"serve", "--provider", std::getenv("MVM_E2E_PROVIDER")}};
    router.welcome();
    router.open(7, "machine/console");
    router.open(8, "machine/control");
    // Before there is a machine nobody can be come to, and what was brought is released.
    const auto bring = [&](std::uint32_t channel, std::string_view port) {
        const auto pair = kal::conn::pair(kal::conn::stream);
        expect(fatal(pair.e == kal_ok));
        std::array<kal_handle, 1> theirs {kal_handle{kal::kind::stream, kal::conn::stream_of(pair.b).h}};
        router.call(channel, "network/open", Fields{{"from", "10.77.0.3"}, {"port", std::string(port)}}, theirs);
        kal::conn::close(pair.b);
        return pair.a;
    };
    const auto ended = [](kal_conn connection) {
        char one = 0;
        const bool over = kal_stream_read(kal::conn::stream_of(connection), &one, 1) <= 0;
        kal::conn::close(connection);
        return over;
    };
    const auto early = bring(1, "80");
    expect(eq(reason_of(router.await(Kind::reply, 1)), std::string("not-found: the machine has no network card")));
    expect(ended(early));

    std::array<kal_handle, 3> handles {kal_handle{kal::kind::file, kernel->handle()}, kal_handle{kal::kind::file, initrd.handle()},
                                       kal_handle{kal::kind::dir, directory(scratch.at / "first").h}};
    Fields asked {{"memory", "536870912"}, {"command-line", "console=hvc0 reboot=k panic=-1 quiet"}, {"initial-files", "1"},
                  {"network", "1"}, {"datagrams", "1"}};
    asked.add("share", "first:ro");
    router.call(2, "machine/start", asked, handles);
    kal_close(handles[2]);
    expect(fatal(eq(reason_of(router.await(Kind::reply, 2)), std::string("reply"))));

    // It says that it is there; by then it takes connections at 80, and at no other port.
    const auto told = router.await(Kind::event, 0);
    expect(fatal(told.has_value()));
    const auto first = openbus::open_envelope(told->payload);
    expect(fatal(first && first->fields.value("path") == "network/datagram")) << router.console;
    expect(eq(first->fields.value("to"), std::string("10.77.0.9")) && eq(first->fields.number("port"), 7412) && eq(first->fields.number("from-port"), 7412));
    expect(eq(first->body, std::string("here")));
    const auto refused = bring(3, "81");
    expect(eq(reason_of(router.await(Kind::reply, 3)), std::string("not-found: the guest takes no connection there")));
    expect(ended(refused));
    const auto taken = bring(4, "80");
    std::string body;
    std::jthread asks([&] {    // the guest's side answers only what it is asked, and the case reads its frames meanwhile
        send_all(taken, "GET /it HTTP/1.0\r\n\r\n");
        std::array<char, 256> part;
        for (kal_intptr n = 0; (n = kal_stream_read(kal::conn::stream_of(taken), part.data(), part.size())) > 0;) body.append(part.data(), static_cast<std::size_t>(n));
        kal::conn::close(taken);
    });
    expect(eq(reason_of(router.await(Kind::reply, 4)), std::string("reply")));
    asks.join();
    expect(body.ends_with("the content of /it\n")) << body;
    Fields to_it {{"path", "network/datagram"}, {"from", "10.77.0.3"}, {"from-port", "6000"}, {"port", "7412"}};
    static_cast<void>(router.send(Kind::event, 0, openbus::address(to_it, "echo")));
    const auto back = router.await(Kind::event, 0);
    expect(fatal(back.has_value()));
    const auto second = openbus::open_envelope(back->payload);
    expect(eq(second->fields.value("to"), std::string("10.77.0.3")) && eq(second->fields.number("port"), 6000) && eq(second->body, std::string("echo")));
    const auto over = router.await(Kind::event, 0);
    expect(fatal(over.has_value()));
    expect(eq(openbus::open_envelope(over->payload)->fields.value("how"), std::string("powered off")));
    for (const std::string_view line : {"told 4", "from 10.77.0.3 for /it", "sent echo", "done"})
        expect(router.control.contains(std::format("{}\n", line))) << line << "\nof:\n" << router.control << router.console;
    static_cast<void>(router.program.wait());
}};

UTest Program__ALinuxByHandReachesWhatWasSaid{"Program.ALinuxByHandReachesWhatWasSaid", tag{"program"}, clause{"MVM-LINUX-NETWORK"},
                                               provider, a_linux, a_loader, an_image, [] {
    const Scratch scratch;
    Local first, second;
    loader_for(scratch.at, std::format("with NET_PORTS={} {}\n", first.port, second.port), "net-guest-by-hand");
    os::process::spawn_options options;
    set_program(options, {"run", "--kernel", std::getenv("MVM_E2E_KERNEL"), "--initrd", (scratch.at / "initrd").string(), "--memory",
                          "512M", "--share", "first=" + (scratch.at / "first").string() + ":ro", "--append",
                          "console=hvc0 reboot=k panic=-1 quiet", "--net", std::format("loopback:{}", first.port), "--net",
                          std::format("localhost:{}", second.port), "--provider", std::getenv("MVM_E2E_PROVIDER")});
    options.in = options.out = options.err = os::process::stdio::pipe;
    options.bound_lifetime = true;
    auto program = os::process::process::spawn(options);
    expect(fatal(program.has_value()));
    std::string complained;
    std::jthread errors([&] {
        while (const auto part = program->read_error()) {
            if (part->empty()) break;
            complained += *part;
        }
    });
    std::string said;
    while (const auto part = program->read_output()) {
        if (part->empty()) break;
        said += *part;
    }
    errors.join();
    const auto status = program->wait();
    expect(fatal(status.has_value()));
    expect(eq(status->code, 0)) << said << complained;
    for (const std::string_view line : {"said port the content of /file", "other port refused", "localhost 10.0.2.2",
                                        "by its name refused", "done"})
        expect(said.contains(line)) << line << "\nof:\n" << said << complained;
    expect(complained.contains(std::format("`localhost` is this computer (127.0.0.1): it is reached only as `--net loopback:{}`",
                                           second.port))) << complained;
    expect(eq(first.asked.load(), 1));
    expect(eq(second.asked.load(), 0)) << "nothing but the port that was said";
}};

namespace {

constexpr std::size_t kMiB = 1u << 20;

// An image of 8 MiB whose partition table says one partition, from its second MiB to its end.
std::string partitioned() {
    std::string image(8 * kMiB, '\0');
    image[446 + 4] = '\x83';
    for (int i = 0; i < 4; ++i) {
        image[446 + 8 + i] = static_cast<char>((2048u >> (8 * i)) & 0xff);
        image[446 + 12 + i] = static_cast<char>((14336u >> (8 * i)) & 0xff);
    }
    image[510] = '\x55';
    image[511] = '\xaa';
    return image;
}

std::string read_whole(const std::filesystem::path& at) {
    std::ifstream in(at, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

}  // namespace

UTest Program__ADiskThatCannotBeUsedIsSaid{"Program.ADiskThatCannotBeUsedIsSaid", tag{"program"}, clause{"MVM-PROGRAM-DISKS"}, [] {
    const Scratch scratch;
    auto kernel = kept(scratch.at / "kernel", multiboot_kernel());
    for (const auto* disk : {"disk", "second"}) std::ofstream(scratch.at / disk, std::ios::binary) << std::string(kMiB, 'd');
    std::ofstream(scratch.at / "other", std::ios::binary) << "not what keeps changes";
    const auto ran = [&](std::string disk) {
        os::process::spawn_options options;
        set_program(options, {"run", "--kernel", (scratch.at / "kernel").string(), "--disk", disk});
        options.out = options.err = os::process::stdio::pipe;
        auto started = os::process::process::spawn(options);
        expect(fatal(started.has_value()));
        std::string said;
        while (const auto part = started->read_error()) {
            if (part->empty()) break;
            said += *part;
        }
        const auto status = started->wait();
        expect(eq(status ? status->code : -1, 1)) << said;
        return said;
    };
    expect(ran((scratch.at / "none").string()).contains((scratch.at / "none").string()));
    const std::string other = (scratch.at / "other").string();
    expect(ran((scratch.at / "disk").string() + ":keep=" + other).contains(
        std::format("`{}`: the file is no qcow2 disk", other)));
    expect(eq(read_whole(scratch.at / "other"), std::string("not what keeps changes"))) << "what is not one is left alone";

    // Over a connection the files come with the call: what is not one is said by the disk's place.
    Router router{{"serve"}};
    router.welcome();
    // Each start has the files opened anew, and nobody else has them: a disk is one machine's.
    const auto start = [&](std::uint32_t channel, const Fields& asked, std::initializer_list<const char*> disks) {
        kal_conn mine{}, theirs{};
        expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) == kal_ok));
        std::thread other(pretend, theirs, std::string());
        std::vector<kal_handle> handles {kal_handle{kal::kind::file, kernel.handle()}};
        std::vector<os::file> files;
        for (const std::string_view name : disks) {
            auto file = os::file::open(scratch.at / name, {.write = name != "second"});
            expect(fatal(file.has_value())) << name;
            handles.push_back(kal_handle{kal::kind::file, file->handle()});
            files.push_back(std::move(*file));
        }
        handles.push_back(kal_handle{kal::kind::conn, mine.h});
        router.call(channel, "machine/start", asked, handles);
        kal_close(handles.back());
        return other;
    };
    auto first = start(1, Fields{{"disks", "keep"}, {"provider", "1"}}, {"disk", "other"});
    expect(eq(reason_of(router.await(Kind::reply, 1)),
              std::string("denied: `the changes of disk 1`: the file is no qcow2 disk")));
    first.join();
    auto second = start(2, Fields{{"disks", "rw"}, {"disks", "sideways"}, {"provider", "1"}}, {"disk", "disk"});
    expect(reason_of(router.await(Kind::reply, 2)).starts_with("denied: `sideways` is not a way to have a disk"));
    second.join();
    // Two disks, one only read, are two block devices of the machine.
    Fields two{{"disks", "rw"}, {"disks", "ro"}, {"provider", "1"}};
    auto third = start(3, two, {"disk", "second"});
    expect(eq(reason_of(router.await(Kind::reply, 3)), std::string("reply")));
    router.call(4, "machine/power-off");
    expect(eq(reason_of(router.await(Kind::reply, 4)), std::string("reply")));
    expect(router.await(Kind::event, 0).has_value());
    third.join();
}};

UTest Program__ALinuxsDisksAreFilesHere{"Program.ALinuxsDisksAreFilesHere", tag{"program"}, clause{"MVM-LINUX-DISKS"}, provider,
                                        a_linux, a_loader, an_image, [] {
    const Scratch scratch;
    const std::string first = partitioned(), second(4 * kMiB, 'b'), third(4 * kMiB, 'c');
    std::ofstream(scratch.at / "a", std::ios::binary) << first;
    std::ofstream(scratch.at / "b", std::ios::binary) << second;
    std::ofstream(scratch.at / "c", std::ios::binary) << third;
    loader_for(scratch.at, "", "disk-guest");
    os::process::spawn_options options;
    set_program(options, {"run", "--kernel", std::getenv("MVM_E2E_KERNEL"), "--initrd", (scratch.at / "initrd").string(), "--memory",
                          "512M", "--share", "first=" + (scratch.at / "first").string() + ":ro", "--append",
                          "console=hvc0 reboot=k panic=-1 quiet", "--disk", (scratch.at / "a").string(), "--disk",
                          (scratch.at / "b").string() + ":ro", "--disk",
                          (scratch.at / "c").string() + ":keep=" + (scratch.at / "changes").string(), "--provider",
                          std::getenv("MVM_E2E_PROVIDER")});
    options.in = options.out = os::process::stdio::pipe;
    options.err = os::process::stdio::inherit;
    options.bound_lifetime = true;
    auto program = os::process::process::spawn(options);
    expect(fatal(program.has_value()));
    std::string said;
    while (const auto part = program->read_output()) {
        if (part->empty()) break;
        said += *part;
    }
    const auto status = program->wait();
    expect(fatal(status.has_value()));
    expect(eq(status->code, 0)) << said;
    for (const std::string_view line : {"vda 16384 sectors, read-only 0", "vdb 8192 sectors, read-only 1",
                                        "vdc 8192 sectors, read-only 0", "vda1 2048", "vdb holds bbbbbbbb, written false",
                                        "vdc holds cccccccc", "vda1 written true", "vdc written true", "done"})
        expect(said.contains(line)) << line << "\nof:\n" << said;
    // What was written inside is in the file of the disk, at its partition's place; the others are as they were.
    std::string expected = first;
    expected.replace(kMiB, 15, "written inside\n");
    expect(read_whole(scratch.at / "a") == expected);
    expect(read_whole(scratch.at / "b") == second);
    expect(read_whole(scratch.at / "c") == third) << "the file under the changes is only read";
    const auto under = openhal::disk::place_at(scratch.at / "c", false), changes = openhal::disk::place_at(scratch.at / "changes", true);
    expect(fatal(under && changes));
    const auto over = openhal::disk::raw().open(*under, false, nullptr).and_then([&](auto base) { return openhal::disk::qcow2().open(*changes, true, std::move(base)); });
    expect(fatal(over.has_value())) << over.error_or("");
    std::array<std::byte, 16> read{};
    expect((*over)->read(0, read));
    expect(std::string(reinterpret_cast<const char*>(read.data()), read.size()) == "kept apart\nccccc");
}};

UTest Program__ALinuxFindsAScreenKeysAPointerAndSound{"Program.ALinuxFindsAScreenKeysAPointerAndSound", tag{"program"},
                                                      clause{"MVM-LINUX-DEVICES"}, provider, a_linux, a_loader, an_image, [] {
    namespace mvm = luban::mvm;
    namespace virtio = openhal::virtio;
    const Scratch scratch;
    loader_for(scratch.at, "", "devices-guest");
    const auto kernel = mvm::program::contents(std::getenv("MVM_E2E_KERNEL"));
    const auto initrd = mvm::program::contents((scratch.at / "initrd").string());
    expect(fatal(kernel && initrd));
    auto contexts = mvm::Contexts::start();
    expect(fatal(contexts.has_value()));

    // What the guest draws is looked at; once the screen is red, a key is typed and a point pointed at.
    std::optional<mvm::Machine> machine;
    std::atomic<bool> drawn{false};
    std::uint32_t width = 0, height = 0;
    virtio::Input keyboard(virtio::Input::Kind::keyboard), pointer(virtio::Input::Kind::pointer);
    virtio::Sound sound;
    virtio::Gpu screen(800, 600, [&](const openhal::machine::Picture& picture, const openhal::machine::Area&) {
        const std::size_t at = 300u * picture.stride + 4 * 400;    // the middle: blue, green, red
        if (drawn || at + 3 > picture.pixels.size() || picture.pixels[at] != std::byte{0} || picture.pixels[at + 1] != std::byte{0}
            || picture.pixels[at + 2] != std::byte{0xaa})
            return;
        drawn = true;
        width = picture.width, height = picture.height;
        machine->post([&] {
            const std::array<openhal::machine::InputEvent, 1> press{{{1, 30, 1}}}, release{{{1, 30, 0}}};
            const std::array<openhal::machine::InputEvent, 2> point{{{3, 0, 100}, {3, 1, 200}}};
            expect(keyboard.give(press) && keyboard.give(release) && pointer.give(point));
        });
    });
    std::string console;
    virtio::Console says{[&](std::span<const std::byte> bytes) { console.append(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }};
    const auto random = mvm::program::random_source();
    const auto share = mvm::program::shared_directory({.tag = "first", .write = false}, {}, directory(scratch.at / "first"),
                                                      contexts->runner());

    mvm::MachineSpec spec{.processors = 2, .memory_bytes = 512ull << 20,
                          .devices = {"console", "random", "gpu", "input", "input", "sound"}};
    spec.kernel.boot = mvm::recognize(*kernel).value_or(mvm::Boot::linux_x86_64);
    spec.kernel.command_line = "console=hvc0 reboot=k panic=-1 quiet";
    spec.kernel.initial_files = true;
    spec.shares = {{.tag = "first"}};
    auto processors = mvm::program::start_processors(std::getenv("MVM_E2E_PROVIDER"));
    expect(fatal(processors.has_value())) << processors.error_or("");
    auto started = mvm::Machine::start(spec, {*kernel, *initrd},
                                       {.processors = processors->connection,
                                        .devices = {share.get(), &says, random.get(), &screen, &keyboard, &pointer, &sound},
                                        .serial = {}});
    expect(fatal(started.has_value())) << (started ? "" : started.error().front());
    machine.emplace(std::move(*started));
    const auto ended = machine->wait();
    expect(ended.how == openhal::cpu::End::power_off) << ended.reason << console;
    machine.reset();
    contexts->leave();

    for (const std::string_view line : {"virtio 0x0003 0x0004 0x0010 0x0012 0x0012 0x0019 0x001a", "screen 800x600", "input openhal keyboard",
                                        "input openhal pointer", "drawn true", "keys 1 30 1 1 30 0", "pointer 3 0 100 3 1 200", "done"})
        expect(console.contains(line)) << line << "\nof:\n" << console;
    expect(drawn && width == 800 && height == 600) << "what was drawn was given to the caller";
}};
