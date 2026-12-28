// luban.mvm.program.control: `mvm serve` -- a machine told what to do over openbus on standard input
// (docs/program.md). The connection carries messages with handles, so that the kernel, its files and a
// connection to a processors' provider travel with the call that starts the machine; openbus' frames are
// the messages' bytes, a long one over several. The other end is the router: it welcomes this node, is
// offered its endpoints, calls them and opens its streams.
export module luban.mvm.program.control;

import std;
import luban.mvm;
import luban.mvm.program.cards;
import luban.mvm.program.disks;
import luban.mvm.program.net;
import luban.mvm.program.options;
import luban.mvm.program.parts;
import luban.mvm.program.screen;
import luban.mvm.program.speaker;
import mcpplibs.os.file;
import mcpplibs.os.random;
import openbus;
import openhal.cpu;
import openhal.disk.place;
import openhal.link;
import openhal.machine;
import openhal.net.packet;
import openhal.net.user;
import openhal.virtio;
import openhal.virtio.render;
import openkal.conn;
import openkal.stream;
import openkal.types;

export namespace luban::mvm::program {

// The port a guest finds the control connection at: /dev/virtio-ports/<name>.
inline constexpr std::string_view kControlPort = "org.openhal.control";

// The status the program ends with.
int serve(const Serve& asked);

}  // namespace luban::mvm::program

module :private;

namespace luban::mvm::program {

namespace {

namespace os = mcpplibs::os;
using openbus::Fields;
using openbus::Frame;
using openbus::Kind;

constexpr std::size_t kPiece = 4096;              // what every message connection carries
constexpr std::size_t kKept = 1u << 20;           // of a stream nobody reads yet
constexpr std::uint64_t kControlWindow = 65536;

Frame frame(Kind kind, std::uint32_t channel, std::string payload = {}, openbus::Codec codec = openbus::Codec::fields) {
    Frame f;
    f.kind = static_cast<std::uint8_t>(kind);
    f.channel = channel;
    f.codec = static_cast<std::uint16_t>(codec);
    f.payload = std::move(payload);
    return f;
}

// The connection, frame by frame. Sending is safe from any thread; receiving is one thread's.
class Bus {
public:
    explicit Bus(kal_conn connection) : connection_(connection) {}

    void send(const Frame& f) {
        const std::string bytes = openbus::encode(f);
        const std::scoped_lock held{sending_};
        for (std::size_t at = 0; at < bytes.size(); at += kPiece) {
            std::string piece = bytes.substr(at, kPiece);
            const kal_message out{sizeof(kal_message), piece.data(), piece.size(), nullptr, 0};
            kal_uintptr sent = 0;
            if (kal_conn_send(connection_, &out, &sent) != kal_ok) return;    // the other end has gone
        }
    }
    // The next frame; nothing when the other end has gone, or, which is said, cannot be understood.
    std::optional<Frame> next() {
        for (;;) {
            auto decoded = decoder_.next();
            if (!decoded) {
                std::println(std::cerr, "mvm: what the other end said is not openbus");
                return std::nullopt;
            }
            if (*decoded) return std::move(**decoded);
            std::array<char, 65536> bytes;
            std::array<kal_handle, 16> handles;
            kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
            if (const int e = kal_conn_recv(connection_, &in); e != kal_ok) {
                if (e != kal_err_closed) std::println(std::cerr, "mvm: what the other end said cannot be received: openkal's error {}", e);
                return std::nullopt;
            }
            decoder_.feed({bytes.data(), in.len});
            handles_.insert(handles_.end(), handles.begin(), handles.begin() + static_cast<std::ptrdiff_t>(in.count));
        }
    }
    // The handles that came with the frames, in order; the caller's to release.
    std::optional<std::vector<kal_handle>> take(std::size_t count) {
        if (handles_.size() < count) return std::nullopt;
        std::vector<kal_handle> taken(handles_.begin(), handles_.begin() + static_cast<std::ptrdiff_t>(count));
        handles_.erase(handles_.begin(), handles_.begin() + static_cast<std::ptrdiff_t>(count));
        return taken;
    }
    void drop_handles() {
        for (const auto& h : handles_) kal_close(h);
        handles_.clear();
    }
    void reply(std::uint32_t channel) {
        send(frame(Kind::reply, channel));
        send(frame(Kind::reply_end, channel));
    }
    void error(std::uint32_t channel, openbus::ErrorCode code, std::span<const std::string> reasons) {
        Fields fields;
        fields.add("code", std::string(openbus::name_of(code)));
        fields.add("message", reasons.empty() ? std::string() : std::ranges::to<std::string>(std::views::join_with(reasons, std::string_view("; "))));
        for (const auto& reason : reasons) fields.add("reason", reason);
        send(frame(Kind::error, channel, fields.encode()));
    }

private:
    kal_conn                 connection_;
    std::mutex               sending_;
    openbus::Decoder         decoder_;
    std::deque<kal_handle>   handles_;
};

// What this node sends on a stream the other end opened, within what it has granted. What is said
// before the stream is open waits.
class Outlet {
public:
    explicit Outlet(Bus& bus) : bus_(bus) {}

