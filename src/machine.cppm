// luban.mvm.machine: the running machine. The processors are a provider at the other end of a connection
// (openhal 0.6 §9.9); the memory is a file with no name that both map; devices answer on one loop, which
// waits for the provider, for the guest's notifications and for what the caller watches, and uses no
// processor time while none of them has anything.
export module luban.mvm.machine;

import std;
import luban.mvm.boot;
import luban.mvm.spec;
import openhal.cpu;
import openhal.device;

export namespace luban::mvm {

struct Ended {
    openhal::cpu::End how { openhal::cpu::End::fault };
    std::string       reason;
};

// What has crossed between the two processes since the machine started.
struct Usage {
    std::uint64_t device_accesses { 0 };    // accesses to a device's registers that the machine answered
    std::uint64_t port_accesses { 0 };      // the same, of the ports
    std::uint64_t notifications { 0 };      // events from the guest
    std::uint64_t interrupts { 0 };         // events to the guest
};

// What a machine is put together from. The devices are borrowed: they are detached when the machine goes,
// and not used after. The connection to the processors' provider (openkal's handle) becomes the machine's, also when
// no machine is given.
struct Parts {
    std::uintptr_t                                  processors { 0 };
    std::vector<openhal::device::Device*>           devices;    // `share`s are given in the shares' order
    std::function<void(std::span<const std::byte>)> serial;     // what the kernel writes to the serial port
    bool                                            wait_by_threads { false };    // as where openkal.event completes nothing
};

class Machine {
public:
    // A machine that runs, or every reason there is none: nothing has started when reasons are given.
    static std::expected<Machine, std::vector<std::string>> start(const MachineSpec& spec, const Images& images, Parts parts);

    Machine(Machine&&) noexcept;
    Machine& operator=(Machine&&) noexcept;
    ~Machine();    // ends the machine if it runs

    // `stream` (openkal's handle, borrowed) is read on the machine's loop and what arrives is given to
    // `heard`; an empty span is its end. It is read on while `heard` returns true. Called before `wait`, or
    // from the loop.
    void watch(std::uintptr_t stream, std::function<bool(std::span<const std::byte>)> heard);

    // What a kernel reads from the serial port, which it asks after (no interrupt says it is there). The
    // same callers as `watch`'s; what is not read is kept up to 64 KiB, and what is beyond that is lost.
    void serial_input(std::span<const std::byte> typed);

    // From any thread; carried out by the loop of `wait`. `paused` is told when no processor runs, and
    // `then` is called on the loop, where a device may be given what arrived for it.
    void post(std::function<void()> then);
    void pause(std::function<void()> paused = {});
    void resume();
    void power_off();

    // Runs the loop until the machine ends; how it ended.
    Ended wait();

    Usage usage() const;    // from the loop's thread, or after `wait`

private:
    struct State;
    explicit Machine(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

}  // namespace luban::mvm

module :private;

import openkal.conn;
import openkal.event;
import openkal.fs;
import openkal.map;
import openkal.stream;
import openkal.types;

namespace luban::mvm {

namespace {

namespace cpu = openhal::cpu;

constexpr std::uint64_t kPatience = 10'000'000'000ull;    // a provider that says nothing this long while a machine is made
constexpr std::uint64_t kDeviceBase = 0xd0000000, kDeviceRoom = 0x1000;
// The interrupt controller's pins a device may have. Devices beyond their number share them: each is edge
// triggered and said to be shared, and a driver asks every device of a line.
constexpr std::uint32_t kFirstLine = 5, kLines = 24;
constexpr std::size_t kMostDevices = 64;

// ── waiting for many sources ────────────────────────────────────────

// What completed: `source` is its number (0: something was asked from another thread).
struct Completion {
    std::uint64_t  source { 0 };
    std::intptr_t  result { 0 };    // bytes, or openkal's negated condition
    std::uintptr_t handles { 0 };
};

enum class Ask : std::uint8_t { pause, resume, power_off, call };

// What crosses threads. A thread that reads a source holds this, so it may outlive the machine.
struct Mail {
    std::mutex                                             lock;
    bool                                                   open { true };
    kal_event                                              queue {};
    std::deque<Completion>                                 done;
    std::deque<std::pair<Ask, std::function<void()>>>      asked;

