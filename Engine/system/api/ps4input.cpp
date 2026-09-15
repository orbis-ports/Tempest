#include "ps4api.h"

#ifdef __PS4__

#include <Tempest/Event>
#include <Tempest/Log>
#include <Tempest/Window>

#include <orbis/Keyboard.h>
#include <orbis/Sysmodule.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>

#include <atomic>
#include <cstdint>

using namespace Tempest;

// A USB keyboard and mouse, delivered as the same events a desktop backend produces. There is no
// controller support on purpose: OpenGothic has none, and forging keyboard input from a pad is a game
// design question this layer should not be answering.
//
// Most of what is known about these two libraries on this console was measured by RetroArch's PS4
// port (input/drivers/ps4_input.c, ps4/orbis_kbd_probe.c, ps4/orbis_mouse_probe.c), 2026-08-28.

// ⚠ THE MOUSE ABI IS NOT IN THE SDK. <orbis/Mouse.h> declares the entry points as `void sceMouseOpen();`,
// which in C++ means "no arguments" and would clash with these, so that header is deliberately not
// included. Prototypes and layout below are RetroArch's hardware measurements.
extern "C" {
int32_t sceMouseInit(void);
int32_t sceMouseOpen(int32_t userId, int32_t type, int32_t index, void* param);
int32_t sceMouseRead(int32_t handle, void* data, int32_t num);
}

namespace {

struct MouseData {
  uint64_t timestamp;   // microseconds
  uint32_t connected;
  uint32_t buttons;     // bit 0 left, bit 1 right, bit 2 middle (bit 2 is HID convention, never measured)
  int32_t  x;
  int32_t  y;
  int32_t  wheel;       // +1 up, -1 down, per notch
  int32_t  tilt;
  };

// The keyboard reports HID usage ids; these are the ones used below.
enum : uint8_t {
  HidNone        = 0x00,
  HidErrRollOver = 0x01,  // too many keys held: the report carries no key state at all
  HidFirstKey    = 0x04,
  HidLCtrl       = 0xE0,  // 0xE0..0xE7 are the modifiers, in the same order as the `mods` bits
  };

// sceKernelGetProcessTime is microseconds. Roughly a desktop keyboard's own repeat.
const uint64_t repeatDelay   = 400*1000;
const uint64_t repeatPeriod  =  40*1000;
// Opening is retried at this period until it succeeds: a failed open allocates no handle.
const uint64_t retryPeriod   = 2000*1000;

struct Keyboard {
  bool     moduleFailed  = false;
  int32_t  handle        = -1;
  uint64_t openAt        = 0;
  bool     openFailSaid  = false;

  std::atomic_bool connected{false};
  int32_t  lastRc        = 0;

  // Indexed by HID usage.
  bool     held[256] = {};
  // The character a press produced, replayed on its release: shift may be let go in between.
  uint32_t code[256] = {};

