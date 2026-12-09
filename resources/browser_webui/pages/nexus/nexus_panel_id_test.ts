// Copyright 2025 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Run: node --test src/custom_browser/resources/browser_webui/pages/nexus/nexus_panel_id_test.ts
import assert from 'node:assert/strict';
import {test} from 'node:test';

import {
  BUILD_TIME_MIN_VISIBLE_MS,
  bootWelcomeIsQuiet,
  bootWaitNotice,
  guestHasAnswered,
  guestStageIsProgress,
  lastFrameFits,
  shellRefusalIsFinal,
  welcomeDismissDelayMs,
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

test('a refusal that ends the panel\'s signals for this load is final', () => {
  for (const code of ['protocol_too_old', 'protocol_too_new', 'unauthorized', 'runtime_unavailable']) {
    assert.equal(shellRefusalIsFinal(code), true, code);
  }
});

test('a replaced panel, a runtime shutting down and an unknown code are not final', () => {
  for (const code of ['replaced', 'shutting_down', 'something_new', '']) {
    assert.equal(shellRefusalIsFinal(code), false, code);
  }
});

test('the guest has answered from the stage after the handshake ack', () => {
  assert.equal(guestHasAnswered('starting'), false);
  assert.equal(guestHasAnswered('connecting'), false);
  for (const stage of ['linking', 'loading', 'rendering', 'finalizing']) {
    assert.equal(guestHasAnswered(stage), true, stage);
  }
});

test('a boot wait notice names the step, what it waits for and for how long', () => {
  assert.equal(
      bootWaitNotice('bridge bootstrap', 'the ports', 5_200),
      '[nexus-boot] bridge bootstrap: still waiting for the ports after 5 s');
});

test('a repeated guest stage is not boot progress; a new one is', () => {
  assert.equal(guestStageIsProgress(null, 'rendering'), true);
  assert.equal(guestStageIsProgress('rendering', 'rendering'), false);
  assert.equal(guestStageIsProgress('rendering', 'sessions'), true);
  assert.equal(guestStageIsProgress('sessions', 'a-stage-of-a-newer-guest'), true);
});

test('the welcome is quiet only when the page joins a running runtime', () => {
  assert.equal(bootWelcomeIsQuiet(true, false), true);
  assert.equal(bootWelcomeIsQuiet(false, false), false);
  assert.equal(bootWelcomeIsQuiet(false, true), false);
  assert.equal(bootWelcomeIsQuiet(true, true), false);
});

test('the last frame is drawn only on a window of its own size', () => {
  const frame = {width: 1280, height: 800};
  assert.equal(lastFrameFits(frame, {width: 1280, height: 800}), true);
  assert.equal(lastFrameFits(frame, {width: 1284, height: 796}), true);
  assert.equal(lastFrameFits(frame, {width: 1288, height: 792}), true);
  assert.equal(lastFrameFits(frame, {width: 1289, height: 800}), false);
  assert.equal(lastFrameFits(frame, {width: 1280, height: 720}), false);
  assert.equal(lastFrameFits(null, {width: 1280, height: 800}), false);
  assert.equal(lastFrameFits({width: 0, height: 0}, {width: 0, height: 0}), false);
});
