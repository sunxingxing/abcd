// Observable checks of the retained ordinary binding interpretation. These
// mocks test recovery, not the unavailable Harmony application or native OOB.
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const text = readFileSync(process.argv[2], 'utf8');
const begin = text.indexOf('  async loadActivities(');
const end = text.indexOf('\n  getCorrectEmotionData(', begin);
assert.ok(begin >= 0 && end > begin);
const body = text.slice(begin, end);
assert.doesNotMatch(body, /UNRECOVERED|INCOMPLETE/);
const make = new Function('Logger', 'AppStorage', 'AppStorageKeyConstant', 'AuthorizeUtil',
  'DateUtil', 'getContext', 'PabService', '$local0', '$local1', '$local2', '$local3',
  `return ({${body}}).loadActivities;`);
let checked = 0;
for (const scenario of ['busy', 'finished', 'query-error', 'catch-error', 'stale', 'last-index', 'paginate', 'final-error', 'more']) {
  const events = [], queryError = {}, catchError = {}, finalError = {};
  const log = (kind, args) => events.push([kind, ...args]);
  const storage = {
    setOrCreate(key, value) { log('storage', [key, value]); },
    get(key) { log('get', [key]); return scenario === 'last-index' ? -1 : 0; },
  };
  const load = make({info() {}, debug() {}, error() {events.push(['error']);}}, storage,
    {IS_SEARCHING_TIME_LINE:'searching', TIME_LINE_LAST_INDEX:'last'},
    {getFirstIntoTimeLine() {return 100;}, saveFirstIntoTimeLine() {throw Error('unexpected');}},
    {getZeroTimeStamp() {return 100;}}, () => ({}),
    {getInstance() {return {async getSession() {events.push(['query']); throw queryError;}};}},
    'tag', 1, 1, 1);
  assert.equal(load.length, 0);
  const receiver = {
    isSearching: scenario === 'busy', isFinish: scenario === 'finished', times:[1],
    dataSource: {
      loadDataArray(value) {log('clear', [value]); if (scenario === 'catch-error') throw catchError;},
      totalCount() {events.push(['count']); return scenario === 'paginate' ? 0 : 10;},
    },
    compareTimes() {events.push(['compare']); if (scenario === 'final-error') throw finalError; return scenario === 'stale';},
    loadActivities(mode) {events.push(['more', mode]);},
  };
  let error;
  try {await load.call(receiver, scenario === 'more' ? 'more' : undefined);} catch (caught) {error = caught;}
  if (scenario === 'busy') {
    assert.deepEqual(events, []); assert.deepEqual(receiver.times, [1]);
  } else if (scenario === 'finished') {
    assert.deepEqual(events, [['storage','searching',true],['storage','searching',false]]);
    assert.equal(receiver.isSearching, false);
  } else {
    const expected = [['storage','searching',true],['query'],['clear',[]]];
    if (scenario !== 'catch-error') expected.push(['error']);
    expected.push(['compare']);
    if (!['stale','final-error'].includes(scenario)) {
      expected.push(['storage','searching',false],['get','last'],['compare']);
      if (scenario !== 'last-index') expected.push(['count']);
      if (scenario === 'paginate') expected.push(['more','more']);
    }
    assert.deepEqual(events, expected, scenario);
    assert.equal(receiver.isSearching, ['stale','final-error'].includes(scenario));
  }
  assert.equal(error, scenario === 'catch-error' ? catchError : scenario === 'final-error' ? finalError : undefined, scenario);
  if (scenario !== 'busy') assert.deepEqual(receiver.times, scenario === 'more' ? [1] : []);
  ++checked;
}
console.log(`${checked} loadActivities ordinary-binding traces passed`);
