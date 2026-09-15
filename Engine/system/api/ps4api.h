#pragma once

#include <Tempest/SystemApi>

namespace Tempest {

class PS4Api final: SystemApi {
  public:
    using  SystemApi::dispatchRender;

    // False until a USB keyboard has been seen. The console has no other input this backend reads, so
    // the title is expected to tell the player to plug one in while this is false.
    static bool isKeyboardConnected();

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
    // SystemApi and only a member of this class may call them. Defined in ps4input.cpp.
    static void inputPoll(Tempest::Window& w);
    static void keyboardPoll(Tempest::Window& w, uint64_t now);
    static void mousePoll(Tempest::Window& w);

  friend class SystemApi;
  };

}
