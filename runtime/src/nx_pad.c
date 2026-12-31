// Controls for guest programs: controller, touch screen and the system's software keyboard, by name through LX_HOST_SYMBOL.
#include <string.h>
#include <switch.h>
#include "lx.h"

struct nx_pad {
    uint64_t buttons;           // HidNpadButton
    float lx, ly, rx, ry;       // -1..1, up is positive
    uint32_t flags;             // 1 = the system wants the program to end, 2 = docked, 4 = in focus
    uint32_t touches;
    struct { uint32_t id; float x, y; } touch[2];   // 0..1
};

int nx_pad(struct nx_pad *p) {
    static PadState pad;
    static bool ready, ending;
    if (!ready) {
        padConfigureInput(1, HidNpadStyleSet_NpadStandard);
        padInitializeAny(&pad);
        hidInitializeTouchScreen();
        ready = true;
    }
    if (!ending && !appletMainLoop()) ending = true;
    padUpdate(&pad);
    HidAnalogStickState l = padGetStickPos(&pad, 0), r = padGetStickPos(&pad, 1);
    HidTouchScreenState t = {0};
    memset(p, 0, sizeof *p);
    p->buttons = padGetButtons(&pad);
    p->lx = l.x / (float)JOYSTICK_MAX; p->ly = l.y / (float)JOYSTICK_MAX;
    p->rx = r.x / (float)JOYSTICK_MAX; p->ry = r.y / (float)JOYSTICK_MAX;
    p->flags = ending | (appletGetOperationMode() == AppletOperationMode_Console) << 1 | (appletGetFocusState() == AppletFocusState_InFocus) << 2;
    if (hidGetTouchScreenStates(&t, 1)) {
        p->touches = t.count > 2 ? 2 : t.count;
        for (uint32_t i = 0; i < p->touches; i++) {
            p->touch[i].id = t.touches[i].finger_id;
            p->touch[i].x = t.touches[i].x / 1280.0f;
            p->touch[i].y = t.touches[i].y / 720.0f;
        }
    }
    return 0;
}

int nx_keyboard(const char *initial, char *out, size_t size) {   // blocks; the length of the text, or -1 if it was cancelled
    SwkbdConfig kb;
    if (R_FAILED(swkbdCreate(&kb, 0))) return -1;
    swkbdConfigMakePresetDefault(&kb);
    swkbdConfigSetInitialText(&kb, initial);
    swkbdConfigSetStringLenMax(&kb, 500);
    Result rc = swkbdShow(&kb, out, size);
    swkbdClose(&kb);
    return R_FAILED(rc) ? -1 : (int)strlen(out);
}
