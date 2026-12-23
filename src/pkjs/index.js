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

function sendDuration(seconds, onSuccess, onFailure) {
  Pebble.sendAppMessage({ duration: seconds }, onSuccess, onFailure);
}

// When the watchapp connects, push the saved setting so a change made while
// the app was closed is picked up as soon as it next opens.
Pebble.addEventListener('ready', function() {
  var saved = localStorage.getItem(STORAGE_KEY);
  if (saved !== null) {
    sendDuration(parseDuration(saved));
  }
});

// Legacy webview flow: opens config.html in a webview; the page returns its
// result via pebblejs://close#<encoded JSON>.
Pebble.addEventListener('showConfiguration', function() {
  var saved = localStorage.getItem(STORAGE_KEY) || String(DEFAULT_SECONDS);
  Pebble.openURL('config.html?duration=' + encodeURIComponent(saved));
});

Pebble.addEventListener('webviewclosed', function(e) {
  if (!e || !e.response) {
    return;
  }
  try {
    var config = JSON.parse(decodeURIComponent(e.response));
    sendDuration(rememberDuration(config.duration));
  } catch (err) {
    // Ignore malformed or cancelled response
  }
});

// Bundled configPage flow: the page talks to pkjs with
// Pebble.sendMessage('pkjs', { duration: <seconds> }).
Pebble.addEventListener('configmessage', function(e) {
  var seconds = rememberDuration(e && e.data ? e.data.duration : null);
  Pebble.sendAppMessage({ duration: seconds },
    function() {
      if (e && typeof e.respond === 'function') {
        e.respond({ ok: true, duration: seconds });
      }
    },
    function() {
      if (e && typeof e.respond === 'function') {
        e.respond({ ok: false, duration: seconds });
      }
    });
});