    void say(std::span<const std::byte> bytes) {
        const std::scoped_lock held{lock_};
        for (const auto b : bytes) waiting_.push_back(static_cast<char>(b));
        flush();
        if (waiting_.size() > kKept) waiting_.erase(0, waiting_.size() - kKept);
    }
    void open(std::uint32_t channel, std::uint64_t window) {
        const std::scoped_lock held{lock_};
        channel_ = channel;
        window_ = window;
        flush();
    }
    void grant(std::uint32_t channel, std::uint64_t bytes) {
        const std::scoped_lock held{lock_};
        if (channel_ != channel) return;
        window_ += bytes;
        flush();
    }
    void close(std::uint32_t channel) {
        const std::scoped_lock held{lock_};
        if (channel_ == channel) channel_.reset();
    }

private:
    void flush() {
        std::size_t sent = 0;
        while (channel_ && window_ > 0 && sent < waiting_.size()) {
            const auto length = std::min<std::uint64_t>({window_, waiting_.size() - sent, kPiece - openbus::kHeaderSize});
            bus_.send(frame(Kind::stream_data, *channel_, waiting_.substr(sent, length), openbus::Codec::raw));
            window_ -= length;
            sent += length;
        }
        waiting_.erase(0, sent);
    }
    Bus&                         bus_;
    std::mutex                   lock_;
    std::optional<std::uint32_t> channel_;
    std::uint64_t                window_ { 0 };
    std::string                  waiting_;
};

// The connection a handle that came with a reply is; nothing, and the handle closed, for what is none.
std::optional<kal_conn> connection_of(kal_handle handle) {
    if (handle.kind == kal::kind::conn) return kal_conn{handle.h};
    kal_conn out{};
    if (kal_conn_adopt(kal_stream_of(handle), kal::conn::stream.bits, &out) == kal_ok) return out;
    kal_close(handle);
    return std::nullopt;
}

// What this node asks of the other end: `network/connect` {host, port}, which the reply answers with the stream
// the connection goes on, brought beside it, and `card/connect`, with a connection to a provider of graphics cards;
// an error refuses. Asked from the threads that connect, answered on the reading one; once it was ended nothing
// more is waited for.
class Asking {
public:
    explicit Asking(Bus& bus) : bus_(bus) {}

