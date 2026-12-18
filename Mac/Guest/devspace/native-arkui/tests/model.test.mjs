import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

function loadJson(rel) {
  return JSON.parse(fs.readFileSync(path.join(root, rel), 'utf8'));
}

// Import pure TypeScript model functions directly via Node's built-in TS support,
// keeping the exact same WorkshopModel.ets file used by ArkUI compilation.
const modelPath = path.join(root, 'entry/src/main/ets/model/WorkshopModel.ets');
const modelSrc = fs.readFileSync(modelPath, 'utf8');
const tmpMod = path.join(root, '.model-test-runtime.mts');
fs.writeFileSync(tmpMod, modelSrc, 'utf8');
let model;
try {
  model = await import('file://' + tmpMod);
} finally {
  fs.rmSync(tmpMod, { force: true });
}

test('app manifest targets dedicated test bundle and OpenHarmony Stage model', () => {
  const app = loadJson('AppScope/app.json5').app;
  assert.equal(app.bundleName, 'com.sunfmin.ohoslab');
  assert.ok(app.versionCode >= 1000001);
  assert.match(app.versionName, /^\d+\.\d+\.\d+$/);

  const mod = loadJson('entry/src/main/module.json5').module;
  assert.equal(mod.type, 'entry');
  assert.equal(mod.mainElement, 'EntryAbility');
  assert.ok(mod.deviceTypes.includes('default'));
  assert.ok(mod.deviceTypes.includes('tablet'));
  assert.equal(mod.abilities[0].exported, true);
});

test('build-profile targets OpenHarmony API 26 without HarmonyOS proprietary SDK', () => {
  const bp = loadJson('build-profile.json5');
  const prod = bp.app.products[0];
  assert.equal(prod.runtimeOS, 'OpenHarmony');
  assert.equal(prod.compileSdkVersion, '26.0.0');
  assert.equal(prod.targetSdkVersion, '26.0.0');
  assert.equal(prod.compatibleSdkVersion, 24);
});

test('WorkshopModel state serialization preserves counter, notes, and theme', () => {
  let st = model.defaultWorkshopState();
  assert.equal(st.counter, 0);
  assert.equal(st.themePref, 'auto');
  st = model.incrementCounter(st);
  st = model.incrementCounter(st);
  st = model.appendWorkshopNote(st, '  测试数据保留  ');
  const raw = model.serializeWorkshopState(st);
  const restored = model.parseWorkshopState(raw);
  assert.equal(restored.counter, 2);
  assert.equal(restored.notes[0], '测试数据保留');
  assert.equal(restored.themePref, 'auto');
});

test('WorkshopModel rejects malformed persisted JSON cleanly', () => {
  const fallback = model.parseWorkshopState('{corrupt');
  assert.equal(fallback.counter, 0);
  assert.ok(fallback.notes.length >= 1);
});

test('WorkshopModel resolves distinct light/dark palettes and responsive orientation', () => {
  const light = model.resolvePalette(false);
  const dark = model.resolvePalette(true);
  assert.notEqual(light.bg, dark.bg);
  assert.notEqual(light.text, dark.text);
  assert.equal(model.isLandscapeLayout(1280, 800), true);
  assert.equal(model.isLandscapeLayout(800, 1280), false);
});

test('Index.ets exposes required visible UI controls and version badge', () => {
  const idx = fs.readFileSync(path.join(root, 'entry/src/main/ets/pages/Index.ets'), 'utf8');
  for (const id of ['lab_title', 'lab_badge', 'counter_value', 'btn_increment', 'btn_add_note', 'btn_theme']) {
    assert.ok(idx.includes(`'${id}'`), `missing control id ${id}`);
  }
  assert.ok(model.APP_HEADLINE.length >= 4);
  assert.ok(model.APP_BADGE.length >= 4);
});
