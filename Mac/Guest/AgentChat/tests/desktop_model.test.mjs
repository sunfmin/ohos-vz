import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

function loadJson(rel) {
  return JSON.parse(fs.readFileSync(path.join(root, rel), 'utf8'));
}

const sortModPath = path.join(root, 'entry/src/main/ets/DesktopTaskSort.ets');
const sortSrc = fs.readFileSync(sortModPath, 'utf8');
const tmpMod = path.join(root, '.desktop-sort-test-runtime.mts');
fs.writeFileSync(tmpMod, sortSrc, 'utf8');
let sortMod;
try {
  sortMod = await import('file://' + tmpMod);
} finally {
  fs.rmSync(tmpMod, { force: true });
}

test('desktop app manifest never targets protected Adaptive Home or Ghostty', () => {
  const app = loadJson('AppScope/app.json5').app;
  assert.ok(
    app.bundleName === 'com.sunfmin.agent' || app.bundleName === 'com.sunfmin.agent.candidate',
    `unexpected desktop bundleName: ${app.bundleName}`
  );
  assert.notEqual(app.bundleName, 'com.sunfmin.desktop');
  assert.notEqual(app.bundleName, 'com.sunfmin.ghostty');

  const mod = loadJson('entry/src/main/module.json5').module;
  assert.equal(mod.type, 'entry');
  assert.equal(mod.mainElement, 'EntryAbility');
});

test('sortTasksForDesktop preserves items without mutating input', () => {
  const sample = [
    { task_id: 't1', status: 'running', needs_human: false, waiting_reason: '' },
    { task_id: 't2', status: 'waiting_human', needs_human: true, waiting_reason: '等待授权确认' },
    { task_id: 't3', status: 'completed', needs_human: false, waiting_reason: '' },
    { task_id: 't4', status: 'waiting_human', needs_human: true, waiting_reason: '需人工拍板' },
  ];
  const defOrder = sortMod.sortTasksForDesktop(sample, 'default');
  assert.deepEqual(defOrder.map(t => t.task_id), ['t1', 't2', 't3', 't4']);
  assert.notStrictEqual(defOrder, sample);

  const confirmOrder = sortMod.sortTasksForDesktop(sample, 'confirm_first');
  assert.equal(confirmOrder.length, sample.length);
  if (sortMod.CONFIRM_SORT_ENTRY_ENABLED) {
    // Once enabled by AI modification, waiting_human tasks must sort strictly first.
    assert.deepEqual(confirmOrder.map(t => t.task_id), ['t2', 't4', 't1', 't3']);
  }
});

test('Home.ets preserves core self-modify, separate auth, keep, undo, and rescue controls', () => {
  const home = fs.readFileSync(path.join(root, 'entry/src/main/ets/Home.ets'), 'utf8');
  for (const id of [
    'btn_self_modify_desktop',
    'btn_desktop_authorize',
    'btn_desktop_keep',
    'btn_desktop_undo',
    'btn_desktop_rescue',
    'coord_task_header',
  ]) {
    assert.ok(home.includes(`'${id}'`), `missing required UI control id: ${id}`);
  }
});
