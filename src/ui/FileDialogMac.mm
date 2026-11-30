#include "ui/FileDialog.h"

#import <Cocoa/Cocoa.h>

namespace mxr {

std::string pickFolder() {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        [panel setCanChooseFiles:NO];
        [panel setCanChooseDirectories:YES];
        [panel setAllowsMultipleSelection:NO];
        [panel setCanCreateDirectories:YES];
        [panel setPrompt:@"Choose"];

        if ([panel runModal] != NSModalResponseOK) return {};

        NSURL* url = [[panel URLs] firstObject];
        if (!url) return {};
        const char* path = [[url path] UTF8String];
        return path ? std::string(path) : std::string();
    }
}

} // namespace mxr
