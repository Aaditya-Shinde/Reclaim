#include <pebble.h>
#include <time.h>

static Window *s_window;
static Layer *s_canvas_layer;      // progress bar, cancel button, cancel glyph
static TextLayer *s_header_layer;  // "RECLAIM" / "CANCELLED"
static TextLayer *s_timer_layer;   // large countdown readout
static TextLayer *s_settings_layer; // centered "Settings" while config is open

// UI geometry (computed once in window_load from the screen bounds).
static GRect s_bar_rect;
static GPoint s_screen_center;
static GPoint s_cancel_center;
static uint16_t s_cancel_radius;

// Timers
static AppTimer *s_tick_timer;        // 1-second repeating countdown
static AppTimer *s_auto_bg_timer;     // 3s after load -> return to watchface
static AppTimer *s_close_timer;       // 3s after cancel -> close app completely

// State
static uint32_t s_duration_sec;       // total timer length (seconds)
static uint32_t s_remaining_sec;      // time left (seconds)
static time_t s_end_time;             // wall-clock deadline for background resume
static bool s_running;                // timer actively counting down
static bool s_cancelled;              // user pressed down to cancel
static bool s_closing;                // app is terminating
static bool s_settings_mode;          // companion app settings page is open
static bool s_auto_started_timer;     // fresh timer started by this launch
static bool s_window_on_stack;        // whether our window is currently visible
static bool s_ui_ready;               // whether window layers are currently created

// Persistent storage keys
#define PERSIST_KEY_DURATION 1
#define PERSIST_KEY_TIMER_STATE 2

// Default timer duration (seconds). Configurable via app settings.
#define DEFAULT_DURATION_SEC (10) //PLACEHOLDER

#define AUTO_BG_MS 3000
#define CLOSE_AFTER_CANCEL_MS 3000
#define CANCEL_MARGIN 16

typedef struct {
  int32_t end_time;
  uint8_t active;
} SavedTimerState;

static void save_timer_state(time_t end_time, bool active) {
  SavedTimerState state = {
    .end_time = (int32_t)end_time,
    .active = active ? 1 : 0,
  };
  persist_write_data(PERSIST_KEY_TIMER_STATE, &state, sizeof(state));
}

static void clear_timer_state(void) {
  persist_delete(PERSIST_KEY_TIMER_STATE);
}

static void stop_timer_handle(AppTimer **timer) {
  if (*timer) {
    app_timer_cancel(*timer);
    *timer = NULL;
  }
}

static void stop_all_timers(void) {
  stop_timer_handle(&s_tick_timer);
  stop_timer_handle(&s_auto_bg_timer);
  stop_timer_handle(&s_close_timer);
}

static void sync_remaining_from_clock(void) {
  if (!s_running || s_cancelled) {
    return;
  }
  time_t now = time(NULL);
  if (now >= s_end_time) {
    s_remaining_sec = 0;
  } else {
    s_remaining_sec = (uint32_t)(s_end_time - now);
  }
}

static bool background_timer_running(void) {
  sync_remaining_from_clock();
  return s_running && !s_cancelled && !s_closing && s_remaining_sec > 0;
}

// Cancel button: circle with an "x", aligned with the down button.
static void draw_cancel_button(GContext *ctx) {
  graphics_context_set_fill_color(ctx, COLOR_FALLBACK(GColorDarkGray, GColorLightGray));
  graphics_fill_circle(ctx, s_cancel_center, s_cancel_radius);
  graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(GColorWhite, GColorBlack));
  graphics_context_set_stroke_width(ctx, 3);
  int r = s_cancel_radius - 6;
  graphics_draw_line(ctx, GPoint(s_cancel_center.x - r, s_cancel_center.y - r),
                          GPoint(s_cancel_center.x + r, s_cancel_center.y + r));
  graphics_draw_line(ctx, GPoint(s_cancel_center.x + r, s_cancel_center.y - r),
                          GPoint(s_cancel_center.x - r, s_cancel_center.y + r));
}

