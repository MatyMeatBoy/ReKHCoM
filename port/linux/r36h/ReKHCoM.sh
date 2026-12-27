#!/bin/sh
# Ports entry for the R36H/R36S with dArkOS (32-bit game in rekhcomr36s32/). This is the installed launcher: keep it
# here, and every KHCOM_ name in it known to the sources (port/tools/test_launcher_env.py).
ports=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P) || exit 1
game="$ports/rekhcomr36s32"
cd "$game" || exit 1

# --- R36S / ArkOS: SDL gamepad map (PortMaster when present, else the firmware's db) ---
for controlfolder in /opt/system/Tools/PortMaster /opt/tools/PortMaster \
    "${XDG_DATA_HOME:-$HOME/.local/share}/PortMaster" "$ports/PortMaster" \
    /roms/ports/PortMaster /roms2/ports/PortMaster; do
    [ -r "$controlfolder/control.txt" ] || continue
    . "$controlfolder/control.txt"
    command -v get_controls >/dev/null 2>&1 && get_controls
    if [ -z "${SDL_GAMECONTROLLERCONFIG:-}" ] && [ -n "${sdl_controllerconfig:-}" ]; then
        export SDL_GAMECONTROLLERCONFIG="$sdl_controllerconfig"
    fi
    break
done
if [ -z "${SDL_GAMECONTROLLERCONFIG:-}" ] && [ -z "${SDL_GAMECONTROLLERCONFIG_FILE:-}" ]; then
    for db in "$game/gamecontrollerdb.txt" /opt/inttools/gamecontrollerdb.txt \
        /roms/ports/PortMaster/gamecontrollerdb.txt /roms2/ports/PortMaster/gamecontrollerdb.txt; do
        [ -r "$db" ] && { export SDL_GAMECONTROLLERCONFIG_FILE="$db"; break; }
    done
fi
# --- end R36S ---

case "$(uname -m)" in
    armv7*|armv8*|aarch64|arm64) ;;
    *) echo 'ReKHCoM R36S requires ARMv7 hard-float support.' >&2; exit 2 ;;
esac

export KHCOM_FBDEV="${KHCOM_FBDEV-/dev/fb0}"
if [ -n "$KHCOM_FBDEV" ] && { [ ! -r "$KHCOM_FBDEV" ] || [ ! -w "$KHCOM_FBDEV" ]; }; then
    printf 'ReKHCoM R36S: framebuffer %s is unavailable.\n' "$KHCOM_FBDEV" >&2
    exit 2
