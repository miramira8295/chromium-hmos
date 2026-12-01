// Host Chromium regression. Use the same CHROME_PATH and PLAYWRIGHT_MODULE as translation-browser.mjs.
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';

const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const cpp = await readFile(new URL('../../overlay/chrome/browser/ui/ohos/shell_page_position_ohos.cc', import.meta.url), 'utf8');

function script(name) {
  const match = cpp.match(new RegExp('\\b' + name + '\\s*\\[\\]\\s*=\\s*u?R"(\\w*)\\(([\\s\\S]*?)\\)\\1";'));
  assert.ok(match, 'missing renderer script ' + name);
  return match[2];
}
const commonScript = script('kImageKeyScript') + '\n';
const captureScript = commonScript + script('kReadPositionScript');
const restoreScript = script('kRestorePositionScript');
const chapter = 'https://reader.test/chapters/7';
const panel = '#p3';
const browser = await chromium.launch({ executablePath: process.env.CHROME_PATH, headless: true });

async function reader({ phone = false, nested = false, missing = false, ad = false } = {}) {
  const width = phone ? 400 : 960;
  const height = phone ? 720 : 800;
  const token = phone ? 'phone-private-query' : 'tablet-private-query';
  const page = await browser.newPage({ viewport: { width, height } });
  function img(id) {
    return '<img id="' + id + '" src="/art/' + id + '.svg?secret=' + token +
      '" alt="private panel caption">';
  }
  const panels = ['p0', 'p1', 'p2', ...(ad ? ['ad'] : []), ...(missing ? [] : ['p3']), 'p4', 'p5', 'p6'];
  const html = '<!doctype html><meta name="viewport" content="width=device-width,initial-scale=1">' +
    '<style>*{overflow-anchor:none}body{margin:0}header{height:700px}@media(max-width:500px){header{height:20px}}' +
    'img{display:block;width:100%;height:auto}' +
    (nested ? 'main{height:100vh;overflow-y:auto}body{overflow:hidden}' : '') +
    '</style><main><header></header>' + panels.map(img).join('') + '</main>';
  await page.route('https://reader.test/**', route => {
    if (new URL(route.request().url()).pathname.endsWith('.svg')) {
      return route.fulfill({ contentType: 'image/svg+xml',
        body: '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 360" width="200" height="360"/>' });
    }
    return route.fulfill({ contentType: 'text/html', body: html });
  });
  await page.goto(chapter);
  const session = await page.context().newCDPSession(page);
  const { frameTree } = await session.send('Page.getFrameTree');
  const { executionContextId } = await session.send('Page.createIsolatedWorld', {
    frameId: frameTree.frame.id, worldName: 'continuation-position-test'
  });
  async function evaluate(expression) {
    const result = await session.send('Runtime.evaluate', {
      expression, contextId: executionContextId, returnByValue: true, awaitPromise: true
    });
    if (result.exceptionDetails) throw Error(JSON.stringify(result.exceptionDetails));
    return result.result.value;
  }
  return {
    page,
    capture: async () => JSON.parse(await evaluate(captureScript)),
    restore(ratio, anchor = {}, url = chapter) {
      const args = [ratio, anchor.imageIndex ?? -1, anchor.imageOffset ?? 0, anchor.imageKey ?? 0, url];
      return evaluate(commonScript + '(' + restoreScript + ')(' + args.map(value => JSON.stringify(value)).join(',') + ')');
    },
    insertPanel: () => page.locator('#p4').evaluate((before, markup) => {
      before.insertAdjacentHTML('beforebegin', markup);
      return before.previousElementSibling.decode();
    }, img('p3'))
  };
}

function waitForPanel(page, offset) {
  return page.waitForFunction(({ selector, fraction }) => {
    const r = document.querySelector(selector)?.getBoundingClientRect();
    return r && Math.abs(r.top + r.height * fraction - innerHeight / 2) < 3;
  }, { selector: panel, fraction: offset }, { timeout: 6000 });
}

