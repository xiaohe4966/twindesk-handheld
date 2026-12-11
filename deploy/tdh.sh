#!/bin/bash
# TwinDesk 遥控：连接 Mac 上的 TwinDesk，摇杆当鼠标、按键当键盘。

GAMEDIR="/roms/ports/tdh"
cd "$GAMEDIR" || exit 1
chmod +x "$GAMEDIR/tdh" 2>/dev/null

export HOME="$GAMEDIR"
export LD_LIBRARY_PATH="$GAMEDIR:$LD_LIBRARY_PATH"
export SDL_VIDEODRIVER=kmsdrm
export SDL_VIDEO_EGL_DRIVER=libEGL.so
export SDL_VIDEO_GL_DRIVER=libGLESv2.so
export SDL_AUDIODRIVER=dummy
export MESA_GL_VERSION_OVERRIDE=2.1
export MESA_GLES_VERSION_OVERRIDE=2.0
export TDH_DEBUG=1

echo "== tdh start $(date) ==" > "$GAMEDIR/stdout.log"
exec "$GAMEDIR/tdh" >> "$GAMEDIR/stdout.log" 2>&1