    static constexpr std::uint64_t kWord = 0;    // the tag of a post

    template <class F>
    void post(F&& add) {
        const std::scoped_lock held{lock};
        if (!open) return;
        add(*this);
        kal_event_post(queue, kWord);
    }
};

// One thing that is read again and again. It owns what an operation writes into.
struct Source {
    bool                      message { false };    // a message connection, or a stream
    std::uintptr_t            handle { 0 };
    std::uint64_t             number { 0 };
    std::array<std::byte, cpu::kMaxMessage> bytes {};
    std::array<kal_handle, 4> handles {};
    kal_message               room {};
    kal_handle                owned {};    // released with the source, once nothing reads it

    // Where openkal.event does not take the source, a thread of its own reads it.
    std::thread               reader;
    std::counting_semaphore<> wanted {0};
    std::atomic<bool>         quit { false };

    ~Source() {
        if (owned.h) kal_close(owned);
    }
    kal_message* offer() {
        room = {sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        return &room;
    }
    Completion read() {
        if (message) {
            const int r = kal_conn_recv(kal_conn{handle}, offer());
            return r == kal_ok ? Completion{number, static_cast<std::intptr_t>(room.len), room.count} : Completion{number, -r, 0};
        }
        return {number, kal_stream_read(kal_stream{handle}, bytes.data(), bytes.size()), 0};
    }
};

void read_by_thread(std::shared_ptr<Source> source, std::shared_ptr<Mail> mail) {
    for (;;) {
        source->wanted.acquire();
        if (source->quit) return;
        const auto completion = source->read();
        if (source->quit) return;
        mail->post([&](Mail& m) { m.done.push_back(completion); });
    }
}

class Waiter {
public:
    Waiter() : mail_(std::make_shared<Mail>()) {}
    Waiter(const Waiter&) = delete;

    bool open(bool by_threads) {
        by_threads_ = by_threads;
        opened_ = kal_event_open(&mail_->queue) == kal_ok;
        return opened_;
    }

    Source& add(bool message, std::uintptr_t handle) {
        auto source = std::make_shared<Source>();
        source->message = message;
        source->handle = handle;
        source->number = sources_.size() + 1;
        sources_.push_back(source);
        return *source;
    }
    Source& source(std::uint64_t number) { return *sources_[number - 1]; }

    // Asks for the next of a source; one at a time.
    void submit(Source& source) {
        if (!source.reader.joinable()) {
            int r = kal_err_not_supported;
            if (!by_threads_)
                r = source.message ? kal_event_recv(mail_->queue, kal_conn{source.handle}, source.offer(), source.number)
                                   : kal_event_read(mail_->queue, kal_stream{source.handle}, source.bytes.data(), source.bytes.size(), source.number);
            if (r == kal_ok) return;
            if (r != kal_err_not_supported) return mail_->post([&](Mail& m) { m.done.push_back({source.number, -r, 0}); });
            source.reader = std::thread(read_by_thread, sources_[source.number - 1], mail_);
        }
        source.wanted.release();
    }

    void ask(Ask what, std::function<void()> then) {
        mail_->post([&](Mail& m) { m.asked.emplace_back(what, std::move(then)); });
    }
    std::optional<std::pair<Ask, std::function<void()>>> asked() {
        const std::scoped_lock held{mail_->lock};
        if (mail_->asked.empty()) return std::nullopt;
        auto first = std::move(mail_->asked.front());
        mail_->asked.pop_front();
        return first;
    }

    // Nothing within `timeout` nanoseconds is nothing. A completion of source 0: see `asked`.
    std::optional<Completion> next(std::uint64_t timeout) {
        for (;;) {
            {
                const std::scoped_lock held{mail_->lock};
                if (!mail_->done.empty()) {
                    const auto first = mail_->done.front();
                    mail_->done.pop_front();
                    return first;
                }
                if (!mail_->asked.empty()) return Completion{};
            }
            kal_completion completion{};
            completion.size = sizeof completion;
            const auto n = kal_event_wait(mail_->queue, &completion, 1, timeout);
            if (n <= 0) return std::nullopt;
            if (completion.tag != Mail::kWord) return Completion{completion.tag, completion.result, completion.count};
        }
    }

