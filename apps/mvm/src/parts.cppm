// luban.mvm.program.parts: what both ways of running `mvm` put a machine together from: files, the
// processors' provider, the devices and the statuses.
export module luban.mvm.program.parts;

import std;
import mcpplibs.os.env;
import mcpplibs.os.file;
import mcpplibs.os.process;
import mcpplibs.os.random;
import luban.mvm;
import luban.mvm.program.options;
import openhal.cpu;
import openhal.machine;
import openhal.virtio;
import openkal.conn;
import openkal.fs;
import openkal.types;

export namespace luban::mvm::program {

// The whole of an open file -- from its first byte, wherever its position is -- or of the file at `path`.
std::expected<std::vector<std::byte>, std::string> contents(mcpplibs::os::file file);
std::expected<std::vector<std::byte>, std::string> contents(const std::string& path);

// The processors' provider, started with its end of a connection. The machine's end is `connection`,
// which whoever takes it releases. The program ends with this one.
struct Processors {
    mcpplibs::os::process::process program;
    std::uintptr_t                 connection { 0 };
};
// `named`, or the one MVM_PROVIDER names, or `openhal-cpu` beside this program or on PATH.
std::expected<Processors, std::string> start_processors(const std::string& named);

// A device that is given bytes from outside. What it has no room for waits here; the guest reading
// shows as a notification, after which more is given.
class Fed final : public openhal::machine::Device {
public:
    using Input = std::function<std::size_t(std::span<const std::byte>)>;    // how many are taken
    using Taken = std::function<void(std::size_t)>;
    Fed(openhal::machine::Device& inner, Input input, Taken taken = {})
        : inner_(inner), input_(std::move(input)), taken_(std::move(taken)) {}

    void give(std::span<const std::byte> bytes);

    openhal::machine::Description describe() const override { return inner_.describe(); }
    void attach(openhal::machine::Memory memory, openhal::machine::Line line) override { inner_.attach(memory, std::move(line)); }
    void detach() override { inner_.detach(); }
    void read(std::uint64_t offset, std::span<std::byte> into) override { inner_.read(offset, into); }
    void write(std::uint64_t offset, std::span<const std::byte> from) override;
    void notify() override;

private:
    void push();
    openhal::machine::Device& inner_;
    Input                    input_;
    Taken                    taken_;
    std::deque<std::byte>    waiting_;
};

std::unique_ptr<openhal::virtio::Random> random_source();

// A directory of this system, opened by its path.
std::expected<kal_dir, std::string> open_directory(const std::string& path);

// The device a kernel mounts `share.tag` by: every request is answered by xfs's file service over
// `directory` (which becomes the device's) on the machine's contexts, every file said to be `owner`'s.
std::unique_ptr<openhal::virtio::Share> shared_directory(const SharedDirectory& share, const Owner& owner, kal_dir directory,
                                                         Contexts::Runner run);

// A share whose top holds directories that come and go while the machine runs, each by a name of its own.
class Given {
public:
    Given(const SharedDirectory& share, const Owner& owner, Contexts::Runner run);
    openhal::virtio::Share& device() { return *device_; }
    // `directory` becomes its own. The error says why not.
    std::expected<void, std::string> add(const std::string& name, kal_dir directory);
    // Nothing reaches into it when this returns, and it is closed. False where nothing has the name.
    bool remove(const std::string& name);

private:
    struct Service;
    std::shared_ptr<Service>                service_;
    std::unique_ptr<openhal::virtio::Share> device_;
};

// The status `mvm` ends with after a machine that ended so. 1 is a machine that was not made.
int status_of(openhal::cpu::End how);

}  // namespace luban::mvm::program

module :private;

import luban.xfs.serve;
import mcpplibs.os.fs;

namespace luban::mvm::program {

namespace os = mcpplibs::os;

std::expected<std::vector<std::byte>, std::string> contents(os::file file) {
    constexpr std::size_t kPart = 1u << 20;
    std::vector<std::byte> bytes;
    for (;;) {
        const std::size_t have = bytes.size();
        bytes.resize(have + kPart);
        const auto got = kal_fs_read_at(kal_file{file.handle()}, bytes.data() + have, kPart, have);
        if (got < 0) return std::unexpected("it cannot be read");
        bytes.resize(have + static_cast<std::size_t>(got));
        if (got == 0) return bytes;
    }
}

std::expected<std::vector<std::byte>, std::string> contents(const std::string& path) {
    auto file = os::file::open(path);
    if (!file) return std::unexpected(std::format("`{}`: {}", path, file.error().message()));
    auto bytes = contents(std::move(*file));
    if (!bytes) return std::unexpected(std::format("`{}`: {}", path, bytes.error()));
    return bytes;
}

namespace {

std::filesystem::path provider_here() {
    constexpr std::array<std::string_view, 2> kNames {"openhal-cpu", "openhal-cpu.exe"};
    std::error_code ignored;
    if (const auto image = os::env::image())
        for (const auto name : kNames)
            if (auto beside = image->parent_path() / name; std::filesystem::exists(beside, ignored)) return beside;
    for (const auto name : kNames)
        if (const auto found = os::env::find_executable(name)) return *found;
    return {};
}

}  // namespace

std::expected<Processors, std::string> start_processors(const std::string& named) {
    std::filesystem::path program = named;
    if (program.empty())
        if (const auto* set = std::getenv("MVM_PROVIDER")) program = set;
    if (program.empty()) program = provider_here();
    if (program.empty()) return std::unexpected("no processors' provider: openhal-cpu is neither beside mvm nor on PATH");
    kal_conn mine {}, theirs {};
    if (kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) != kal_ok)
        return std::unexpected("no connection can be made for the processors' provider");
    auto given = os::channel::endpoint::adopt(theirs.h);
    os::process::spawn_options options;
    options.program = program;
    options.input_channel = &given;
    options.out = options.err = os::process::stdio::inherit;
    options.bound_lifetime = true;
    auto started = os::process::process::spawn(options);
    if (!started) {
        kal_close(kal_handle{kal::kind::conn, mine.h});
        return std::unexpected(std::format("`{}` cannot be started: {}", program.string(), started.error().message()));
    }
    return Processors{std::move(*started), mine.h};
}