// Draws the progress bar, cancel button and the big cancel glyph.
static void canvas_update_proc(Layer *layer, GContext *ctx) {
  graphics_context_set_antialiased(ctx, true);

  if (s_cancelled) {
    // Cancel state: a large "X" in the middle of the screen, no timer.
    int arm = (s_screen_center.x < s_screen_center.y ? s_screen_center.x : s_screen_center.y) / 4;
    graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(GColorWhite, GColorBlack));
    graphics_context_set_stroke_width(ctx, 8);
    graphics_draw_line(ctx, GPoint(s_screen_center.x - arm, s_screen_center.y - arm),
                            GPoint(s_screen_center.x + arm, s_screen_center.y + arm));
    graphics_draw_line(ctx, GPoint(s_screen_center.x + arm, s_screen_center.y - arm),
                            GPoint(s_screen_center.x - arm, s_screen_center.y + arm));
    return;
  }

  if (!s_settings_mode) {
    // Progress bar track.
    uint16_t radius = s_bar_rect.size.h / 2;
    graphics_context_set_fill_color(ctx, COLOR_FALLBACK(GColorDarkGray, GColorDarkGray));
    graphics_fill_rect(ctx, s_bar_rect, radius, GCornersAll);

    // Progress bar fill: the remaining fraction of the configured duration.
    if (s_running && s_duration_sec > 0 && s_remaining_sec > 0) {
      uint32_t clamped = s_remaining_sec > s_duration_sec ? s_duration_sec : s_remaining_sec;
      int fill_w = (s_bar_rect.size.w * (int)clamped) / (int)s_duration_sec;
      if (fill_w > 0) {
        uint16_t fill_radius = (fill_w < 2 * radius) ? (uint16_t)(fill_w / 2) : radius;
        GRect fill_rect = GRect(s_bar_rect.origin.x, s_bar_rect.origin.y, (int16_t)fill_w, s_bar_rect.size.h);
        graphics_context_set_fill_color(ctx, COLOR_FALLBACK(GColorMediumAquamarine, GColorWhite));
        graphics_fill_rect(ctx, fill_rect, fill_radius, GCornersAll);
      }
    }
  }

  draw_cancel_button(ctx);
}

static void update_display(void) {
  if (!s_ui_ready || !s_window || !s_canvas_layer || !s_header_layer || !s_timer_layer || !s_settings_layer) {
    return;
  }

  if (s_cancelled) {
    // Redshifted cancel state: no timer, "CANCELLED" header, big X on the canvas.
    layer_set_hidden(text_layer_get_layer(s_settings_layer), true);
    layer_set_hidden(text_layer_get_layer(s_header_layer), false);
    layer_set_hidden(text_layer_get_layer(s_timer_layer), false);
    window_set_background_color(s_window, COLOR_FALLBACK(GColorDarkCandyAppleRed, GColorWhite));
    text_layer_set_text_color(s_header_layer, COLOR_FALLBACK(GColorWhite, GColorBlack));
    text_layer_set_text(s_header_layer, "CANCELLED");
    text_layer_set_text(s_timer_layer, "");
  } else if (s_settings_mode) {
    // Settings-only screen: centered "Settings" and the cancel button.
    window_set_background_color(s_window, GColorBlack);
    layer_set_hidden(text_layer_get_layer(s_header_layer), true);
    layer_set_hidden(text_layer_get_layer(s_timer_layer), true);
    layer_set_hidden(text_layer_get_layer(s_settings_layer), false);
  } else {
    window_set_background_color(s_window, GColorBlack);
    layer_set_hidden(text_layer_get_layer(s_settings_layer), true);
    layer_set_hidden(text_layer_get_layer(s_header_layer), false);
    layer_set_hidden(text_layer_get_layer(s_timer_layer), false);
    text_layer_set_text_color(s_header_layer, COLOR_FALLBACK(GColorMediumAquamarine, GColorWhite));
    text_layer_set_text(s_header_layer, "RECLAIM");

    if (!s_running) {
      text_layer_set_text(s_timer_layer, "00:00");
    } else {
      sync_remaining_from_clock();
      uint32_t minutes = s_remaining_sec / 60;
      uint32_t seconds = s_remaining_sec % 60;
      static char buffer[12];
      snprintf(buffer, sizeof(buffer), "%02lu:%02lu",
               (unsigned long)minutes, (unsigned long)seconds);
      text_layer_set_text(s_timer_layer, buffer);
    }
  }

  layer_mark_dirty(s_canvas_layer);
}

