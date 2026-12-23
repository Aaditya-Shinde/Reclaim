#include <pebble.h>
#include <time.h>

static Window *s_window;

// Sidebar (right strip) fill layer — also used to "redshift" the screen on cancel.
static TextLayer *s_sidebar_layer;
// Main countdown readout (MM:SS) — shows "cancel" in cancel state.
static TextLayer *s_timer_layer;
// Cancel glyph ("x") in the sidebar, aligned with the down button.
static TextLayer *s_cancel_layer;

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
static bool s_window_on_stack;        // whether our window is currently visible
static bool s_ui_ready;               // whether window layers are currently created

// Message key index matches package.json messageKeys: ["duration"] => 0
#define MSG_KEY_DURATION 0

// Persistent storage keys
#define PERSIST_KEY_DURATION 1
#define PERSIST_KEY_TIMER_STATE 2

// Default timer duration (seconds). Configurable via app settings.
#define DEFAULT_DURATION_SEC (10) //PLACEHOLDER

#define SIDEBAR_WIDTH 44
#define AUTO_BG_MS 3000
#define CLOSE_AFTER_CANCEL_MS 3000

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

static void update_display(void) {
  if (!s_ui_ready || !s_window || !s_sidebar_layer || !s_timer_layer || !s_cancel_layer) {
    return;
  }

  GColor bg = s_cancelled ? GColorRed : GColorBlack;
  window_set_background_color(s_window, bg);
  text_layer_set_background_color(s_sidebar_layer, bg);

  if (s_cancelled) {
    text_layer_set_text(s_timer_layer, "cancel");
    text_layer_set_text(s_cancel_layer, "");
    return;
  }

  text_layer_set_text(s_cancel_layer, "x");

  if (!s_running) {
    text_layer_set_text(s_timer_layer, "00:00");
    return;
  }

  sync_remaining_from_clock();
  uint32_t minutes = s_remaining_sec / 60;
  uint32_t seconds = s_remaining_sec % 60;

  static char buffer[9];
  snprintf(buffer, sizeof(buffer), "%02lu:%02lu", (unsigned long)minutes, (unsigned long)seconds);
  text_layer_set_text(s_timer_layer, buffer);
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
  if (s_closing || s_cancelled) {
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
    exit_app_completely();
    return;
  }

  update_display();
  s_tick_timer = app_timer_register(1000, tick_timer_callback, NULL);
}

static void start_fresh_timer(uint32_t duration_sec) {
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
  s_auto_bg_timer = app_timer_register(AUTO_BG_MS, auto_bg_timer_callback, NULL);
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
  Tuple *duration_tuple = dict_find(iter, MSG_KEY_DURATION);
  if (!duration_tuple) {
    return;
  }

  uint32_t seconds = duration_tuple->value->uint32;
  if (seconds == 0) {
    seconds = DEFAULT_DURATION_SEC;
  }
  persist_write_int(PERSIST_KEY_DURATION, (int)seconds);
  s_duration_sec = seconds;

  if (s_running && !s_cancelled && !s_closing) {
    start_fresh_timer(seconds);
  }
}

static void prv_window_load(Window *window) {
  Layer *window_layer = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(window_layer);
  int sidebar_x = bounds.size.w - SIDEBAR_WIDTH;
  int main_w = bounds.size.w - SIDEBAR_WIDTH;

  s_sidebar_layer = text_layer_create(GRect(sidebar_x, 0, SIDEBAR_WIDTH, bounds.size.h));
  text_layer_set_text(s_sidebar_layer, "");
  text_layer_set_background_color(s_sidebar_layer, GColorBlack);
  layer_add_child(window_layer, text_layer_get_layer(s_sidebar_layer));

  s_timer_layer = text_layer_create(GRect(0, bounds.size.h / 2 - 24, main_w, 48));
  text_layer_set_font(s_timer_layer, fonts_get_system_font(FONT_KEY_BITHAM_42_BOLD));
  text_layer_set_text_color(s_timer_layer, GColorWhite);
  text_layer_set_background_color(s_timer_layer, GColorClear);
  text_layer_set_text_alignment(s_timer_layer, GTextAlignmentCenter);
  layer_add_child(window_layer, text_layer_get_layer(s_timer_layer));

  s_cancel_layer = text_layer_create(GRect(sidebar_x, bounds.size.h - 52, SIDEBAR_WIDTH, 44));
  text_layer_set_font(s_cancel_layer, fonts_get_system_font(FONT_KEY_BITHAM_42_BOLD));
  text_layer_set_text_color(s_cancel_layer, GColorWhite);
  text_layer_set_background_color(s_cancel_layer, GColorClear);
  text_layer_set_text_alignment(s_cancel_layer, GTextAlignmentCenter);
  text_layer_set_text(s_cancel_layer, "x");
  layer_add_child(window_layer, text_layer_get_layer(s_cancel_layer));

  s_ui_ready = true;
  s_window_on_stack = true;

  // Resume persisted timer if one is still active and unexpired.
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
      return;
    }
    clear_timer_state();
  }

  // Fresh start: read duration from persistent storage; default to 10 seconds.
  uint32_t duration_sec = DEFAULT_DURATION_SEC;
  if (persist_exists(PERSIST_KEY_DURATION)) {
    int saved = persist_read_int(PERSIST_KEY_DURATION);
    if (saved > 0) {
      duration_sec = (uint32_t)saved;
    }
  }

  start_fresh_timer(duration_sec);
}

static void prv_window_unload(Window *window) {
  text_layer_destroy(s_sidebar_layer);
  text_layer_destroy(s_timer_layer);
  text_layer_destroy(s_cancel_layer);
  s_sidebar_layer = NULL;
  s_timer_layer = NULL;
  s_cancel_layer = NULL;
  s_ui_ready = false;
  s_window_on_stack = false;
}

static void app_focus_handler(bool in_focus) {
  if (in_focus && !s_closing && background_timer_running() && s_window && !s_window_on_stack) {
    window_stack_push(s_window, false);
  }
}

static void prv_init(void) {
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