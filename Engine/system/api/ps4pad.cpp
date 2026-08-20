#include "ps4pad.h"

#ifdef __PS4__

#include <Tempest/Log>

#include <cstdio>
#include <cstring>
#include <cstdlib>

using namespace Tempest;
using namespace Tempest::Detail;

namespace {

struct NamedIn {
  const char* name;
  uint8_t     in;
  };

// The names the config file uses. Sony's face-button names rather than SDL's South/East/West/North,
// because this file is edited by someone holding a DualShock and looking at the symbols on it.
const NamedIn inNames[] = {
  {"Cross",   PadCross},   {"Circle",  PadCircle},
  {"Triangle",PadTriangle},{"Square",  PadSquare},
  {"L1",      PadL1},      {"R1",      PadR1},
  {"L2",      PadL2},      {"R2",      PadR2},
  {"L3",      PadL3},      {"R3",      PadR3},
  {"DUp",     PadDUp},     {"DDown",   PadDDown},
  {"DLeft",   PadDLeft},   {"DRight",  PadDRight},
  {"Options", PadOptions}, {"Touch",   PadTouch},
  {"LUp",     PadLUp},     {"LDown",   PadLDown},
  {"LLeft",   PadLLeft},   {"LRight",  PadLRight},
  };

struct NamedKey {
  const char*    name;
  Event::KeyType key;
  };

// Only the keys this game can actually use, and NOT a full keyboard: every name here is either bound
// in a stock Gothic.ini or hard-coded in an OpenGothic widget. A shorter table is a shorter list of
// things that can be misspelled.
const NamedKey keyNames[] = {
  {"A",Event::K_A},{"B",Event::K_B},{"C",Event::K_C},{"D",Event::K_D},{"E",Event::K_E},
  {"F",Event::K_F},{"G",Event::K_G},{"H",Event::K_H},{"I",Event::K_I},{"J",Event::K_J},
  {"K",Event::K_K},{"L",Event::K_L},{"M",Event::K_M},{"N",Event::K_N},{"O",Event::K_O},
  {"P",Event::K_P},{"Q",Event::K_Q},{"R",Event::K_R},{"S",Event::K_S},{"T",Event::K_T},
  {"U",Event::K_U},{"V",Event::K_V},{"W",Event::K_W},{"X",Event::K_X},{"Y",Event::K_Y},
  {"Z",Event::K_Z},
  {"0",Event::K_0},{"1",Event::K_1},{"2",Event::K_2},{"3",Event::K_3},{"4",Event::K_4},
  {"5",Event::K_5},{"6",Event::K_6},{"7",Event::K_7},{"8",Event::K_8},{"9",Event::K_9},
  {"Up",Event::K_Up},{"Down",Event::K_Down},{"Left",Event::K_Left},{"Right",Event::K_Right},
  {"Return",Event::K_Return},{"Escape",Event::K_ESCAPE},{"Space",Event::K_Space},
  {"Tab",Event::K_Tab},{"Back",Event::K_Back},{"Delete",Event::K_Delete},
  {"LCtrl",Event::K_LControl},{"LShift",Event::K_LShift},{"LAlt",Event::K_LAlt},
  {"RCtrl",Event::K_RControl},{"RShift",Event::K_RShift},{"RAlt",Event::K_RAlt},
  {"F1",Event::K_F1},{"F2",Event::K_F2},{"F3",Event::K_F3},{"F4",Event::K_F4},
  {"F5",Event::K_F5},{"F6",Event::K_F6},{"F7",Event::K_F7},{"F8",Event::K_F8},
  {"F9",Event::K_F9},{"F10",Event::K_F10},{"F11",Event::K_F11},{"F12",Event::K_F12},
  };

bool eqi(const char* a, const char* b) {
  for(;; ++a,++b) {
    const char ca = (*a>='A' && *a<='Z') ? char(*a-'A'+'a') : *a;
    const char cb = (*b>='A' && *b<='Z') ? char(*b-'A'+'a') : *b;
    if(ca!=cb)
      return false;
    if(ca=='\0')
      return true;
    }
  }

const char* keyName(Event::KeyType k) {
  for(auto& i:keyNames)
    if(i.key==k)
      return i.name;
  return "?";
  }

void trim(char*& s) {
  while(*s==' ' || *s=='\t')
    ++s;
  size_t n = std::strlen(s);
  while(n>0 && (s[n-1]==' ' || s[n-1]=='\t' || s[n-1]=='\r' || s[n-1]=='\n'))
    s[--n] = '\0';
  }

}