static void exit_app_completely(void) {
  if (s_closing) {
    return;
  }
  s_closing = true;
  s_running = false;
  stop_all_timers();
  clear_timer_state();

  if (s_window_on_stack && s_window) {
    window_stack_remove(s_window, false);
    s_window_on_stack = false;
  }

  Window *top = window_stack_get_top_window();
  while (top) {
    window_stack_pop(false);
    top = window_stack_get_top_window();
  }
}

// 3 seconds after load: return to watchface silently.
static void auto_bg_timer_callback(void *data) {
  s_auto_bg_timer = NULL;
  if (s_closing || s_cancelled || s_settings_mode) {
    return;
  }
  if (s_window_on_stack && s_window) {
    window_stack_remove(s_window, false);
    s_window_on_stack = false;
  }
}

static void close_timer_callback(void *data) {
  s_close_timer = NULL;
  exit_app_completely();
}

static void tick_timer_callback(void *data) {
  s_tick_timer = NULL;
  if (!s_running || s_cancelled || s_closing) {
    return;
  }

  sync_remaining_from_clock();
  if (s_remaining_sec == 0) {
    s_running = false;
    clear_timer_state();
    if (s_settings_mode) {
      // Keep the app alive while the companion settings page is open.
      update_display();
      return;
    }
    exit_app_completely();
    return;
  }

  update_display();
  s_tick_timer = app_timer_register(1000, tick_timer_callback, NULL);
}

static void start_fresh_timer(uint32_t duration_sec, bool schedule_auto_bg) {
  stop_all_timers();

  s_duration_sec = (duration_sec == 0) ? DEFAULT_DURATION_SEC : duration_sec;
  s_remaining_sec = s_duration_sec;
  s_end_time = time(NULL) + (time_t)s_duration_sec;
  s_running = true;
  s_cancelled = false;
  s_closing = false;

  save_timer_state(s_end_time, true);
  update_display();

  s_tick_timer = app_timer_register(1000, tick_timer_callback, NULL);
  if (schedule_auto_bg) {
    s_auto_bg_timer = app_timer_register(AUTO_BG_MS, auto_bg_timer_callback, NULL);
  }
}

static void cancel_timer(void) {
  if (s_cancelled || s_closing) {
    return;
  }

  s_cancelled = true;
  s_running = false;
  s_remaining_sec = 0;
  stop_all_timers();
  clear_timer_state();

  update_display();

  s_close_timer = app_timer_register(CLOSE_AFTER_CANCEL_MS, close_timer_callback, NULL);
}

static void prv_select_click_handler(ClickRecognizerRef recognizer, void *context) {}
static void prv_up_click_handler(ClickRecognizerRef recognizer, void *context) {}
static void prv_down_click_handler(ClickRecognizerRef recognizer, void *context) {
  cancel_timer();
}

static void prv_click_config_provider(void *context) {
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_select_click_handler);
  window_single_click_subscribe(BUTTON_ID_UP, prv_up_click_handler);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_down_click_handler);
}

