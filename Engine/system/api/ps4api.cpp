#include "ps4api.h"

#ifdef __PS4__

#include <Tempest/Log>
#include <Tempest/Window>

#include <orbabi/libkernel.h>

// clock_gettime is interposed by orbis-compat: this SDK's clock-id table is Linux's, the kernel's is
// FreeBSD's, and CLOCK_MONOTONIC lands on CPU time. See its include/orbis_clock.h.
#include <orbis_clock.h>

#include <cstdio>   // fflush before the hard exit below - the log relay is buffered
#include <cstdlib>  // _Exit: the exit watchdog

#include <atomic>
#include <thread>

using namespace Tempest;

// The console owns the display: VideoOut opens at a fixed mode and never resizes, so geometry is a
// constant rather than a query. Overridable to separate "too much pixel work" from "too many draws":
// halving both axes quarters the pixels and leaves the draw count alone.
#ifndef PS4_RENDER_WIDTH
#define PS4_RENDER_WIDTH  1920
#endif
#ifndef PS4_RENDER_HEIGHT
#define PS4_RENDER_HEIGHT 1080
#endif

static const int32_t screenWidth  = PS4_RENDER_WIDTH;
static const int32_t screenHeight = PS4_RENDER_HEIGHT;

// SystemApi::Window is an opaque incomplete type; only createSwapchain looks at it.
struct PS4Window {
  Tempest::Window* owner = nullptr;
  };

static PS4Window        mainWindow;
static std::atomic_bool isExit{false};

PS4Api::PS4Api() {
  }

SystemApi::Window* PS4Api::implCreateWindow(Tempest::Window* owner, uint32_t width, uint32_t height) {
  return implCreateWindow(owner,ShowMode::FullScreen);
  }

SystemApi::Window* PS4Api::implCreateWindow(Tempest::Window* owner, ShowMode sm) {
  mainWindow.owner = owner;
  return reinterpret_cast<SystemApi::Window*>(&mainWindow);
  }

void PS4Api::implDestroyWindow(SystemApi::Window* w) {
  auto wx = reinterpret_cast<PS4Window*>(w);
  wx->owner = nullptr;
  }

void PS4Api::implExit() {
  if(isExit.exchange(true))
    return;
  // ⚠ THE WATCHDOG IS WHAT ENDS THE PROCESS, NOT HANG-INSURANCE. Returning from main() is reported as
  // CE-34878-0, so the title idles after implExec returns - and that idle is unbounded. Measured on the
  // console 2026-08-20: implExec returned 20 ms after the quit request, so teardown is clean; this thread
  // is the only thing that ends the process. Closing with the PS button is no alternative: it is a
  // handshake nothing here answers (sceLncService).
  //
  // ⚠ ON A THREAD: isExit ends implExec's loop, so nothing on the main thread runs again to check a
  // deadline.
  Log::i("ps4: quit requested - the process exits hard in 5 s");
  std::thread([]{
    sceKernelUsleep(5*1000*1000);
    Log::e("ps4: 5 s after the quit request the process is still alive - exiting hard (CE-34878-0 "
           "is expected). The engine unwinds in ~20 ms; what holds the process is main()'s idle.");
    std::fflush(nullptr);
    _Exit(0);
    }).detach();
  }

Rect PS4Api::implWindowClientRect(SystemApi::Window* w) {
  return Rect(0,0,screenWidth,screenHeight);
  }

bool PS4Api::implSetAsFullscreen(SystemApi::Window* w, bool fullScreen) {
  return fullScreen;
  }

bool PS4Api::implIsFullscreen(SystemApi::Window* w) {
  return true;
  }

void PS4Api::implSetCursorPosition(SystemApi::Window* w, int x, int y) {
  }

void PS4Api::implShowCursor(SystemApi::Window* w, CursorShape cursor) {
  }

bool PS4Api::implIsRunning() {
  return !isExit.load();
  }

int PS4Api::implExec(AppCallBack& cb) {
  while(!isExit.load()) {
    implProcessEvents(cb);
    }
  return 0;
  }

void PS4Api::implProcessEvents(AppCallBack& cb) {
  // Once per process, and it reports through orbis_log - the same hook every other correction
  // in the overlay writes to. A clock that silently regressed would put every wall-time number
  // measured on this console back into doubt, so it is not gated.
  orbis::clockProbe();
  if(mainWindow.owner!=nullptr) {
    inputPoll(*mainWindow.owner);
    }
    {
    cb.onTimer();
    }
  if(mainWindow.owner!=nullptr) {
    dispatchRender(*mainWindow.owner);
    }
  }

void PS4Api::implSetWindowTitle(SystemApi::Window* w, const char* utf8) {
  }

#endif
