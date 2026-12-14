#include "gaming_mode.h"

/* See gaming_mode.h. Tiles launch through the existing
   FisixOS app path (gui_open_app_public / lvgl_apps_show),
   so every tile here is a real installed app, not a mock. */
static const gaming_tile_t gaming_tile_list[GAMING_TILE_COUNT] = {
    { "Games",   "GAMES",       0x008272 },
    { "Pong",    "PONG",        0x038387 },
    { "Mines",   "MINESWEEPER", 0xCA5010 },
    { "Snake",   "SNAKE",       0x107C10 },
    { "Clipong", "CLIPONG",     0x008272 },
    { "Files",   "FILES",       0x107C10 },
    { "Terminal","TERMINAL",    0x0078D7 },
    { "Desktop", "DESKTOP",     0x69797E },
};

const gaming_tile_t *gaming_tiles(void)
{
    return gaming_tile_list;
}

void gaming_enter(gaming_state_t *st, amd_zseries_chip_t chip)
{
    if (!st) return;
    st->active = 1;
    st->selected = 0;
    st->chip = chip;
    st->prev_buttons = 0;
    st->prev_hat = -1;
    st->stick_latched_x = 0;
    st->stick_latched_y = 0;
}

void gaming_exit(gaming_state_t *st)
{
    if (st) st->active = 0;
}

int gaming_should_auto_enter(amd_zseries_chip_t chip)
{
    return amd_zseries_gaming_auto_enter(chip);
}

void gaming_move(gaming_state_t *st, int dx, int dy)
{
    int col, row, rows;
    if (!st || !st->active) return;
    rows = (GAMING_TILE_COUNT + GAMING_COLUMNS - 1) / GAMING_COLUMNS;
    col = st->selected % GAMING_COLUMNS;
    row = st->selected / GAMING_COLUMNS;
    col += dx;
    row += dy;
    if (col < 0) col = 0;
    if (col >= GAMING_COLUMNS) col = GAMING_COLUMNS - 1;
    if (row < 0) row = 0;
    if (row >= rows) row = rows - 1;
    st->selected = row * GAMING_COLUMNS + col;
    if (st->selected >= GAMING_TILE_COUNT)
        st->selected = GAMING_TILE_COUNT - 1;
}

static gaming_action_t activate_selected(gaming_state_t *st)
{
    const gaming_tile_t *tile = &gaming_tile_list[st->selected];
    /* "DESKTOP" is the exit tile, not an app name. */
    if (tile->app[0] == 'D' && tile->app[1] == 'E' &&
        tile->app[2] == 'S' && tile->app[3] == 'K')
        return GAMING_ACTION_EXIT;
    return GAMING_ACTION_LAUNCH;
}

gaming_action_t gaming_activate_tile(gaming_state_t *st, int index)
{
    if (!st || !st->active) return GAMING_ACTION_NONE;
    if (index < 0 || index >= GAMING_TILE_COUNT)
        return GAMING_ACTION_NONE;
    st->selected = index;
    return activate_selected(st);
}

gaming_action_t gaming_gamepad(gaming_state_t *st, uint32_t buttons,
                               int hat, int stick_x, int stick_y)
{
    uint32_t pressed;
    if (!st || !st->active) return GAMING_ACTION_NONE;
    pressed = buttons & ~st->prev_buttons;
    st->prev_buttons = buttons;

    /* D-pad (hat): act on change into a direction, so holding
       a direction moves once. Diagonals move both axes. */
    if (hat != st->prev_hat) {
        int dx = 0, dy = 0;
        st->prev_hat = hat;
        if (hat == 0 || hat == 1 || hat == 7) dy = -1;
        if (hat == 3 || hat == 4 || hat == 5) dy = 1;
        if (hat == 1 || hat == 2 || hat == 3) dx = 1;
        if (hat == 5 || hat == 6 || hat == 7) dx = -1;
        if (dx || dy) gaming_move(st, dx, dy);
    }

    /* Left stick: past 50% moves once, must recentre below
       25% before it can move again on that axis. */
    if (stick_x > 50 && !st->stick_latched_x) {
        gaming_move(st, 1, 0);
        st->stick_latched_x = 1;
    } else if (stick_x < -50 && !st->stick_latched_x) {
        gaming_move(st, -1, 0);
        st->stick_latched_x = 1;
    } else if (stick_x > -25 && stick_x < 25) {
        st->stick_latched_x = 0;
    }
    if (stick_y > 50 && !st->stick_latched_y) {
        gaming_move(st, 0, 1);
        st->stick_latched_y = 1;
    } else if (stick_y < -50 && !st->stick_latched_y) {
        gaming_move(st, 0, -1);
        st->stick_latched_y = 1;
    } else if (stick_y > -25 && stick_y < 25) {
        st->stick_latched_y = 0;
    }

    if (pressed & 0x2u) return GAMING_ACTION_EXIT;   /* B */
    if (pressed & 0x1u) return activate_selected(st); /* A */
    return GAMING_ACTION_NONE;
}

gaming_action_t gaming_key(gaming_state_t *st, gaming_key_t key)
{
    if (!st || !st->active) return GAMING_ACTION_NONE;
    switch (key) {
    case GAMING_KEY_UP: gaming_move(st, 0, -1); break;
    case GAMING_KEY_DOWN: gaming_move(st, 0, 1); break;
    case GAMING_KEY_LEFT: gaming_move(st, -1, 0); break;
    case GAMING_KEY_RIGHT: gaming_move(st, 1, 0); break;
    case GAMING_KEY_ENTER: return activate_selected(st);
    case GAMING_KEY_ESC: return GAMING_ACTION_EXIT;
    default: break;
    }
    return GAMING_ACTION_NONE;
}
