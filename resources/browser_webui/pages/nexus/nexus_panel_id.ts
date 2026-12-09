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
 * goes on waiting. A runtime that refuses the panel for good closes it, since
 * the signal cannot come on that load. Pure, so the rules are testable without
 * a browser.
 */

export const BUILD_TIME_MIN_VISIBLE_MS = 2_000;
export const WELCOME_STALL_NOTICE_MS = 25_000;
/**
 * A boot wait with no deadline still unanswered after this long is reported
 * once in the console, naming what it waits for. It decides nothing.
 */
export const BOOT_WAIT_NOTICE_MS = 5_000;

/** The console line for a boot wait that passed BOOT_WAIT_NOTICE_MS. */
export function bootWaitNotice(
    step: string, waitingFor: string, waitedMs: number): string {
  return `[nexus-boot] ${step}: still waiting for ${waitingFor} after ${
      Math.round(waitedMs / 1000)} s`;
}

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
 * Whether the boot welcome is quiet: a plain surface with no greeting, footer
 * or build-time hold. So it is when the page joins a runtime that already
 * runs (a window opened again while its sessions ran on), where nothing boots
 * and the page only has to draw. A first run is never quiet.
 */
export function bootWelcomeIsQuiet(
    runtimeRunning: boolean, firstRun: boolean): boolean {
  return runtimeRunning && !firstRun;
}

/** A width and height in CSS pixels. */
export interface FrameSize {
  width: number;
  height: number;
}

/**
 * How far, in CSS pixels, a window may differ in width or height from the
 * frame a closed window left and still draw it. A window placed beside
 * another one comes back a few pixels larger.
 */
export const LAST_FRAME_SIZE_SLACK = 8;

/**
 * Whether the frame a closed window left still matches this window: drawn
 * unscaled from the top-left corner it covers the viewport to within
 * LAST_FRAME_SIZE_SLACK. A window that came back at another size draws no
 * frame, since its layout would not line up with the picture.
 */
export function lastFrameFits(
    frame: FrameSize|null, viewport: FrameSize): boolean {
  return frame !== null && frame.width > 0 && frame.height > 0 &&
      Math.abs(frame.width - viewport.width) <= LAST_FRAME_SIZE_SLACK &&
      Math.abs(frame.height - viewport.height) <= LAST_FRAME_SIZE_SLACK;
}

/**
 * Whether the runtime's `bye` to this panel means its shell signals will never
 * come on this load, so the welcome has nothing left to wait for: a protocol
 * version the runtime does not serve, a refused panel, or a runtime that did
 * not come up. A panel that was replaced, or a runtime that is shutting down,
 * is followed by a new connection instead. An unknown code is not final.
 */
export function shellRefusalIsFinal(code: string): boolean {
  return code === 'protocol_too_old' || code === 'protocol_too_new' ||
      code === 'unauthorized' || code === 'runtime_unavailable';
}

/**
 * Whether a handshake stage means the guest has answered. Before that the
 * handshake's own deadline reports a guest that did not load, so the welcome
 * does not offer a reload of its own.
 */
export function guestHasAnswered(stage: string): boolean {
  return stage !== 'starting' && stage !== 'connecting';
}

/**
 * Whether a stage the guest reports is boot progress. The worker repeats its
 * current stage on a clock, whether or not the boot moves, so a repeat is not
 * progress: only a stage other than the last one reported is.
 */
export function guestStageIsProgress(
    lastReported: string|null, stage: string): boolean {
  return stage !== lastReported;
}