static void inbox_received_handler(DictionaryIterator *iter, void *context) {
  Tuple *settings_tuple = dict_find(iter, MESSAGE_KEY_settings);
  bool from_settings = false;

  if (settings_tuple) {
    bool active = settings_tuple->value->uint8 != 0;
    s_settings_mode = active;
    from_settings = active;
    if (active) {
      stop_timer_handle(&s_auto_bg_timer);
      if (s_auto_started_timer) {
        // Launched via the companion settings page: don't leave a timer started.
        stop_timer_handle(&s_tick_timer);
        s_running = false;
        s_remaining_sec = 0;
        clear_timer_state();
      }
    } else if (!s_closing && !s_cancelled && s_window_on_stack && !s_auto_bg_timer) {
      // Settings closed: resume the normal 3s return to watchface.
      s_auto_bg_timer = app_timer_register(AUTO_BG_MS, auto_bg_timer_callback, NULL);
    }
    s_auto_started_timer = false;
    update_display();
  }

  Tuple *duration_tuple = dict_find(iter, MESSAGE_KEY_duration);
  if (!duration_tuple) {
    return;
  }

  uint32_t seconds = duration_tuple->value->uint32;
  if (seconds == 0) {
    seconds = DEFAULT_DURATION_SEC;
  }
  persist_write_int(PERSIST_KEY_DURATION, (int)seconds);

  uint32_t previous = s_duration_sec;
  s_duration_sec = seconds;

  // Restart a running timer only if the configured duration actually changed.
  if (s_running && !s_cancelled && !s_closing && seconds != previous) {
    start_fresh_timer(seconds, !from_settings);
  } else if (from_settings) {
    update_display();
  }
}

