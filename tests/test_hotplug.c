/* Standalone SDL3 test. Run without physical joysticks attached. */
#include "inputmap.h"
#include <assert.h>

int main(void)
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.naxes = 2;
    desc.nbuttons = 1;
    assert(SDL_Init(SDL_INIT_JOYSTICK));
    im_refresh_stick();
    if (g_im_dev.joy) {
        SDL_CloseJoystick(g_im_dev.joy);
        SDL_Quit();
        puts("Skipping hotplug test with a joystick attached");
        return 77;
    }
    SDL_JoystickID first = SDL_AttachVirtualJoystick(&desc);
    assert(first);
    im_refresh_stick();
    assert(SDL_GetJoystickID(g_im_dev.joy) == first);
    assert(SDL_SetJoystickVirtualAxis(g_im_dev.joy, 0, 32767));
    SDL_UpdateJoysticks();
    im_dos_poll_stick(1, 0);
    assert(g_im_dos_stick.value[0] > 0);
    assert(im_stick_shape(0, 1) == 1);

    SDL_JoystickID second = SDL_AttachVirtualJoystick(&desc);
    assert(second);
    im_refresh_stick();
    assert(SDL_GetJoystickID(g_im_dev.joy) == first);
    assert(g_im_dos_stick.value[0] > 0);
    assert(SDL_DetachVirtualJoystick(first));
    im_refresh_stick();
    assert(SDL_GetJoystickID(g_im_dev.joy) == second);
    assert(g_im_dos_stick.value[0] == 0);
    assert(im_stick_shape(0, 0) == 0);
    assert(SDL_DetachVirtualJoystick(second));
    im_refresh_stick();
    assert(!g_im_dev.joy);
    SDL_Quit();
    puts("Joystick hotplug checks passed");
    return 0;
}
