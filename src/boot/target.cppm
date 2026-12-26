// luban.mvm.boot.target: the memory a kernel and what it is told are written into, for luban.mvm.boot.
export module luban.mvm.boot.target;

import std;
import openhal.machine;

export namespace luban::mvm::boot {

// A little-endian number in an image; 0 when the image ends before it.
constexpr std::uint64_t field(std::span<const std::byte> image, std::size_t at, std::size_t size) {
    if (at > image.size() || image.size() - at < size) return 0;
    std::uint64_t value = 0;
    for (std::size_t i = size; i > 0; --i) value = value << 8 | std::to_integer<std::uint64_t>(image[at + i - 1]);
    return value;
}

// Every place is looked up in the memory first: once something did not lie in it, the target is not `good`.
struct Target {
    const openhal::machine::Memory& memory;
    bool                           good { true };

    std::span<std::byte> room(std::uint64_t at, std::uint64_t length) {
        if (const auto there = memory.at(at, length)) return *there;
        good = false;
        return {};
    }
    void put(std::uint64_t at, std::uint64_t value, std::size_t size) {
        auto there = room(at, size);
        for (std::size_t i = 0; i < there.size(); ++i) there[i] = static_cast<std::byte>(value >> (8 * i));
    }
    void copy(std::uint64_t at, std::span<const std::byte> bytes) {
        auto there = room(at, bytes.size());
        if (!there.empty()) std::ranges::copy(bytes, there.begin());
    }
    // Puts `bytes` as far up as they go below `top`, from a page's start and not under `from`; where. None are at 0.
    std::expected<std::uint64_t, std::string> below(std::uint64_t top, std::uint64_t from, std::span<const std::byte> bytes) {
        if (bytes.empty()) return 0;
        const std::uint64_t at = bytes.size() > top ? 0 : (top - bytes.size()) & ~0xfffull;
        if (at < from) return std::unexpected("the kernel and its initial files do not fit in the memory");
        copy(at, bytes);
        return at;
    }
};

// Why a kernel that takes `room` bytes from `at` does not lie in the `low` bytes of memory at 0.
inline std::expected<void, std::string> fits(std::uint64_t at, std::uint64_t room, std::uint64_t low) {
    if (at < low && room <= low - at) return {};
    const std::uint64_t end = at + room;
    return std::unexpected(end < at ? "the kernel's image asks for more memory than there can be"
                                    : std::format("the kernel needs memory to {} bytes, and this machine has {}", end, low));
}

}  // namespace luban::mvm::boot
