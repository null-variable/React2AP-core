// Built without ARC.
#include "test_view.h"

#import <AppKit/AppKit.h>

#include <fstream>

namespace react2ap::test {

TestView::TestView() {
    [NSApplication sharedApplication];
    view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 640, 400)];
}

TestView::~TestView() { [static_cast<NSView*>(view) release]; }

size_t TestView::children() const { return static_cast<NSView*>(view).subviews.count; }
double TestView::childWidth() const { return static_cast<NSView*>(view).subviews.firstObject.frame.size.width; }
double TestView::childHeight() const { return static_cast<NSView*>(view).subviews.firstObject.frame.size.height; }

void writeCallingPage(const std::filesystem::path& bundle, const std::string& method, const std::string& args) {
    const auto ui = bundle / "Contents" / "Resources" / "ui";
    std::filesystem::create_directories(ui);
    std::ofstream(ui / "index.html", std::ios::binary) << R"html(<!doctype html><script>
const say = message => window.__react2ap.send(JSON.stringify({ v: 1, ...message }));
let asked = false;
window.__react2ap.receive = text => {
  if (asked || JSON.parse(text).t !== 'hello') return;
  asked = true;
  say({ t: 'call', req: 1, method: ')html" << method << R"html(', args: )html" << args << R"html( });
};
say({ t: 'ready', protocol: '1.0', sdk: '1.0.0' });
</script>)html";
}

void writeResizingPage(const std::filesystem::path& bundle) {
    writeCallingPage(bundle, "ui.resize", R"({"width":800,"height":500})");
}

bool runUntil(const std::function<bool()>& done) {
    for (int i = 0; i < 3000 && !done(); ++i) {
        @autoreleasepool {
            [NSRunLoop.mainRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
        }
    }
    return done();
}

}  // namespace react2ap::test