    std::optional<kal_conn> connect(const std::string& host, std::uint16_t port) {
        Fields body;
        body.add("host", host).add("port", static_cast<std::int64_t>(port));
        const auto brought = ask("network/connect", body);
        return brought ? connection_of(*brought) : std::nullopt;
    }
    std::expected<openhal::link::Provider, std::string> card() {
        const auto brought = ask("card/connect", {});
        if (brought && brought->kind == kal::kind::conn) return openhal::link::Provider{std::make_shared<openhal::link::End>(brought->h), nullptr};
        if (brought) kal_close(*brought);
        return std::unexpected("it was not given one");
    }
    bool waits(std::uint32_t channel) {
        const std::scoped_lock held{lock_};
        return asked_.contains(channel);
    }
    void answered(std::uint32_t channel, std::optional<kal_handle> brought) {
        const std::scoped_lock held{lock_};
        const auto at = asked_.find(channel);
        if (at == asked_.end()) return;
        at->second.set_value(brought);
        asked_.erase(at);
    }
    void end() {
        const std::scoped_lock held{lock_};
        ended_ = true;
        for (auto& [channel, promise] : asked_) promise.set_value(std::nullopt);
        asked_.clear();
    }

private:
    std::optional<kal_handle> ask(std::string_view path, const Fields& body) {
        std::future<std::optional<kal_handle>> answer;
        std::uint32_t channel = 0;
        {
            const std::scoped_lock held{lock_};
            if (ended_) return std::nullopt;
            channel = next_++;    // a node's channels have the high bit clear
            answer = asked_[channel].get_future();
        }
        // Sent with no lock held: a send may wait for the other end to read, and the reading thread takes the
        // lock for every reply.
        Fields envelope;
        envelope.add("path", std::string(path));
        bus_.send(frame(Kind::call, channel, openbus::address(envelope, body.encode())));
        return answer.get();
    }

    Bus&                                                               bus_;
    std::mutex                                                         lock_;
    std::map<std::uint32_t, std::promise<std::optional<kal_handle>>>   asked_;
    std::uint32_t                                                      next_ { 0x100 };    // past the offers'
    bool                                                               ended_ { false };
};

// Whether a call's target is this node's endpoint `name`: a router may have made the path absolute.
bool names(std::string_view path, std::string_view name) {
    return path == name || (path.size() > name.size() && path.ends_with(name) && path[path.size() - name.size() - 1] == '/');
}

class Session {
public:
    Session(Bus& bus, const Serve& asked)
        : bus_(bus), asked_(asked), console_out_(bus), control_out_(bus),
          console_([this](std::span<const std::byte> b) { console_out_.say(b); }),
          control_(std::string(kControlPort), [this](std::span<const std::byte> b) { control_out_.say(b); }),
          control_in_(control_, [this](std::span<const std::byte> b) { return control_.input(b); },
                      [this](std::size_t taken) { credit(taken); }),
          random_(random_source()), asking_(std::make_shared<Asking>(bus)) {}

    void heard(const Frame& f) {
        switch (f.known()) {
            case Kind::welcome: return offer();
            case Kind::reply:
            case Kind::reply_end:
            case Kind::error: return answered(f);
            case Kind::call:
                call(f);
                return bus_.drop_handles();    // what a call brought and did not take is nobody else's
            case Kind::stream_open: return open(f);
            case Kind::event: return event(f);
            case Kind::stream_data:
                if (f.channel == control_channel_ && machine_) {
                    auto bytes = std::as_bytes(std::span(f.payload));
                    machine_->post([this, typed = std::vector<std::byte>(bytes.begin(), bytes.end())] { control_in_.give(typed); });
                }
                return;
            case Kind::credit: {
                const auto fields = Fields::decode(f.payload);
                const auto bytes = static_cast<std::uint64_t>(std::max<std::int64_t>(fields ? fields->number("bytes") : 0, 0));
                console_out_.grant(f.channel, bytes);
                control_out_.grant(f.channel, bytes);
                return;
            }
            case Kind::stream_close:
                console_out_.close(f.channel);
                control_out_.close(f.channel);
                if (f.channel == control_channel_) control_channel_ = 0;
                return;
            case Kind::ping: return bus_.send(frame(Kind::pong, f.channel));
            default: return;
        }
    }
    // The other end has gone: the machine is turned off, and this program ends with it. The status when none
    // was made.
    int gone() {
        asking_->end();    // the threads that connect are answered
        if (machine_) machine_->power_off();
        if (runner_.joinable()) runner_.join();
        return 1;
    }

private:
    void answered(const Frame& f) {
        if (!asking_->waits(f.channel)) return;
        const auto brought = f.known() == Kind::reply ? bus_.take(1) : std::nullopt;
        asking_->answered(f.channel, brought ? std::optional(brought->front()) : std::nullopt);
        bus_.drop_handles();
    }