    // Ends every reader and the queue; after this no buffer of a source is written. `wake` ends a read
    // that waits, where it can; a reader it cannot end is left, holding its own source until what it
    // reads ends.
    void close(const std::function<bool(Source&)>& wake) {
        {
            const std::scoped_lock held{mail_->lock};
            mail_->open = false;
        }
        for (const auto& source : sources_) {
            if (!source->reader.joinable()) continue;
            source->quit = true;
            source->wanted.release();
            if (wake(*source)) source->reader.join();
            else source->reader.detach();
        }
        if (opened_) kal::event::close(mail_->queue);
        opened_ = false;
    }

private:
    std::shared_ptr<Mail>                mail_;
    std::vector<std::shared_ptr<Source>> sources_;
    bool                                 by_threads_ { false };
    bool                                 opened_ { false };
};

// ── the serial port ─────────────────────────────────────────────────

// A 16550's transmit and receive registers (openhal §8.5), polled: it has always sent everything, and
// says whether there is something to read.
struct Serial {
    bool                  divisor { false };    // the first two registers are the divisor's while set
    std::deque<std::byte> typed;                // what the kernel has not read yet

    std::optional<std::byte> write(std::uint16_t at, std::uint8_t value) {
        if (at == 3) divisor = value & 0x80;
        if (at == 0 && !divisor) return static_cast<std::byte>(value);
        return std::nullopt;
    }
    std::uint8_t read(std::uint16_t at) {
        switch (at) {
            case 0: {
                if (divisor || typed.empty()) return 0;
                const auto first = std::to_integer<std::uint8_t>(typed.front());
                typed.pop_front();
                return first;
            }
            case 2: return 0x01;    // no interrupt pends
            case 5: return typed.empty() ? 0x60 : 0x61;    // ready for the next byte; one has arrived
            case 6: return 0xb0;    // the other end is there
            default: return 0;
        }
    }
};

constexpr std::uint64_t ones(std::uint32_t size) { return size >= 8 ? ~0ull : (1ull << (8 * size)) - 1; }

}  // namespace

// ── the machine ─────────────────────────────────────────────────────

struct Machine::State {
    struct Placed {
        openhal::device::Device*      device {};
        openhal::device::Description  is;
        Slot                          slot;
        std::atomic<std::uint32_t>*   status {};
        kal_handle                    interrupt {};
        kal_handle                    notify {};
        std::uint64_t                 source { 0 };    // of the notifications, whose source releases `notify`
    };
    struct Watched {
        std::uint64_t                                    source { 0 };
        std::function<bool(std::span<const std::byte>)>  heard;
    };

    kal_conn                                        provider {};
    Waiter                                          waiter;
    std::span<std::byte>                            region;    // the memory and the registers behind it
    std::vector<Placed>                             placed;
    std::vector<Watched>                            watched;
    std::function<void(std::span<const std::byte>)> serial_out;
    Serial                                          serial;
    std::deque<std::function<void()>>               pausing;
    std::optional<Ended>                            decided;    // by the guest, awaiting the provider's stop
    std::optional<Ended>                            over;
    Usage                                           usage;
    std::atomic<std::uint64_t>                      raised { 0 };    // a device raises from any context

    explicit State(std::uintptr_t connection) : provider{connection} {}

    ~State() {
        // Before anything a device could use goes: what is still being answered for one is dropped.
        for (auto& p : placed) p.device->detach();
        // The provider ends the machine. Where a connection of messages ends only whole, a thread that receives
        // from it is left, and ends with the connection below.
        const bool ended = provider.h && kal::conn::shutdown(provider, kal::conn::shut::both) == kal_ok;
        waiter.close([ended](Source& s) {
            if (s.message) return ended;
            // An event the guest signals is one the machine can signal too. What cannot be -- a pipe,
            // or a stream of the caller's -- ends when its other end does.
            const std::uint64_t one = 1;
            return s.owned.h != 0 && kal_stream_write(kal_stream{s.handle}, &one, sizeof one) == sizeof one;
        });
        for (auto& p : placed) {
            if (p.interrupt.h) kal_close(p.interrupt);
            if (p.notify.h && !p.source) kal_close(p.notify);
        }
        if (provider.h) kal_close(kal_handle{kal::kind::conn, provider.h});
        if (!region.empty()) kal_map_release(region.data(), region.size());
    }

