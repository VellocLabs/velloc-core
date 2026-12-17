import {
  CrLitElement,
  css,
  html,
  nothing,
  type CSSResultGroup,
} from 'chrome://resources/lit/v3_0/lit.rollup.js';
import {
  onBootProgress,
  onBuildInfo,
  onDismissBootWelcome,
  onMainContentsLayout,
  onShellSignalsLost,
  type BootProgressPayload,
  type BuildInfoPayload,
  type MainContentsLayoutPayload,
} from './nexus_shell_client.js';

import {sendWithPromise} from 'chrome://resources/js/cr.js';

import './nexus_welcome.js';
import './nexus_guest_recovery.js';
import {isNexusFirstRun, isNexusRuntimeRunning} from './nexus_shared.js';
import {LOADING_STAGE_ORDER, type LoadingStage, WELCOME_FADE_MS} from './nexus_welcome.js';
import {bootstrapNexusGuest} from './nexus_runtime_bootstrap.js';
import {
  bootWaitNotice,
  bootWelcomeIsQuiet,
  guestHasAnswered,
  guestStageIsProgress,
  WELCOME_STALL_NOTICE_MS,
  welcomeDismissDelayMs,
} from './nexus_panel_id.js';

// How long a first run sits on the boot welcome before its subtitle switches
// to the first-run patience note.
const FIRST_RUN_NOTE_DELAY_MS = 10_000;

export class NexusViewElement extends CrLitElement {
  static get is() {
    return 'nexus-view';
  }

  static override styles: CSSResultGroup = css`
    :host {
      display: flex;
      flex: 1 1 auto;
      height: 100%;
      min-height: 0;
      width: 100%;
      /* Make the host a containing block for the absolutely positioned
       * children: the boot-time welcome overlay AND the
       * <main-contents-view> overlay (whose inline left/top/width/height
       * are written in host coordinates by applyMainContentsLayout_). */
      position: relative;
      -webkit-app-region: no-drag;
      overflow: hidden;
      /* The <webview> is allowtransparency; until the guest paints, this is
       * what shows through. Same neutral as <nexus-page> and the guest's own
       * pre-stylesheet ground. */
      background: var(--color-toolbar);
    }

    /* The native main-contents-view holder. The guest owns the geometry:
     * each session's webview_area placeholder (MultiSessionShell) reports
     * its rect through the SharedWorker as nexus.ui.mainContentsLayout,
     * and applyMainContentsLayout_() mirrors it into this element's inline
     * styles. The NativeViewHolder machinery then measures the element
     * (ResizeObserver + style-attribute MutationObserver) and pushes the
     * bounds + visibility over Mojo — display:none reports visible:false.
     * Hidden until the first visible report; no flex participation. */
    main-contents-view {
      position: absolute;
      display: none;
    }

    webview#nexusPane {
      flex: 1 1 auto;
      min-height: 0;
      min-width: 0;
      width: 100%;
      height: 100%;
    }

    /* Boot-time: keep the <webview> at full layout size but visually
     * hidden so the inner React app lays out at the real conversation
     * viewport and produces compositor frames the entire time the
     * <nexus-welcome> overlay is up. Reveal is a pure visibility flip —
     * no compositor wake-up. The <webview> tag is a GuestView spawning a
     * separate guest process; visibility:hidden propagates correctly
     * through the embedder so the guest stays mounted but invisible. */
    webview#nexusPane.tiny-corner {
      visibility: hidden;
    }

    /* The welcome overlay covers the entire <nexus-view> host width during
     * boot. The guest <webview> is always full-bleed underneath it. */
    nexus-welcome.welcome-overlay {
      position: absolute;
      inset: 0;
      width: 100%;
      height: 100%;
      z-index: 10;
    }

    /* Same geometry as the welcome overlay, one layer above it: the two are
     * mutually exclusive in render(), but the guest <webview> underneath may
     * be showing a 404 body and must stay covered. */
    nexus-guest-recovery.recovery-overlay {
      position: absolute;
      inset: 0;
      width: 100%;
      height: 100%;
      z-index: 11;
    }
  `;