    void offer() {
        std::uint32_t channel = 1;
        for (const auto& [path, kind] : {std::pair{"machine/start", "service"}, {"machine/give", "service"}, {"machine/withdraw", "service"}, {"machine/pause", "service"},
                                         {"machine/resume", "service"}, {"machine/power-off", "service"}, {"network/open", "service"},
                                         {"machine/console", "stream"}, {"machine/control", "stream"},
                                         {"machine/ended", "topic"}}) {
            Fields fields;
            fields.add("path", path).add("kind", kind).add("codec", "2");
            bus_.send(frame(Kind::offer, ++channel, fields.encode()));
        }
    }

    void call(const Frame& f) {
        const auto envelope = openbus::open_envelope(f.payload);
        const std::string path = envelope ? envelope->fields.value("path") : std::string();
        const auto wrong = [&](openbus::ErrorCode code, std::string why) { bus_.error(f.channel, code, std::array{std::move(why)}); };
        if (names(path, "machine/start")) {
            const auto body = Fields::decode(envelope->body);
            if (!body) return wrong(openbus::ErrorCode::malformed, "the call's fields cannot be read");
            if (machine_) return wrong(openbus::ErrorCode::taken, "a machine is already started");
            return start(f.channel, *body);
        }
        if (names(path, "network/open")) {
            const auto body = Fields::decode(envelope->body);
            if (!body) return wrong(openbus::ErrorCode::malformed, "the call's fields cannot be read");
            return come(f.channel, *body);
        }
        if (names(path, "machine/give") || names(path, "machine/withdraw")) {
            const auto body = Fields::decode(envelope->body);
            if (!body) return wrong(openbus::ErrorCode::malformed, "the call's fields cannot be read");
            return names(path, "machine/give") ? give(f.channel, *body) : withdraw(f.channel, *body);
        }
        const bool pause = names(path, "machine/pause"), resume = names(path, "machine/resume"), off = names(path, "machine/power-off");
        if (!pause && !resume && !off) return wrong(openbus::ErrorCode::not_found, std::format("there is no `{}` here", path));
        if (!machine_) return wrong(openbus::ErrorCode::not_found, "no machine is started");
        if (pause) return machine_->pause([this, channel = f.channel] { bus_.reply(channel); });
        bus_.reply(f.channel);    // before it: `machine/ended` comes after the reply to what ended it
        if (resume) machine_->resume();
        else machine_->power_off();
    }

    // Somebody comes to the guest: `from`, an address, and `port`, with the connection beside the call. Answered once the
    // guest took it, or did not.
    void come(std::uint32_t channel, const Fields& asked) {
        const auto wrong = [&](openbus::ErrorCode code, std::string why) { bus_.error(channel, code, std::array{std::move(why)}); };
        const auto brought = bus_.take(1);
        const auto connection = brought ? connection_of(brought->front()) : std::nullopt;
        if (!connection) return wrong(openbus::ErrorCode::malformed, "the call did not bring a connection");
        const auto from = openhal::net::packet::read_ip(asked.value("from"));
        const auto port = asked.number("port");
        if (!card_ || !from || port < 1 || port > 65535) {
            kal::conn::close(*connection);
            return card_ ? wrong(openbus::ErrorCode::malformed, "`from` is an IPv4 address, and `port` from 1 to 65535")
                         : wrong(openbus::ErrorCode::not_found, "the machine has no network card");
        }
        card_->network().open(*from, static_cast<std::uint16_t>(port), *connection, [this, channel](bool took) {
            if (took) bus_.reply(channel);
            else bus_.error(channel, openbus::ErrorCode::not_found, std::array{std::string("the guest takes no connection there")});
        });
    }
    // A datagram for the guest: `from`, `from-port`, `port`, and its bytes.
    void event(const Frame& f) {
        const auto envelope = openbus::open_envelope(f.payload);
        if (!envelope || !card_ || !names(envelope->fields.value("path"), "network/datagram")) return;
        const auto& said = envelope->fields;
        if (const auto from = openhal::net::packet::read_ip(said.value("from")))
            card_->network().datagram(*from, static_cast<std::uint16_t>(said.number("from-port")), static_cast<std::uint16_t>(said.number("port")),
                                      std::as_bytes(std::span(envelope->body)));
    }
    // One the guest sends.
    void sends(std::uint16_t from_port, openhal::net::packet::Ip to, std::uint16_t port, std::span<const std::byte> bytes) {
        Fields envelope;
        envelope.add("path", "network/datagram").add("from-port", static_cast<std::int64_t>(from_port)).add("to", openhal::net::packet::text(to));
        envelope.add("port", static_cast<std::int64_t>(port));
        bus_.send(frame(Kind::event, 0, openbus::address(envelope, {reinterpret_cast<const char*>(bytes.data()), bytes.size()}), openbus::Codec::raw));
    }

