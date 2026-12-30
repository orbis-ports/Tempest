// Copyright (c) 2026 Mikołaj Mikołajczyk
// SPDX-License-Identifier: MIT
//
// SDL2 as the platform of the engine: windows, input and the Vulkan surface. An application adds this file to its
// sources, links SDL2 and builds the engine with TEMPEST_EXTERNAL_PLATFORM.
#include <Tempest/Event>
#include <Tempest/Except>
#include <Tempest/Log>
#include <Tempest/SystemApi>
#include <Tempest/TextCodec>
#include <Tempest/Window>

#include <SDL.h>
#include <SDL_vulkan.h>

#include <atomic>
#include <cstring>
#include <stdexcept>
#include <unordered_map>

using namespace Tempest;

static std::atomic_bool                                 isExit{false};
static std::unordered_map<SDL_Window*,Tempest::Window*> windows;
static Point                                            cursor;
static uint32_t                                         keyText[SDL_NUM_SCANCODES] = {};

static SDL_Window* toSdl(SystemApi::Window* w) {
  return reinterpret_cast<SDL_Window*>(w);
  }

static Event::MouseButton toButton(uint8_t b) {
  switch(b) {
    case SDL_BUTTON_LEFT:   return Event::ButtonLeft;
    case SDL_BUTTON_RIGHT:  return Event::ButtonRight;
    case SDL_BUTTON_MIDDLE: return Event::ButtonMid;
    case SDL_BUTTON_X1:     return Event::ButtonBack;
    case SDL_BUTTON_X2:     return Event::ButtonForward;
    }
  return Event::ButtonNone;
  }

// SDL sends the text of a key right after the key itself
static uint32_t takeText() {
  SDL_Event e = {};
  if(SDL_PeepEvents(&e,1,SDL_PEEKEVENT,SDL_FIRSTEVENT,SDL_LASTEVENT)!=1 || e.type!=SDL_TEXTINPUT)
    return 0;
  SDL_PeepEvents(&e,1,SDL_GETEVENT,SDL_TEXTINPUT,SDL_TEXTINPUT);
  auto u16 = TextCodec::toUtf16(e.text.text);
  return u16.empty() ? 0 : u16[0];
  }

static Event::KeyType toKey(SDL_Scancode scan) {
  // translateKey takes K_0 for the start of 0..9, and here 0 comes after 9
  if(scan==SDL_SCANCODE_0)
    return Event::K_0;
  return Event::KeyType(SystemApi::translateKey(scan));
  }

class Sdl2Api final: public SystemApi {
  public:
    Sdl2Api();

  private:
    Window*     implCreateWindow(Tempest::Window *owner, uint32_t width, uint32_t height) override;
    Window*     implCreateWindow(Tempest::Window *owner, ShowMode sm) override;
    void        implDestroyWindow(Window* w) override;
    void        implExit() override;

    Rect        implWindowClientRect(SystemApi::Window *w) override;

    bool        implSetAsFullscreen(SystemApi::Window *w, bool fullScreen) override;
    bool        implIsFullscreen(SystemApi::Window *w) override;

    void        implSetWindowTitle(SystemApi::Window *w, const char* utf8) override;

    void        implSetCursorPosition(SystemApi::Window *w, int x, int y) override;
    void        implShowCursor(SystemApi::Window *w, CursorShape show) override;

    int         implExec(AppCallBack& cb) override;
    void        implProcessEvents(AppCallBack& cb) override;
    bool        implIsRunning() override;

    void        dispatchEvent(const SDL_Event& e);
  };

SystemApi& SystemApi::inst() {
  static Sdl2Api api;
  return api;
  }

