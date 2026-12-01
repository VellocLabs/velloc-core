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
 * When the boot welcome may close: a build time it shows stays readable, and
 * the dismiss fallback waits while the runtime is silent (P-6). Pure, so the
 * rules are testable without a browser.
 */

export const BUILD_TIME_MIN_VISIBLE_MS = 2_000;
export const RUNTIME_SILENT_FALLBACK_CAP_MS = 90_000;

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
 * Whether an expired dismiss fallback may close the welcome. `bootStartedAt`
 * is when the panel armed its first fallback.
 */
export function welcomeFallbackMayFire(
    heardFromRuntime: boolean, bootStartedAt: number, now: number): boolean {
  return heardFromRuntime || now - bootStartedAt >= RUNTIME_SILENT_FALLBACK_CAP_MS;
}

/**
 * Milliseconds until the next dismiss-fallback check: `fallbackMs`, cut short
 * while the runtime is silent so the check lands on the cap, not past it.
 */
export function welcomeFallbackDelayMs(
    fallbackMs: number, heardFromRuntime: boolean, bootStartedAt: number,
    now: number): number {
  if (heardFromRuntime) {
    return fallbackMs;
  }
  return Math.min(
      fallbackMs,
      Math.max(0, bootStartedAt + RUNTIME_SILENT_FALLBACK_CAP_MS - now));
}