const char* Tempest::Detail::padInName(uint8_t in) {
  for(auto& i:inNames)
    if(i.in==in)
      return i.name;
  return "?";
  }

void PadMap::reset() {
  count = 0;
  auto add = [this](uint8_t in, uint8_t mod, PadTargetKind kind,
                    Event::KeyType key, Event::MouseButton btn, bool repeat) {
    if(count>=MaxBinds)
      return;
    PadBind& b = bind[count++];
    b.in = in; b.mod = mod; b.kind = kind; b.key = key; b.btn = btn; b.repeat = repeat;
    };
  auto key   = [&](uint8_t in, uint8_t mod, Event::KeyType k, bool rep=false) {
    add(in,mod,TgtKey,k,Event::ButtonNone,rep);
    };
  auto mouse = [&](uint8_t in, uint8_t mod, Event::MouseButton b) {
    add(in,mod,TgtMouse,Event::K_NoKey,b,false);
    };

  // ---- movement. The four keys are the SECONDARY bindings of a stock Gothic.ini
  // (keyUp=c800`1100`, keyDown=d000`1f00`, keyStrafeLeft=d300`1e00`, keyStrafeRight=d100`2000`), and
  // they are also what MenuRoot accepts for navigation. One set, every context.
  key(PadLUp,   ModNone,Event::K_W);
  key(PadLDown, ModNone,Event::K_S);
  key(PadLLeft, ModNone,Event::K_A);
  key(PadLRight,ModNone,Event::K_D);

  // ---- the two mouse buttons, which are the whole reason this approach works. Left is keyAction
  // (0x0c02) in the world and "activate the selected item" in every menu; right is keyParade (0x0d02)
  // in the world - the BLOCK - and "back" in every menu.
  mouse(PadCross, ModNone,Event::ButtonLeft);
  mouse(PadCircle,ModNone,Event::ButtonRight);

  // ---- the rest of the world, each targeting a key a stock ini already binds
  key(PadTriangle,ModNone,Event::K_Space);     // keyWeapon  3900
  key(PadSquare,  ModNone,Event::K_H);         // keyHeal    2300
  key(PadL2,      ModNone,Event::K_LAlt);      // keySMove   3800 - jump, and "take all" in the loot
  key(PadR2,      ModNone,Event::K_LControl);  // keyAction  1d00 - attack, beside Cross
  key(PadL3,      ModNone,Event::K_X);         // keySneak   2d00
  key(PadR3,      ModNone,Event::K_F);         // keyLookFP  2100
  key(PadTouch,   ModNone,Event::K_P);         // keyPotion  1900
  key(PadOptions, ModNone,Event::K_ESCAPE);

  // ---- the four screens. Repeat is off: opening the inventory twice is not what holding means.
  key(PadDUp,   ModNone,Event::K_Tab);         // keyInventory  0f00
  key(PadDDown, ModNone,Event::K_B);           // keyShowStatus 3000
  key(PadDLeft, ModNone,Event::K_N);           // keyShowLog    3100
  key(PadDRight,ModNone,Event::K_M);           // keyShowMap    3200

  // ---- L1: the eight spell slots. KeyCodec maps the number row in code, not through the ini, so
  // these are unreachable any other way - and the same keys assign a slot in the inventory.
  key(PadDUp,     ModL1,Event::K_3);
  key(PadDRight,  ModL1,Event::K_4);
  key(PadDDown,   ModL1,Event::K_5);
  key(PadDLeft,   ModL1,Event::K_6);
  key(PadTriangle,ModL1,Event::K_7);
  key(PadCircle,  ModL1,Event::K_8);
  key(PadCross,   ModL1,Event::K_9);
  key(PadSquare,  ModL1,Event::K_0);

  // ---- R1: choosing a weapon, which Triangle alone cannot do (it toggles the LAST one)
  key(PadTriangle,ModR1,Event::K_1);           // melee
  key(PadSquare,  ModR1,Event::K_2);           // bow
  key(PadDUp,     ModR1,Event::K_R);           // keyLook 1300 - look back
  // Walk on a BUTTON: it is a toggle in the game, and a toggle wants a press rather than a stick
  // position. walkZone drives it from deflection instead, and defaults off - see padPoll's walk block.
  key(PadDDown,   ModR1,Event::K_LShift);      // keySlow 2a00 - walk/run toggle

  // ---- L2 as a modifier as well as a jump: camera distance in the world, and the wheel is also
  // navigation in a menu and scrolling in the inventory.
  add(PadDUp,  ModL2,TgtWheelUp,  Event::K_NoKey,Event::ButtonNone,true);
  add(PadDDown,ModL2,TgtWheelDown,Event::K_NoKey,Event::ButtonNone,true);

  deadzone    = 0.35f;
  // OFF. See the walk block in ps4api.cpp's padPoll: Walk is a toggle in this game, so tying it to a
  // stick position means mirroring state that lives somewhere else and can change without us.
  walkZone    = 0.0f;
  strafeBias  = 1.6f;
  lookScale   = 45.0f;
  lookCurve   = 1.6f;
  lookInvertY = false;
  }