  uint8_t  repeatKey = HidNone;
  uint64_t repeatAt  = 0;
  };

struct Mouse {
  bool     moduleFailed  = false;
  int32_t  handle        = -1;
  uint64_t openAt        = 0;
  bool     openFailSaid  = false;
  bool     connected     = false;
  uint32_t buttons       = 0;
  };

Keyboard kbd;
Mouse    mouse;
bool     focusSent = false;

int32_t userId() {
  // A guessed id opens the device for nobody, and the 0xFF "main user" constant is refused on
  // hardware. Initialize reports "already initialized" when the title did it first - harmless.
  OrbisUserServiceInitializeParams param = {};
  param.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
  sceUserServiceInitialize(&param);

  int32_t user = ORBIS_USER_SERVICE_USER_ID_INVALID;
  if(sceUserServiceGetInitialUser(&user)<0)
    return ORBIS_USER_SERVICE_USER_ID_INVALID;
  return user;
  }

// ⚠ THE MODULE FIRST, ALWAYS. libSceKeyboard and libSceMouse are .sprx a title has to load itself, and
// calling into one that is not loaded does not fail - it ends the process with no message. That is what
// was once recorded here as "sceKeyboardInit traps on this firmware".
bool loadModule(OrbisSysModule id, const char* name) {
  if(sceSysmoduleIsLoaded(id)==0)
    return true;
  const int32_t rc = sceSysmoduleLoadModule(id);
  if(rc!=0) {
    Log::e("ps4 input: sceSysmoduleLoadModule(",name,") failed rc=",rc," - no ",name);
    return false;
    }
  return true;
  }

Event::KeyType hidToKey(uint8_t u) {
  if(0x04<=u && u<=0x1D)
    return Event::KeyType(Event::K_A + (u-0x04));
  if(0x1E<=u && u<=0x26)
    return Event::KeyType(Event::K_1 + (u-0x1E));
  if(0x3A<=u && u<=0x45)
    return Event::KeyType(Event::K_F1 + (u-0x3A));
  if(0x68<=u && u<=0x73)
    return Event::KeyType(Event::K_F13 + (u-0x68));
  switch(u) {
    case 0x27: return Event::K_0;
    case 0x28: return Event::K_Return;
    case 0x29: return Event::K_ESCAPE;
    case 0x2A: return Event::K_Back;
    case 0x2B: return Event::K_Tab;
    case 0x2C: return Event::K_Space;
    case 0x39: return Event::K_CapsLock;
    case 0x48: return Event::K_Pause;
    case 0x49: return Event::K_Insert;
    case 0x4A: return Event::K_Home;
    case 0x4C: return Event::K_Delete;
    case 0x4D: return Event::K_End;
    case 0x4F: return Event::K_Right;
    case 0x50: return Event::K_Left;
    case 0x51: return Event::K_Down;
    case 0x52: return Event::K_Up;
    case 0x58: return Event::K_Return;   // keypad enter
    case 0xE0: return Event::K_LControl;
    case 0xE1: return Event::K_LShift;
    case 0xE2: return Event::K_LAlt;
    case 0xE3: return Event::K_LCommand;
    case 0xE4: return Event::K_RControl;
    case 0xE5: return Event::K_RShift;
    case 0xE6: return Event::K_RAlt;
    case 0xE7: return Event::K_RCommand;
    }
  return Event::K_NoKey;
  }

// US layout only: the console reports positions, not characters, and the layout the player set in the
// system settings is not something this backend can read.
uint32_t hidToChar(uint8_t u, bool shift, bool caps) {
  if(0x04<=u && u<=0x1D)
    return uint32_t(((shift!=caps) ? 'A' : 'a') + (u-0x04));
  if(0x1E<=u && u<=0x27) {
    static const char plain  [] = "1234567890";
    static const char shifted[] = "!@#$%^&*()";
    return uint32_t((shift ? shifted : plain)[u-0x1E]);
    }
  if(0x2D<=u && u<=0x38 && u!=0x32) {
    static const char plain  [] = "-=[]\\\0;'`,./";
    static const char shifted[] = "_+{}|\0:\"~<>?";
    return uint32_t((shift ? shifted : plain)[u-0x2D]);
    }
  if(0x59<=u && u<=0x62) {
    static const char pad[] = "1234567890";
    return uint32_t(pad[u-0x59]);
    }
  switch(u) {
    case 0x2C: return ' ';
    case 0x54: return '/';
    case 0x55: return '*';
    case 0x56: return '-';
    case 0x57: return '+';
    case 0x63: return '.';
    }
  return 0;
  }

}

bool PS4Api::isKeyboardConnected() {
  return kbd.connected.load();
  }

void PS4Api::inputPoll(Tempest::Window& w) {
  // ⚠ THE WINDOW NEEDS FOCUS AND NOTHING HERE GRANTS IT. Every other backend dispatches FocusEvent when
  // the OS does; this platform has no OS to ask. MainWindow::processMouse tests hasFocus() and discards
  // every look delta without it. Nothing here can lose focus, so it is granted once.
  if(!focusSent) {
    focusSent = true;
    FocusEvent e(true,Event::UnknownReason);
    SystemApi::dispatchFocus(w,e);
    }

  const uint64_t now = sceKernelGetProcessTime();
  keyboardPoll(w,now);
  mousePoll(w);
  }