Sdl2Api::Sdl2Api() {
  static const TranslateKeyPair k[] = {
    { SDL_SCANCODE_LCTRL,     Event::K_LControl },
    { SDL_SCANCODE_RCTRL,     Event::K_RControl },
    { SDL_SCANCODE_LGUI,      Event::K_LCommand },
    { SDL_SCANCODE_RGUI,      Event::K_RCommand },
    { SDL_SCANCODE_LSHIFT,    Event::K_LShift   },
    { SDL_SCANCODE_RSHIFT,    Event::K_RShift   },
    { SDL_SCANCODE_LALT,      Event::K_LAlt     },
    { SDL_SCANCODE_RALT,      Event::K_RAlt     },

    { SDL_SCANCODE_INSERT,    Event::K_Insert   },
    { SDL_SCANCODE_DELETE,    Event::K_Delete   },
    { SDL_SCANCODE_HOME,      Event::K_Home     },
    { SDL_SCANCODE_END,       Event::K_End      },
    { SDL_SCANCODE_PAGEUP,    Event::K_PageUp   },
    { SDL_SCANCODE_PAGEDOWN,  Event::K_PageDown },

    { SDL_SCANCODE_LEFT,      Event::K_Left     },
    { SDL_SCANCODE_RIGHT,     Event::K_Right    },
    { SDL_SCANCODE_UP,        Event::K_Up       },
    { SDL_SCANCODE_DOWN,      Event::K_Down     },

    { SDL_SCANCODE_ESCAPE,    Event::K_ESCAPE   },
    { SDL_SCANCODE_TAB,       Event::K_Tab      },
    { SDL_SCANCODE_BACKSPACE, Event::K_Back     },
    { SDL_SCANCODE_PAUSE,     Event::K_Pause    },
    { SDL_SCANCODE_RETURN,    Event::K_Return   },
    { SDL_SCANCODE_KP_ENTER,  Event::K_Return   },
    { SDL_SCANCODE_SPACE,     Event::K_Space    },
    { SDL_SCANCODE_CAPSLOCK,  Event::K_CapsLock },

    { SDL_SCANCODE_1,         Event::K_1 },
    { SDL_SCANCODE_2,         Event::K_2 },
    { SDL_SCANCODE_3,         Event::K_3 },
    { SDL_SCANCODE_4,         Event::K_4 },
    { SDL_SCANCODE_5,         Event::K_5 },
    { SDL_SCANCODE_6,         Event::K_6 },
    { SDL_SCANCODE_7,         Event::K_7 },
    { SDL_SCANCODE_8,         Event::K_8 },
    { SDL_SCANCODE_9,         Event::K_9 },

    { SDL_SCANCODE_F1,        Event::K_F1       },
    { SDL_SCANCODE_A,         Event::K_A        },

    { 0,                      Event::K_NoKey    }
    };
  setupKeyTranslate(k,11);

  SDL_SetMainReady();
  if(SDL_InitSubSystem(SDL_INIT_VIDEO)!=0)
    Log::e("SDL2: ",SDL_GetError());
  }

const char* SystemApi::surfaceExtension() {
  inst();
  const char* ext[8] = {};
  unsigned    count  = 8;
  if(SDL_Vulkan_GetInstanceExtensions(nullptr,&count,ext))
    for(unsigned i=0; i<count; ++i)
      if(std::strcmp(ext[i],"VK_KHR_surface")!=0)
        return ext[i];
  throw std::runtime_error(SDL_GetError());
  }

bool SystemApi::createSurface(void* instance, SystemApi::Window* w, void* surface) {
  if(SDL_Vulkan_CreateSurface(toSdl(w),VkInstance(instance),reinterpret_cast<VkSurfaceKHR*>(surface)))
    return true;
  Log::e("SDL2: ",SDL_GetError());
  return false;
  }