    bool say(const cpu::Message& message, const kal_handle* handle = nullptr) {
        auto bytes = cpu::encode(message);
        kal_handle carried = handle ? *handle : kal_handle{};
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), &carried, handle ? 1u : 0u};
        kal_uintptr sent = 0;
        return kal_conn_send(provider, &out, &sent) == kal_ok;    // a provider that has gone is found out at the next receive
    }

    struct Said {
        cpu::Message message;
        kal_handle   handle {};    // the caller's to release
    };
    // The provider's message in a completion of its source. The error says why there is none.
    static std::expected<Said, std::string> said(Source& source, const Completion& completion) {
        const auto close = [&] { for (std::size_t i = 0; i < completion.handles && i < source.handles.size(); ++i) kal_close(source.handles[i]); };
        if (completion.result < 0 || (completion.result == 0 && completion.handles == 0))
            return std::unexpected("the processors' provider is gone");
        auto message = cpu::decode(std::span(source.bytes).first(static_cast<std::size_t>(completion.result)));
        if (!message || cpu::handles_of(*message) != completion.handles) {
            close();
            return std::unexpected(message ? "the processors' provider sent the wrong handles" : "the processors' provider: " + message.error());
        }
        return Said{std::move(*message), completion.handles ? source.handles[0] : kal_handle{}};
    }

    // ── making it ──

    // The provider's next message, while the machine is being made.
    std::expected<Said, std::vector<std::string>> hear(Source& source) {
        waiter.submit(source);
        const auto completion = waiter.next(kPatience);
        if (!completion) return std::unexpected(std::vector<std::string>{"the processors' provider does not answer"});
        auto heard = said(source, *completion);
        if (!heard) return std::unexpected(std::vector<std::string>{heard.error()});
        if (auto* refused = std::get_if<cpu::Refused>(&heard->message)) return std::unexpected(std::move(refused->reasons));
        return std::move(*heard);
    }
    // Asks, and takes the answer of the kind `Answer`.
    template <class Answer>
    std::expected<Said, std::vector<std::string>> request(Source& source, const cpu::Message& message, const kal_handle* handle = nullptr) {
        say(message, handle);
        auto heard = hear(source);
        if (heard && !std::holds_alternative<Answer>(heard->message)) {
            if (heard->handle.h) kal_close(heard->handle);
            return std::unexpected(std::vector<std::string>{"the processors' provider answers something else than it was asked"});
        }
        return heard;
    }

    std::expected<void, std::vector<std::string>> make(const MachineSpec& spec, const Images& images, Parts& parts);

    // ── running it ──

    std::uint64_t port(const cpu::Access& access) {
        const auto at = static_cast<std::uint16_t>(access.address);
        const auto value = static_cast<std::uint8_t>(access.value);
        if (at >= kSerialPort && at < kSerialPort + 8) {
            if (!access.write) return serial.read(at - kSerialPort);
            if (const auto byte = serial.write(at - kSerialPort, value); byte && serial_out) serial_out(std::span(&*byte, 1));
            return 0;
        }
        const auto end = [&](cpu::End how, std::string_view why) {
            if (!decided) decided = Ended{how, std::string(why)};
        };
        if (access.write) {
            // A write of several bytes puts each at the port after the one before (openhal §8.8).
            for (std::uint32_t i = 0; i < std::min(access.size, 4u); ++i) {
                const auto to = static_cast<std::uint16_t>(at + i);
                const auto byte = static_cast<std::uint8_t>(access.value >> (8 * i));
                if (to == kKeyboardPort && byte == 0xfe) end(cpu::End::reboot, "the kernel reset the machine at the keyboard controller");
                else if (to == kResetPort && byte == kResetValue) end(cpu::End::reboot, "the kernel reset the machine");
                else if (to == kSleepPort && (byte & 0x20) && ((byte >> 2) & 7) == kSleepType) end(cpu::End::power_off, "the kernel powered the machine off");
                else if (to == kPanicPort && (byte & 1)) end(cpu::End::crashed, "the kernel panicked");
            }
            return 0;
        }
        if (at == kKeyboardPort || at == kSleepPort || at == kSleepStatusPort) return 0;    // nothing pends
        if (at == kPanicPort) return 1;                           // a panic can be told
        return ones(access.size);
    }

