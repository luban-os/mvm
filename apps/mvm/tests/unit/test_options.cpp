// mvm: the command line.
import std;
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
                               "--memory", "2G", "--share", "/srv/app:app", "--share", "C:\\tools:tools:ro", "--provider", "kvm"});
    expect(fatal(command.has_value())) << command.error_or("");
    const auto& run = std::get<Run>(*command);
    expect(eq(run.kernel, std::string("vmlinuz")));
    expect(eq(run.initial_files, std::string("init.cpio")));
    expect(run.command_line == std::optional<std::string>("quiet"));
    expect(eq(run.processors, 4u));
    expect(eq(run.memory_bytes, 2ull << 30));
    expect(eq(run.provider, std::string("kvm")));
    expect(fatal(run.shares.size() == 2u));
    expect(run.shares[0].path == "/srv/app" && run.shares[0].tag == "app" && run.shares[0].write);
    expect(run.shares[1].path == "C:\\tools" && run.shares[1].tag == "tools" && !run.shares[1].write);
    const auto bare = said({"run", "--kernel", "k"});
    expect(fatal(bare.has_value()));
    expect(eq(std::get<Run>(*bare).memory_bytes, 512ull << 20));
    expect(eq(std::get<Run>(*bare).processors, 1u));
    expect(!std::get<Run>(*bare).command_line);
    expect(std::holds_alternative<Serve>(*said({"serve"})));
    expect(std::holds_alternative<Help>(*said({})));
}};

UTest Options__WhatIsNotUnderstoodIsSaid{"Options.WhatIsNotUnderstoodIsSaid", tag{"program"}, clause{"MVM-PROGRAM-RUN"}, [] {
    expect(eq(why({"start"}), std::string("`start` is not something mvm does")));
    expect(eq(why({"run"}), std::string("`mvm run` needs `--kernel`")));
    expect(eq(why({"run", "--kernel"}), std::string("`--kernel` needs a value")));
    expect(eq(why({"run", "--disk", "x"}), std::string("`mvm run` has no `--disk`")));
    expect(eq(why({"serve", "--kernel", "x"}), std::string("`mvm serve` has no `--kernel`")));
    expect(eq(why({"run", "--kernel", "k", "--memory", "lots"}), std::string("`lots` is not a size")));
    expect(eq(why({"run", "--kernel", "k", "--processors", "two"}), std::string("`two` is not a number of processors")));
    expect(eq(why({"run", "--kernel", "k", "--share", "nowhere"}), std::string("`nowhere` is not <directory>:<tag>[:ro]")));
    expect(size_of("64K") == std::optional<std::uint64_t>(65536));
    expect(!size_of("") && !size_of("M") && !size_of("1.5G") && !size_of("99999999999999999999G"));
}};
