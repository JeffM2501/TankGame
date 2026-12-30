// node check.mjs URL [--gpu] [--shots FOLDER]: opens the game's page in a headless Chrome, and
// checks that the menu draws and that a match against bots starts and plays.
// Exits 0 if all is well. tools/package.py check runs it on a web package.
//
// It draws on the processor (SwiftShader), so it needs no graphics card;
// --gpu uses the real one. Chrome is $CHROME, or where it is usually installed.
//
// On Linux it opens a window: there a headless Chrome leaves WebGPU out of its
// screenshots. Without a screen, run it under `xvfb-run -a`.
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const url = process.argv[2];
const gpu = process.argv.includes('--gpu');
const shots = process.argv.includes('--shots') ? process.argv[process.argv.indexOf('--shots') + 1] : null;
const sleep = (ms) => new Promise((done) => setTimeout(done, ms));

const chrome = [process.env.CHROME, '/usr/bin/google-chrome', '/usr/bin/google-chrome-stable', '/usr/bin/chromium',
  'C:/Program Files/Google/Chrome/Application/chrome.exe', 'C:/Program Files (x86)/Google/Chrome/Application/chrome.exe',
  '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'].find((file) => file && fs.existsSync(file));
if (!url || !chrome) {
  console.error(url ? 'Chrome not found: set CHROME to it' : 'usage: node check.mjs URL [--gpu] [--shots FOLDER]');
  process.exit(2);
}

const windowed = process.platform === 'linux';
if (windowed && !process.env.DISPLAY && !process.env.WAYLAND_DISPLAY) {
  console.error('No screen to open Chrome on: run this under xvfb-run -a');
  process.exit(2);
}

const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'tankgame-web-'));
const browser = spawn(chrome, [...(windowed ? [] : ['--headless=new']), '--remote-debugging-port=0', `--user-data-dir=${profile}`,
  '--no-first-run', '--no-default-browser-check', `--window-size=${windowed ? '800,600' : '640,360'}`, '--mute-audio',
  ...(gpu ? [] : ['--enable-unsafe-webgpu', '--use-webgpu-adapter=swiftshader', '--enable-unsafe-swiftshader',
    ...(process.platform === 'linux' ? ['--enable-features=Vulkan', '--use-vulkan=swiftshader'] : [])]),
  ...(process.env.CI ? ['--no-sandbox', '--disable-dev-shm-usage'] : []), // the CI machine is thrown away afterwards
  'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });

function finish(code) {
  browser.once('exit', () => {
    try { fs.rmSync(profile, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 }); } catch { /* left behind */ }
    process.exit(code);
  });
  browser.kill();
  setTimeout(() => process.exit(code), 5000);
}

let failed = false;
function result(what, ok, more = '') {
  failed ||= !ok;
  console.log(`${what}: ${ok ? 'ok' : 'FAILED'}${more ? ` (${more})` : ''}`);
}

// ---------------------------------------------------------- talking to Chrome

const socketUrl = await new Promise((done, fail) => {
  let text = '';
  browser.stderr.on('data', (chunk) => {
    text += chunk;
    const found = /DevTools listening on (\S+)/.exec(text);
    if (found) done(found[1]);
  });
  browser.once('exit', () => fail(new Error('Chrome ended at once:\n' + text)));
  setTimeout(() => fail(new Error('Chrome did not start:\n' + text)), 30000);
});
const port = new URL(socketUrl).port;
const page = (await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find((target) => target.type === 'page');
const socket = new WebSocket(page.webSocketDebuggerUrl);
await new Promise((done) => { socket.onopen = done; });
const waiting = new Map();
const complaints = [];
let leaving = false; // from asking for another page until the old one is gone
let nextId = 0;
let received = 0;
socket.onmessage = ({ data }) => {
  const message = JSON.parse(data);
  if (message.id) {
    const [done, fail] = waiting.get(message.id);
    waiting.delete(message.id);
    message.error ? fail(new Error(message.error.message)) : done(message.result);
  } else if (message.method === 'Runtime.exceptionThrown') {
    const { text, exception } = message.params.exceptionDetails;
    const complaint = `${text} ${exception?.description ?? ''}`;
    // Emscripten doesn't expect onSubmittedWorkDone() to fail, which it does in a page
    // that is being left. In a page that stays, it means the graphics process is gone.
    if (!leaving || !complaint.includes('A valid external Instance reference no longer exists')) complaints.push(complaint);
  } else if (message.method === 'Runtime.executionContextsCleared') {
    leaving = false;
  } else if (message.method === 'Network.loadingFinished') {
    received += message.params.encodedDataLength;
  }
};
const send = (method, params = {}) => new Promise((done, fail) => {
  waiting.set(++nextId, [done, fail]);
  socket.send(JSON.stringify({ id: nextId, method, params }));
});
async function run(expression) {
  const reply = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true });
  if (reply.exceptionDetails) throw new Error(reply.exceptionDetails.exception?.description ?? 'script error');
  return reply.result.value;
}
async function until(expression, seconds) {
  for (const end = Date.now() + seconds * 1000; Date.now() < end; await sleep(100)) {
    if (await run(expression)) return true;
  }
  return false;
}

