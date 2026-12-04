#ifndef OVERLAY_H
#define OVERLAY_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define OVERLAY_POLL_MS 2000u

HWND overlay_create(HINSTANCE inst);

#endif