    void open(const Frame& f) {
        const auto envelope = openbus::open_envelope(f.payload);
        const std::string path = envelope ? envelope->fields.value("path") : std::string();
        const auto window = static_cast<std::uint64_t>(std::max<std::int64_t>(envelope ? envelope->fields.number("credit") : 0, 0));
        const auto accept = [&](std::uint64_t bytes) {
            Fields fields;
            fields.add("bytes", static_cast<std::int64_t>(bytes));
            bus_.send(frame(Kind::credit, f.channel, fields.encode()));
        };
        if (names(path, "machine/console")) {
            accept(0);    // the console is only read
            console_out_.open(f.channel, window);
        } else if (names(path, "machine/control")) {
            control_channel_ = f.channel;
            accept(kControlWindow);
            control_out_.open(f.channel, window);
        } else {
            bus_.error(f.channel, openbus::ErrorCode::not_found, std::array{std::format("there is no `{}` here", path)});
        }
    }

    // What the guest has taken of the control stream may be sent again.
    void credit(std::size_t taken) {
        if (control_channel_ == 0) return;
        Fields fields;
        fields.add("bytes", static_cast<std::int64_t>(taken));
        bus_.send(frame(Kind::credit, control_channel_, fields.encode()));
    }

    // A directory for a share that is said to be `:several`: `share`, `name`, and its handle beside the call.
    void give(std::uint32_t channel, const Fields& asked) {
        const auto wrong = [&](openbus::ErrorCode code, std::string why) { bus_.error(channel, code, std::array{std::move(why)}); };
        const auto at = given_.find(asked.value("share"));
        if (at == given_.end()) return wrong(openbus::ErrorCode::not_found, std::format("there is no share `{}` that directories are given to", asked.value("share")));
        const auto brought = bus_.take(1);
        if (!brought) return wrong(openbus::ErrorCode::malformed, "the call did not bring a directory");
        if (brought->front().kind != kal::kind::dir) {
            kal_close(brought->front());
            return wrong(openbus::ErrorCode::denied, "what was given is not a directory");
        }
        if (const auto added = at->second->add(asked.value("name"), kal_dir{brought->front().h}); !added) return wrong(openbus::ErrorCode::taken, added.error());
        bus_.reply(channel);
    }
    void withdraw(std::uint32_t channel, const Fields& asked) {
        const auto at = given_.find(asked.value("share"));
        if (at != given_.end() && at->second->remove(asked.value("name"))) return bus_.reply(channel);
        bus_.error(channel, openbus::ErrorCode::not_found, std::array{std::format("nothing in `{}` is called `{}`", asked.value("share"), asked.value("name"))});
    }

