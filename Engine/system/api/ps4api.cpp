#include "ps4api.h"

#ifdef __PS4__

#include <Tempest/Event>
#include <Tempest/Log>
#include <Tempest/Window>

#include <orbis/Pad.h>
#include <orbis/Keyboard.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>

#include "ps4pad.h"

// clock_gettime is interposed by orbis-compat: this SDK's clock-id table is Linux's, the kernel's is
// FreeBSD's, and CLOCK_MONOTONIC lands on CPU time. See its include/orbis_clock.h.
#include <orbis_clock.h>

#include <sys/stat.h>

#include <cmath>
#include <cstdio>   // fflush before the hard exit below - the log relay is buffered
#include <cstdlib>  // _Exit: the exit watchdog's blunt half

#include <atomic>
#include <chrono>
#include <cstddef>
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

// ---------------------------------------------------------------- the pad
// ps4pad.h says why events are forged and what the map looks like; this is the polling.
static Tempest::Detail::PadMap padMap;

// sceKernelGetProcessTime() is microseconds. Roughly a desktop keyboard's own repeat.
static const uint64_t padRepeatDelay  = 400*1000;
static const uint64_t padRepeatPeriod = 130*1000;

// Absolute on purpose: getcwd is ENOSYS here, so a relative path has no meaning.
static const char* padCfgPath = "/data/tempest-pad.cfg";
// Not every frame: `stat` is a syscall and only a human edits the file.
static const uint64_t padCfgPollPeriod = 1000*1000;

static struct PadState {
  int32_t  handle    = -1;
  bool     setupDone = false;
  bool     ready     = false;
  bool     readFail  = false;
  bool     connected = false;
  bool     focusSent = false;

  // Which inputs were held on the previous poll, indexed by PadIn.
  bool     held[Tempest::Detail::PadInCount] = {};
  // ⚠ The press records its bind; the release replays it. The modifier mask can change while a button
  // is held, and releasing by the CURRENT mask would leave the pressed key held forever.
  Tempest::Detail::PadBind fired[Tempest::Detail::PadInCount] = {};
  bool     hasFired[Tempest::Detail::PadInCount] = {};
  uint64_t repeatAt[Tempest::Detail::PadInCount] = {};

  // Walk is held alongside a direction while the stick is barely deflected - see PadMap::walkZone.
  bool     walkHeld = false;
  // Previous poll, so the camera turns per SECOND rather than per frame.
  uint64_t lastPollAt = 0;

  uint64_t cfgCheckedAt = 0;
  int64_t  cfgStamp     = -1;
  } pad;

// UNIQUE per bind and STABLE across polls: the dispatcher keys its held-key map by this, so two binds
// sharing a scancode would make a release of either cancel both.
static uint32_t padScancode(uint8_t in, uint8_t mod) {
  return 0x8000u | (uint32_t(in)<<4) | uint32_t(mod & 0x0Fu);
  }

// Re-read whenever its mtime moves, so remapping costs a file copy rather than a build and a flash.
static void padLoadMap(bool first) {
  using namespace Tempest::Detail;
  if(first)
    padMap.reset();

  struct stat st = {};
  if(::stat(padCfgPath,&st)!=0) {
    if(first) {
      Log::i("pad: no ",padCfgPath," - using the built-in table. Drop a file there to remap "
             "without rebuilding; it is re-read when its timestamp changes.");
      padMap.say("built-in");
      }
    pad.cfgStamp = -1;
    return;
    }

  // ⚠ 1024, NOT 1000. The size term is masked to 0..1023, so a 1000 multiplier let 24 of its values
  // carry into the next second: a 1000-byte file at T and a 1024-byte file at T+1 both stamped
  // 1000*T+1000, and the edit was skipped in silence.
  const int64_t stamp = int64_t(st.st_mtime)*1024 + int64_t(st.st_size & 0x3FF);
  if(stamp==pad.cfgStamp)
    return;
  pad.cfgStamp = stamp;

  char why[192] = {};
  if(padMap.load(padCfgPath,why,sizeof(why))) {
    padMap.say(padCfgPath);
    } else {
    // The old table stays and the log says so: a refused file that killed the pad silently would look
    // exactly like a broken pad.
    Log::e("pad: ",padCfgPath," refused: ",why," - keeping the table already loaded");
    }
  }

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
  isExit.store(true);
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