  // Latches once: controls the <nexus-welcome> overlay AND the
  // <webview#nexusPane>'s visibility. Flipped on the
  // 'nexusDismissBootWelcome' event (fired when the React guest calls
  // nexus.ui.dismissBootWelcome), on a failed guest, or when the runtime
  // refuses this panel for good.
  private bootWelcomeDismissed_ = false;
  // The guest runtime has never finished booting on this profile. Read once:
  // a reload after the first successful boot reads false.
  private readonly firstRun_ = isNexusFirstRun();
  // The page joins a runtime that already runs: the welcome is a plain
  // surface and holds for no build time.
  private readonly quietWelcome_ =
      bootWelcomeIsQuiet(isNexusRuntimeRunning(), this.firstRun_);
  // The overlay drew the last window's frame: the host keeps the mark
  // (`last-frame-drawn`) after the overlay is gone.
  private onLastFrameShown_() {
    this.toggleAttribute('last-frame-drawn', true);
    this.pageUnderFrame_ = true;
    this.requestUpdate();
  }
  // The opaque overlay draws the frame: the webview under it is shown, so the
  // page lays out and runs its frames before the hand-over; a hidden guest
  // runs none.
  private pageUnderFrame_ = false;
  // A closed overlay that held the last window's frame stays until the frame
  // is sharp, then for WELCOME_FADE_MS, fading over the revealed page; the
  // host keeps the mark (`last-frame-faded`).
  private welcomeLeaving_ = false;
  private welcomeFading_ = false;
  private welcomeLeaveTimer_: number|null = null;
  // Set FIRST_RUN_NOTE_DELAY_MS into a first run's welcome; passed down to
  // <nexus-welcome>, which then shows the patience note.
  private firstRunNoteShown_ = false;
  private firstRunNoteTimer_: number|null = null;
  // Latches once markRuntimeBooted has been sent for this page.
  private bootRecorded_ = false;
  // Guest bundle build time (ISO string), pushed once by the guest early in
  // boot via nexus.ui.buildInfo. Empty until it arrives; passed down to the
  // <nexus-welcome> overlay whose footer renders it. Applied via
  // requestUpdate() (like bootWelcomeDismissed_) — a single low-frequency
  // event, not a per-frame stream.
  private buildTime_ = '';
  // Current boot stage, advanced by the host handshake (bootstrapNexusGuest)
  // and passed to <nexus-welcome> for the footer's live loading-status
  // segment. Applied via requestUpdate() like the other overlay inputs.
  private loadingStage_: LoadingStage = 'starting';
  // Latest guest-reported webview_area geometry, null until the first event.
  // Applied imperatively: the guest streams one event per frame during drags.
  private mainContentsLayout_: MainContentsLayoutPayload|null = null;
  private mainContentsEl_: HTMLElement|null = null;
  // Set when the guest is known not to be coming up: either the `nexus-init`
  // handshake never got an ack (bootstrapNexusGuest's onFailure — the case
  // that matters, because a wrong-but-valid URL yields a 404 the <webview>
  // loads SUCCESSFULLY) or the load failed at the network layer (loadabort).
  // Non-null renders <nexus-guest-recovery>, which is the only in-product way
  // back from a bad `nexus.webapp_url` — the pref's other editor lives in the
  // guest's own Settings · About page, i.e. inside the app that just failed.
  private guestFailureUrl_: string|null = null;
  // Why the guest failed (onGuestFailure_'s `reason`), for the offline test.
  private guestFailureReason_ = '';
  // `online` / `offline` on window: while the recovery overlay is up it
  // follows the connection (see isGuestOffline_), and coming back online
  // retries the guest by itself — the offline overlay promises exactly that.
  private readonly onConnectionChange_ = () => this.onConnectionChanged_();
  private dismissBootWelcomeUnsubscribe_: (() => void)|null = null;
  private shellSignalsLostUnsubscribe_: (() => void)|null = null;
  private mainContentsLayoutUnsubscribe_: (() => void)|null = null;
  private buildInfoUnsubscribe_: (() => void)|null = null;
  private bootProgressUnsubscribe_: (() => void)|null = null;
  // Fires when the welcome has seen no sign of progress for
  // WELCOME_STALL_NOTICE_MS: it then offers a reload. It closes nothing.
  private welcomeStallTimer_: number|null = null;
  private welcomeStalled_ = false;
  // The last stage the guest reported, to tell a new stage from a repeat.
  private lastGuestStage_: string|null = null;
  // When the build time first reached the open welcome; a dismissal holds
  // until it has been on screen for BUILD_TIME_MIN_VISIBLE_MS.
  private buildTimeShownAt_: number|null = null;
  private dismissHoldTimer_: number|null = null;

