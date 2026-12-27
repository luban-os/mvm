// mvm: the command line.
import std;
import luban.mvm.program.net;
import luban.mvm.program.options;
import mcpplibs.mtest;

using namespace mcpplibs::mtest;
using namespace luban::mvm::program;

namespace {

std::expected<Command, std::string> said(std::initializer_list<std::string> arguments) {
    return parse(std::vector<std::string>(arguments));
}
std::string why(std::initializer_list<std::string> arguments) {
    const auto command = said(arguments);
    return command ? std::string("understood") : command.error();
}

}  // namespace

UTest Options__AMachineIsAskedForByHand{"Options.AMachineIsAskedForByHand", tag{"program"}, clause{"MVM-PROGRAM-RUN"}, [] {
    const auto command = said({"run", "--kernel", "vmlinuz", "--initrd", "init.cpio", "--append", "quiet", "--processors", "4",
                               "--memory", "2G", "--share", "app=/srv/app", "--share", "tools=C:\\tools:ro", "--share", "root=/:steady",
                               "--owner", "1000:100", "--provider", "kvm", "--card", "here", "--display", "/bin/shows",
                               "--sound", "here", "--microphone", "--disk", "a.img", "--disk", "b.qcow2:qcow2:ro", "--disk", "c:qcow2:keep=d",
                               "--clock", "+40d"});
    expect(fatal(command.has_value())) << command.error_or("");
    const auto& run = std::get<Run>(*command);
    expect(eq(run.kernel, std::string("vmlinuz")));
    expect(eq(run.initial_files, std::string("init.cpio")));
    expect(run.command_line == std::optional<std::string>("quiet"));
    expect(eq(run.processors, 4u));
    expect(eq(run.memory_bytes, 2ull << 30));
    expect(eq(run.provider, std::string("kvm")));
    expect(run.card == "") << "one is asked for, whichever is found";
    expect(run.display == "/bin/shows" && run.sound == "" && run.microphone);
    expect(fatal(run.disks.size() == 3u));
    expect(run.disks[0].path == "a.img" && run.disks[0].format == "raw" && run.disks[0].write && run.disks[0].changes.empty());
    expect(run.disks[1].path == "b.qcow2" && run.disks[1].format == "qcow2" && !run.disks[1].write);
    expect(run.disks[2].path == "c" && run.disks[2].format == "qcow2" && run.disks[2].changes == "d");
    expect(run.owner.user == 1000u && run.owner.group == 100u);
    expect(run.ahead == std::chrono::days{40});
    expect(fatal(run.shares.size() == 3u));
    expect(run.shares[0].path == "/srv/app" && run.shares[0].tag == "app" && run.shares[0].write);
    expect(run.shares[1].path == "C:\\tools" && run.shares[1].tag == "tools" && !run.shares[1].write && !run.shares[1].steady);
    expect(run.shares[2].path == "/" && run.shares[2].tag == "root" && !run.shares[2].write && run.shares[2].steady);
    const auto bare = said({"run", "--kernel", "k"});
    expect(fatal(bare.has_value()));
    expect(eq(std::get<Run>(*bare).memory_bytes, 512ull << 20));
    expect(eq(std::get<Run>(*bare).processors, 1u));
    expect(std::get<Run>(*bare).owner.user == 0u && std::get<Run>(*bare).owner.group == 0u);
    expect(!std::get<Run>(*bare).command_line && !std::get<Run>(*bare).display && !std::get<Run>(*bare).sound && !std::get<Run>(*bare).microphone);
    expect(std::holds_alternative<Serve>(*said({"serve"})));
    expect(std::holds_alternative<Help>(*said({})));
}};