void PS4Api::padSetup() {
  pad.setupDone = true;

  const int32_t rc = scePadInit();
  if(rc!=0) {
    Log::e("pad: scePadInit failed rc=",rc," - no controller input");
    return;
    }

  // scePadOpen wants a logged-in user id and there is no other way to learn one; a guessed id opens
  // the pad for nobody. OpenOrbis' own samples pair these two calls exactly like this.
  OrbisUserServiceInitializeParams param = {};
  param.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
  sceUserServiceInitialize(&param);

  int32_t       user = ORBIS_USER_SERVICE_USER_ID_INVALID;
  const int32_t urc  = sceUserServiceGetInitialUser(&user);
  if(urc<0) {
    Log::e("pad: sceUserServiceGetInitialUser failed rc=",urc," - no controller input");
    return;
    }

  pad.handle = scePadOpen(user,ORBIS_PAD_PORT_TYPE_STANDARD,0,nullptr);
  if(pad.handle<0) {
    Log::e("pad: scePadOpen failed rc=",pad.handle," user=",user," - no controller input");
    return;
    }

  pad.ready = true;
  Log::i("pad: ready handle=",pad.handle," user=",user);
  // Here rather than lazily in the poll, so the resolved table is logged once and early.
  padLoadMap(true);
  }

// ---------------------------------------------------------------- the keyboard
// ⚠ THERE IS NONE, AND THAT IS MEASURED. sceKeyboardInit does not return on this firmware - it traps as
// an unpatched function and takes the process with it. Not a link error: the module is in NEEDED and the
// symbols are in its dynsym, but the console does not export what the SDK stub promises. The pad forges
// keyboard events anyway, so a real one would only have removed the forging.

// Every input the dispatcher still believes is down, released, with the bind the PRESS recorded -
// the modifier mask may have moved since, and releasing by the current one would send a key-up for a
// key that was never pressed. Idempotent: a second call finds nothing held.
void PS4Api::padReleaseAll(Tempest::Window& w) {
  using namespace Tempest::Detail;
  for(uint8_t i=0; i<PadInCount; ++i) {
    if(pad.held[i] && pad.hasFired[i])
      padEmit(w,pad.fired[i],false);
    pad.held[i]     = false;
    pad.hasFired[i] = false;
    pad.repeatAt[i] = 0;
    }
  }