    std::uint64_t memory_access(const cpu::Access& access) {
        for (auto& p : placed) {
            if (access.address < p.slot.base || access.address - p.slot.base >= p.slot.window) continue;
            const std::uint64_t offset = access.address - p.slot.base;
            if (access.size == 0 || access.size > 8 || access.size > p.slot.window - offset) break;
            std::array<std::byte, 8> bytes{};
            const auto part = std::span(bytes).first(access.size);
            if (access.write) {
                for (std::size_t i = 0; i < part.size(); ++i) part[i] = static_cast<std::byte>(access.value >> (8 * i));
                p.device->write(offset, part);
                return 0;
            }
            p.device->read(offset, part);
            std::uint64_t value = 0;
            for (std::size_t i = part.size(); i > 0; --i) value = value << 8 | std::to_integer<std::uint64_t>(part[i - 1]);
            return value;
        }
        return access.write ? 0 : ones(access.size);    // nothing is there
    }

    void end(Ended ended) { over = decided ? *decided : std::move(ended); }

    void provider_said(Source& source, const Completion& completion) {
        auto heard = said(source, completion);
        if (!heard) return end({cpu::End::fault, heard.error()});
        if (heard->handle.h) kal_close(heard->handle);
        if (const auto* access = std::get_if<cpu::Access>(&heard->message)) {
            const bool is_port = access->space == cpu::Space::port;
            ++(is_port ? usage.port_accesses : usage.device_accesses);
            const bool was_decided = decided.has_value();
            const std::uint64_t value = is_port ? port(*access) : memory_access(*access);
            say(cpu::Answer{access->processor, value});
            if (decided && !was_decided) say(cpu::Stop{});
        } else if (auto* ended = std::get_if<cpu::Ended>(&heard->message)) {
            return end({ended->how, std::move(ended->reason)});
        } else if (std::holds_alternative<cpu::Paused>(heard->message)) {
            if (!pausing.empty()) {
                const auto then = std::move(pausing.front());
                pausing.pop_front();
                if (then) then();
            }
        } else if (const auto* refused = std::get_if<cpu::Refused>(&heard->message)) {
            return end({cpu::End::fault, refused->reasons.empty() ? "the processors' provider refused" : refused->reasons.front()});
        } else {
            return end({cpu::End::fault, "the processors' provider said what it does not say"});
        }
        waiter.submit(source);
    }