fi
export SDL_VIDEO_DRIVER="${SDL_VIDEO_DRIVER:-offscreen}"
export SDL_AUDIO_DRIVER="${SDL_AUDIO_DRIVER:-alsa}"
export KHCOM_FIXED_FULLSCREEN=1 KHCOM_FIXED_480P=1
export KHCOM_GA36_HUD_RAISE=1
export KHCOM_PPU_NEON_NARROW_COMPOSE=1 KHCOM_GA36_MENU_43_BANDS=1 KHCOM_GA36_SKIP_EMPTY_JOURNAL_SIDES=1 KHCOM_FBDEV_SPARSE_FRACTIONAL=1 KHCOM_PPU_SPOTLIGHT_TILE_RUNS=1 KHCOM_FBDEV_WORLDINSPECT_FIT=1 KHCOM_GA36_SKIP_WORLDINSPECT_SIDES=1 KHCOM_PPU_SPOTLIGHT_BG0_RUNS=1 KHCOM_PPU_SPOTLIGHT_TRIM_MARGINS=1 KHCOM_PPU_SPOTLIGHT_OVERLAY_FAST=1 KHCOM_PPU_SPOTLIGHT_BG0_EDGES=1 KHCOM_PPU_SPOTLIGHT_CLEAR_ROWS=1 KHCOM_PPU_WORLDINSPECT_BACKGROUND_VECTOR=1 KHCOM_GA36_WORLDINSPECT_BLUR_COVER=1 KHCOM_PSG_SKIP_UNROUTED_WAVE=1 KHCOM_PPU_MAPINSPECT_OPAQUE_VECTOR=1 KHCOM_FBDEV_JOURNAL_FIT=1 KHCOM_PPU_JOURNAL_CENTRAL_VECTOR=1 KHCOM_FBDEV_OVERLAY_240_RUNS=1
export KHCOM_PPU_MENU_HEADER_PARALLEL=1 KHCOM_PPU_NEON_TEXT_COVERAGE=1 KHCOM_PPU_TEXT_BUCKETS=1
export KHCOM_FBDEV_DIRECT_WORLD_GLYPHS=1 KHCOM_FAST_MENU_HEADER_PICK=1
export KHCOM_FBDEV_CLIPPED_GLYPHS=1 KHCOM_FBDEV_FRACTIONAL_OVERLAY=1
export KHCOM_WORLDSELECT_TUTORIAL_TILE_RESERVE=1 KHCOM_UI_FAST_ART=1 KHCOM_GA36_OPTIONS_2X=1
export KHCOM_FBDEV_NATIVE_OVERLAY_2X=1
export KHCOM_FBDEV_DIRECT_BLUR=1 KHCOM_BLUR_PARTIAL_INTERPOLATION=1
export KHCOM_FBDEV_CLIP_OVERLAY=1 KHCOM_FBDEV_TIGHT_OVERLAY=1 KHCOM_FBDEV_NATIVE_OVERLAY=1
export KHCOM_PPU_FUSE_PICTURE_BOTTOM=1 KHCOM_PPU_FUSE_ALL_ROWS=1
export KHCOM_FBDEV_ASYNC_COPY=1 KHCOM_PPU_NEON_OPAQUE_COMPOSE=1
export KHCOM_PPU_NEON_SCREEN_COMPOSE=1 KHCOM_FBDEV_DIRECT_GLYPHS=1
export KHCOM_PPU_TRANSPARENT_BG_MARGINS=1
export KHCOM_FBDEV_DEFER_BASE_UPLOAD=1 KHCOM_PSG_REUSE_INTEGRAL=1
export KHCOM_TALL_FIT="${KHCOM_TALL_FIT:-0}"
export KHCOM_CONFIG="fullscreen=1;view_mode=4;aspect=5;zoom=4;battle_zoom=4;filter=0${KHCOM_CONFIG:+;$KHCOM_CONFIG}"

export KHCOM_PPU_THREADS=4 KHCOM_PPU_INNER=1
export KHCOM_HD_DECK_CARDS=1 # the deck's menus with the HD cards too
export KHCOM_KMS_HZ=0 # never touch the panel clock: the game takes the panel's own mode nearest 60 Hz
export KHCOM_KMS_TINT="${KHCOM_KMS_TINT-0.93,0.97,1}"
export KHCOM_PPU_STATIC_MOSAIC=1 KHCOM_PPU_MOSAIC_MARGINS=1 KHCOM_PPU_TEXT_MOSAIC_RUNS=1 KHCOM_PPU_MOSAIC_SCROLL_DMA=1
export KHCOM_PPU_LIBRARY_PAIR=1
export KHCOM_DARKSIDE_INDEX_SHORE=1
export KHCOM_CONFIG="$KHCOM_CONFIG;graphics_mode=2;hd_text=1;experimental_frame_skip=0"

