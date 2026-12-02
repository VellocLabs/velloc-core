// Copyright 2025 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

/**
 * This panel's id. One window is one panel; the guest and this page meet on
 * `shell/<panelId>`, so one window's layout frames cannot move another's native
 * views. Minted per page load and sent in the `nexus-init` payload.
 */

let cached: string|undefined;

export function panelId(): string {
  if (cached === undefined) {
    const random = globalThis.crypto?.randomUUID?.() ??
        `${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 10)}`;
    cached = `panel-${random}`;
  }
  return cached;
}

/**
 * When the boot welcome may close: only on the guest's own signal, and a
 * build time it shows stays readable first (P-6). No clock closes it: after
 * WELCOME_STALL_NOTICE_MS with no sign of progress it offers a reload and
 * goes on waiting. Pure, so the rules are testable without a browser.
 */

export const BUILD_TIME_MIN_VISIBLE_MS = 2_000;
export const WELCOME_STALL_NOTICE_MS = 25_000;

/**
 * Milliseconds a dismissal must still wait. `buildTimeShownAt` is when the
 * build time first reached the welcome, null when it has not (nothing to
 * hold for).
 */
export function welcomeDismissDelayMs(
    buildTimeShownAt: number|null, now: number): number {
  if (buildTimeShownAt === null) {
    return 0;
  }
  return Math.max(0, buildTimeShownAt + BUILD_TIME_MIN_VISIBLE_MS - now);
}

/**
 * Milliseconds until the welcome offers a reload: WELCOME_STALL_NOTICE_MS
 * after the last sign of progress.
 */
export function welcomeStallDelayMs(lastProgressAt: number, now: number): number {
  return Math.max(0, lastProgressAt + WELCOME_STALL_NOTICE_MS - now);
}