  constructor() {
    super();
    // Register listeners as early as possible — before the element is even
    // attached — so a fast broadcast can't race past us. The bridge
    // transport attaches lazily on the first subscribe and reuses the
    // same connection across both event types. (The SharedWorker also
    // replays the last mainContentsLayout to each newly attached WebUI
    // port, so even a missed live broadcast self-heals on attach.)
    this.dismissBootWelcomeUnsubscribe_ = onDismissBootWelcome(
        () => this.onDismissBootWelcome_());
    this.shellSignalsLostUnsubscribe_ =
        onShellSignalsLost(() => this.onShellSignalsLost_());
    this.mainContentsLayoutUnsubscribe_ = onMainContentsLayout(
        payload => this.onMainContentsLayout_(payload));
    this.buildInfoUnsubscribe_ = onBuildInfo(
        payload => this.onBuildInfo_(payload));
    this.bootProgressUnsubscribe_ = onBootProgress(
        payload => this.onBootProgress_(payload));
    window.addEventListener('online', this.onConnectionChange_);
    window.addEventListener('offline', this.onConnectionChange_);
  }

  override firstUpdated() {
    this.mainContentsEl_ =
        this.shadowRoot?.querySelector('main-contents-view') ?? null;
    this.applyMainContentsLayout_();
    if (this.firstRun_ && !this.bootWelcomeDismissed_) {
      this.firstRunNoteTimer_ = setTimeout(() => {
        this.firstRunNoteTimer_ = null;
        this.firstRunNoteShown_ = true;
        this.requestUpdate();
      }, FIRST_RUN_NOTE_DELAY_MS);
    }
    // Hand the guest <webview> off to the bootstrap controller. It sets the
    // src, runs the nexus-init handshake, calls
    // NexusBridgeBootstrap.guestReady(), and forwards the bridge ports
    // returned by the browser process to the webview. After that, the
    // SharedWorker inside the guest talks directly to NexusBridgePortService
    // — no chrome://glic intermediate.
    const webview = this.shadowRoot?.getElementById('nexusPane');
    if (webview) {
      // `loadabort` only covers network-layer failures (DNS, refused
      // connection). It is a latency optimisation, not the primary trigger:
      // an HTTP 404 — the interface-skew case, where the origin is reachable
      // but does not serve this binary's /runtime/v<N>/ — is a SUCCESSFUL load that
      // never fires it. The handshake timeout below is what catches that.
      webview.addEventListener('loadabort', (e: Event) => {
        const detail = e as Event & {isTopLevel?: boolean, reason?: string};
        // Subframe aborts are the guest's business, and ERR_ABORTED is what
        // our own re-navigation produces — neither means the guest is dead.
        if (detail.isTopLevel === false || detail.reason === 'ERR_ABORTED') {
          return;
        }
        this.onGuestFailure_(null, `loadabort ${detail.reason ?? ''}`.trim());
      });
      void bootstrapNexusGuest(
          webview,
          stage => this.onLoadingStage_(stage),
          detail => this.onGuestFailure_(detail.guestUrl, detail.message))
          .catch((error: unknown) => {
            console.error('[NexusView] bootstrapNexusGuest failed', error);
          });
    } else {
      console.error('[NexusView] missing #nexusPane <webview> element');
    }
  }

