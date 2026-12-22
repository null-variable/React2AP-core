// The app that carries the AUv3 extension. Opening it once makes the system register the extension;
// it only shows which plugin that is and whether hosts can find it.
#import <AppKit/AppKit.h>
#import <AudioToolbox/AudioToolbox.h>

namespace {

OSType codeOf(NSDictionary* component, NSString* key) {
    NSString* text = component[key];
    return text.length == 4 ? UTGetOSTypeFromString((__bridge CFStringRef)text) : 0;
}

NSDictionary* componentInside(NSBundle* app) {
    for (NSURL* url in [NSBundle URLsForResourcesWithExtension:@"appex" subdirectory:nil inBundleWithURL:app.builtInPlugInsURL]) {
        NSDictionary* extension = [[NSBundle bundleWithURL:url] objectForInfoDictionaryKey:@"NSExtension"];
        NSArray* components = extension[@"NSExtensionAttributes"][@"AudioComponents"];
        if (components.count > 0) return components.firstObject;
    }
    return nil;
}

}  // namespace

@interface AppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation AppDelegate {
    NSWindow* _window;
    NSTextField* _status;
    NSDictionary* _component;
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
    NSBundle* app = NSBundle.mainBundle;
    _component = componentInside(app);

    NSTextField* name = [NSTextField labelWithString:_component[@"name"] ?: @"No plugin in this app"];
    name.font = [NSFont boldSystemFontOfSize:17];
    NSString* number = [app objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
    NSTextField* version = [NSTextField labelWithString:[NSString stringWithFormat:@"Version %@", number]];
    _status = [NSTextField labelWithString:@""];

    NSStackView* stack = [NSStackView stackViewWithViews:@[ name, version, _status ]];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.edgeInsets = NSEdgeInsetsMake(24, 32, 24, 32);
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 420, 140)
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.releasedWhenClosed = NO;
    _window.title = [app objectForInfoDictionaryKey:@"CFBundleName"];
    _window.contentView = stack;
    [_window center];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];

    // The system registers the extension some time after the app is opened.
    NSString* changed = (__bridge NSString*)kAudioComponentRegistrationsChangedNotification;
    [NSNotificationCenter.defaultCenter addObserverForName:changed
                                                    object:nil
                                                     queue:NSOperationQueue.mainQueue
                                                usingBlock:^(NSNotification*) { [self showStatus]; }];
    [self showStatus];
}

- (void)showStatus {
    const AudioComponentDescription wanted{codeOf(_component, @"type"), codeOf(_component, @"subtype"),
                                           codeOf(_component, @"manufacturer"), 0, 0};
    const bool isInstalled = _component && AudioComponentFindNext(nullptr, &wanted);
    _status.stringValue = isInstalled ? @"Installed. Hosts can find this Audio Unit." : @"Not installed yet.";
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)application {
    return YES;
}
@end

int main() {
    @autoreleasepool {
        NSApplication* application = NSApplication.sharedApplication;
        AppDelegate* delegate = [AppDelegate new];
        application.delegate = delegate;
        NSMenu* bar = [NSMenu new];
        NSMenuItem* item = [bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
        item.submenu = [NSMenu new];
        [item.submenu addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
        application.mainMenu = bar;
        [application run];
    }
}
