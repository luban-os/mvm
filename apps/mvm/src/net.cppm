// luban.mvm.program.net: the guest's network card, openhal.virtio.net over openhal.net.user, and who decides what
// leaves by it: `mvm` itself by what `--net` said, or whoever started it, who then opens every connection, and brings
// the guest those that others open to it.
export module luban.mvm.program.net;

import std;
import luban.mvm;
import luban.mvm.program.options;
import openhal.machine;
import openhal.net.user;
import openhal.virtio.net;

export namespace luban::mvm::program {

// The network the guest sees is openhal.net.user's: itself at 10.0.2.15, the gateway at 10.0.2.2, names at
// 10.0.2.3. A Linux takes these from its command line where it has CONFIG_IP_PNP; the caller's own `ip=` wins.
std::string with_address(std::string command_line);

// The card and the network behind it. It goes after the machine that has its device.
class NetworkCard {
public:
    explicit NetworkCard(openhal::net::user::Options options);

    openhal::machine::Device& device() { return card_; }
    // Whoever its owner brings to the guest.
    openhal::net::user::Network& network() { return network_; }

private:
    openhal::virtio::Net        card_;
    openhal::net::user::Network network_;    // after the card: its thread, which gives it frames, ends first
};

// Whether a datagram can be received at `address` here: the address is this computer's own.
bool address_is_own(std::string_view address);

// What `mvm run` lets out. A connection is allowed where `--net` named what the guest went by, or said `any`;
// never to this computer itself, but to its loopback by the ports said for it. `say` is told why something
// that was named is not reached, once for each reason.
openhal::net::user::May may_of(Reach reach, std::function<bool(std::string_view)> own, std::function<void(const std::string&)> say);

}  // namespace luban::mvm::program

module :private;

import openkal.datagram;
import openkal.types;

namespace luban::mvm::program {

namespace {

constexpr openhal::virtio::Net::Address kCard{0x52, 0x54, 0x00, 0x12, 0x34, 0x56};

}  // namespace

std::string with_address(std::string command_line) {
    return unless_said(std::move(command_line), "ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off:10.0.2.3");
}

NetworkCard::NetworkCard(openhal::net::user::Options options)
    : card_(kCard, [this](std::span<const std::byte> frame) { network_.from_guest(frame); }, [this] { network_.room(); }),
      network_(std::move(options), [this](std::span<const std::byte> frame) { return card_.receive(frame); }) {}

bool address_is_own(std::string_view address) {
    kal_endpoint e{};
    e.addr_len = 4;
    const char* at = address.data();
    const char* const end = at + address.size();
    for (int i = 0; i < 4; ++i) {
        const auto [next, error] = std::from_chars(at, end, e.addr[i]);
        if (error != std::errc{}) return false;
        at = next == end ? end : next + 1;
    }
    const auto opened = kal::datagram::open(e);
    if (opened.e != kal_ok) return false;
    kal::datagram::close(opened.d);
    return true;
}

openhal::net::user::May may_of(Reach reach, std::function<bool(std::string_view)> own, std::function<void(const std::string&)> say) {
    return [reach = std::move(reach), own = std::move(own), say = std::move(say), said = std::make_shared<std::set<std::string>>()](
               std::string_view host, std::string_view address, std::uint16_t port) {
        const auto once = [&](std::string why) {
            if (said->insert(why).second) say(why);
            return false;
        };
        const bool look_up = address.empty();
        const bool named = std::ranges::any_of(reach.hosts, [&](const Reach::Host& h) {
            return h.name == host && (look_up || !h.port || h.port == port);
        });
        if (look_up) return reach.any || named;
        if (address.starts_with("127.")) {
            if (std::ranges::contains(reach.loopback, port)) return true;
            if (named) return once(std::format("`{}` is this computer ({}): it is reached only as `--net loopback:{}`", host, address, port));
            return false;
        }
        if (!reach.any && !named) return false;
        if (own(address))
            return once(std::format("`{}` is this computer's own address {}, which is not reached; what listens on its loopback is "
                                    "reached as `--net loopback:<port>`", host, address));
        return true;
    };
}

}  // namespace luban::mvm::program
