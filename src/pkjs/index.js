Pebble.addEventListener('showConfiguration', function() {
  var saved = localStorage.getItem('buffer-duration') || '10';
  var url = 'config.html?duration=' + encodeURIComponent(saved);
  Pebble.openURL(url);
});

Pebble.addEventListener('webviewclosed', function(e) {
  if (!e || !e.response) {
    return;
  }
  try {
    var config = JSON.parse(decodeURIComponent(e.response));
    var seconds = parseInt(config.duration, 10);
    if (!seconds || seconds < 1) {
      seconds = 10;
    }
    localStorage.setItem('buffer-duration', String(seconds));
    Pebble.sendAppMessage({ duration: seconds });
  } catch (err) {
    // Ignore malformed or cancelled response
  }
});