const PadBind* PadMap::find(uint8_t in, uint8_t mod) const {
  for(uint32_t i=0; i<count; ++i)
    if(bind[i].in==in && bind[i].mod==mod)
      return &bind[i];
  return nullptr;
  }

bool PadMap::load(const char* path, char* why, size_t whySize) {
  FILE* f = std::fopen(path,"rb");
  if(f==nullptr) {
    std::snprintf(why,whySize,"no file at %s",path);
    return false;
    }

  // Parsed into a scratch map, published only on success: a half-applied file would leave the pad in a
  // state no file describes.
  PadMap  next;
  next.reset();
  next.count = 0;                 // a file replaces the table rather than adding to it

  char    line[256] = {};
  uint32_t lineNo = 0, bad = 0;
  while(std::fgets(line,sizeof(line),f)!=nullptr) {
    ++lineNo;
    char* s = line;
    trim(s);
    if(*s=='\0' || *s=='#' || *s==';')
      continue;

    char* eq = std::strchr(s,'=');
    if(eq==nullptr) {
      if(bad==0)
        std::snprintf(why,whySize,"line %u has no '=': %s",lineNo,s);
      ++bad;
      continue;
      }
    *eq = '\0';
    char* lhs = s;
    char* rhs = eq+1;
    trim(lhs);
    trim(rhs);

    // the tunables
    if(eqi(lhs,"deadzone"))    { next.deadzone    = float(std::atof(rhs)); continue; }
    if(eqi(lhs,"walkZone"))    { next.walkZone    = float(std::atof(rhs)); continue; }
    if(eqi(lhs,"strafeBias"))  { next.strafeBias  = float(std::atof(rhs)); continue; }
    if(eqi(lhs,"lookScale"))   { next.lookScale   = float(std::atof(rhs)); continue; }
    if(eqi(lhs,"lookCurve"))   { next.lookCurve   = float(std::atof(rhs)); continue; }
    if(eqi(lhs,"lookInvertY")) { next.lookInvertY = (std::atoi(rhs)!=0);   continue; }

    // `repeat` is a trailing word on the value, so the common case stays one token
    bool  repeat = false;
    char* sp     = std::strchr(rhs,' ');
    if(sp==nullptr)
      sp = std::strchr(rhs,'\t');
    if(sp!=nullptr) {
      *sp = '\0';
      char* tail = sp+1;
      trim(tail);
      repeat = eqi(tail,"repeat");
      trim(rhs);
      }

    // MOD+INPUT on the left
    uint8_t mod = ModNone;
    for(;;) {
      char* plus = std::strchr(lhs,'+');
      if(plus==nullptr)
        break;
      *plus = '\0';
      char* m = lhs;
      trim(m);
      if(eqi(m,"L1"))      mod |= ModL1;
      else if(eqi(m,"R1")) mod |= ModR1;
      else if(eqi(m,"L2")) mod |= ModL2;
      else if(eqi(m,"R2")) mod |= ModR2;
      else {
        if(bad==0)
          std::snprintf(why,whySize,"line %u: '%s' is not a modifier (L1 R1 L2 R2)",lineNo,m);
        ++bad;
        }
      lhs = plus+1;
      trim(lhs);
      }

    uint8_t in = PadInCount;
    for(auto& i:inNames)
      if(eqi(lhs,i.name)) {
        in = i.in;
        break;
        }
    if(in==PadInCount) {
      if(bad==0)
        std::snprintf(why,whySize,"line %u: '%s' is not a pad input",lineNo,lhs);
      ++bad;
      continue;
      }

    PadBind b;
    b.in     = in;
    b.mod    = mod;
    b.repeat = repeat;
    if(eqi(rhs,"none")) {
      b.kind = TgtNone;
      }
    else if(eqi(rhs,"look")) {
      b.kind = TgtLook;
      }
    else if(eqi(rhs,"wheelUp")) {
      b.kind = TgtWheelUp;
      }
    else if(eqi(rhs,"wheelDown")) {
      b.kind = TgtWheelDown;
      }
    else if(eqi(rhs,"LMB")) {
      b.kind = TgtMouse; b.btn = Event::ButtonLeft;
      }
    else if(eqi(rhs,"RMB")) {
      b.kind = TgtMouse; b.btn = Event::ButtonRight;
      }
    else if(eqi(rhs,"MMB")) {
      b.kind = TgtMouse; b.btn = Event::ButtonMid;
      }
    else {
      for(auto& k:keyNames)
        if(eqi(rhs,k.name)) {
          b.kind = TgtKey; b.key = k.key;
          break;
          }
      if(b.kind!=TgtKey) {
        if(bad==0)
          std::snprintf(why,whySize,"line %u: '%s' is not a key or a target",lineNo,rhs);
        ++bad;
        continue;
        }
      }

    // Last one wins, so a file can restate a line without the earlier one lingering.
    bool replaced = false;
    for(uint32_t i=0; i<next.count; ++i)
      if(next.bind[i].in==in && next.bind[i].mod==mod) {
        next.bind[i] = b;
        replaced = true;
        break;
        }
    if(!replaced) {
      if(next.count>=MaxBinds) {
        if(bad==0)
          std::snprintf(why,whySize,"more than %u binds",uint32_t(MaxBinds));
        ++bad;
        continue;
        }
      next.bind[next.count++] = b;
      }
    }
  std::fclose(f);

  if(bad!=0) {
    // Refused whole. `why` already names the FIRST bad line, which is the one to fix; naming all of
    // them would bury it.
    char tail[64] = {};
    std::snprintf(tail,sizeof(tail)," (%u bad line(s))",bad);
    const size_t n = std::strlen(why);
    if(n+std::strlen(tail)<whySize)
      std::strcat(why,tail);
    return false;
    }
  if(next.count==0) {
    std::snprintf(why,whySize,"%s parsed but declares no bind",path);
    return false;
    }

  *this = next;
  return true;
  }