  // Reveal the recovery overlay. Latches on the FIRST failure: the handshake
  // and loadabort can both fire for one dead load, and the first has the more
  // useful URL. Also dismisses the boot welcome, which would otherwise cover
  // the recovery UI.
  private onGuestFailure_(guestUrl: string|null, reason: string) {
    if (this.guestFailureUrl_ !== null) {
      return;
    }
    console.error('[NexusView] guest failed to start', {guestUrl, reason});
    this.guestFailureUrl_ = guestUrl ?? '';
    this.guestFailureReason_ = reason;
    if (!this.bootWelcomeDismissed_) {
      this.bootWelcomeDismissed_ = true;
      this.onBootWelcomeClosed_();
    }
    this.clearWelcomeStallTimer_();
    this.clearDismissHoldTimer_();
    this.requestUpdate();
  }

  private recordRuntimeBooted_() {
    if (!this.firstRun_ || this.bootRecorded_) {
      return;
    }
    this.bootRecorded_ = true;
    chrome.send('markRuntimeBooted');
  }

  // Runs once, when bootWelcomeDismissed_ latches.
  private onBootWelcomeClosed_() {
    this.clearFirstRunNoteTimer_();
  }

  private clearFirstRunNoteTimer_() {
    if (this.firstRunNoteTimer_ !== null) {
      clearTimeout(this.firstRunNoteTimer_);
      this.firstRunNoteTimer_ = null;
    }
  }

  // Clears the `nexus.webapp_url` override (empty = built-in default) and
  // restarts the client, which restores the open session. The restart goes by
  // `chrome.send`: that route never answers, and the guest bridge is
  // unreachable from this overlay.
  private async onRecoveryReset_() {
    try {
      await sendWithPromise('setWebappUrl', '');
    } catch (e) {
      // Fall through to the restart anyway: if the pref write failed the panel
      // comes back to this same overlay, which is a better outcome than a
      // dead button.
      console.error('[NexusView] setWebappUrl reset failed', e);
    }
    chrome.send('restartBrowser');
  }

  // A browser-side reload (NexusSettingsHandler::HandleReloadPanel): the
  // page's own `location.reload()` is aborted on this WebUI and leaves the
  // overlay standing, which made Try again a dead button.
  private onRecoveryRetry_() {
    chrome.send('reloadPanel');
  }

  // Offline means the runtime source is not the suspect: the overlay then says
  // so instead of offering to reset it. `navigator.onLine` is the browser's own
  // view; ERR_INTERNET_DISCONNECTED is what a load aborted for the same reason
  // reports, in case the event and the abort race. A first launch with no
  // network is the case this is for — once the guest has loaded online it is
  // served from the HTTP cache and boots offline without ever getting here.
  private isGuestOffline_(): boolean {
    return navigator.onLine === false ||
        this.guestFailureReason_ === 'loadabort ERR_INTERNET_DISCONNECTED';
  }

  private onConnectionChanged_() {
    if (this.guestFailureUrl_ === null) {
      return;
    }
    if (navigator.onLine) {
      this.onRecoveryRetry_();
      return;
    }
    this.requestUpdate();
  }

  // Host-handshake stage source (bootstrapNexusGuest's onStatus callback):
  // starting → connecting → linking → loading.
  private onLoadingStage_(stage: LoadingStage) {
    // Until the guest answers, the handshake's own deadline reports a guest
    // that did not load; the wait for a reload offer starts with the answer.
    if (guestHasAnswered(stage)) {
      this.noteBootProgress_();
    }
    this.advanceLoadingStage_(stage);
  }

  // Guest stage source (nexus.ui.bootProgress broadcast): the post-handshake
  // milestones the host can't observe (rendering, finalizing) PLUS keepalives
  // the SharedWorker re-emits during its long runtime build. The stage is a
  // free-form string on the wire so a newer guest can add stages without
  // breaking us; an unknown value is ignored by advanceLoadingStage_.
  private onBootProgress_(payload: BootProgressPayload) {
    // A repeated stage is the worker's keepalive, sent on a clock whether or
    // not the boot moves, so only a new stage takes the reload offer back.
    if (guestStageIsProgress(this.lastGuestStage_, payload.stage)) {
      this.lastGuestStage_ = payload.stage;
      this.noteBootProgress_();
    }
    this.advanceLoadingStage_(payload.stage as LoadingStage);
  }