void PS4Api::keyboardPoll(Tempest::Window& w, uint64_t now) {
  if(kbd.moduleFailed)
    return;

  if(kbd.handle<0) {
    if(kbd.openAt!=0 && now<kbd.openAt)
      return;
    kbd.openAt = now+retryPeriod;

    static bool initDone = false;
    if(!initDone) {
      if(!loadModule(ORBIS_SYSMODULE_KEYBOARD,"keyboard")) {
        kbd.moduleFailed = true;
        return;
        }
      const int32_t rc = sceKeyboardInit();
      if(rc!=0) {
        Log::e("ps4 input: sceKeyboardInit failed rc=",rc," - no keyboard");
        kbd.moduleFailed = true;
        return;
        }
      initDone = true;
      }

    const int32_t user = userId();
    // ⚠ ONE HANDLE FOR THE LIFE OF THE PROCESS. This console hands out a finite number of these per
    // process and does not take a closed one back (RetroArch's audio ran out after eight), so a handle
    // is never closed and, once open, never reopened.
    const int32_t h = sceKeyboardOpen(user,0,0,nullptr);
    if(h<0) {
      if(!kbd.openFailSaid) {
        kbd.openFailSaid = true;
        Log::e("ps4 input: sceKeyboardOpen failed rc=",h," user=",user," - retrying every 2 s");
        }
      return;
      }
    kbd.handle = h;
    Log::i("ps4 input: keyboard handle=",h," user=",user);
    }

  OrbisKeyboardData data = {};
  const int32_t     rc   = sceKeyboardReadState(kbd.handle,&data);

  if(rc!=kbd.lastRc) {
    kbd.lastRc = rc;
    if(rc!=0)
      Log::e("ps4 input: sceKeyboardReadState rc=",rc); else
      Log::i("ps4 input: sceKeyboardReadState rc=0 again");
    }

  bool rollOver = false;
  if(rc==0) {
    for(int32_t i=0; i<data.nkeys && i<32; ++i)
      if(data.keycodes[i]==HidErrRollOver)
        rollOver = true;
    }

  // ⚠ THE CONNECTED FLAG IS THE SDK's `unk1` AT 0x10, and a pulled keyboard is NOT a read error. Measured
  // 2026-09-15 by unplugging and replugging three times: ReadState kept returning 0 throughout, and the
  // header went 01 00 00 00 at 0x10 while attached, 00 00 00 00 while not - nothing else before nkeys
  // moved, and the timestamp read 0 either way. The SDK's "always 1" was written with a keyboard in.
  const bool connected = (rc==0) && (data.unk1!=0);
  if(connected!=kbd.connected.load()) {
    kbd.connected.store(connected);
    if(connected)
      Log::i("ps4 input: keyboard connected"); else
      Log::i("ps4 input: keyboard disconnected");
    }

  // Keeping the previous state on a roll-over report: it lists no keys, and treating that as "all
  // released" would drop every held key the moment one too many is pressed.
  if(connected && rollOver)
    return;

  bool now_[256] = {};
  if(connected) {
    // ⚠ AN EMPTY REPORT IS nkeys == 1 WITH keycodes[0] == 0, not nkeys == 0 (measured) - hence the
    // HidFirstKey test rather than trusting nkeys.
    for(int32_t i=0; i<data.nkeys && i<32; ++i) {
      const uint16_t k = data.keycodes[i];
      if(k>=HidFirstKey && k<256)
        now_[k] = true;
      }
    // Modifiers come in their own bitmask, in HID order, and possibly not in keycodes[] at all.
    for(uint8_t i=0; i<8; ++i)
      if(data.mods & (1u<<i))
        now_[HidLCtrl+i] = true;
    }

  const bool shift = (data.mods & (ORBIS_KEYBOARD_MOD_LEFT_SHIFT|ORBIS_KEYBOARD_MOD_RIGHT_SHIFT))!=0;
  const bool caps  = (data.locks & ORBIS_KEYBOARD_CAPS_LOCK)!=0;

  // ⚠ EVERY USAGE, NOT ONLY THE ONES IN THIS REPORT. A released key is simply absent from keycodes[], so
  // a loop over the report alone could press keys but never let one go. A disconnect lands here too, as
  // every held key released - a keyboard pulled out must not leave a key down in the dispatcher.
  for(uint32_t u=HidFirstKey; u<256; ++u) {
    if(now_[u]==kbd.held[u])
      continue;
    kbd.held[u] = now_[u];

    const Event::KeyType key = hidToKey(uint8_t(u));
    if(now_[u]) {
      kbd.code[u] = hidToChar(uint8_t(u),shift,caps);
      if(key==Event::K_NoKey && kbd.code[u]==0)
        continue;
      KeyEvent e(key,kbd.code[u],Event::M_NoModifier,Event::KeyDown);
      dispatchKeyDown(w,e,u);
      if(u<HidLCtrl) {
        kbd.repeatKey = uint8_t(u);
        kbd.repeatAt  = now+repeatDelay;
        }
      } else {
      if(key==Event::K_NoKey && kbd.code[u]==0)
        continue;
      KeyEvent e(key,kbd.code[u],Event::M_NoModifier,Event::KeyUp);
      dispatchKeyUp(w,e,u);
      if(kbd.repeatKey==u)
        kbd.repeatKey = HidNone;
      }
    }

  // A second down on a held scancode arrives as keyRepeatEvent, which is what menus and text fields
  // scroll and type on. The report is a snapshot with no repeat of its own, so the rate is ours.
  if(kbd.repeatKey!=HidNone && kbd.held[kbd.repeatKey] && now>=kbd.repeatAt) {
    const uint8_t u = kbd.repeatKey;
    KeyEvent e(hidToKey(u),kbd.code[u],Event::M_NoModifier,Event::KeyDown);
    dispatchKeyDown(w,e,u);
    kbd.repeatAt = now+repeatPeriod;
    }
  }

