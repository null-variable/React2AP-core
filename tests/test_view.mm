// Built without ARC.
#include "test_view.h"

#import <AppKit/AppKit.h>

namespace react2ap::test {

TestView::TestView() {
    [NSApplication sharedApplication];
    view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 640, 400)];
}

TestView::~TestView() { [static_cast<NSView*>(view) release]; }

size_t TestView::children() const { return static_cast<NSView*>(view).subviews.count; }
double TestView::childWidth() const { return static_cast<NSView*>(view).subviews.firstObject.frame.size.width; }
double TestView::childHeight() const { return static_cast<NSView*>(view).subviews.firstObject.frame.size.height; }

}  // namespace react2ap::test