  // Single funnel for BOTH stage sources. Advances the footer's loading-status
  // strictly FORWARD (by LOADING_STAGE_ORDER): the host handshake callback and
  // the guest's real-milestone `bootProgress` broadcasts feed it over two
  // channels, so a late-arriving earlier stage — or an unknown stage from a
  // newer guest — must never move the footer backwards. There is deliberately
  // NO timed advance: every stage change reflects a real boot event.
  private advanceLoadingStage_(stage: LoadingStage) {
    const next = LOADING_STAGE_ORDER.indexOf(stage);
    const current = LOADING_STAGE_ORDER.indexOf(this.loadingStage_);
    if (next < 0 || next <= current) {
      return;
    }
    this.loadingStage_ = stage;
    this.requestUpdate();
    // Progress is noted in the two signal entry points (onLoadingStage_ /
    // onBootProgress_), so a stage this footer does not know still counts.
  }

  override disconnectedCallback(): void {
    if (this.welcomeLeaveTimer_ !== null) {
      clearTimeout(this.welcomeLeaveTimer_);
      this.welcomeLeaveTimer_ = null;
      this.welcomeLeaving_ = false;
      this.welcomeFading_ = false;
    }
    if (this.dismissBootWelcomeUnsubscribe_) {
      this.dismissBootWelcomeUnsubscribe_();
      this.dismissBootWelcomeUnsubscribe_ = null;
    }
    if (this.shellSignalsLostUnsubscribe_) {
      this.shellSignalsLostUnsubscribe_();
      this.shellSignalsLostUnsubscribe_ = null;
    }
    if (this.mainContentsLayoutUnsubscribe_) {
      this.mainContentsLayoutUnsubscribe_();
      this.mainContentsLayoutUnsubscribe_ = null;
    }
    if (this.buildInfoUnsubscribe_) {
      this.buildInfoUnsubscribe_();
      this.buildInfoUnsubscribe_ = null;
    }
    if (this.bootProgressUnsubscribe_) {
      this.bootProgressUnsubscribe_();
      this.bootProgressUnsubscribe_ = null;
    }
    this.clearWelcomeStallTimer_();
    this.clearDismissHoldTimer_();
    this.clearFirstRunNoteTimer_();
    window.removeEventListener('online', this.onConnectionChange_);
    window.removeEventListener('offline', this.onConnectionChange_);
    super.disconnectedCallback();
  }

  // The guest's own ready signal: the only thing that closes the welcome
  // short of a failed guest, and what proves the runtime booted.
  private onDismissBootWelcome_() {
    this.recordRuntimeBooted_();
    if (this.bootWelcomeDismissed_) {
      return;
    }
    // A build time that just reached the footer stays readable first.
    const hold =
        welcomeDismissDelayMs(this.buildTimeShownAt_, performance.now());
    if (hold > 0) {
      // The boot is over: nothing is stalled while the build time is read.
      this.clearWelcomeStallTimer_();
      if (this.welcomeStalled_) {
        this.welcomeStalled_ = false;
        this.requestUpdate();
      }
      if (this.dismissHoldTimer_ === null) {
        this.dismissHoldTimer_ = setTimeout(() => {
          this.dismissHoldTimer_ = null;
          this.buildTimeShownAt_ = null;
          this.onDismissBootWelcome_();
        }, hold);
      }
      return;
    }
    this.closeWelcome_();
  }

  // The runtime refused this panel for good, so the ready signal cannot come:
  // the welcome closes to show the guest as it is. Nothing is recorded as a
  // finished boot.
  private onShellSignalsLost_() {
    if (this.bootWelcomeDismissed_) {
      return;
    }
    this.closeWelcome_();
  }

