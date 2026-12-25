#include <pi/coding-agent/session.hpp>
#include <iostream>

int main(int argc, char** argv) {
    using namespace pi::coding_agent;
    if (argc != 3) return 2;
    try {
        const std::string mode = argv[1];
#ifdef PICPP_SCAN
        if (mode == "scan") {
            const auto result = scanSessionFile(argv[2], [](const SessionEntry&) {});
            std::cout << result.entryCount << '\n';
            return result.skippedLines.empty() ? 0 : 1;
        }
#endif
        auto store = SessionStore::open(argv[2], ".");
        if (mode == "append") store.appendMessage(pi::ai::UserMessage{"continue", 42});
        else if (mode != "open") return 2;
        std::cout << store.document().entries.size() << '\n';
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
