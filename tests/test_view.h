// Helpers for tests of the plugin's window, also for those that are not written in Objective-C++.
#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>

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

// Gives the bundle a page that asks for a window of 800 x 500.
void writeResizingPage(const std::filesystem::path& bundle);

// Runs the main loop until `done`, for 30 seconds at most.
bool runUntil(const std::function<bool()>& done);

}  // namespace react2ap::test
