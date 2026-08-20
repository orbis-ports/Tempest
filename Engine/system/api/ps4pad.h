#pragma once

// Before the guard, deliberately: platform.h is what maps __ORBIS__ onto __PS4__, and this header is
// the first include of ps4pad.cpp - so without it the guard below would be testing a macro the
// toolchain happens to pass rather than the one the engine defines.
#include <Tempest/Platform>

#ifdef __PS4__

#include <Tempest/Event>

#include <cstddef>
#include <cstdint>

// The DualShock 4 as a source of the keyboard and mouse events OpenGothic already understands.
//
// ⚠ EVENTS ARE FORGED RATHER THAN ABSTRACTED, and an input interface inside the game was written and
// then dropped for it. Gothic's UI already resolves context that a platform layer cannot: a stock
// Gothic.ini binds keyAction to the LEFT MOUSE BUTTON, the widgets hard-code left/right for
// activate/close, and menu navigation takes the movement keys as well as the arrows. So ONE forged
// input serves the world, the menu, the dialog and the inventory at once.
//
// The MAP is data - `/data/tempest-pad.cfg`, re-read on mtime, editable over FTP without leaving the
// game - because it is the only unknown here and will change twenty times in an evening. The built-in
// table is the fallback, so a typo cannot take input away.
namespace Tempest {
namespace Detail {

// Buttons, plus the left stick as four digital directions: Gothic's movement is bools, so an axis has
// to be thresholded somewhere and the edge keeps one representation.
enum PadIn : uint8_t {
  PadCross = 0, PadCircle, PadTriangle, PadSquare,
  PadL1, PadR1, PadL2, PadR2, PadL3, PadR3,
  PadDUp, PadDDown, PadDLeft, PadDRight,
  PadOptions, PadTouch,
  PadLUp, PadLDown, PadLLeft, PadLRight,
  PadInCount
  };

// Modifier layers. A bind matches only when the held set is EXACTLY its `mod`, so `L1+Cross` and
// `Cross` are different binds and holding L1 does not also fire the bare one.
enum PadMod : uint8_t {
  ModNone = 0,
  ModL1   = 1,
  ModR1   = 2,
  ModL2   = 4,
  ModR2   = 8,
  };

enum PadTargetKind : uint8_t {
  TgtNone = 0,
  TgtKey,        // forge a KeyEvent
  TgtMouse,      // forge a MouseEvent button
  TgtLook,       // the right stick: forge mouse MOVEMENT, which is the only route to the camera
  TgtWheelUp,    // forge a wheel step: camera zoom in the world, navigation/scroll in the ui
  TgtWheelDown,
  };

struct PadBind {
  uint8_t            in     = PadInCount;
  uint8_t            mod    = ModNone;
  PadTargetKind      kind   = TgtNone;
  Event::KeyType     key    = Event::K_NoKey;
  Event::MouseButton btn    = Event::ButtonNone;
  // The difference between a direction and a decision: holding a direction in a menu is a request to
  // keep moving, holding "confirm" is not a request to confirm again.
  bool               repeat = false;
  };

struct PadMap {
  enum : uint32_t { MaxBinds = 80 };

  PadBind  bind[MaxBinds] = {};
  uint32_t count = 0;

  // Stick shaping, in the file because you only get these right by feeling them.
  //
  // `walkZone` is the one place the analogue stick earns anything here: between it and `deadzone` the
  // Walk key is held alongside the direction. ZERO DISABLES IT.
  //
  // ⚠ Measured on the DOMINANT AXIS, not the vector magnitude. Magnitude made walking look random: a
  // cardinal 0.4 walked, a diagonal 0.4+0.4 has magnitude 0.57 and ran - same thumb travel on the axis
  // actually in use, two results, nothing on screen to explain it.
  float deadzone   = 0.35f;
  float walkZone   = 0.55f;
  // How much bigger sideways must be than forward before the stick strafes. Gothic has no diagonal
  // movement, so above 1 favours forward and a 10-degree lean does not strafe.
  float strafeBias = 1.6f;
  // Stick units (-1..1) to forged mouse pixels at a nominal 60 Hz. Gothic applies its own [GAME]
  // mouseSensitivity on top, which is what makes the right number un-guessable:
  //
  //     degrees per frame = pixels * (mouseSensitivity/mouseSysSpeed) / screenWidth * 270
  //                       = pixels * 0.0703      at the stock 0.5/1.0 and 1920 wide
  //
  // So 45 is ~190 degrees a second at full deflection; Gothic's own clamp is 720, so there is headroom.
  float lookScale   = 45.0f;
  // The exponent on the stick's deflection: 1 is linear, higher gives finer control near the centre
  // for the same top speed. Aiming a bow wants the small end, turning around wants the large one.
  float lookCurve   = 1.6f;
  // Separate from Gothic's camLookaroundInverse: that one belongs to the mouse.
  bool  lookInvertY = false;

  // The built-in table. Also what `load` starts from, so a file may be partial.
  void           reset();

  // False when absent OR malformed, `why` says which. The caller keeps its old table: half a mapping
  // is worse than the default.
  bool           load(const char* path, char* why, size_t whySize);

  // The bind for exactly this input under exactly this modifier set, or null.
  const PadBind* find(uint8_t in, uint8_t mod) const;

  // One line per bind, once per load. Says what the console PARSED, so a typo is a line not a puzzle.
  void           say(const char* origin) const;
  };

const char* padInName(uint8_t in);

}
}

#endif