SystemApi::Window* Sdl2Api::implCreateWindow(Tempest::Window* owner, uint32_t width, uint32_t height) {
  auto w = SDL_CreateWindow("",SDL_WINDOWPOS_CENTERED,SDL_WINDOWPOS_CENTERED,int(width),int(height),
                            SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
  if(w==nullptr) {
    Log::e("SDL2: ",SDL_GetError());
    return nullptr;
    }
  windows[w] = owner;
  if(owner!=nullptr) {
    int ww=0, wh=0;
    SDL_GetWindowSize(w,&ww,&wh);
    SizeEvent e(ww,wh);
    SystemApi::dispatchResize(*owner,e);
    }
  return reinterpret_cast<SystemApi::Window*>(w);
  }

SystemApi::Window* Sdl2Api::implCreateWindow(Tempest::Window* owner, ShowMode sm) {
  auto w = implCreateWindow(owner,800,600);
  if(w==nullptr)
    return nullptr;
  switch(sm) {
    case Hidden:     SDL_HideWindow    (toSdl(w)); break;
    case Minimized:  SDL_MinimizeWindow(toSdl(w)); break;
    case Maximized:  SDL_MaximizeWindow(toSdl(w)); break;
    case FullScreen: implSetAsFullscreen(w,true);  break;
    case Normal:     break;
    }
  return w;
  }

void Sdl2Api::implDestroyWindow(SystemApi::Window* w) {
  windows.erase(toSdl(w));
  SDL_DestroyWindow(toSdl(w));
  }

void Sdl2Api::implExit() {
  isExit.store(true);
  }

bool Sdl2Api::implIsRunning() {
  return !isExit.load();
  }

Rect Sdl2Api::implWindowClientRect(SystemApi::Window* w) {
  int x=0, y=0, ww=0, wh=0;
  SDL_GetWindowPosition(toSdl(w),&x,&y);
  SDL_GetWindowSize(toSdl(w),&ww,&wh);
  return Rect(x,y,ww,wh);
  }

bool Sdl2Api::implSetAsFullscreen(SystemApi::Window* w, bool fullScreen) {
  return SDL_SetWindowFullscreen(toSdl(w), fullScreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0)==0;
  }

bool Sdl2Api::implIsFullscreen(SystemApi::Window* w) {
  return (SDL_GetWindowFlags(toSdl(w)) & SDL_WINDOW_FULLSCREEN)!=0;
  }

void Sdl2Api::implSetWindowTitle(SystemApi::Window* w, const char* utf8) {
  SDL_SetWindowTitle(toSdl(w),utf8);
  }

void Sdl2Api::implSetCursorPosition(SystemApi::Window* w, int x, int y) {
  // a hidden cursor is only a number here, see implShowCursor
  cursor = Point(x,y);
  if(!SDL_GetRelativeMouseMode())
    SDL_WarpMouseInWindow(toSdl(w),x,y);
  }

void Sdl2Api::implShowCursor(SystemApi::Window*, CursorShape show) {
  SDL_SetRelativeMouseMode(show==CursorShape::Hidden ? SDL_TRUE : SDL_FALSE);
  }

int Sdl2Api::implExec(AppCallBack& cb) {
  while(!isExit.load())
    implProcessEvents(cb);
  return 0;
  }

void Sdl2Api::implProcessEvents(AppCallBack& cb) {
  // like X11: one event per call, else timers and rendering
  SDL_Event e = {};
  if(SDL_PollEvent(&e)) {
    dispatchEvent(e);
    return;
    }
  if(cb.onTimer()==0)
    SDL_Delay(0);
  for(auto& i:windows)
    if(i.second!=nullptr)
      SystemApi::dispatchRender(*i.second);
  }

void Sdl2Api::dispatchEvent(const SDL_Event& e) {
  if(e.type==SDL_QUIT) {
    SystemApi::exit();
    return;
    }

  // windowID is at the same place in every event used below
  auto it = windows.find(SDL_GetWindowFromID(e.window.windowID));
  if(it==windows.end() || it->second==nullptr)
    return;
  Tempest::Window& w = *it->second;

  switch(e.type) {
    case SDL_WINDOWEVENT: {
      if(e.window.event==SDL_WINDOWEVENT_SIZE_CHANGED) {
        SizeEvent s(e.window.data1,e.window.data2);
        SystemApi::dispatchResize(w,s);
        }
      else if(e.window.event==SDL_WINDOWEVENT_FOCUS_GAINED || e.window.event==SDL_WINDOWEVENT_FOCUS_LOST) {
        FocusEvent f(e.window.event==SDL_WINDOWEVENT_FOCUS_GAINED,Event::UnknownReason);
        SystemApi::dispatchFocus(w,f);
        }
      break;
      }
    case SDL_KEYDOWN:
    case SDL_KEYUP: {
      const auto scan = e.key.keysym.scancode;
      const bool down = e.type==SDL_KEYDOWN;
      if(down)
        keyText[scan] = takeText();
      KeyEvent k(toKey(scan),keyText[scan],Event::M_NoModifier,
                 down ? Event::KeyDown : Event::KeyUp);
      if(down)
        SystemApi::dispatchKeyDown(w,k,scan); else
        SystemApi::dispatchKeyUp  (w,k,scan);
      break;
      }
    case SDL_TEXTINPUT: {
      // from an on-screen keyboard: takeText has the text of a real one
      for(char16_t c:TextCodec::toUtf16(e.text.text)) {
        KeyEvent down(Event::K_NoKey,c,Event::M_NoModifier,Event::KeyDown);
        KeyEvent up  (Event::K_NoKey,c,Event::M_NoModifier,Event::KeyUp);
        SystemApi::dispatchKeyDown(w,down,SDL_NUM_SCANCODES);
        SystemApi::dispatchKeyUp  (w,up,  SDL_NUM_SCANCODES);
        }
      break;
      }
    case SDL_MOUSEMOTION: {
      if(SDL_GetRelativeMouseMode())
        cursor += Point(e.motion.xrel,e.motion.yrel); else
        cursor  = Point(e.motion.x,e.motion.y);
      MouseEvent m(cursor.x,cursor.y,Event::ButtonNone,Event::M_NoModifier,0,0,Event::MouseMove);
      SystemApi::dispatchMouseMove(w,m);
      break;
      }
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: {
      const bool down = e.type==SDL_MOUSEBUTTONDOWN;
      MouseEvent m(cursor.x,cursor.y,toButton(e.button.button),Event::M_NoModifier,0,0,
                   down ? Event::MouseDown : Event::MouseUp);
      if(down)
        SystemApi::dispatchMouseDown(w,m); else
        SystemApi::dispatchMouseUp  (w,m);
      break;
      }
    case SDL_MOUSEWHEEL: {
      MouseEvent m(cursor.x,cursor.y,Event::ButtonNone,Event::M_NoModifier,e.wheel.y*120,0,Event::MouseWheel);
      SystemApi::dispatchMouseWheel(w,m);
      break;
      }
    }
  }