void PadMap::say(const char* origin) const {
  Log::i("pad: map from ",origin," - ",count," bind(s), deadzone ",deadzone,
         " walk<",walkZone==0.f ? 0.f : walkZone," strafeBias ",strafeBias,
         " lookScale ",lookScale," curve ",lookCurve,lookInvertY ? " invertY" : "");
  if(walkZone<=deadzone)
    Log::i("pad:   walk is OFF (walkZone is not above deadzone) - every deflection runs");
  for(uint32_t i=0; i<count; ++i) {
    const PadBind& b = bind[i];
    char lhs[48] = {};
    std::snprintf(lhs,sizeof(lhs),"%s%s%s%s%s",
                  (b.mod & ModL1)!=0 ? "L1+" : "",
                  (b.mod & ModR1)!=0 ? "R1+" : "",
                  (b.mod & ModL2)!=0 ? "L2+" : "",
                  (b.mod & ModR2)!=0 ? "R2+" : "",
                  padInName(b.in));
    const char* rhs = "none";
    switch(b.kind) {
      case TgtNone:      rhs = "none";      break;
      case TgtKey:       rhs = keyName(b.key); break;
      case TgtMouse:     rhs = (b.btn==Event::ButtonLeft)  ? "LMB" :
                               (b.btn==Event::ButtonRight) ? "RMB" : "MMB"; break;
      case TgtLook:      rhs = "look";      break;
      case TgtWheelUp:   rhs = "wheelUp";   break;
      case TgtWheelDown: rhs = "wheelDown"; break;
      }
    Log::i("pad:   ",lhs," = ",rhs,b.repeat ? "  repeat" : "");
    }
  }

#endif
