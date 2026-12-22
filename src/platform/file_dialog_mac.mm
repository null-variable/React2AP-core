// Built without ARC.
#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <utility>

#include "platform/file_dialog.h"

namespace react2ap {
namespace {

class MacFileDialog final : public FileDialog {
public:
    MacFileDialog(const std::vector<std::string>& extensions, Done newDone)
        : done(std::make_shared<Done>(std::move(newDone))), panel([[NSOpenPanel openPanel] retain]) {
        NSMutableArray<UTType*>* types = [NSMutableArray array];
        for (const auto& extension : extensions)
            if (UTType* type = [UTType typeWithFilenameExtension:@(extension.c_str())]) [types addObject:type];
        panel.allowedContentTypes = types;
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        // Some hosts keep plugin windows above normal ones.
        panel.level = NSModalPanelWindowLevel;
        // The panel may outlive this object, so the block has only its own copies.
        const auto call = done;
        NSOpenPanel* const shown = panel;
        [panel beginWithCompletionHandler:^(NSModalResponse response) {
            const auto finished = std::exchange(*call, {});
            if (!finished) return;
            NSURL* url = response == NSModalResponseOK ? shown.URL : nil;
            finished(url ? std::optional<std::filesystem::path>(url.fileSystemRepresentation) : std::nullopt);
        }];
    }

    ~MacFileDialog() override {
        if (std::exchange(*done, {})) [panel cancel:nil];
        [panel release];
    }

private:
    const std::shared_ptr<Done> done;  // Empty after the call.
    NSOpenPanel* const panel;
};

}  // namespace

std::unique_ptr<FileDialog> openFileDialog(const std::vector<std::string>& extensions, FileDialog::Done done) {
    return std::make_unique<MacFileDialog>(extensions, std::move(done));
}

}  // namespace react2ap
