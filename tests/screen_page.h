// The page that the tests of the plugin's window show.
#pragma once

namespace react2ap::test {

// Reports what it saw as the saved screen data, where the test can read it.
inline constexpr const char* page = R"(<!doctype html><script src="app.js"></script>)";
inline constexpr const char* script = R"js(
const say = message => window.__react2ap.send(JSON.stringify({ v: 1, ...message }));
let framed = false, started = false;
window.addEventListener('message', () => { framed = true; });
window.__react2ap.receive = async text => {
  const message = JSON.parse(text);
  if (message.t !== 'hello' || started) return;
  started = true;
  say({ t: 'param.set', id: 'level', value: -30 });
  const missing = await fetch('missing.json').then(r => !r.ok, () => true);
  const outside = await fetch('/%2e%2e/graph.json').then(r => !r.ok, () => true);
  const frame = document.createElement('iframe');
  frame.src = "data:text/html,<script>parent.postMessage('loaded', '*')<\/script>";
  document.documentElement.append(frame);
  await new Promise(done => setTimeout(done, 300));
  say({ t: 'ui.set', data: { report: ['done', missing, outside, framed, 'é\u2028"', innerWidth].join('|') } });
};
say({ t: 'ready', protocol: '1.0', sdk: '1.0.0' });
)js";

}  // namespace react2ap::test