void PS4Api::padPoll(Tempest::Window& w) {
  using namespace Tempest::Detail;
  if(!pad.ready)
    return;

  // ⚠ THE WINDOW NEEDS FOCUS AND NOTHING HERE GRANTS IT. Every other backend dispatches FocusEvent when
  // the OS does; this platform has no OS to ask. Menus never noticed - the key chain ignores focus - but
  // MainWindow::processMouse tests hasFocus() and discards every look delta without it. Nothing here can
  // lose focus, so it is granted once and never withdrawn.
  if(!pad.focusSent) {
    pad.focusSent = true;
    FocusEvent e(true,Event::UnknownReason);
    SystemApi::dispatchFocus(w,e);
    Log::i("pad: focus granted to the main window - without it processMouse discards every look "
           "delta and the camera cannot move");
    }

  // ReadState, not Read: the latter drains a queue and returns a sample count this loop has no use for.
  OrbisPadData  data = {};
  const int32_t rc   = scePadReadState(pad.handle,&data);
  if(rc!=0) {
    if(!pad.readFail) {
      pad.readFail = true;
      Log::e("pad: scePadReadState failed rc=",rc);
      }
    // ⚠ RELEASE, DO NOT JUST RETURN. Returning freezes pad.held[], so a key held when the read
    // started stays down in the dispatcher forever - and a modifier held that way poisons every
    // later event with a phantom M_Ctrl. Same failure the disconnect path below avoids.
    padReleaseAll(w);
    return;
    }
  pad.readFail = false;

  const uint64_t now = sceKernelGetProcessTime();
  if(now-pad.cfgCheckedAt>=padCfgPollPeriod) {
    pad.cfgCheckedAt = now;
    padLoadMap(false);
    }

  // A pad that walks away must not leave a key held down in the dispatcher, so a
  // disconnect is reported as every button released rather than as no news.
  const bool     connected = (data.connected!=0);
  const uint32_t buttons   = connected ? data.buttons : 0;
  if(connected!=pad.connected) {
    pad.connected = connected;
    if(connected)
      Log::i("pad: connected"); else
      Log::i("pad: disconnected");
    }

  // ---------------------------------------------------------------- the way out
  // ⚠ THIS TITLE HAS NO OTHER EXIT. Returning from main() is reported as CE-34878-0, so the title idles
  // instead; and closing with the PS button is a HANDSHAKE nobody here answers - nothing calls
  // sceSystemService*, so the shell blocks ("Main thread has frozen in sceLncServiceKeepAlive() for 501
  // seconds"). Without this the only way out is the power button.
  //
  // Four shoulders for three seconds: not a Gothic input, unhittable by accident, and the pad is already
  // read here. Clean first, then guaranteed - teardown reaches arenas this port has never exercised, so a
  // clean exit may hang, and _Exit skips the atexit handlers that would be doing the hanging.
  {
    const uint32_t combo = ORBIS_PAD_BUTTON_L1|ORBIS_PAD_BUTTON_L2|ORBIS_PAD_BUTTON_R1|ORBIS_PAD_BUTTON_R2;
    static uint64_t heldSince = 0;
    static bool     asked     = false;
    const uint64_t  now       = sceKernelGetProcessTimeCounter();
    // The rate is asked for, not assumed - a clock here can be a CPU-time clock (orbis_clock.h).
    const uint64_t  hz        = sceKernelGetProcessTimeCounterFrequency();
    if(hz==0 && !asked)
      Log::e("pad: counter frequency is 0 - the shoulder combo cannot be timed, so there is no way out "
             "of this title but the power button");

    if((buttons & combo)==combo) {
      if(heldSince==0)
        heldSince = now;
      else if(!asked && hz!=0 && (now-heldSince) > 3*hz) {
        asked = true;
        Log::i("pad: L1+L2+R1+R2 held - asking the engine to quit (the shell cannot ask us, nothing here "
               "answers sceLncService)");
        isExit.store(true);
        // ⚠ ON A THREAD: isExit ends implExec's loop, so padPoll is never entered again and a deadline
        // checked here could never fire. One sat here doing exactly that.
        //
        // ⚠ AND IT IS NOT HANG-INSURANCE, which is what it was written as. Measured on the console
        // 2026-08-20: implExec returned 20 ms after the combo, so teardown is clean. What keeps the
        // process alive is main() idling rather than returning, because a return is CE-34878-0 - and
        // that idle is unbounded. This thread is the only thing that ends the process.
        std::thread([]{
          sceKernelUsleep(5*1000*1000);
          Log::e("pad: 5 s after the quit request the process is still alive - exiting hard (CE-34878-0 "
                 "is expected). The engine unwinds in ~20 ms; what holds the process is main()'s idle.");
          std::fflush(nullptr);
          _Exit(0);
          }).detach();
        }
      }
    else if(!asked) {
      heldSince = 0;
      }
    }

  // ---------------------------------------------------------------- the sticks
  // uint8, 128 at rest, so the halves have 128 and 127 steps - one divisor would clip an end.
  auto axis = [](uint8_t v) -> float {
    const float f = float(v)-128.f;
    return f<0.f ? f/128.f : f/127.f;
    };
  // ⚠ GATED ON `connected` LIKE THE BUTTONS ARE, and for a sharper reason: `data` is zero-initialised
  // every poll and 128 is the resting value, so a zero byte is axis() = -1.0 - FULL deflection, not
  // centre. Ungated, an absent pad reads as a corner held down: W pressed forever and the camera
  // turning by itself.
  float lx = connected ? axis(data.leftStick.x)  : 0.f;
  float ly = connected ? axis(data.leftStick.y)  : 0.f;
  float rx = connected ? axis(data.rightStick.x) : 0.f;
  float ry = connected ? axis(data.rightStick.y) : 0.f;

  // Digitised with HYSTERESIS - entering at the deadzone, leaving at 80% of it - because a stick
  // resting on the threshold would otherwise emit a stream of press/release pairs, and every one of
  // them is a keyDown plus a keyUp through the whole widget chain.
  const float onZ  = padMap.deadzone;
  const float offZ = padMap.deadzone*0.8f;

  bool in[PadInCount] = {};
  in[PadCross]    = (buttons & ORBIS_PAD_BUTTON_CROSS)!=0;
  in[PadCircle]   = (buttons & ORBIS_PAD_BUTTON_CIRCLE)!=0;
  in[PadTriangle] = (buttons & ORBIS_PAD_BUTTON_TRIANGLE)!=0;
  in[PadSquare]   = (buttons & ORBIS_PAD_BUTTON_SQUARE)!=0;
  in[PadL1]       = (buttons & ORBIS_PAD_BUTTON_L1)!=0;
  in[PadR1]       = (buttons & ORBIS_PAD_BUTTON_R1)!=0;
  in[PadL2]       = (buttons & ORBIS_PAD_BUTTON_L2)!=0;
  in[PadR2]       = (buttons & ORBIS_PAD_BUTTON_R2)!=0;
  in[PadL3]       = (buttons & ORBIS_PAD_BUTTON_L3)!=0;
  in[PadR3]       = (buttons & ORBIS_PAD_BUTTON_R3)!=0;
  in[PadDUp]      = (buttons & ORBIS_PAD_BUTTON_UP)!=0;
  in[PadDDown]    = (buttons & ORBIS_PAD_BUTTON_DOWN)!=0;
  in[PadDLeft]    = (buttons & ORBIS_PAD_BUTTON_LEFT)!=0;
  in[PadDRight]   = (buttons & ORBIS_PAD_BUTTON_RIGHT)!=0;
  in[PadOptions]  = (buttons & ORBIS_PAD_BUTTON_OPTIONS)!=0;
  in[PadTouch]    = (buttons & ORBIS_PAD_BUTTON_TOUCH_PAD)!=0;
  // ⚠ ONE DIRECTION AT A TIME, a property of the GAME: Gothic writes forwardBackward and strafeRightLeft
  // as separate bools with no blend, so W and A together asks for something it cannot serve. The axes
  // compete; strafeBias makes sideways prove itself, because a slight lean is not an intent to strafe.
  const float ax = (lx<0.f) ? -lx : lx;
  const float ay = (ly<0.f) ? -ly : ly;
  const bool  useX = (ax > ay*padMap.strafeBias);
  // Walk is measured on the USED axis, not the vector magnitude - see PadMap::walkZone.
  const float used = useX ? ax : ay;

  // y grows DOWNWARD in this encoding, as it does on a screen, so "up" is the negative half.
  in[PadLUp]      = !useX && (-ly > (pad.held[PadLUp]    ? offZ : onZ));
  in[PadLDown]    = !useX && ( ly > (pad.held[PadLDown]  ? offZ : onZ));
  in[PadLLeft]    =  useX && (-lx > (pad.held[PadLLeft]  ? offZ : onZ));
  in[PadLRight]   =  useX && ( lx > (pad.held[PadLRight] ? offZ : onZ));

  const uint8_t modAll = uint8_t((in[PadL1] ? ModL1 : 0) | (in[PadR1] ? ModR1 : 0) |
                                 (in[PadL2] ? ModL2 : 0) | (in[PadR2] ? ModR2 : 0));

  // ---------------------------------------------------------------- edges
  for(uint8_t i=0; i<PadInCount; ++i) {
    // ⚠ AN INPUT IS EXCLUDED FROM ITS OWN MASK, which is what lets one button be both a bind and a
    // modifier: L2 down puts ModL2 in the mask, and L2's own bind has mod None, so it would never match.
    uint8_t self = 0;
    if(i==PadL1) self = ModL1;
    if(i==PadR1) self = ModR1;
    if(i==PadL2) self = ModL2;
    if(i==PadR2) self = ModR2;
    const uint8_t mod = uint8_t(modAll & ~self);

    const bool down = in[i];
    const bool prev = pad.held[i];

    if(down && !prev) {
      const PadBind* b = padMap.find(i,mod);
      if(b==nullptr && mod!=ModNone)
        b = padMap.find(i,ModNone);
      if(b!=nullptr && b->kind!=TgtNone) {
        pad.fired[i]    = *b;
        pad.hasFired[i] = true;
        padEmit(w,*b,true);
        pad.repeatAt[i] = b->repeat ? now+padRepeatDelay : 0;
        } else {
        pad.hasFired[i] = false;
        pad.repeatAt[i] = 0;
        }
      }
    else if(!down && prev) {
      if(pad.hasFired[i])
        padEmit(w,pad.fired[i],false);
      pad.hasFired[i] = false;
      pad.repeatAt[i] = 0;
      }
    else if(down && pad.hasFired[i] && pad.repeatAt[i]!=0 && now>=pad.repeatAt[i]) {
      // A second down on a held scancode arrives as keyRepeatEvent, which is what a menu scrolls on. The
      // rate is ours: this loop is uncapped, so one per frame would cross the whole menu in a blink.
      padEmit(w,pad.fired[i],true);
      pad.repeatAt[i] = now+padRepeatPeriod;
      }

    pad.held[i] = down;
    }

  // ---------------------------------------------------------------- walk
  //
  // ⚠ WALK IS A TOGGLE, NOT A HOLD, AND THAT INVALIDATED THE FIRST TWO VERSIONS OF THIS.
  // `PlayerControl::onKeyPressed` does `if(a==Action::Walk) toggleWalkMode()` (playercontrol.cpp:180)
  // and toggleWalkMode XORs the bit (:417). So only the PRESS does anything; the release is inert.
  //
  // Held like a modifier - press on entering the band, release on leaving it - the flip happened on
  // the way IN and nothing undid it on the way OUT, so a full deflection left the player walking. And
  // at a 36 ms poll a quick push skips the 0.35-0.55 band entirely and flips nothing at all. The
  // symptom was a character that walked or ran with no pattern, which is exactly what it was: not a
  // zone with a soft edge, a coin toss.
  //
  //   LEDGER: A CONTINUOUS QUANTITY CANNOT DRIVE A TOGGLE BY ITS EDGES. Doing it needs a MIRROR of the
  //   state the toggle holds, and this one lives in the game where a script or a loaded save can change
  //   it - so the mirror can desync and stay wrong. That is why walkZone now defaults to 0 (off) and
  //   Walk is on a button in the default map, which is the control a toggle actually wants.
  //
  // When it IS enabled, each crossing of a band edge sends a TAP - press and release together - so the
  // mode flips both on the way in and on the way out, and the two cancel for a push that passes
  // straight through.
  // Hysteresis on the UPPER edge too, and the lower one is the deadzone's. Without it a thumb resting
  // near walkZone toggles LShift every poll, which is a keyDown and a keyUp through the whole widget
  // chain each time - and the symptom is a character that switches between walking and running for no
  // reason the player can see.
  const float walkOff = padMap.walkZone*1.15f;
  const bool  walk    = (padMap.walkZone>padMap.deadzone) && (used > onZ) &&
                        (used < (pad.walkHeld ? walkOff : padMap.walkZone));
  if(walk!=pad.walkHeld) {
    pad.walkHeld = walk;
    const uint32_t scan = padScancode(PadInCount,0);
    KeyEvent down(Event::K_LShift,uint32_t(0),Event::M_NoModifier,Event::KeyDown);
    KeyEvent up  (Event::K_LShift,uint32_t(0),Event::M_NoModifier,Event::KeyUp);
    dispatchKeyDown(w,down,scan);
    dispatchKeyUp  (w,up,  scan);
    }

  // ---------------------------------------------------------------- the camera
  //
  // The right stick becomes MOUSE MOVEMENT, because mouse movement is the only thing that reaches the
  // camera: MainWindow::tickMouse consumes `dMouse` and no key produces it. The position is
  // centre+delta and that is exact rather than approximate - implSetCursorPosition is a no-op on this
  // platform, so nothing warps the cursor out from under us and the delta processMouse computes is
  // exactly what is put here.
  //
  // Two corrections over the first version, and both were felt rather than reasoned about:
  //
  //   * SCALED BY ELAPSED TIME, normalised to 60 Hz. The delta used to be per-poll, so the turn rate
  //     tracked the frame rate - and this title's frame rate moves with where the camera points, which
  //     means the camera's own speed depended on what it was looking at.
  //   * A RESPONSE CURVE. `lookCurve` above 1 gives fine control near the centre for the same top
  //     speed, which is what aiming a bow needs and what a linear stick cannot give at a turn rate
  //     high enough to be usable.
  const uint64_t dtUs = (pad.lastPollAt==0) ? 16667 : (now-pad.lastPollAt);
  pad.lastPollAt = now;
  // Clamped so that one long frame - a level load, a save - cannot fling the camera.
  const float dtNorm = (dtUs>100000 ? 100000.f : float(dtUs))/16667.f;

  // Clamped to 1: a diagonal push reaches sqrt(2), and without the clamp the curve would make a
  // diagonal turn 24% faster than a cardinal one at the same physical stick travel.
  float rmag = (rx*rx + ry*ry>0.f) ? std::sqrt(rx*rx + ry*ry) : 0.f;
  if(rmag>1.f)
    rmag = 1.f;
  if(rmag > onZ) {
    const float sy = padMap.lookInvertY ? -1.f : 1.f;
    // The curve is applied to the MAGNITUDE and the result redistributed along the same direction, so
    // shaping the response cannot bend a straight stick push into a curve on screen.
    const float shaped = std::pow(rmag,padMap.lookCurve)/rmag;
    const float g      = padMap.lookScale*dtNorm*shaped;
    const int   dx = int(rx*g);
    const int   dy = int(ry*g*sy);
    if(dx!=0 || dy!=0) {
      MouseEvent e(screenWidth/2+dx, screenHeight/2+dy,
                   Event::ButtonNone, Event::M_NoModifier, 0, 0, Event::MouseMove);
      SystemApi::dispatchMouseMove(w,e);
      }
    }
  }