UTest Options__WhatIsNotUnderstoodIsSaid{"Options.WhatIsNotUnderstoodIsSaid", tag{"program"}, clause{"MVM-PROGRAM-RUN"}, [] {
    expect(eq(why({"start"}), std::string("`start` is not something mvm does")));
    expect(eq(why({"run"}), std::string("`mvm run` needs `--kernel`")));
    expect(eq(why({"run", "--kernel"}), std::string("`--kernel` needs a value")));
    expect(eq(why({"run", "--drive", "x"}), std::string("`mvm run` has no `--drive`")));
    for (const std::string_view owner : {"1000", ":0", "1:", "a:b", "1:2:3"})
        expect(eq(why({"run", "--kernel", "k", "--owner", std::string(owner)}), std::format("`{}` is not <uid>:<gid>", owner)));
    expect(eq(why({"serve", "--kernel", "x"}), std::string("`mvm serve` has no `--kernel`")));
    expect(eq(why({"run", "--kernel", "k", "--memory", "lots"}), std::string("`lots` is not a size")));
    expect(eq(why({"run", "--kernel", "k", "--processors", "two"}), std::string("`two` is not a number of processors")));
    expect(eq(why({"run", "--kernel", "k", "--share", "nowhere"}), std::string("`nowhere` is not <name>=<directory>[:ro|:steady]")));
    expect(eq(why({"run", "--kernel", "k", "--share", "a=/b:several"}), std::string("`a=/b:several` is not <name>=<directory>[:ro|:steady]"))) << "nobody gives it one by hand";
    expect(eq(why({"run", "--kernel", "k", "--microphone"}), std::string("`--microphone` is of a machine's sound card: `--sound` gives it one")));
    expect(eq(why({"run", "--kernel", "k", "--disk", ":qcow2"}), std::string("`:qcow2` is not <file>[:qcow2][:ro|:keep=<file>]")));
    expect(eq(why({"run", "--kernel", "k", "--clock", "tomorrow"}), std::string("`tomorrow` is not how far a clock is apart: +40d, -90m")));
    using namespace std::chrono_literals;
    expect(apart_of("-90m") == -90min && apart_of("+7s") == 7s && apart_of("+14600d") == kFarthest);
    for (const std::string_view none : {"", "+", "+d", "40d", "+40", "+4.5h", "+-3h", "+14601d", "+99999999999d"}) expect(!apart_of(none)) << none;
    expect(size_of("64K") == std::optional<std::uint64_t>(65536));
    expect(!size_of("") && !size_of("M") && !size_of("1.5G") && !size_of("99999999999999999999G"));
}};

UTest Options__WhereAMachineMayConnectIsSaid{"Options.WhereAMachineMayConnectIsSaid", tag{"program"}, clause{"MVM-PROGRAM-NET"}, [] {
    const auto command = said({"run", "--kernel", "k", "--net", "Example.COM", "--net", "files.test:8080", "--net", "loopback:5000",
                               "--net", "any"});
    expect(fatal(command.has_value())) << command.error_or("");
    const auto& net = std::get<Run>(*command).net;
    expect(net.any && net.network());
    expect(fatal(net.hosts.size() == 2u));
    expect(net.hosts[0].name == "example.com" && net.hosts[0].port == 0);
    expect(net.hosts[1].name == "files.test" && net.hosts[1].port == 8080);
    expect(net.loopback == std::vector<std::uint16_t>{5000});
    expect(!std::get<Run>(*said({"run", "--kernel", "k"})).net.network());
    for (const std::string_view wrong : {"", "loopback", "loopback:0", "host:", "host:0", "host:70000", "host:x", "a b", "any:80", "::1"})
        expect(eq(why({"run", "--kernel", "k", "--net", std::string(wrong)}),
                  std::format("`{}` is not `any`, `loopback:<port>` or <host>[:<port>]", wrong)));
    expect(eq(why({"serve", "--net", "any"}), std::string("`mvm serve` has no `--net`")));
}};

UTest Options__ALinuxIsGivenItsAddressUnlessTheCallerDid{"Options.ALinuxIsGivenItsAddressUnlessTheCallerDid", tag{"program"},
                                                          clause{"MVM-PROGRAM-NET"}, [] {
    const std::string words = "ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off:10.0.2.3";
    expect(eq(with_address("console=hvc0 quiet"), "console=hvc0 quiet " + words));
    expect(eq(with_address(""), words));
    expect(eq(with_address("quiet ip=dhcp"), std::string("quiet ip=dhcp")));
    expect(eq(with_address("skip=1"), "skip=1 " + words));    // a word that only ends so is another
    // What follows `--` is the first program's, not the kernel's.
    expect(eq(with_address("quiet -- ip=dhcp"), "quiet " + words + " -- ip=dhcp"));
    expect(eq(with_address("-- run"), words + " -- run"));
}};

