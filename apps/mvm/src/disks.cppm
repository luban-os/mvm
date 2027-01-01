// luban.mvm.program.disks: a machine's disks -- a file as it is, a disk that takes the room of what was written, or one that is
// only read under another that keeps what is written (openhal.disk) -- behind virtio-blk, moved on contexts of their own.
export module luban.mvm.program.disks;

import std;
import luban.mvm;
import luban.mvm.program.options;
import openhal.disk.formats;
import openhal.machine;
import openhal.virtio.block;

export namespace luban::mvm::program {

class Disks {
public:
    using File = std::shared_ptr<openhal::disk::Place>;
    // The next disk, in the guest's order: `file` is the disk, and `changes` the file that keeps what is written where `asked`
    // names one; an empty one is made such a disk. The machine finds it by its identity, `disk<n>` from 0. The error says why it
    // cannot be a disk.
    std::expected<void, std::string> add(const DiskAsked& asked, File file, File changes);
    void put(std::vector<openhal::machine::Device*>& devices) const;    // in their order
    std::size_t size() const { return disks_.size(); }
    // Waits for what is being moved and keeps what was written: which disks could not, by their files.
    std::vector<std::string> close();

private:
    struct Disk {
        std::string                             name;
        bool                                    writes;
        std::shared_ptr<openhal::disk::Open>    disk;
        std::unique_ptr<openhal::virtio::Block> device;
    };

    std::vector<Disk>       disks_;
    std::optional<Contexts> contexts_;    // after the disks they move: it goes before them
};

}  // namespace luban::mvm::program

module :private;

namespace luban::mvm::program {

std::expected<void, std::string> Disks::add(const DiskAsked& asked, File file, File changes) {
    if (!contexts_) {
        auto started = Contexts::start();
        if (!started) return std::unexpected(started.error());
        contexts_.emplace(std::move(*started));
    }
    const auto* const format = openhal::disk::format_named(asked.format);
    if (!format) return std::unexpected(std::format("a disk is not kept the way of `{}`", asked.format));
    const bool apart = changes != nullptr, writes = asked.write || apart;
    auto disk = format->open(std::move(file), asked.write && !apart, nullptr);
    if (!disk) return std::unexpected(std::format("`{}`: {}", asked.path, disk.error()));
    if (apart) {
        const auto& keeps = openhal::disk::qcow2();
        disk = changes->size() == 0 ? keeps.derive(*std::move(disk), changes) : keeps.open(changes, true, *std::move(disk));
        if (!disk) return std::unexpected(std::format("`{}`: {}", asked.changes, disk.error()));
    }
    // Every transfer goes to a context: a slow disk holds nothing else back.
    const std::uint64_t size = (*disk)->size();
    auto device = std::make_unique<openhal::virtio::Block>(
        size, !writes, [disk = *disk, move = openhal::virtio::Block::asking(**disk), run = contexts_->runner()](const openhal::machine::Transfer& t, openhal::machine::Moved moved) {
            run([disk, move, t, moved = std::move(moved)] { move(t, moved); });
        },
        std::format("disk{}", disks_.size()), (*disk)->traits().apart);
    disks_.push_back({asked.path, writes, *std::move(disk), std::move(device)});
    return {};
}

void Disks::put(std::vector<openhal::machine::Device*>& devices) const {
    for (const auto& disk : disks_) devices.push_back(disk.device.get());
}

std::vector<std::string> Disks::close() {
    contexts_.reset();    // what runs is waited for; what has not begun was never said to be done
    std::vector<std::string> lost;
    for (const auto& disk : disks_)
        if (disk.writes && !disk.disk->flush()) lost.push_back(disk.name);
    return lost;
}

}  // namespace luban::mvm::program
