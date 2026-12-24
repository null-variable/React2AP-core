// The app that carries the AUv3 extension. It runs the plugin itself, with the files of the extension.
// Opening it once makes the system register the extension.
#import <Foundation/Foundation.h>

#include "apps/devhost/window.h"

int main() {
    std::filesystem::path resources;
    @autoreleasepool {
        NSURL* plugins = NSBundle.mainBundle.builtInPlugInsURL;
        NSURL* extension = [NSBundle URLsForResourcesWithExtension:@"appex" subdirectory:nil inBundleWithURL:plugins].firstObject;
        if (extension) resources = [NSBundle bundleWithURL:extension].resourceURL.fileSystemRepresentation;
    }
    return react2ap::runWindow({resources, true});
}
