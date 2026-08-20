#pragma once

#include <Tempest/SystemApi>

namespace Tempest {

namespace Detail {
// The pad's binding record, declared rather than included: only padEmit's signature needs
// the type and ps4pad.h pulls in the whole Event header.
struct PadBind;
}

class PS4Api final: SystemApi {
  public:
    using  SystemApi::dispatchRender;

  private:
    PS4Api();

    Window*  implCreateWindow(Tempest::Window *owner, uint32_t width, uint32_t height) override;
    Window*  implCreateWindow(Tempest::Window *owner, ShowMode sm) override;
    void     implDestroyWindow(Window* w) override;
    void     implExit() override;

    Rect     implWindowClientRect(SystemApi::Window *w) override;
    bool     implSetAsFullscreen(SystemApi::Window *w, bool fullScreen) override;
    bool     implIsFullscreen(SystemApi::Window *w) override;

    void     implSetCursorPosition(SystemApi::Window *w, int x, int y) override;
    void     implShowCursor(SystemApi::Window *w, CursorShape cursor) override;

    bool     implIsRunning() override;
    int      implExec(AppCallBack& cb) override;
    void     implProcessEvents(AppCallBack& cb) override;

    void     implSetWindowTitle(SystemApi::Window *w, const char* utf8) override;

    // Members and not file-scope helpers: dispatchKeyDown/Up are protected statics of
    // SystemApi and only a member of this class may call them.
    static void padSetup();
    static void padPoll(Tempest::Window& w);
    static void padEmit(Tempest::Window& w, const Tempest::Detail::PadBind& b, bool down);
    static void padReleaseAll(Tempest::Window& w);

  friend class SystemApi;
  };

}
