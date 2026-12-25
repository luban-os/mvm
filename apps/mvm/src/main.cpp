// mvm: one machine in one process (README.md).
import std;
import mcpplibs.os.env;
import luban.mvm.program.control;
import luban.mvm.program.options;
import luban.mvm.program.run;

int main() {
    using namespace luban::mvm::program;
    auto arguments = mcpplibs::os::env::arguments();
    if (!arguments.empty()) arguments.erase(arguments.begin());
    const auto command = parse(arguments);
    if (!command) {
        std::println(std::cerr, "mvm: {}\n{}", command.error(), kUsage);
        return 2;
    }
    if (const auto* asked = std::get_if<Run>(&*command)) return run(*asked);
    if (const auto* asked = std::get_if<Serve>(&*command)) return serve(*asked);
    std::print("{}", kUsage);
    return 0;
}
