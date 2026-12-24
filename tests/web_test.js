// Uses the page the way a person would. Needs Playwright: node tests/web_test.js [picture folder]
const { chromium } = require('playwright');
const assert = require('assert');
const path = require('path');

(async () => {
  const browser = await chromium.launch();
  const use = async (name, width, colorScheme) => {
    const page = await browser.newPage({ viewport: { width, height: 900 }, colorScheme });
    const errors = [];
    page.on('pageerror', e => errors.push(e.message));
    await page.goto('file://' + path.resolve(__dirname, '../web/index.html'), { waitUntil: 'domcontentloaded' });
    const text = id => page.innerText('#' + id);
    const number = async id => Number((await text(id)).replace(/[^\d.-]/g, ''));
    const says = (part, timeout = 30000) =>
      page.waitForFunction(p => document.getElementById('say').textContent.includes(p), part, { timeout });
    await says('Pick one');
    const shot = async n => process.argv[2] && page.screenshot({ path: `${process.argv[2]}/${name}-${n}.png`, fullPage: true });
    await page.waitForTimeout(1500);
    await shot('start');
    await page.click('text=Fast >> nth=0');

    const before = await number('s-price');
    await page.click('[data-do=bad]');
    await says('caught up');
    assert(await number('s-price') < before - 0.2, 'bad news lowers the price');

    await page.click('[data-do=makers]');
    await says('Without market makers');
    console.log(name, await text('say'));
    await shot('no-makers');
    await page.click('[data-do=makers]');
    await page.waitForTimeout(1500);

    await page.click('[data-do=halt]');
    await says('Trading is open again');
    console.log(name, await text('say'));
    await page.click('[data-do=fund]');
    await says('The fund is done', 60000);
    console.log(name, await text('say'));

    await page.click('#play');  // paused, so nothing moves under the next steps
    const step = await number('s-req');
    await page.waitForTimeout(300);
    assert.equal(await number('s-req'), step, 'pause stops the market');
    await page.fill('#price', '50');
    await page.click('#send');
    assert.match(await text('mine'), /Buy 100 at \$50\.00/);
    await page.click('#mine button');
    assert.equal(await page.locator('#mine li').count(), 0);
    await page.selectOption('#type', '1');
    await page.click('#send');
    assert.match(await text('answer'), /100 traded at once/);
    assert.equal(await text('pos6'), '100');
    await page.click('#bench');
    console.log(name, await text('benchout'));
    await page.locator('#chart').hover();
    assert.match(await text('ctip'), /true value/);
    await shot('end');
    assert.equal(await page.evaluate(() => document.documentElement.scrollWidth - innerWidth), 0, 'no sideways scroll');
    assert.deepEqual(errors, []);
    await page.close();
  };
  await Promise.all([use('wide', 1240, 'light'), use('phone', 380, 'dark')]);
  await browser.close();
  console.log('ok');
})().catch(e => { console.error(e); process.exit(1); });
