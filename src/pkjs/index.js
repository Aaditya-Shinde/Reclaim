var STORAGE_KEY = 'buffer-duration';
var DEFAULT_SECONDS = 10;

function parseDuration(value) {
  var seconds = parseInt(value, 10);
  if (!seconds || seconds < 1) {
    seconds = DEFAULT_SECONDS;
  }
  return seconds;
}

function rememberDuration(value) {
  var seconds = parseDuration(value);
  localStorage.setItem(STORAGE_KEY, String(seconds));
  return seconds;
}

function sendDuration(seconds, fromSettings, onSuccess, onFailure) {
  var message = { duration: seconds };
  if (fromSettings) {
    message.settings = 1;
  }
  Pebble.sendAppMessage(message, onSuccess, onFailure);
}

function sendSettingsFlag(active, onSuccess, onFailure) {
  Pebble.sendAppMessage({ settings: active ? 1 : 0 }, onSuccess, onFailure);
}

function respondToConfig(e, reply) {
  if (e && typeof e.respond === 'function') {
    e.respond(reply);
  }
}

// When the watchapp connects, push the saved setting so a change made while
// the app was closed is picked up as soon as it next opens.
Pebble.addEventListener('ready', function() {
  var saved = localStorage.getItem(STORAGE_KEY);
  if (saved !== null) {
    sendDuration(parseDuration(saved), false);
  }
});

// Legacy webview flow: opens config.html in a webview; the page returns its
// result via pebblejs://close#<encoded JSON>.
Pebble.addEventListener('showConfiguration', function() {
  sendSettingsFlag(true);
  var saved = localStorage.getItem(STORAGE_KEY) || String(DEFAULT_SECONDS);
  Pebble.openURL('config.html?duration=' + encodeURIComponent(saved));
});

Pebble.addEventListener('webviewclosed', function(e) {
  if (!e || !e.response) {
    sendSettingsFlag(false);
    return;
  }
  try {
    var config = JSON.parse(decodeURIComponent(e.response));
    // Keep the watch in settings mode until the duration has applied, then
    // let it return to its normal auto-background behavior.
    sendDuration(rememberDuration(config.duration), true, function() {
      sendSettingsFlag(false);
    }, function() {
      sendSettingsFlag(false);
    });
  } catch (err) {
    // Ignore malformed or cancelled response
    sendSettingsFlag(false);
  }
});

// Bundled configPage flow: the page talks to pkjs with
// Pebble.sendMessage('pkjs', { duration: <seconds> }) or
// { settings: true/false } while the settings UI is open/closed.
Pebble.addEventListener('configmessage', function(e) {
  var data = (e && e.data) || {};

  if (typeof data.settings === 'boolean') {
    sendSettingsFlag(data.settings,
      function() { respondToConfig(e, { ok: true, settings: data.settings }); },
      function() { respondToConfig(e, { ok: false, settings: data.settings }); });
    return;
  }

  var seconds = rememberDuration(data.duration);
  sendDuration(seconds, true,
    function() {
      respondToConfig(e, { ok: true, duration: seconds });
    },
    function() {
      respondToConfig(e, { ok: false, duration: seconds });
    });
});