try {
  const phone = await reader({ phone: true });
  const fraction = 0.65;
  await phone.page.locator(panel).evaluate((el, offset) => {
    const rect = el.getBoundingClientRect();
    window.scrollBy(0, rect.top + rect.height * offset - innerHeight / 2);
  }, fraction);
  const saved = await phone.capture();
  assert.equal(saved.imageIndex, 3);
  assert.ok(Math.abs(saved.imageOffset - fraction) < 0.003);
  assert.ok(Number.isInteger(saved.imageKey) && saved.imageKey > 0 && saved.imageKey <= 0xffffffff);
  assert.ok(Object.values(saved).every(value => typeof value === 'number'), 'only numeric position fields leave the page');
  const ratio = saved.scrollY / saved.pageHeight;
  await phone.page.locator(panel).evaluate(async image => {
    image.src = 'data:image/svg+xml,' + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="200" height="360"/>');
    await image.decode();
  });
  const ordinal = await phone.capture();
  assert.equal(ordinal.imageIndex, saved.imageIndex);
  assert.equal(ordinal.imageKey, undefined, 'inline artwork has no shareable resource path');
  await phone.page.evaluate(() => {
    const embedded = document.createElement('iframe');
    embedded.srcdoc = '<img src="/private-frame-panel.svg">';
    embedded.setAttribute('sandbox', '');
    embedded.style.cssText = 'position:fixed;inset:0;width:100%;height:100%;border:0';
    document.body.append(embedded);
  });
  const embedded = await phone.capture();
  assert.equal(embedded.imageIndex, undefined, 'an overlaid iframe owns the reading position');
  await phone.page.close();

  const tablet = await reader({ ad: true });
  await tablet.restore(ratio);
  await tablet.page.waitForFunction(() => window.scrollY > 0);
  const ratioError = await tablet.page.locator(panel).evaluate((image, offset) => {
    const rect = image.getBoundingClientRect();
    return Math.abs(rect.top + rect.height * offset - innerHeight / 2);
  }, saved.imageOffset);
  assert.ok(ratioError > 200, 'fixture must move the panel relative to document progress');
  await tablet.restore(ratio, saved);
  await waitForPanel(tablet.page, saved.imageOffset);
  assert.equal((await tablet.capture()).imageKey, saved.imageKey, 'query tokens differ across devices');
  console.log('PASS phone to tablet preserves panel and in-image offset (' + Math.round(ratioError) + 'px ratio-only error)');
  await tablet.page.close();

  const delayed = await reader({ ad: true, nested: true, missing: true });
  await delayed.restore(ratio, saved);
  await delayed.page.waitForTimeout(250);
  await delayed.insertPanel();
  await waitForPanel(delayed.page, saved.imageOffset);
  await delayed.page.locator('#p0').evaluate(image => { image.style.height = '2200px'; });
  await waitForPanel(delayed.page, saved.imageOffset);
  assert.equal(await delayed.page.evaluate(() => window.scrollY), 0);
  const nestedAnchor = await delayed.capture();
  assert.equal(nestedAnchor.imageKey, saved.imageKey);
  assert.ok(Math.abs(nestedAnchor.imageOffset - saved.imageOffset) < 0.003);
  const nestedRatio = await delayed.page.locator('main').evaluate(main => main.scrollTop / main.scrollHeight);
  assert.ok(nestedRatio > 0 && Math.abs(nestedRatio - nestedAnchor.scrollRatio) < 0.001);
  console.log('PASS a late panel in a scrolling reader can be restored and captured');
  await delayed.page.close();

  const noMatch = await reader({ phone: true, nested: true, missing: true });
  await noMatch.restore(nestedAnchor.scrollRatio, nestedAnchor);
  await noMatch.page.waitForFunction(ratio => {
    const main = document.querySelector('main');
    return Math.abs(main.scrollTop - main.scrollHeight * ratio) <= 1;
  }, nestedRatio);
  // The reader's layout can grow within the five-second image lookup window.
  await noMatch.page.locator('#p0').evaluate(image => { image.style.height = '1200px'; });
  await noMatch.page.waitForFunction(ratio => {
    const main = document.querySelector('main');
    return Math.abs(main.scrollTop - main.scrollHeight * ratio) <= 1;
  }, nestedRatio, { timeout: 6500 });
  assert.equal(await noMatch.page.evaluate(() => window.scrollY), 0);
  console.log('PASS missing artwork restores the independent reading pane by its saved ratio');
  await noMatch.page.close();

  const manual = await reader({ missing: true });
  await manual.restore(ratio, saved);
  await manual.page.mouse.move(200, 150);
  const beforeWheel = await manual.page.evaluate(() => window.scrollY);
  await manual.page.mouse.wheel(0, 180);
  await manual.page.waitForFunction(y => window.scrollY > y + 10, beforeWheel);
  await manual.page.waitForTimeout(150);
  const readerPosition = await manual.page.evaluate(() => window.scrollY);
  await manual.insertPanel();
  await manual.page.waitForTimeout(650);
  assert.equal(await manual.page.evaluate(() => window.scrollY), readerPosition, 'late panel must not override a reader gesture');
  console.log('PASS a real wheel gesture cancels pending repositioning');
  await manual.page.close();

  const legacy = await reader();
  await legacy.restore(ratio, ordinal);
  await waitForPanel(legacy.page, ordinal.imageOffset);
  await legacy.page.mouse.click(20, 20);
  const expected = await legacy.page.evaluate(r => Math.round(document.scrollingElement.scrollHeight * r), ratio);
  await legacy.restore(ratio);
  await legacy.page.waitForFunction(y => Math.abs(window.scrollY - y) <= 1, expected);
  await legacy.page.evaluate(() => {
    document.querySelectorAll('img').forEach(image => image.remove());
    document.querySelector('main').style.height = '4000px';
    window.scrollTo(0, 1200);
  });
  const textOnly = await legacy.capture();
  assert.equal(textOnly.scrollY, 1200);
  assert.equal(textOnly.imageIndex, undefined);
  assert.equal(textOnly.imageOffset, undefined);
  console.log('PASS ordinal and ratio-only payloads restore without sharing inline artwork or frame contents');
  await legacy.page.close();

  const wrong = await reader({ missing: true });
  await wrong.restore(ratio, saved, 'https://reader.test/chapters/8');
  await wrong.page.waitForTimeout(300);
  assert.equal(await wrong.page.evaluate(() => window.scrollY), 0);
  await wrong.restore(ratio, saved);
  await wrong.page.waitForFunction(() => window.scrollY > 0);
  await wrong.page.evaluate(() => {
    history.pushState({}, '', '/chapters/8');
    window.scrollTo(0, 250);
  });
  await wrong.insertPanel();
  await wrong.page.waitForTimeout(650);
  assert.equal(await wrong.page.evaluate(() => window.scrollY), 250);
  console.log('PASS another chapter rejects both new and outstanding restores');
} finally {
  await browser.close();
}