void Fed::give(std::span<const std::byte> bytes) {
    waiting_.append_range(bytes);
    push();
}

void Fed::write(std::uint64_t offset, std::span<const std::byte> from) {
    inner_.write(offset, from);
    push();
}

void Fed::notify() {
    inner_.notify();
    push();
}

void Fed::push() {
    std::size_t taken = 0;
    while (!waiting_.empty()) {
        std::array<std::byte, 4096> part;
        const auto length = std::min(part.size(), waiting_.size());
        std::copy_n(waiting_.begin(), length, part.begin());
        const auto n = input_(std::span(part).first(length));
        if (n == 0) break;
        waiting_.erase(waiting_.begin(), waiting_.begin() + static_cast<std::ptrdiff_t>(n));
        taken += n;
    }
    if (taken && taken_) taken_(taken);
}

std::unique_ptr<openhal::virtio::Random> random_source() {
    return std::make_unique<openhal::virtio::Random>([](std::span<std::byte> out) {
        if (!os::random::fill(out)) std::ranges::fill(out, std::byte{0});
    });
}

std::expected<kal_dir, std::string> open_directory(const std::string& path) {
    const auto there = os::fs::locate(path);
    if (!there) return std::unexpected(std::format("`{}` is beneath no directory this program was given", path));
    kal_dir out{};
    const kal_dir beneath{static_cast<kal_uintptr>(there->directory)};
    if (kal_fs_open_dir(beneath, there->relative.data(), there->relative.size(), &out) != kal_ok)
        return std::unexpected(std::format("`{}` cannot be opened as a directory", path));
    return out;
}

std::unique_ptr<openhal::virtio::Share> shared_directory(const SharedDirectory& share, const Owner& owner, kal_dir directory,
                                                         Contexts::Runner run) {
    namespace serve = luban::xfs::serve;
    // Held by the device and by every request being answered: the last one closes the directory.
    struct Service {
        kal_dir       directory;
        serve::Server server;
        Service(kal_dir dir, const serve::Options& options) : directory(dir), server(dir, options) {}
        ~Service() { kal::fs::close(directory); }
    };
    const auto service = std::make_shared<Service>(directory, serve::Options{.unchanging = share.steady, .read_only = !share.write,
                                                                             .user = owner.user, .group = owner.group});
    openhal::machine::Submit submit = [service, run = std::move(run)](std::span<const openhal::machine::Bytes> request,
                                                                     std::span<const openhal::machine::MutableBytes> reply,
                                                                     openhal::machine::Done done) {
        run([service, request, reply, done = std::move(done)] { done(service->server.answer(request, reply)); });
    };
    return std::make_unique<openhal::virtio::Share>(share.tag, std::move(submit));
}

struct Given::Service {
    luban::xfs::serve::Server      server;
    std::mutex                     mutex;
    std::map<std::string, kal_dir> all;
    explicit Service(const luban::xfs::serve::Options& options) : server(luban::xfs::serve::Server::several(options)) {}
    ~Service() { for (const auto& [name, directory] : all) kal::fs::close(directory); }
};

Given::Given(const SharedDirectory& share, const Owner& owner, Contexts::Runner run)
    : service_(std::make_shared<Service>(luban::xfs::serve::Options{.read_only = !share.write, .user = owner.user, .group = owner.group})) {
    device_ = std::make_unique<openhal::virtio::Share>(
        share.tag, [service = service_, run = std::move(run)](std::span<const openhal::machine::Bytes> request, std::span<const openhal::machine::MutableBytes> reply, openhal::machine::Done done) {
            run([service, request, reply, done = std::move(done)] { done(service->server.answer(request, reply)); });
        });
}

std::expected<void, std::string> Given::add(const std::string& name, kal_dir directory) {
    const std::lock_guard held{service_->mutex};
    if (!service_->server.add(name, directory)) {
        kal::fs::close(directory);
        return std::unexpected(std::format("`{}` is taken, or is no name of one directory", name));
    }
    service_->all.emplace(name, directory);
    return {};
}

bool Given::remove(const std::string& name) {
    const std::lock_guard held{service_->mutex};
    const auto at = service_->all.find(name);
    if (at == service_->all.end() || !service_->server.remove(name)) return false;
    kal::fs::close(at->second);
    service_->all.erase(at);
    return true;
}

int status_of(openhal::cpu::End how) {
    switch (how) {
        case openhal::cpu::End::power_off: return 0;
        case openhal::cpu::End::reboot:    return 3;
        case openhal::cpu::End::crashed:   return 4;
        case openhal::cpu::End::stopped:   return 5;
        case openhal::cpu::End::fault:     return 6;
    }
    return 6;
}

}  // namespace luban::mvm::program