UTest Options__WhatByHandMayReachIsDecidedByWhatWasSaid{"Options.WhatByHandMayReachIsDecidedByWhatWasSaid", tag{"program"},
                                                         clause{"MVM-PROGRAM-NET"}, [] {
    Reach reach;
    for (const std::string_view rule : {"files.test:80", "open.test", "loopback:5000", "198.51.100.7:443"}) expect(take_net(rule, reach));
    std::vector<std::string> told;
    const auto own = [](std::string_view address) { return address == "192.0.2.1"; };
    const auto say = [&](const std::string& why) { told.push_back(why); };
    const auto may = may_of(reach, own, say);
    // A name is looked up where a rule names it, and reached by the port of the rule.
    expect(may("files.test", "", 0) && may("open.test", "", 0) && !may("other.test", "", 0));
    expect(may("files.test", "198.51.100.1", 80) && !may("files.test", "198.51.100.1", 81));
    expect(may("open.test", "198.51.100.2", 1) && may("198.51.100.7", "198.51.100.7", 443));
    expect(!may("other.test", "198.51.100.1", 80) && !may("198.51.100.8", "198.51.100.8", 443));
    expect(told.empty()) << told.size();
    // This computer: its loopback by the ports said for it, whatever the guest called it; its own addresses never.
    expect(may("127.0.0.1", "127.0.0.1", 5000) && may("open.test", "127.0.0.1", 5000));
    expect(!may("127.0.0.1", "127.0.0.1", 80));
    expect(told.empty()) << "what was not named is refused without a word";
    expect(!may("files.test", "127.0.0.1", 80) && !may("files.test", "127.0.0.1", 80));
    expect(!may("open.test", "192.0.2.1", 80));
    expect(fatal(told.size() == 2u)) << "each reason once";
    expect(told[0].contains("`files.test` is this computer (127.0.0.1)") && told[0].contains("`--net loopback:80`")) << told[0];
    expect(told[1].contains("this computer's own address 192.0.2.1")) << told[1];
    Reach everywhere;
    expect(take_net("any", everywhere));
    const auto any = may_of(everywhere, own, say);
    expect(any("anything.test", "", 0) && any("anything.test", "198.51.100.9", 25));
    expect(!any("127.0.0.1", "127.0.0.1", 80) && !any("anything.test", "192.0.2.1", 80)) << "`any` is never this computer";
}};

UTest Options__ThisComputersAddressesAreTold{"Options.ThisComputersAddressesAreTold", tag{"program"}, clause{"MVM-PROGRAM-NET"}, [] {
    expect(address_is_own("127.0.0.1"));
    expect(!address_is_own("192.0.2.1"));    // of a block kept for documents
    expect(!address_is_own("not an address"));
}};

UTest Options__DisksAreSaidInTheirOrder{"Options.DisksAreSaidInTheirOrder", tag{"program"}, clause{"MVM-PROGRAM-RUN"}, [] {
    const auto command = said({"run", "--kernel", "k", "--disk", "system.img", "--disk", "C:\\data.img:ro", "--disk",
                               "/srv/base.img:keep=/tmp/mine", "--disk", "changes.qcow2:qcow2:ro"});
    expect(fatal(command.has_value())) << command.error_or("");
    const auto& disks = std::get<Run>(*command).disks;
    expect(fatal(disks.size() == 4u));
    expect(disks[0].path == "system.img" && disks[0].write && disks[0].changes.empty());
    expect(disks[1].path == "C:\\data.img" && !disks[1].write && disks[1].changes.empty());
    expect(disks[2].path == "/srv/base.img" && disks[2].write && disks[2].changes == "/tmp/mine" && disks[2].format == "raw");
    expect(disks[3].path == "changes.qcow2" && !disks[3].write && disks[3].format == "qcow2");
    for (const std::string_view wrong : {"", ":ro", "x:keep=", ":keep=y"})
        expect(eq(why({"run", "--kernel", "k", "--disk", std::string(wrong)}), std::format("`{}` is not <file>[:qcow2][:ro|:keep=<file>]", wrong)));
}};
