/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __DISPLAY_PROTOCOL_H__
#define __DISPLAY_PROTOCOL_H__

// Between the server and the service that owns the virtual display.
//
// The server connects to the pipe and sends sizes, such as "1280x720". The
// service answers with "ok " and the instance id of the display adapter when
// there is a display that has this size in its list, or with "error " and a
// reason. The display is gone again when the connection is closed, however
// that happens.

#define DISPLAY_PIPE L"\\\\.\\pipe\\LionRemoteDisplay"

#define DISPLAY_MIN 200
#define DISPLAY_MAX_WIDTH 7680
#define DISPLAY_MAX_HEIGHT 4320

#endif