// ------------------------------------------------------------------ the checks

const log = () => run("document.getElementById('log').textContent");

// Presses the page's button, with the game's command-line options, and waits for its first frame.
async function start(what, options) {
  received = 0;
  leaving = true;
  await send('Page.navigate', { url });
  const ready = await until("document.readyState === 'complete' && !!document.getElementById('play') && " +
                            "(!document.getElementById('play').hidden || document.getElementById('progress').hidden)", 60);
  if (!ready || await run("document.getElementById('play').hidden")) {
    result(what, false, await run("document.getElementById('message')?.textContent ?? 'no page'"));
    return false;
  }
  const began = Date.now();
  await run(`Module.arguments = ${JSON.stringify(options)}; document.getElementById('play').click()`);
  const drawn = await until("document.getElementById('front').hidden", 120);
  result(what, drawn, drawn ? `${((Date.now() - began) / 1000).toFixed(1)} s, ${(received / 1048576).toFixed(1)} MB so far`
                            : await run("document.getElementById('message').textContent"));
  return drawn;
}

// How many different colours are on the screen: a blank or flat one has few.
async function colours(name) {
  const { data } = await send('Page.captureScreenshot', { format: 'png' });
  if (shots) {
    fs.mkdirSync(shots, { recursive: true });
    fs.writeFileSync(path.join(shots, name + '.png'), Buffer.from(data, 'base64'));
  }
  return run(`(async () => {
    const image = await createImageBitmap(await (await fetch('data:image/png;base64,${data}')).blob());
    const canvas = new OffscreenCanvas(image.width, image.height).getContext('2d');
    canvas.drawImage(image, 0, 0);
    return new Set(new Uint32Array(canvas.getImageData(0, 0, image.width, image.height).data.buffer)).size;
  })()`);
}

try {
  for (const domain of ['Runtime', 'Page', 'Network']) await send(domain + '.enable');
  await send('Page.addScriptToEvaluateOnNewDocument', { source: `window.gpuErrors = [];
    if (window.GPUAdapter) {
      const real = GPUAdapter.prototype.requestDevice;
      GPUAdapter.prototype.requestDevice = async function (...args) {
        const device = await real.apply(this, args);
        device.addEventListener('uncapturederror', (event) => gpuErrors.push(event.error.message));
        return device;
      };
    }` });

  if (await start('the menu draws', [])) {
    await sleep(1000);
    const seen = await colours('menu');
    result('it looks like something', seen > 100, `${seen} colours`);
  }
  if (await start('a match against bots starts', ['--bots', '3', '--map', 'twin_bases', '--mode', 'ctf', '--autopilot'])) {
    result('the match is joined', await until("/joined as client/.test(document.getElementById('log').textContent)", 180));
    await sleep(5000);
    const seen = await colours('match');
    result('it looks like a match', seen > 2000, `${seen} colours, ${(received / 1048576).toFixed(1)} MB downloaded`);
    const title = await run('document.title');
    result('it goes on playing', /[1-9]\d* fps/.test(title), title.split('|')[0].trim());
  }
  const errors = await run('gpuErrors');
  result('no WebGPU errors', errors.length === 0, errors[0] ?? '');
  result('no script errors', complaints.length === 0, complaints[0] ?? '');
  if (failed) console.log('\nthe game\'s log:\n' + (await log()).split('\n').slice(-40).join('\n'));
} catch (error) {
  result('the check', false, error.message);
}
finish(failed ? 1 : 0);
