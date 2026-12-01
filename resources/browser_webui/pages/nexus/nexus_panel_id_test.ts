// Copyright 2025 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Run: node --test src/custom_browser/resources/browser_webui/pages/nexus/nexus_panel_id_test.ts
import assert from 'node:assert/strict';
import {test} from 'node:test';

import {
  BUILD_TIME_MIN_VISIBLE_MS,
  RUNTIME_SILENT_FALLBACK_CAP_MS,
  welcomeDismissDelayMs,
  welcomeFallbackDelayMs,
  welcomeFallbackMayFire,
} from './nexus_panel_id.ts';

test('a dismissal with no build time shown closes at once', () => {
  assert.equal(welcomeDismissDelayMs(null, 5_000), 0);
});

test('a build time that arrives with the dismissal is held on screen', () => {
  assert.equal(welcomeDismissDelayMs(10_000, 10_000), BUILD_TIME_MIN_VISIBLE_MS);
  assert.equal(welcomeDismissDelayMs(10_000, 10_500), BUILD_TIME_MIN_VISIBLE_MS - 500);
});

test('a build time shown long enough before the dismissal adds no delay', () => {
  assert.equal(welcomeDismissDelayMs(10_000, 10_000 + BUILD_TIME_MIN_VISIBLE_MS), 0);
  assert.equal(welcomeDismissDelayMs(1_000, 30_000), 0);
});

test('the fallback waits while the runtime has not answered', () => {
  assert.equal(welcomeFallbackMayFire(false, 0, 25_000), false);
  assert.equal(welcomeFallbackMayFire(false, 0, RUNTIME_SILENT_FALLBACK_CAP_MS - 1), false);
});

test('the fallback fires once the runtime answered, or at the cap', () => {
  assert.equal(welcomeFallbackMayFire(true, 0, 25_000), true);
  assert.equal(welcomeFallbackMayFire(false, 0, RUNTIME_SILENT_FALLBACK_CAP_MS), true);
});

test('a silent runtime\'s last fallback check lands on the cap', () => {
  assert.equal(welcomeFallbackDelayMs(25_000, false, 0, 0), 25_000);
  assert.equal(welcomeFallbackDelayMs(25_000, false, 0, 75_000),
      RUNTIME_SILENT_FALLBACK_CAP_MS - 75_000);
  assert.equal(welcomeFallbackDelayMs(25_000, false, 0, RUNTIME_SILENT_FALLBACK_CAP_MS + 1), 0);
});

test('once the runtime answered the fallback keeps its full window', () => {
  assert.equal(welcomeFallbackDelayMs(25_000, true, 0, 89_000), 25_000);
});