# v0.6
export KHCOM_AUDIO_REFILL=1
export KHCOM_AUDIO_RESCUE_SKIP=4
export KHCOM_AUDIO_TARGET_FRAMES=6
export KHCOM_FBDEV_2X_ROWCOPY=1
export KHCOM_FBDEV_FIT_NEON=1
export KHCOM_FBDEV_FIT_ROWCOPY=1
export KHCOM_FBDEV_OVERLAY_ROW_GROUPS=1
export KHCOM_FBDEV_PARALLEL_PRESENT=1
export KHCOM_FBDEV_SPARSE_RUNS=1
export KHCOM_GA36_BATTLE_COVER=1
export KHCOM_GA36_ENEMY_RAISE=-3
export KHCOM_GA36_HAND_RAISE=6
export KHCOM_GA36_JOURNAL_LIGHT_BASE=1
export KHCOM_GA36_MENU_43_BANDS=1
export KHCOM_GA36_MENU_43_EXTEND=1
export KHCOM_GA36_MENU_FIT=1
export KHCOM_GA36_MENU_FIT_BAND_CLEAR=1
export KHCOM_GA36_MENU_FIT_LAZY_UPLOAD=1
export KHCOM_GA36_MENU_FIT_SKIP_COVERED=1
export KHCOM_PPU_BG_PLAIN_ROWS=1
export KHCOM_PPU_HEADER_GONE_PARALLEL=1
export KHCOM_PPU_JOURNAL_PAGE_VECTOR=1
export KHCOM_PPU_MENU_BG_COPY=1
export KHCOM_PPU_MENU_BG_VECTOR=1
export KHCOM_PPU_NARROW_PLAIN_VECTOR=1
export KHCOM_PPU_NARROW_SECOND_VECTOR=1
export KHCOM_PPU_NARROW_SIDE_FILL=1
export KHCOM_PPU_NEON_EFFECT_COMPOSE=1
export KHCOM_PPU_OBJ_ROW_RUNS=1
export KHCOM_PPU_SPOTLIGHT_SKIP_MARGINS=1
export KHCOM_PPU_TEXT_NEON=1
export KHCOM_SAVE_ASYNC=1

# v0.8
export KHCOM_GA36_ALLMAP_ANCHOR=1
export KHCOM_GA36_LEVELUP_FLAT=1
# the HD HUD option (off by default) is offered only with its files in hd/sprites
export KHCOM_HD_HUD_PACK=1

# v0.12
export KHCOM_GA36_ALLMAP_SCALE="${KHCOM_GA36_ALLMAP_SCALE:-2}"
export KHCOM_PPU_NEON_NARROW_COMPOSE=1

# R36H 5.10: si KMS no arranca, el respaldo fbdev necesita fb0 conectado al panel tras EmulationStation
# Con el nucleo marcado por un fallo (bits 128 y 512) esa llamada se queda colgada hasta reiniciar: ni se hace ni se abre.
read -r tainted < /proc/sys/kernel/tainted 2>/dev/null || tainted=0
if [ $((tainted & 640)) != 0 ]; then
    echo "ReKHCoM: the console's kernel reported a fault ($tainted): restart the console before playing." >&2
    exit 3
fi
if [ "$(cat /sys/class/graphics/fb0/name 2>/dev/null)" = rockchipdrmfb ]; then
    python3 -c 'import fcntl, os; fd = os.open("/dev/fb0", os.O_RDWR); fcntl.ioctl(fd, 0x4611, 0)' 2>/dev/null || :
fi

# The text console's cursor is drawn over /dev/fb0: hidden on the console that is on screen (not on this script's
# output) while the game runs, and shown again however the game ends. EmulationStation is not touched.
say_vt() {
    [ -n "$vt" ] || return 1
    { printf '%b' "$1" > "$vt"; } 2>/dev/null || printf '%b' "$1" | sudo -n tee "$vt" >/dev/null 2>&1
}
vt=
if read -r active_vt < /sys/class/tty/tty0/active 2>/dev/null; then
    case "$active_vt" in tty[0-9]|tty[0-9][0-9]) vt="/dev/$active_vt" ;; esac
fi
game_pid=
stop_game() {
    trap '' HUP INT TERM
    game_pid=${game_pid:-$!}
    if [ -n "$game_pid" ]; then
        kill -TERM "$game_pid" 2>/dev/null
        # it gives the screen back and leaves in under a second; forced only if it hangs
        i=0
        while [ $i -lt 60 ] && kill -0 "$game_pid" 2>/dev/null; do sleep 0.5; i=$((i + 1)); done
        [ $i -lt 60 ] || kill -KILL "$game_pid" 2>/dev/null
        wait "$game_pid" 2>/dev/null
    fi
    exit "$1"
}
trap 'stop_game 129' HUP
trap 'stop_game 130' INT
trap 'stop_game 143' TERM
trap 'say_vt "\033[?25h"' 0
say_vt '\033[?25l' || echo 'ReKHCoM: the console cursor could not be hidden.' >&2
/bin/sh "$game/ReKHCoM.sh" --force32 "$@" &
game_pid=$!
wait "$game_pid"
exit "$?"
