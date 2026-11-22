import assert from 'node:assert/strict';
import { test } from 'node:test';

import { mergeLibrary, photoKey } from '../src/features/library/merge.ts';

const cam = (id: number, date: number) => ({ id, date });
const copy = (id: number, date: number) => ({ key: photoKey({ id, date }), id, date });

test('camera only, phone only, both', () => {
  const m = mergeLibrary([cam(3, 300), cam(2, 200)], true, [copy(2, 200), copy(1, 100)]);
  assert.deepEqual(
    m.map((e) => [e.key, e.where]),
    [
      ['3-300', 'camera'],
      ['2-200', 'both'],
      ['1-100', 'phone'],
    ],
  );
});

test('camera off: the phone copies alone', () => {
  const m = mergeLibrary([], false, [copy(1, 100), copy(2, 200)]);
  assert.deepEqual(m.map((e) => e.where), ['phone', 'phone']);
  assert.equal(m[0].date, 200);
});

test('while paging, older phone copies wait for the camera listing', () => {
  const partial = mergeLibrary([cam(9, 900), cam(8, 800)], false, [copy(5, 500), copy(9, 900), copy(7, 850)]);
  assert.deepEqual(partial.map((e) => e.key), ['9-900', '7-850', '8-800']);
  const done = mergeLibrary([cam(9, 900), cam(8, 800)], true, [copy(5, 500)]);
  assert.deepEqual(done.map((e) => e.key), ['9-900', '8-800', '5-500']);
});

test('a reused id after a format is a different photo', () => {
  const m = mergeLibrary([cam(1, 1000)], true, [copy(1, 100)]);
  assert.deepEqual(m.map((e) => e.where), ['camera', 'phone']);
});
