#include "plugins/vst3/Vst3Editor.h"

#import <Cocoa/Cocoa.h>

#include <utility>

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

namespace st = Steinberg;
namespace vst = Steinberg::Vst;

namespace mxr {
class Vst3Editor;
}

// Delegate that forwards window resizes to the C++ editor.
@interface MxrEditorWindowDelegate : NSObject <NSWindowDelegate> {
  @public
    mxr::Vst3Editor* owner;
}
@end

namespace mxr {

class Vst3Editor : public st::IPlugFrame {
public:
    explicit Vst3Editor(st::IPtr<vst::IEditController> controller)
        : controller_(std::move(controller)) {}
    ~Vst3Editor();

    bool show();
    void hide();
    void constrainSize(st::ViewRect* rect);
    void onWindowResized(int width, int height);

    // IPlugFrame
    st::tresult PLUGIN_API resizeView(st::IPlugView* view, st::ViewRect* newSize) override;

    // FUnknown (host-owned: release() never deletes)
    st::tresult PLUGIN_API queryInterface(const st::TUID _iid, void** obj) override;
    st::uint32 PLUGIN_API addRef() override { return 1000; }
    st::uint32 PLUGIN_API release() override { return 1000; }

private:
    st::IPtr<vst::IEditController> controller_;
    st::IPtr<st::IPlugView> view_;
    NSWindow* window_ = nil;
    MxrEditorWindowDelegate* delegate_ = nil;
    bool resizing_ = false;
};

Vst3Editor::~Vst3Editor() {
    if (view_) {
        view_->setFrame(nullptr);
        view_->removed();
        view_ = nullptr;
    }
    if (window_) {
        [window_ setDelegate:nil];
        [window_ close];
        [window_ release];
        window_ = nil;
    }
    if (delegate_) {
        [delegate_ release];
        delegate_ = nil;
    }
}

bool Vst3Editor::show() {
    if (window_) {
        [window_ makeKeyAndOrderFront:nil];
        return true;
    }
    if (!controller_) return false;

    st::IPlugView* raw = controller_->createView(vst::ViewType::kEditor);
    if (!raw) return false;
    view_ = st::owned(raw);

    if (view_->isPlatformTypeSupported(st::kPlatformTypeNSView) != st::kResultTrue) {
        view_ = nullptr;
        return false;
    }

    st::ViewRect rect{};
    if (view_->getSize(&rect) != st::kResultTrue) {
        view_ = nullptr;
        return false;
    }

    NSUInteger style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                       NSWindowStyleMaskMiniaturizable;
    if (view_->canResize() == st::kResultTrue) style |= NSWindowStyleMaskResizable;

    window_ = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, rect.getWidth(), rect.getHeight())
                                          styleMask:style
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    if (!window_) {
        view_ = nullptr;
        return false;
    }
    [window_ setReleasedWhenClosed:NO];
    [window_ setTitle:@"mxr"];

    delegate_ = [[MxrEditorWindowDelegate alloc] init];
    delegate_->owner = this;
    [window_ setDelegate:delegate_];

    view_->setFrame(this);
    if (view_->attached((void*)[window_ contentView], st::kPlatformTypeNSView) !=
        st::kResultTrue) {
        [window_ setDelegate:nil];
        [window_ release];
        window_ = nil;
        [delegate_ release];
        delegate_ = nil;
        view_ = nullptr;
        return false;
    }

    [window_ center];
    [window_ makeKeyAndOrderFront:nil];
    return true;
}

void Vst3Editor::hide() {
    if (window_) [window_ orderOut:nil];
}

void Vst3Editor::constrainSize(st::ViewRect* rect) {
    if (view_) view_->checkSizeConstraint(rect);
}

void Vst3Editor::onWindowResized(int width, int height) {
    if (resizing_ || !view_) return;
    st::ViewRect rect{};
    rect.right = width;
    rect.bottom = height;
    view_->onSize(&rect);
}

st::tresult PLUGIN_API Vst3Editor::resizeView(st::IPlugView* view, st::ViewRect* newSize) {
    if (!newSize || view != view_.get() || !window_) return st::kInvalidArgument;
    if (resizing_) return st::kResultFalse;

    st::ViewRect current{};
    if (view_->getSize(&current) != st::kResultTrue) return st::kInternalError;
    if (current.left == newSize->left && current.top == newSize->top &&
        current.right == newSize->right && current.bottom == newSize->bottom) {
        return st::kResultTrue;
    }

    resizing_ = true;
    [window_ setContentSize:NSMakeSize(newSize->getWidth(), newSize->getHeight())];
    resizing_ = false;
    view_->onSize(newSize);
    return st::kResultTrue;
}

st::tresult PLUGIN_API Vst3Editor::queryInterface(const st::TUID _iid, void** obj) {
    if (st::FUnknownPrivate::iidEqual(_iid, st::IPlugFrame::iid) ||
        st::FUnknownPrivate::iidEqual(_iid, st::FUnknown::iid)) {
        *obj = this;
        return st::kResultTrue;
    }
    *obj = nullptr;
    return st::kNoInterface;
}

} // namespace mxr

@implementation MxrEditorWindowDelegate
- (NSSize)windowWillResize:(NSWindow*)sender toSize:(NSSize)frameSize {
    if (!owner) return frameSize;
    NSRect rect;
    rect.size = frameSize;
    rect = [sender contentRectForFrameRect:rect];
    st::ViewRect viewRect{};
    viewRect.right = static_cast<st::int32>(rect.size.width);
    viewRect.bottom = static_cast<st::int32>(rect.size.height);
    owner->constrainSize(&viewRect);
    rect.size.width = viewRect.right - viewRect.left;
    rect.size.height = viewRect.bottom - viewRect.top;
    rect = [sender frameRectForContentRect:rect];
    return rect.size;
}

- (void)windowDidResize:(NSNotification*)notification {
    if (!owner) return;
    NSWindow* window = [notification object];
    NSRect rect = [window contentRectForFrameRect:window.frame];
    owner->onWindowResized(static_cast<int>(rect.size.width),
                           static_cast<int>(rect.size.height));
}
@end

namespace mxr {

Vst3Editor* createVst3Editor(vst::IEditController* controller) {
    if (!controller) return nullptr;
    return new Vst3Editor(st::IPtr<vst::IEditController>(controller));
}

void destroyVst3Editor(Vst3Editor* editor) {
    delete editor;
}

bool showVst3Editor(Vst3Editor* editor) {
    return editor && editor->show();
}

void hideVst3Editor(Vst3Editor* editor) {
    if (editor) editor->hide();
}

void pollVst3EditorEvents() {}

st::FUnknown* vst3PluginFactoryContext() {
    return nullptr;
}

} // namespace mxr