void PS4Api::mousePoll(Tempest::Window& w) {
  if(mouse.moduleFailed)
    return;

  if(mouse.handle<0) {
    const uint64_t now = sceKernelGetProcessTime();
    if(mouse.openAt!=0 && now<mouse.openAt)
      return;
    mouse.openAt = now+retryPeriod;

    static bool initDone = false;
    if(!initDone) {
      if(!loadModule(ORBIS_SYSMODULE_MOUSE,"mouse")) {
        mouse.moduleFailed = true;
        return;
        }
      sceMouseInit();
      initDone = true;
      }

    const int32_t user = userId();
    // One handle for the life of the process, for the keyboard's reason.
    const int32_t h = sceMouseOpen(user,0,0,nullptr);
    if(h<0) {
      if(!mouse.openFailSaid) {
        mouse.openFailSaid = true;
        Log::e("ps4 input: sceMouseOpen failed rc=",h," user=",user," - retrying every 2 s");
        }
      return;
      }
    mouse.handle = h;
    Log::i("ps4 input: mouse handle=",h," user=",user);
    }

  // ⚠ ONE RECORD PER CALL, AND THE RETURN IS A COUNT, NOT A STATUS. Measured by RetroArch: the return is
  // only ever 0 or 1, and asking for more records fills the array with copies of the same state, which
  // multiplies the delta. On 0 the buffer is stale and must not be applied again.
  MouseData     data = {};
  const int32_t rc   = sceMouseRead(mouse.handle,&data,1);
  if(rc<=0)
    return;

  const bool connected = (data.connected!=0);
  if(connected!=mouse.connected) {
    mouse.connected = connected;
    if(connected)
      Log::i("ps4 input: mouse connected"); else
      Log::i("ps4 input: mouse disconnected");
    }

  const Point center(w.w()/2,w.h()/2);
  const uint32_t buttons = connected ? data.buttons : 0;

  // implSetCursorPosition is a no-op here, so the cursor never moves and "centre plus delta" is exactly
  // the relative motion MainWindow::processMouse extracts.
  if(connected && (data.x!=0 || data.y!=0)) {
    MouseEvent e(center.x+data.x, center.y+data.y, Event::ButtonNone, Event::M_NoModifier, 0, 0, Event::MouseMove);
    SystemApi::dispatchMouseMove(w,e);
    }

  static const Event::MouseButton btn[3] = {Event::ButtonLeft, Event::ButtonRight, Event::ButtonMid};
  for(uint32_t i=0; i<3; ++i) {
    const uint32_t bit = 1u<<i;
    if((buttons & bit)==(mouse.buttons & bit))
      continue;
    const bool down = (buttons & bit)!=0;
    MouseEvent e(center.x, center.y, btn[i], Event::M_NoModifier, 0, 0, down ? Event::MouseDown : Event::MouseUp);
    if(down)
      SystemApi::dispatchMouseDown(w,e); else
      SystemApi::dispatchMouseUp  (w,e);
    }
  mouse.buttons = buttons;

  if(connected && data.wheel!=0) {
    // One notch is 120, which is what a desktop wheel reports and what Gothic divides by.
    MouseEvent e(center.x, center.y, Event::ButtonNone, Event::M_NoModifier, data.wheel*120, 0, Event::MouseWheel);
    SystemApi::dispatchMouseWheel(w,e);
    }
  }

#endif
