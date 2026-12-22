// clap-wrapper includes a file of this name, which its build tool normally writes for one plugin.
// This one serves every plugin: it takes the only plugin of the CLAP entry, whatever its id. The class
// names can be the same in every plugin, because each extension runs in a process of its own.
#pragma once

#import "detail/auv3/auv3_audiounit.h"

// Called on the main thread after the plugin has changed its values itself, as when it loads a preset.
@interface ClapAUv3AudioUnit (ParameterValues)
- (void)_notifyParameterValuesChanged;
@end

// Keeps the state under the same key as the AUv2 plugin instead of the one that clap-wrapper uses.
@interface React2APAudioUnitV3 : ClapAUv3AudioUnit
@end

@implementation React2APAudioUnitV3
- (NSDictionary<NSString*, id>*)fullState {
    NSMutableDictionary* state = [[super fullState] mutableCopy];
    state[@"react2ap"] = state[@"clapState"];
    [state removeObjectForKey:@"clapState"];
    return state;
}

- (void)setFullState:(NSDictionary<NSString*, id>*)fullState {
    NSMutableDictionary* state = [fullState mutableCopy];
    const id bytes = state[@"react2ap"];
    state[@"clapState"] = [bytes isKindOfClass:NSData.class] ? bytes : nil;
    [state removeObjectForKey:@"react2ap"];
    [super setFullState:state];
    [self refreshParameters];
}

- (void)_notifyParameterValuesChanged {
    [self refreshParameters];
    [super _notifyParameterValuesChanged];
}

// clap-wrapper leaves the old values in the parameter objects, where hosts read them. The plugin has the
// new ones already, and must not get them back rounded to float.
- (void)refreshParameters {
    AUParameterTree* tree = self.parameterTree;
    const AUImplementorValueObserver observer = tree.implementorValueObserver;
    tree.implementorValueObserver = ^(AUParameter*, AUValue) {};
    for (AUParameter* parameter in tree.allParameters) parameter.value = tree.implementorValueProvider(parameter);
    tree.implementorValueObserver = observer;
}
@end

// Named in the Info.plist.
@interface React2APViewController : ClapAUv3ViewController
@end

@implementation React2APViewController
- (AUAudioUnit*)createAudioUnitWithComponentDescription:(AudioComponentDescription)description error:(NSError**)error {
    return [self createAudioUnitOnce:^ClapAUv3AudioUnit*(NSError** problem) {
        return [[React2APAudioUnitV3 alloc] initWithComponentDescription:description
                                                                 options:0
                                                                   error:problem
                                                                clapName:@""
                                                                  clapId:nil
                                                               clapIndex:0];
    } error:error];
}
@end