  // The window may draw the last frame natively over this page until the
  // page's own sharp copy is about to fade, or its UI is up without one (P-6).
  private lastFrameCoverReleased_ = false;
  private releaseLastFrameCover_() {
    if (this.lastFrameCoverReleased_) {
      return;
    }
    this.lastFrameCoverReleased_ = true;
    chrome.send('releaseLastFrameCover');
  }

  private closeWelcome_() {
    const welcome = this.shadowRoot?.querySelector('nexus-welcome');
    if (welcome?.showsLastFrame && this.welcomeLeaveTimer_ === null) {
      // The overlay stays until its frame is sharp, then fades.
      this.welcomeLeaving_ = true;
      this.welcomeLeaveTimer_ = setTimeout(() => {
        this.welcomeFading_ = true;
        this.releaseLastFrameCover_();
        this.toggleAttribute('last-frame-faded', true);
        this.requestUpdate();
        this.welcomeLeaveTimer_ = setTimeout(() => {
          this.welcomeLeaveTimer_ = null;
          this.welcomeLeaving_ = false;
          this.welcomeFading_ = false;
          this.requestUpdate();
        }, WELCOME_FADE_MS);
      }, welcome.sharpenLeftMs);
    }
    if (this.welcomeLeaveTimer_ === null) {
      this.releaseLastFrameCover_();
    }
    this.bootWelcomeDismissed_ = true;
    this.clearWelcomeStallTimer_();
    this.clearDismissHoldTimer_();
    this.onBootWelcomeClosed_();
    this.requestUpdate();
    // A layout that arrived during boot (e.g. the SharedWorker's
    // replay-on-attach of a pre-reload session's geometry) was stored but
    // deliberately not applied — apply it now that the guest is visible.
    this.applyMainContentsLayout_();
  }

  private onMainContentsLayout_(payload: MainContentsLayoutPayload) {
    this.mainContentsLayout_ = payload;
    this.applyMainContentsLayout_();
  }

  private onBuildInfo_(payload: BuildInfoPayload) {
    if (payload.buildTime === this.buildTime_) {
      return;
    }
    this.buildTime_ = payload.buildTime;
    if (!this.bootWelcomeDismissed_ && !this.quietWelcome_ &&
        this.buildTime_ && this.buildTimeShownAt_ === null) {
      this.buildTimeShownAt_ = performance.now();
    }
    // Only the overlay renders it, so a re-render after dismissal is wasted;
    // still cheap and harmless (the overlay is gone from the tree by then).
    this.requestUpdate();
  }

  // Mirrors the guest-reported rect into <main-contents-view>'s inline
  // styles, converting guest-viewport coords (1:1 with this page's CSS px —
  // same assumption as ui.setWindowDragRegions) into host-relative offsets
  // for the absolute positioning. While the boot welcome is up the view
  // stays hidden regardless of reports: the SharedWorker survives panel
  // reloads and may replay a stale visible layout from the previous panel
  // life before the rebooting guest posts a fresh state.
  private applyMainContentsLayout_() {
    const el = this.mainContentsEl_;
    if (!el) {
      return;
    }
    const layout = this.mainContentsLayout_;
    const rect = layout?.rect;
    if (!this.bootWelcomeDismissed_ || !layout?.visible || !rect) {
      el.style.display = 'none';
      return;
    }
    const hostRect = this.getBoundingClientRect();
    const webview = this.shadowRoot?.getElementById('nexusPane');
    const baseRect = webview ? webview.getBoundingClientRect() : hostRect;
    el.style.display = 'block';
    el.style.left =
        `${Math.round(baseRect.left - hostRect.left + rect.left)}px`;
    el.style.top = `${Math.round(baseRect.top - hostRect.top + rect.top)}px`;
    el.style.width = `${Math.round(rect.width)}px`;
    el.style.height = `${Math.round(rect.height)}px`;
  }