    // The files of every shared directory are said to be `owner`'s (`<uid>:<gid>`; user and group 0 unless said).
    // `network` 1 gives it a network card whose every connection is asked of the other end (`Asking`), which is told of
    // every datagram too where `datagrams` is 1.
    // The call's handles: the kernel, then the files it starts with when `initial-files` is 1, then a
    // directory for each `share` field (`<name>[:ro|:steady]`; none for `<name>:several`, see `give`), in their order, then for
    // each `disks` field (`rw`, `ro` or `keep`, then `:qcow2` where it lies so) its file, and after that of a `keep` the file
    // for changes; then connections to providers, each where its field is 1: `provider` of processors, `card` of graphics cards --
    // further ones are asked for (`Asking`) --, `display` and `sound`.
    void start(std::uint32_t channel, const Fields& asked) {
        const bool files = asked.number("initial-files") == 1, given = asked.number("provider") == 1,
                   with_card = asked.number("card") == 1, with_display = asked.number("display") == 1, with_sound = asked.number("sound") == 1;
        std::vector<SharedDirectory> shared;
        for (const std::string_view field : asked.all("share")) {
            auto text = field;
            SharedDirectory share;
            take_mode(text, share);
            share.tag = text;
            shared.push_back(std::move(share));
        }
        std::vector<DiskAsked> wanted;
        std::size_t disk_files = 0;
        std::vector<std::string> why;
        for (const std::string_view field : asked.all("disks")) {
            const auto mode = field.substr(0, field.find(':'));
            DiskAsked disk{.path = std::format("disk {}", wanted.size() + 1), .write = mode != "ro"};
            if (mode.size() < field.size()) disk.format = field.substr(mode.size() + 1);
            if (mode == "keep") disk.changes = std::format("the changes of disk {}", wanted.size() + 1);
            else if (mode != "rw" && mode != "ro") why.push_back(std::format("`{}` is not a way to have a disk: rw, ro or keep", mode));
            disk_files += mode == "keep" ? 2 : 1;
            wanted.push_back(std::move(disk));
        }
        const std::size_t first_disk = 1u + files + static_cast<std::size_t>(std::ranges::count(shared, false, &SharedDirectory::several));
        const auto handles = bus_.take(first_disk + disk_files + given + with_card + with_display + with_sound);
        if (!handles) return bus_.error(channel, openbus::ErrorCode::malformed, std::array{std::string("the call did not bring its handles")});
        const auto read = [&](kal_handle handle) {
            auto bytes = handle.kind == kal::kind::file ? contents(os::file::adopt(handle.h))
                                                        : std::unexpected<std::string>("what was given is not a file");
            if (handle.kind != kal::kind::file) kal_close(handle);
            if (!bytes) why.push_back(bytes.error());
            return bytes.value_or(std::vector<std::byte>{});
        };
        const auto kernel = read((*handles)[0]);
        const auto initial_files = files ? read((*handles)[1]) : std::vector<std::byte>{};

        Owner owner;
        if (const std::string said = asked.value("owner"); !said.empty()) {
            if (const auto given_to = owner_of(said)) owner = *given_to;
            else why.push_back(std::format("`{}` is not <uid>:<gid>", said));
        }
        const std::chrono::seconds ahead{asked.number("clock")};
        if (std::chrono::abs(ahead) > kFarthest) why.push_back("a clock is at most forty years apart");
        MachineSpec spec;
        spec.processors = static_cast<std::uint32_t>(std::clamp<std::int64_t>(asked.number("processors", 1), 0, 0xffffffff));
        spec.memory_bytes = static_cast<std::uint64_t>(std::max<std::int64_t>(asked.number("memory", 512ll << 20), 0));
        spec.kernel.command_line = asked.value("command-line");
        spec.kernel.initial_files = files;
        spec.kernel.boot = recognize(kernel).value_or(Boot::linux_x86_64);
        for (const auto boot : {Boot::linux_x86_64, Boot::multiboot, Boot::linux_arm64})
            if (asked.value("boot") == name_of(boot)) spec.kernel.boot = boot;
        shares_.clear(), given_.clear();    // of a start that was refused
        if (!shared.empty() && !contexts_) {
            if (auto started = Contexts::start()) contexts_.emplace(std::move(*started));
            else why.push_back(started.error());
        }
        std::vector<openhal::machine::Device*> shares;    // in their order
        for (std::size_t i = 0, next = 1u + files; i < shared.size(); ++i) {
            spec.shares.push_back({.tag = shared[i].tag, .write = shared[i].write, .steady = shared[i].steady});
            if (shared[i].several) {
                if (!contexts_) continue;
                const auto& one = given_.insert_or_assign(shared[i].tag, std::make_unique<Given>(shared[i], owner, contexts_->runner())).first->second;
                shares.push_back(&one->device());
                continue;
            }
            const kal_handle directory = (*handles)[next++];
            if (directory.kind == kal::kind::dir && contexts_) {
                shares_.push_back(shared_directory(shared[i], owner, kal_dir{directory.h}, contexts_->runner()));
                shares.push_back(shares_.back().get());
                continue;
            }
            if (directory.kind != kal::kind::dir) why.push_back(std::format("what was given to share as `{}` is not a directory", shared[i].tag));
            kal_close(directory);
        }
        for (const auto device : asked.all("device")) spec.devices.emplace_back(device);
        if (spec.devices.empty()) spec.devices = {"console", "random", "control"};
        disks_.emplace();    // what a start that was refused had goes
        std::size_t next_file = first_disk;
        for (const auto& disk : wanted) {
            const kal_handle file = (*handles)[next_file++];
            const kal_handle changes = disk.changes.empty() ? kal_handle{} : (*handles)[next_file++];
            if (file.kind != kal::kind::file || (!disk.changes.empty() && changes.kind != kal::kind::file)) {
                why.push_back(std::format("what was given for {} is not a file", disk.path));
                kal_close(file);
                if (!disk.changes.empty()) kal_close(changes);
                continue;
            }
            if (const auto added = disks_->add(disk, openhal::disk::place_of(file.h), disk.changes.empty() ? nullptr : openhal::disk::place_of(changes.h)); !added) why.push_back(added.error());
            else spec.devices.emplace_back("block");
        }
        const bool network = asked.value("network") == "1" || asked.value("network") == "true";
        if (network && !std::ranges::contains(spec.devices, "network")) spec.devices.emplace_back("network");
        if (network && of_linux(spec.kernel.boot)) spec.kernel.command_line = with_address(spec.kernel.command_line);

        std::size_t next_provider = first_disk + disk_files + given;
        const auto connection = [&](std::string_view what) -> std::optional<openhal::link::Provider> {
            const kal_handle brought = (*handles)[next_provider++];
            if (brought.kind == kal::kind::conn) return openhal::link::Provider{std::make_shared<openhal::link::End>(brought.h), nullptr};
            kal_close(brought);
            why.push_back(std::format("what was given as {} is not a connection", what));
            return std::nullopt;
        };
        graphics_.reset(), screen_.reset(), speaker_.reset();    // of a start that was refused
        const auto has_card = [&](std::expected<openhal::virtio::Cards, Reasons> cards) {
            if (cards) graphics_ = std::make_unique<openhal::virtio::Render>(std::move(*cards), mapped_at_most(spec.memory_bytes));
            else why.append_range(cards.error());
        };
        if (with_card) {
            if (!std::ranges::contains(spec.devices, "render")) spec.devices.emplace_back("render");
            if (auto first = connection("a graphics cards' provider")) has_card(cards_over(*std::move(first), [asking = asking_] { return asking->card(); }));
        } else if (std::ranges::contains(spec.devices, "render")) has_card(cards_of(asked_.card));
        if (with_display)
            if (auto first = connection("a displays' provider")) {
                // Closing it a second time turns the machine off, as `machine/power-off` does.
                if (auto on = Screen::on(*std::move(first), {.closes = [this] { if (started_) machine_->power_off(); }})) screen_ = std::move(*on), spec.devices.insert(spec.devices.end(), Screen::kDevices.begin(), Screen::kDevices.end());
                else why.push_back(on.error());
            }
        if (with_sound)
            if (auto first = connection("a provider of sound")) {
                if (auto on = Speaker::on(*std::move(first))) speaker_ = std::move(*on), spec.devices.emplace_back(Speaker::kDevice);
                else why.push_back(on.error());
            }

        std::uintptr_t processors = 0;
        if (given) processors = (*handles)[first_disk + disk_files].h;
        else if (auto started = start_processors(asked_.provider)) {
            processors = started->connection;
            processors_ = std::move(*started);
        } else why.push_back(started.error());
        const auto refuse = [&](std::span<const std::string> reasons) {
            processors_.reset();    // the provider started for it is ended, and waited for
            graphics_.reset(), screen_.reset(), speaker_.reset();
            bus_.error(channel, openbus::ErrorCode::denied, reasons);
        };
        if (!why.empty()) {
            if (processors) kal_close(kal_handle{kal::kind::conn, processors});
            return refuse(why);
        }

        auto devices = shares;    // first
        devices.append_range(std::initializer_list<openhal::machine::Device*>{&console_, random_.get(), &control_in_});
        disks_->put(devices);
        card_.reset();    // of a start that was refused
        if (network) {
            // The other end decides and opens everything, the gateway's own connections included.
            openhal::net::user::Options options{
                .connect = [asking = asking_](const std::string& host, std::uint16_t port) { return asking->connect(host, port); },
                .loopback = true};
            if (asked.number("datagrams") == 1) options.datagram = std::bind_front(&Session::sends, this);
            card_.emplace(std::move(options));
            devices.push_back(&card_->device());
        }
        if (graphics_) devices.push_back(graphics_.get());
        if (screen_) screen_->put(devices);
        if (speaker_) speaker_->put(devices);
        auto machine = Machine::start(spec, {kernel, initial_files},
                                      {.processors = processors, .devices = std::move(devices),
                                       .serial = [this](std::span<const std::byte> b) { console_out_.say(b); }, .now = clock_ahead(ahead)});
        if (!machine) return refuse(machine.error());
        machine_.emplace(std::move(*machine));
        started_ = true;
        bus_.reply(channel);
        runner_ = std::thread([this] {
            Ended ended = machine_->wait();
            // Before it is told: whoever then reads a disk's file finds what was written.
            for (const auto& disk : disks_->close())
                ended = {openhal::cpu::End::fault, std::format("{} did not keep everything that was written", disk)};
            Fields envelope;
            envelope.add("path", "machine/ended").add("how", std::string(openhal::cpu::name_of(ended.how))).add("reason", ended.reason);
            std::string value(8, '\0');
            value[0] = static_cast<char>(ended.how);
            bus_.send(frame(Kind::event, 0, openbus::address(envelope, value), openbus::Codec::raw));
            // One process, one machine: it has ended, and so does this, although a receive still waits, which
            // not every environment lets another context end.
            std::fflush(nullptr);
            std::_Exit(status_of(ended.how));
        });
    }

