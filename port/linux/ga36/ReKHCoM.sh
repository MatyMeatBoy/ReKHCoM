#!/bin/sh
# Manual Ports entry for the GA36 Allwinner handhelds.
# The settings below are the ones measured on the test console (they were only on its hand-copied launcher
# until v2.15: the published ZIP ran without most of them).
ports=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P) || exit 1
game="$ports/rekhcomga36"
cd "$game" || exit 1

case "$(uname -m)" in
    armv7*|armv8*|aarch64|arm64) ;;
    *) echo 'ReKHCoM GA36 requires ARMv7 hard-float support.' >&2; exit 2 ;;
esac

export KHCOM_FBDEV="${KHCOM_FBDEV-/dev/fb0}"
if [ -n "$KHCOM_FBDEV" ] && { [ ! -r "$KHCOM_FBDEV" ] || [ ! -w "$KHCOM_FBDEV" ]; }; then
    printf 'ReKHCoM GA36: framebuffer %s is unavailable.\n' "$KHCOM_FBDEV" >&2
    exit 2
fi
export SDL_VIDEO_DRIVER="${SDL_VIDEO_DRIVER:-offscreen}"
export SDL_AUDIO_DRIVER="${SDL_AUDIO_DRIVER:-alsa}"
export KHCOM_FIXED_FULLSCREEN=1 KHCOM_FIXED_480P=1
export KHCOM_GA36_HUD_RAISE=1
export KHCOM_GA36_ALLMAP_SCALE="${KHCOM_GA36_ALLMAP_SCALE:-2}"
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
export KHCOM_CONFIG="fullscreen=1;view_mode=4;aspect=5;zoom=4;battle_zoom=4;filter=0;graphics_mode=2;hd_text=1;experimental_frame_skip=0${KHCOM_CONFIG:+;$KHCOM_CONFIG}"

unset KHCOM_FAST KHCOM_FRAMELOG KHCOM_AUDIOLOG KHCOM_TIMING KHCOM_FBDEV_PROFILE KHCOM_TRACE_MODES
# The PPU uses every core by default (log: "ppu: 4 cores"); KHCOM_PPU_THREADS=1 only to compare.
export KHCOM_PPU_STATIC_MOSAIC=1 KHCOM_PPU_MOSAIC_MARGINS=1
export KHCOM_PPU_LIBRARY_PAIR=1
export KHCOM_DARKSIDE_INDEX_SHORE=1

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

# fbcon can draw over the game's framebuffer. Disable its cursor only while
# this launcher owns the game process. Do not require elevated privileges.
cursor=/sys/class/graphics/fbcon/cursor_blink
cursor_mode=
if [ "$KHCOM_FBDEV" = /dev/fb0 ] && [ -r "$cursor" ] &&
    read -r cursor_before < "$cursor" && [ "$cursor_before" = 1 ]; then
    if [ -w "$cursor" ] && printf '0\n' > "$cursor"; then
        cursor_mode=blink
    elif read -r active_vt < /sys/class/tty/tty0/active; then
        case "$active_vt" in
            tty[0-9]|tty[0-9][0-9])
                cursor_vt="/dev/$active_vt"
                # DECTCEM on the Linux VT, never stdout or a terminal emulator.
                if [ -c "$cursor_vt" ] && [ -w "$cursor_vt" ] && printf '\033[?25l' > "$cursor_vt"; then
                    cursor_mode=visibility
                fi
                ;;
        esac
    fi
    if [ -z "$cursor_mode" ]; then
        printf '%s\n' 'ReKHCoM GA36: console cursor control unavailable.' >&2
    fi
fi

if [ -n "$cursor_mode" ]; then
    restore_cursor() {
        case "$cursor_mode" in
            blink) printf '%s\n' "$cursor_before" > "$cursor" ;;
            visibility) printf '\033[?25h' > "$cursor_vt" ;;
        esac
    }
    terminate_game() {
        if [ -n "$game_pid" ]; then
            kill -TERM "$game_pid" 2>/dev/null || :
            wait "$game_pid" 2>/dev/null || :
        fi
        exit "$1"
    }
    printf 'ReKHCoM GA36: console cursor suppressed (%s).\n' "$cursor_mode"
    game_pid=
    trap restore_cursor 0
    trap 'terminate_game 129' HUP
    trap 'terminate_game 130' INT
    trap 'terminate_game 143' TERM
    /bin/sh "$game/ReKHCoM.sh" --force32 "$@" &
    game_pid=$!
    wait "$game_pid"
    exit "$?"
fi

exec /bin/sh "$game/ReKHCoM.sh" --force32 "$@"