  // Phase 4: the panel no longer hosts settings (moved into the React guest).
  // `<nexus-page>` calls this to forward the C++ `ui.openNexusSettings`
  // deep-link to the guest <webview>, whose React `MultiSessionShell` listens
  // for `nexus-settings-deep-link` and opens the matching section. Best-effort
  // — a no-op if the guest webview hasn't attached its contentWindow yet.
  public forwardSettingsDeepLink(section: string): void {
    const webview = this.shadowRoot?.getElementById('nexusPane') as
        (HTMLElement & {contentWindow?: Window | null}) | null;
    webview?.contentWindow?.postMessage(
        {type: 'nexus-settings-deep-link', section}, '*');
  }

  // A sign of boot progress: the handshake moved, or the guest reported a
  // stage. Takes back a reload offer and starts the wait for the next one
  // from now, so the offer follows "no progress for a while", not total boot
  // time. Nothing here closes the welcome.
  private noteBootProgress_() {
    if (this.bootWelcomeDismissed_ || this.dismissHoldTimer_ !== null ||
        !this.isConnected) {
      return;
    }
    this.clearWelcomeStallTimer_();
    if (this.welcomeStalled_) {
      this.welcomeStalled_ = false;
      this.requestUpdate();
    }
    this.welcomeStallTimer_ = setTimeout(() => {
      this.welcomeStallTimer_ = null;
      this.welcomeStalled_ = true;
      this.releaseLastFrameCover_();
      console.warn(bootWaitNotice(
          `welcome (stage ${this.loadingStage_})`,
          'boot progress or the ready signal of the guest',
          WELCOME_STALL_NOTICE_MS));
      this.requestUpdate();
    }, WELCOME_STALL_NOTICE_MS);
  }

  private clearWelcomeStallTimer_() {
    if (this.welcomeStallTimer_ !== null) {
      clearTimeout(this.welcomeStallTimer_);
      this.welcomeStallTimer_ = null;
    }
  }

  private clearDismissHoldTimer_() {
    if (this.dismissHoldTimer_ !== null) {
      clearTimeout(this.dismissHoldTimer_);
      this.dismissHoldTimer_ = null;
    }
  }

  protected override render() {
    // <webview#nexusPane> stays mounted and full-bleed; <main-contents-view> is
    // an overlay tracking the guest's reports. While the boot welcome is up the
    // webview keeps its layout size but is hidden (`tiny-corner`), so reveal is
    // a pure visibility flip. The guest draws the pane's own frame, so the
    // native view reports no background colour and no radius: the host then
    // paints no corner overlay over the tab.
    return html`
      <webview id="nexusPane" name="nexus-ui"
               class=${this.bootWelcomeDismissed_ || this.pageUnderFrame_ ?
          '' : 'tiny-corner'}
               partition="persist:nexus" allowtransparency="on">
      </webview>
      <main-contents-view background-color="" corner-radius="0">
      </main-contents-view>
      ${this.bootWelcomeDismissed_ && !this.welcomeLeaving_ ? nothing : html`
        <nexus-welcome class="welcome-overlay"
            ?leaving=${this.welcomeLeaving_}
            ?fading=${this.welcomeFading_}
            .buildTime=${this.buildTime_}
            .loadingStage=${this.loadingStage_}
            .firstRunNote=${this.firstRunNoteShown_}
            .stalled=${this.welcomeStalled_}
            .quiet=${this.quietWelcome_}
            @nexus-last-frame-shown=${this.onLastFrameShown_}
            @nexus-welcome-reload=${this.onRecoveryRetry_}></nexus-welcome>
      `}
      ${this.guestFailureUrl_ === null ? nothing : html`
        <nexus-guest-recovery class="recovery-overlay"
            .guestUrl=${this.guestFailureUrl_}
            .offline=${this.isGuestOffline_()}
            @nexus-guest-recovery-reset=${this.onRecoveryReset_}
            @nexus-guest-recovery-retry=${this.onRecoveryRetry_}>
        </nexus-guest-recovery>
      `}
    `;
  }
}

declare global {
  interface HTMLElementTagNameMap {
    'nexus-view': NexusViewElement;
  }
}

customElements.define(NexusViewElement.is, NexusViewElement);