    Bus&                                   bus_;
    const Serve&                           asked_;
    Outlet                                 console_out_, control_out_;
    std::atomic<std::uint32_t>             control_channel_ { 0 };
    openhal::virtio::Console               console_;
    openhal::virtio::Control               control_;
    Fed                                    control_in_;
    std::unique_ptr<openhal::virtio::Random> random_;
    std::optional<Processors>              processors_;
    std::optional<Contexts>                contexts_;    // shared directories are answered on them
    std::vector<std::unique_ptr<openhal::virtio::Share>> shares_;
    std::map<std::string, std::unique_ptr<Given>> given_;    // those directories are given to while the machine runs
    std::optional<Disks>                   disks_;
    std::shared_ptr<Asking>                asking_;    // shared with the threads that connect
    std::optional<NetworkCard>             card_;
    std::unique_ptr<openhal::virtio::Render> graphics_;
    std::unique_ptr<Screen>                screen_;
    std::unique_ptr<Speaker>               speaker_;
    std::atomic<bool>                      started_ { false };    // `machine_` is there, for the screen's thread
    std::optional<Machine>                 machine_;    // after its devices: it goes before them
    std::thread                            runner_;
};

}  // namespace

int serve(const Serve& asked) {
    kal_conn connection {};
    if (kal_conn_adopt(kal_stdin(), kal::conn::messages_with_handles.bits, &connection) != kal_ok) {
        std::println(std::cerr, "mvm: standard input is not a connection to be told over");
        return 2;
    }
    Bus bus{connection};
    const auto session = std::make_unique<Session>(bus, asked);
    {
        Fields hello;
        hello.add("openbus", std::string(openbus::kVersion)).add("node", mcpplibs::os::random::hex(16).value_or("mvm"));
        hello.add("name", "mvm").add("transport", "descriptors");
        bus.send(frame(Kind::hello, 1, hello.encode()));
    }
    while (const auto f = bus.next()) session->heard(*f);
    bus.drop_handles();
    return session->gone();
}

}  // namespace luban::mvm::program
