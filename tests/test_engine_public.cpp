#include "thunder/engine.hpp"

#include <cassert>
#include <stdexcept>

int main() {
    thunder::Engine engine;
    bool threw = false;
    try {
        (void)engine.state();
    } catch (const std::logic_error&) {
        threw = true;
    }
    assert(threw);

    thunder::EngineConfig config;
    config.threadPoolSize = 1;
    engine.initialize(config);
    assert(engine.state() == thunder::EngineState::Ready);
    unsigned char pixels[] = {42};
    const auto image = engine.importImage(pixels, 1, 1, 0);
    const auto view = engine.pixels(image);
    assert(view.data == pixels && view.rows == 1 && view.cols == 1);
    engine.shutdown();
}