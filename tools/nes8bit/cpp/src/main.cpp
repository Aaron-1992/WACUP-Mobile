#include "cli.hpp"

#include <string>

#ifdef _WIN32
int run_native_ui();
#endif

namespace {

bool wants_cli(int argc, char** argv) {
    if (argc <= 1) return false;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--cli" || argument == "--input" || argument == "-i" ||
            argument == "--output" || argument == "-o" || argument == "--groups" ||
            argument == "--midi-channels" || argument == "--rate" ||
            argument == "--list-channels" || argument == "--help" || argument == "-h") {
            return true;
        }
        if (!argument.empty() && argument[0] != '-') return true;
    }
    return false;
}

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    if (!wants_cli(argc, argv)) return run_native_ui();
#else
    (void)wants_cli;
#endif
    return chip8bit::run_cli(argc, argv);
}