    void arrived(const Completion& completion) {
        auto& source = waiter.source(completion.source);
        if (source.message) return provider_said(source, completion);
        for (auto& p : placed) {
            if (p.source != source.number) continue;
            if (completion.result <= 0) return;
            ++usage.notifications;
            p.device->notify();
            return waiter.submit(source);
        }
        for (std::size_t i = 0; i < watched.size(); ++i) {
            if (watched[i].source != source.number) continue;
            const auto length = static_cast<std::size_t>(std::max<std::intptr_t>(completion.result, 0));
            const auto heard = watched[i].heard;    // `heard` may watch more
            if (heard(std::span(source.bytes).first(length)) && length > 0) waiter.submit(source);
            return;
        }
    }
};

std::expected<void, std::vector<std::string>> Machine::State::make(const MachineSpec& spec, const Images& images, Parts& parts) {
    using Reasons = std::vector<std::string>;
    if (!waiter.open(parts.wait_by_threads)) return std::unexpected(Reasons{"nothing can be waited for here"});
    Source& link = waiter.add(true, provider.h);
    const auto first = hear(link);
    if (!first) return std::unexpected(first.error());
    const auto* hello = std::get_if<cpu::Hello>(&first->message);
    if (!hello || hello->protocol != cpu::kProtocol) return std::unexpected(Reasons{"the processors' provider does not speak this protocol"});

    // Everything that can be said against the machine, before any of it is made.
    Abilities here{.backend = hello->backend, .processors = hello->processors, .memory_bytes = hello->memory_bytes, .boots = {},
                   .shares = 0, .devices = {}};
    if (std::ranges::contains(hello->modes, cpu::Mode::x86_64_long)) here.boots.push_back(Boot::linux_x86_64);
    if (std::ranges::contains(hello->modes, cpu::Mode::x86_32_protected)) here.boots.push_back(Boot::multiboot);
    std::vector<std::pair<openhal::device::Device*, openhal::device::Description>> offered;
    for (auto* device : parts.devices) offered.emplace_back(device, device->describe());
    for (const auto& [device, is] : offered) {
        if (is.name == "share") ++here.shares;
        else here.devices.push_back(is.name);
    }
    Reasons why = refusals(spec, here);
    if (const auto boot = recognize(images.kernel); !boot) why.push_back(boot.error());
    else if (*boot != spec.kernel.boot)
        why.push_back(std::format("the kernel is started the way of {}, not of {}", name_of(*boot), name_of(spec.kernel.boot)));
    if (images.initial_files.empty() == spec.kernel.initial_files)
        why.push_back(spec.kernel.initial_files ? "the files the kernel is to start with are empty"
                                                : "files to start with are given to a machine that asks for none");

    // The shared directories in their order, then the devices by name.
    std::vector<std::size_t> chosen;
    const auto choose = [&](std::string_view name) {
        for (std::size_t i = 0; i < offered.size(); ++i) {
            if (offered[i].second.name != name || std::ranges::contains(chosen, i)) continue;
            chosen.push_back(i);
            return true;
        }
        return false;
    };
    for (std::size_t i = 0; i < spec.shares.size(); ++i) choose("share");
    for (const auto& name : spec.devices)
        if (!choose(name) && std::ranges::contains(here.devices, name)) why.push_back(std::format("there are not as many `{}` devices as are asked for", name));
    if (chosen.size() > kMostDevices) why.push_back(std::format("{} devices are asked for, and at most {} can be had", chosen.size(), kMostDevices));
    for (const auto i : chosen)
        if (offered[i].second.window > kDeviceRoom) why.push_back(std::format("the registers of `{}` do not fit a device's place", offered[i].second.name));
    if (!why.empty()) return std::unexpected(std::move(why));

    // The memory, the registers the guest does not see behind it.
    const std::uint64_t memory_bytes = spec.memory_bytes, bytes = memory_bytes + cpu::kRegisterBytes;
    kal_file file{};
    void* mapped = nullptr;
    const bool made = kal_fs_open(kal_dir{}, nullptr, 0, (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits, &file) == kal_ok;
    const bool there = made && kal_fs_truncate(file, bytes) == kal_ok
                       && kal_map_file(file, 0, bytes, (kal::map::write | kal::map::shared).bits, &mapped) == kal_ok;
    const kal_handle carried{kal::kind::file, file.h};
    if (!there) {
        if (made) kal_close(carried);
        return std::unexpected(Reasons{std::format("{} bytes of memory cannot be had", memory_bytes)});
    }
    region = {static_cast<std::byte*>(mapped), static_cast<std::size_t>(bytes)};
    const std::uint64_t low = std::min(memory_bytes, cpu::kLowMemoryEnd);
    const openhal::device::Memory memory{region.first(low), region.subspan(low, memory_bytes - low), cpu::kHighMemoryStart};

    std::vector<Slot> slots;
    for (std::size_t i = 0; i < chosen.size(); ++i)
        slots.push_back({kDeviceBase + i * kDeviceRoom, offered[chosen[i]].second.window, kFirstLine + static_cast<std::uint32_t>(i % (kLines - kFirstLine))});
    const auto start = load(spec, images, slots, memory);
    if (!start) {
        kal_close(carried);
        return std::unexpected(Reasons{start.error()});
    }
    const auto created = request<cpu::Created>(link, cpu::Create{spec.processors, memory_bytes, *start}, &carried);
    kal_close(carried);
    if (!created) return std::unexpected(created.error());

    // The devices: an event for each way, and the registers the provider answers by itself.
    auto* registers = region.data() + memory_bytes;
    for (std::size_t i = 0; i < chosen.size(); ++i) {
        const auto& [device, is] = offered[chosen[i]];
        auto& p = placed.emplace_back(Placed{.device = device, .is = is, .slot = slots[i],
                                             .status = new (registers + 4 * i) std::atomic<std::uint32_t>{0}});
        const auto event = [&](const cpu::Message& message) -> std::expected<kal_handle, Reasons> {
            auto heard = request<cpu::Event>(link, message);
            if (!heard) return std::unexpected(heard.error());
            return heard->handle;
        };
        if (is.notify) {
            const auto notify = event(cpu::Notify{p.slot.base + *is.notify, 4});
            if (!notify) return std::unexpected(notify.error());
            p.notify = *notify;
        }
        const auto interrupt = event(cpu::Interrupt{p.slot.line});
        if (!interrupt) return std::unexpected(interrupt.error());
        p.interrupt = *interrupt;
        for (const auto& [at, kind] : {std::pair{is.interrupt_status, cpu::RegisterKind::read},
                                       std::pair{is.interrupt_ack, cpu::RegisterKind::write_clears}}) {
            if (!at) continue;
            const auto done = request<cpu::Done>(link, cpu::Register{p.slot.base + *at, kind, static_cast<std::uint32_t>(4 * i)});
            if (!done) return std::unexpected(done.error());
        }
        device->attach(memory, {p.status, [this, i] {
            const std::uint64_t one = 1;
            ++raised;
            kal_stream_write(kal_stream{placed[i].interrupt.h}, &one, sizeof one);
        }});
    }

    serial_out = std::move(parts.serial);
    for (auto& p : placed) {
        if (!p.notify.h) continue;
        auto& source = waiter.add(false, p.notify.h);
        source.owned = p.notify;
        p.source = source.number;
        waiter.submit(source);
    }
    say(cpu::Run{});
    waiter.submit(link);
    return {};
}

std::expected<Machine, std::vector<std::string>> Machine::start(const MachineSpec& spec, const Images& images, Parts parts) {
    auto state = std::make_unique<State>(parts.processors);
    if (auto made = state->make(spec, images, parts); !made) return std::unexpected(std::move(made.error()));
    return Machine{std::move(state)};
}

Machine::Machine(std::unique_ptr<State> state) : state_(std::move(state)) {}
Machine::Machine(Machine&&) noexcept = default;
Machine& Machine::operator=(Machine&&) noexcept = default;
Machine::~Machine() = default;

void Machine::watch(std::uintptr_t stream, std::function<bool(std::span<const std::byte>)> heard) {
    auto& source = state_->waiter.add(false, stream);
    state_->watched.push_back({source.number, std::move(heard)});
    state_->waiter.submit(source);
}

void Machine::serial_input(std::span<const std::byte> typed) {
    auto& kept = state_->serial.typed;
    kept.append_range(typed.first(std::min(typed.size(), 65536 - std::min<std::size_t>(kept.size(), 65536))));
}

void Machine::post(std::function<void()> then) { state_->waiter.ask(Ask::call, std::move(then)); }
void Machine::pause(std::function<void()> paused) { state_->waiter.ask(Ask::pause, std::move(paused)); }
void Machine::resume() { state_->waiter.ask(Ask::resume, {}); }
void Machine::power_off() { state_->waiter.ask(Ask::power_off, {}); }

Ended Machine::wait() {
    State& s = *state_;
    while (!s.over) {
        if (auto asked = s.waiter.asked()) {
            switch (asked->first) {
                case Ask::pause:
                    s.pausing.push_back(std::move(asked->second));
                    s.say(cpu::Pause{});
                    break;
                case Ask::resume: s.say(cpu::Run{}); break;
                case Ask::power_off: s.say(cpu::Stop{}); break;
                case Ask::call: asked->second(); break;
            }
            continue;
        }
        const auto completion = s.waiter.next(kal::event::forever);
        if (!completion) s.end({openhal::cpu::End::fault, "waiting failed"});
        else if (completion->source != 0) s.arrived(*completion);
    }
    return *s.over;
}

Usage Machine::usage() const {
    Usage usage = state_->usage;
    usage.interrupts = state_->raised.load();
    return usage;
}

}  // namespace luban::mvm
