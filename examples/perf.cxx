/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <nodel/core.hxx>
#include <nodel/support/Stopwatch.hxx>


using namespace nodel;

int main(int argc, char** argv) {
    debug::Stopwatch sw;
    Object obj{Object::OMAP};
    auto n = 1e6;
    for (auto i=0; i<n; i++) {
        sw.start();
        obj.set(i, i);
        sw.stop();
    }
    sw.finish();
    return 0;
}
