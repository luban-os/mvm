// luban.mvm.program.disks: a machine's disks -- a file as it is, or one that is only read under a second that
// keeps what is written (openhal.disk) -- behind virtio-blk, moved on contexts of their own.
export module luban.mvm.program.disks;

import std;
import luban.mvm;
import luban.mvm.program.options;
import mcpplibs.os.file;
import openhal.device;
import openhal.disk;
import openhal.virtio.block;

export namespace luban::mvm::program {

class Disks {
public:
    // The next disk, in the guest's order: `file` is the disk, opened as `asked` says, and `changes` the file
    // that keeps what is written where `asked` names one. The error says why it cannot be a disk.
    std::expected<void, std::string> add(const DiskAsked& asked, mcpplibs::os::file file, std::optional<mcpplibs::os::file> changes);
    void put(std::vector<openhal::device::Device*>& devices) const;    // in their order
    std::size_t size() const { return disks_.size(); }
    // Waits for what is being moved and keeps what was written: which disks could not, by their files.
    std::vector<std::string> close();

private:
    struct Disk {
        std::string                                      name;
        mcpplibs::os::file                               file;
        std::optional<mcpplibs::os::file>                changes;
        std::function<bool()>                            keep;    // what was written is durable
        std::unique_ptr<openhal::virtio::Block>          device;
    };
    std::expected<Contexts::Runner, std::string> runner();

    std::vector<std::unique_ptr<Disk>> disks_;
    std::optional<Contexts>            contexts_;    // after the disks they move: it goes before them
};

}  // namespace luban::mvm::program

module :private;

import openkal.fs;

namespace luban::mvm::program {

namespace {

// The block device of `disk`, whose every transfer `run` moves.
template <openhal::device::Disk D>
std::unique_ptr<openhal::virtio::Block> block_of(std::shared_ptr<D> disk, bool read_only, const Contexts::Runner& run) {
    const std::uint64_t size = disk->size();
    openhal::device::Move move = openhal::virtio::Block::asking(*disk);
    return std::make_unique<openhal::virtio::Block>(
        size, read_only, [disk, move = std::move(move), run](const openhal::device::Transfer& t, openhal::device::Moved moved) {
            run([disk, move, t, moved = std::move(moved)] { move(t, moved); });
        });
}

}  // namespace

std::expected<Contexts::Runner, std::string> Disks::runner() {
    if (!contexts_) {
        auto started = Contexts::start();
        if (!started) return std::unexpected(started.error());
        contexts_.emplace(std::move(*started));
    }
    return contexts_->runner();
}

std::expected<void, std::string> Disks::add(const DiskAsked& asked, mcpplibs::os::file file,
                                            std::optional<mcpplibs::os::file> changes) {
    const auto run = runner();
    if (!run) return std::unexpected(run.error());
    auto disk = std::make_unique<Disk>(Disk{.name = asked.path, .file = std::move(file), .changes = std::move(changes)});
    const kal_file base{disk->file.handle()};
    if (disk->changes) {
        auto made = openhal::disk::Overlay::over(base, kal_file{disk->changes->handle()});
        if (!made) return std::unexpected(std::format("`{}`: {}", asked.changes, made.error()));
        std::shared_ptr<openhal::disk::Overlay> overlay = std::move(*made);
        disk->keep = [overlay] { return overlay->close(); };
        disk->device = block_of(overlay, false, *run);
    } else {
        auto raw = std::make_shared<openhal::disk::Raw>(base);
        disk->keep = [raw, write = asked.write] { return !write || raw->flush(); };
        disk->device = block_of(raw, !asked.write, *run);
    }
    disks_.push_back(std::move(disk));
    return {};
}

void Disks::put(std::vector<openhal::device::Device*>& devices) const {
    for (const auto& disk : disks_) devices.push_back(disk->device.get());
}

std::vector<std::string> Disks::close() {
    contexts_.reset();    // what runs is waited for; what has not begun was never said to be done
    std::vector<std::string> lost;
    for (const auto& disk : disks_)
        if (!disk->keep()) lost.push_back(disk->name);
    return lost;
}

}  // namespace luban::mvm::program
