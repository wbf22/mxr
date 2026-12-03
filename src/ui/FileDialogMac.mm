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

std::string pickSaveFile(const std::string& default_path) {
    @autoreleasepool {
        NSSavePanel* panel = [NSSavePanel savePanel];
        [panel setCanCreateDirectories:YES];
        [panel setPrompt:@"Export"];
        if (!default_path.empty()) {
            const std::string full = default_path;
            const std::size_t slash = full.find_last_of('/');
            if (slash != std::string::npos) {
                [panel setDirectoryURL:[NSURL fileURLWithPath:
                                                   [NSString stringWithUTF8String:
                                                                 full.substr(0, slash).c_str()]]];
                [panel setNameFieldStringValue:
                          [NSString stringWithUTF8String:full.substr(slash + 1).c_str()]];
            } else {
                [panel setNameFieldStringValue:
                          [NSString stringWithUTF8String:full.c_str()]];
            }
        }

        if ([panel runModal] != NSModalResponseOK) return {};

        NSURL* url = [panel URL];
        if (!url) return {};
        const char* path = [[url path] UTF8String];
        return path ? std::string(path) : std::string();
    }
}

} // namespace mxr