// One bind, one direction. Separated from the loop above so a press and its release cannot drift
// apart: both go through here, and the release is handed the very bind the press recorded.
void PS4Api::padEmit(Tempest::Window& w, const Tempest::Detail::PadBind& b, bool down) {
  using namespace Tempest::Detail;
  const uint32_t scan = padScancode(b.in,b.mod);
  switch(b.kind) {
    case TgtNone:
      break;
    case TgtKey: {
      KeyEvent e(b.key,uint32_t(0),Event::M_NoModifier,down ? Event::KeyDown : Event::KeyUp);
      if(down)
        dispatchKeyDown(w,e,scan); else
        dispatchKeyUp  (w,e,scan);
      break;
      }
    case TgtMouse: {
      MouseEvent e(screenWidth/2, screenHeight/2, b.btn, Event::M_NoModifier, 0, 0,
                   down ? Event::MouseDown : Event::MouseUp);
      if(down)
        SystemApi::dispatchMouseDown(w,e); else
        SystemApi::dispatchMouseUp  (w,e);
      break;
      }
    case TgtLook:
      break;                        // the right stick is polled, not bound
    case TgtWheelUp:
    case TgtWheelDown: {
      // Press only. A wheel has no release, and Gothic reads the SIGN and divides by 120 - one notch,
      // which is what a real wheel reports (inventorymenu.cpp:387).
      if(!down)
        break;
      MouseEvent e(screenWidth/2, screenHeight/2, Event::ButtonNone, Event::M_NoModifier,
                   b.kind==TgtWheelUp ? 120 : -120, 0, Event::MouseWheel);
      SystemApi::dispatchMouseWheel(w,e);
      break;
      }
    }
  }

void PS4Api::implProcessEvents(AppCallBack& cb) {
  // Once per process, and it reports through orbis_log - the same hook every other correction
  // in the overlay writes to. A clock that silently regressed would put every wall-time number
  // measured on this console back into doubt, so it is not gated.
  orbis::clockProbe();
  if(!pad.setupDone)
    padSetup();
  if(mainWindow.owner!=nullptr) {
    padPoll(*mainWindow.owner);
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
