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

// Don't auto-push a timer on 'ready' — wait for user launch or config save.
Pebble.addEventListener('ready', function() {});

Pebble.addEventListener('showConfiguration', function() {
  var saved = localStorage.getItem(STORAGE_KEY) || String(DEFAULT_SECONDS);
  sendSettingsFlag(true, function() {
    Pebble.openURL('config.html?duration=' + encodeURIComponent(saved));
  }, function() {
    Pebble.openURL('config.html?duration=' + encodeURIComponent(saved));
  });
});

Pebble.addEventListener('webviewclosed', function(e) {
  if (!e || !e.response) {
    sendSettingsFlag(false);
    return;
  }
  try {
    var config = JSON.parse(decodeURIComponent(e.response));
    var seconds = rememberDuration(config.duration);
    // Keep settings=1 on the duration update so the watch saves the new
    // duration without starting a timer from the settings session.
    sendDuration(seconds, true);
  } catch (err) {
    sendSettingsFlag(false);
  }
});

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
    function() { respondToConfig(e, { ok: true, duration: seconds }); },
    function() { respondToConfig(e, { ok: false, duration: seconds }); });
});