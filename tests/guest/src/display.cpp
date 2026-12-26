// openhal-display of a machine: see mcpp.toml.
import std;
import openhal.display.system;

int main(int count, char** words) {
    const std::vector<std::string_view> given(words + 1, words + count);
    return openhal::display::program(given);
}
