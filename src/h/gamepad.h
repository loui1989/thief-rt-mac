#ifndef __GAMEPAD_H
#define __GAMEPAD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GAMEPAD_MAX_CONTROLLERS 4

typedef enum eGamepadButton
{
   kGamepadButtonA = 0,
   kGamepadButtonB,
   kGamepadButtonX,
   kGamepadButtonY,
   kGamepadButtonLeftShoulder,
   kGamepadButtonRightShoulder,
   kGamepadButtonView,
   kGamepadButtonMenu,
   kGamepadButtonLeftStick,
   kGamepadButtonRightStick,
   kGamepadButtonDpadUp,
   kGamepadButtonDpadDown,
   kGamepadButtonDpadLeft,
   kGamepadButtonDpadRight,
   kGamepadButtonLeftTrigger,
   kGamepadButtonRightTrigger,
   kGamepadButtonTouchLeanForward,
   kGamepadButtonTouchClearWeapon,
   kGamepadButtonTouchDropItem,
   kGamepadButtonTouchCycleWeapon,
   kGamepadButtonTouchCycleItem,
   // Logical buttons synthesized by the shared controller action layer.
   // Backends never set these bits directly.
   kGamepadButtonWeaponToggle,
   kGamepadButtonDropItem,
   kGamepadButtonSpeedToggle,
   kGamepadButtonQuickSave,
   kGamepadButtonQuickLoad,
   kGamepadButtonConsole,
   kGamepadButtonCount
} eGamepadButton;

typedef struct sGamepadState
{
   int connected;
   unsigned controller_index;
   unsigned packet_number;

   uint32_t buttons;
   uint32_t buttons_pressed;
   uint32_t buttons_released;

   float left_x;
   float left_y;
   float right_x;
   float right_y;
   float left_trigger;
   float right_trigger;
} sGamepadState;

int GamepadInit(void);
void GamepadTerm(void);
void GamepadUpdate(void);
const sGamepadState *GamepadGetState(unsigned index);
unsigned GamepadGetActiveIndex(void);
unsigned GamepadGetLastInputIndex(void);
void GamepadNotifyInput(unsigned index);
int GamepadOwnsInput(void);
const char *GamepadGetBackendName(void);

void GamepadSetActive(int active);
void GamepadSetRumble(unsigned index, float low, float high);
void GamepadStopAllRumble(void);

// The menus' controller options (the Remastered's Controls page): the
// sticks' dead zones (0..1 of the throw), the sticks swapped, rumble on and
// how strong (0..1)
void GamepadSetMenuOptions(float left_deadzone, float right_deadzone, int swap_sticks, int rumble,
                           float rumble_scale);

#ifdef __cplusplus
}
#endif

#endif
