// Copyright 2025 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Run: node --test src/custom_browser/resources/browser_webui/pages/nexus/nexus_panel_id_test.ts
import assert from 'node:assert/strict';
import {test} from 'node:test';

import {
  BUILD_TIME_MIN_VISIBLE_MS,
  WELCOME_STALL_NOTICE_MS,
  welcomeDismissDelayMs,
  welcomeStallDelayMs,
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

test('the reload offer comes a fixed time after the last sign of progress', () => {
  assert.equal(welcomeStallDelayMs(0, 0), WELCOME_STALL_NOTICE_MS);
  assert.equal(welcomeStallDelayMs(10_000, 15_000), WELCOME_STALL_NOTICE_MS - 5_000);
  assert.equal(welcomeStallDelayMs(10_000, 10_000 + WELCOME_STALL_NOTICE_MS), 0);
  assert.equal(welcomeStallDelayMs(0, 10 * WELCOME_STALL_NOTICE_MS), 0);
});
