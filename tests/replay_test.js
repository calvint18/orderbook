// Runs saved tournament days again in the browser build of the engine and checks
// that every competitor ends with the same profit: node tests/replay_test.js <results.json...>
const fs = require('fs');
const create = require('../web/engine.js');

create().then(engine => {
  const call = (name, result, ...values) => engine.ccall(name, result, values.map(() => 'number'), values);
  let wrong = 0, days = 0;
  for (const file of process.argv.slice(2)) {
    if (file.endsWith('index.json')) continue;  // the list of tournaments
    for (const day of JSON.parse(fs.readFileSync(file)).days) {
      const market = call('day_new', 'number', day.seed);
      let step = 0;
      const until = to => { call('day_step', null, market, to - step); step = to; };
      for (const d of day.decisions) {
        until(d.step);
        call('day_plan', null, market, d.who, d.target_shares,
          ['passive', 'normal', 'aggressive'].indexOf(d.urgency), Math.round(d.price_limit * 100),
          d.quote_cents, d.quote_shares, d.delay);
      }
      until(234000);
      call('day_step', null, market, 1);
      const end = JSON.parse(call('day_json', 'string', market));
      call('day_free', null, market);
      const same = day.trades === end.trades && day.requests === end.requests && day.final.every(
        (f, i) => Math.abs(f.profit - end.agents[i].profit) < 0.01 && f.taken === end.agents[i].taken);
      if (!same) console.log(`${file}, day ${days + 1}: different`, day.trades, end.trades);
      wrong += !same;
      days++;
    }
  }
  console.log(`${days - wrong} of ${days} days replayed exactly`);
  process.exit(wrong || !days ? 1 : 0);
});