static void prv_window_load(Window *window) {
  Layer *window_layer = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(window_layer);
  int w = bounds.size.w;
  int h = bounds.size.h;

  s_screen_center = GPoint(w / 2, h / 2);

  // Full-screen canvas for the progress bar, cancel button and cancel glyph.
  s_canvas_layer = layer_create(bounds);
  layer_set_update_proc(s_canvas_layer, canvas_update_proc);
  layer_add_child(window_layer, s_canvas_layer);

  // Header / status label ("RECLAIM", flips to "CANCELLED" on cancel).
  s_header_layer = text_layer_create(GRect(0, PBL_IF_ROUND_ELSE(14, 8), w, 20));
  text_layer_set_font(s_header_layer, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD));
  text_layer_set_background_color(s_header_layer, GColorClear);
  text_layer_set_text_color(s_header_layer, COLOR_FALLBACK(GColorMediumAquamarine, GColorWhite));
  text_layer_set_text_alignment(s_header_layer, GTextAlignmentCenter);
  text_layer_set_text(s_header_layer, "RECLAIM");
  layer_add_child(window_layer, text_layer_get_layer(s_header_layer));

  // Large countdown readout.
  int timer_center_y = h * 44 / 100;
  s_timer_layer = text_layer_create(GRect(0, timer_center_y - 24, w, 48));
  text_layer_set_font(s_timer_layer, fonts_get_system_font(FONT_KEY_LECO_38_BOLD_NUMBERS));
  text_layer_set_background_color(s_timer_layer, GColorClear);
  text_layer_set_text_color(s_timer_layer, GColorWhite);
  text_layer_set_text_alignment(s_timer_layer, GTextAlignmentCenter);
  layer_add_child(window_layer, text_layer_get_layer(s_timer_layer));

  // Centered "Settings" label shown while the companion settings page is open.
  s_settings_layer = text_layer_create(GRect(0, h / 2 - 18, w, 36));
  text_layer_set_font(s_settings_layer, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD));
  text_layer_set_background_color(s_settings_layer, GColorClear);
  text_layer_set_text_color(s_settings_layer, GColorWhite);
  text_layer_set_text_alignment(s_settings_layer, GTextAlignmentCenter);
  text_layer_set_text(s_settings_layer, "Settings");
  layer_add_child(window_layer, text_layer_get_layer(s_settings_layer));
  layer_set_hidden(text_layer_get_layer(s_settings_layer), true);

  // Slim rounded progress bar below the countdown.
  int bar_margin = w / 6;
  s_bar_rect = GRect(bar_margin, timer_center_y + 30, w - 2 * bar_margin, 8);

  // Cancel button (bottom-right; pulled inward on round screens).
  s_cancel_radius = 15;
  s_cancel_center = PBL_IF_ROUND_ELSE(
      GPoint(w / 2 + (w * 24) / 100, h / 2 + (h * 29) / 100),
      GPoint(w - CANCEL_MARGIN - s_cancel_radius, h - CANCEL_MARGIN - s_cancel_radius));

  s_ui_ready = true;
  s_window_on_stack = true;

  // Load the duration configured by the companion app; default to the placeholder value.
  uint32_t duration_sec = DEFAULT_DURATION_SEC;
  if (persist_exists(PERSIST_KEY_DURATION)) {
    int saved = persist_read_int(PERSIST_KEY_DURATION);
    if (saved > 0) {
      duration_sec = (uint32_t)saved;
    }
  }
  s_duration_sec = duration_sec;

  s_auto_started_timer = false;
  if (s_settings_mode) {
    // Opened from companion settings: show only the Settings screen, no timer.
    s_running = false;
    s_cancelled = false;
    s_closing = false;
    update_display();
    return;
  }

  // Resume a persisted timer if one is still active and unexpired.
  SavedTimerState saved_state = {0};
  if (persist_exists(PERSIST_KEY_TIMER_STATE) &&
      persist_read_data(PERSIST_KEY_TIMER_STATE, &saved_state, sizeof(saved_state)) == (int)sizeof(saved_state) &&
      saved_state.active) {
    time_t now = time(NULL);
    if (now < (time_t)saved_state.end_time) {
      s_end_time = (time_t)saved_state.end_time;
      s_remaining_sec = (uint32_t)(s_end_time - now);
      s_running = true;
      s_cancelled = false;
      s_closing = false;

      update_display();
      stop_timer_handle(&s_tick_timer);
      s_tick_timer = app_timer_register(1000, tick_timer_callback, NULL);
      s_auto_bg_timer = app_timer_register(AUTO_BG_MS, auto_bg_timer_callback, NULL);
      return;
    }
    clear_timer_state();
  }

  start_fresh_timer(duration_sec, true);
  s_auto_started_timer = true;
}

static void prv_window_unload(Window *window) {
  text_layer_destroy(s_header_layer);
  text_layer_destroy(s_timer_layer);
  text_layer_destroy(s_settings_layer);
  layer_destroy(s_canvas_layer);
  s_header_layer = NULL;
  s_timer_layer = NULL;
  s_settings_layer = NULL;
  s_canvas_layer = NULL;
  s_ui_ready = false;
  s_window_on_stack = false;
}

static void app_focus_handler(bool in_focus) {
  if (in_focus && !s_closing && background_timer_running() && s_window && !s_window_on_stack) {
    window_stack_push(s_window, false);
  }
}

static void prv_init(void) {
  s_settings_mode = false;
  s_auto_started_timer = false;
  s_window = window_create();
  window_set_click_config_provider(s_window, prv_click_config_provider);
  window_set_window_handlers(s_window, (WindowHandlers) {
    .load = prv_window_load,
    .unload = prv_window_unload,
  });

  app_message_register_inbox_received(inbox_received_handler);
  app_message_open(64, 64);

  app_focus_service_subscribe(app_focus_handler);

  window_stack_push(s_window, true);
}

static void prv_deinit(void) {
  stop_all_timers();
  app_focus_service_unsubscribe();
  if (s_window) {
    window_destroy(s_window);
    s_window = NULL;
  }
}

int main(void) {
  prv_init();
  app_event_loop();
  prv_deinit();
  return 0;
}
