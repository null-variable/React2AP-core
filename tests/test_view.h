// An NSView for tests that are not written in Objective-C++.
#pragma once

#include <cstddef>

namespace react2ap::test {

class TestView {
public:
    TestView();
    ~TestView();
    TestView(const TestView&) = delete;
    TestView& operator=(const TestView&) = delete;

    void* handle() const { return view; }
    size_t children() const;
    // Of the first child.
    double childWidth() const;
    double childHeight() const;

private:
    void* view;
};

}  // namespace react2ap::test
