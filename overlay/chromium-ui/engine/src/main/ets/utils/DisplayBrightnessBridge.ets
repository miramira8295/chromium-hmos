/* Copyright 2026. Licensed under the Apache License, Version 2.0. */
import display from '@ohos.display';

export interface DisplayBrightnessNativePort {
  UpdateDisplayBrightness(displayId: number, sdrNits: number,
    currentHeadroom: number, maxHeadroom: number): void;
}

const MIN_PUBLISH_INTERVAL_MS: number = 80;
const REFERENCE_WHITE_NITS: number = 203.0;
const CONTENT_PEAK_EPSILON_NITS: number = 1.0;
const HEADROOM_IMMEDIATE_DELTA: number = 0.15;
const HDR_ACTIVE_THRESHOLD: number = 1.001;
const HEADROOM_CEILING_EPSILON: number = 0.005;

// Public API 22. Query before Chromium startup; keep all backends up to date
// using system events, with no per-frame calls into the display service.
// Continuous HDR brightness ramps fire at display refresh rate (~120 Hz);
// coalesce intermediate ramp steps while keeping startup, display changes,
// HDR boundary transitions, and the final steady-state value immediate/exact.
// Pure panel sdrNits ramps with steady headroom and sub-nit content peak jitter
// (< 1 nit) are dropped because RenderService applies panel sdrNits itself.
export class DisplayBrightnessBridge {
  private displayId: number = -1;
  private brightnessListening: boolean = false;
  private displayListening: boolean = false;
  private warned: boolean = false;
  private queryReported: boolean = false;
  private eventReported: boolean = false;
  private lastReported: string = "";
  private hasPublished: boolean = false;
  private lastPublishedDisplayId: number = -1;
  private lastPublishedValid: boolean = false;
  private lastPublishedEffectiveHeadroom: number = 0;
  private lastPublishedMaxHeadroom: number = 0;
  private lastPublishAtMs: number = 0;
  private publishTimer: number = -1;
  private pendingInfo: display.BrightnessInfo | null = null;
  private onBrightness = (id: number, info: display.BrightnessInfo): void => {
    if (id !== this.displayId) {
      return;
    }
    if (!this.eventReported) {
      this.report('first-event', info);
      this.eventReported = true;
    }
    this.schedulePublish(info);
  };
  private onDisplay = (_id: number): void => { this.refresh(); };

  private port: DisplayBrightnessNativePort;

  constructor(port: DisplayBrightnessNativePort) {
    this.port = port;
  }

  start(): void {
    // Subscribe first so a change during the initial query is not missed.
    try {
      display.on('brightnessInfoChange', this.onBrightness);
      this.brightnessListening = true;
    } catch (error) {
      this.warn(error);
    }
    try {
      display.on('change', this.onDisplay);
      this.displayListening = true;
    } catch (error) {
      this.warn(error);
    }
    this.refresh();
  }

  refresh(): void {
    this.clearPendingPublish();
    try {
      this.displayId = display.getDefaultDisplaySync().id;
      const info = display.getBrightnessInfo(this.displayId);
      if (!this.queryReported) {
        this.report('first-query', info);
        this.queryReported = true;
      }
      this.publishNow(info);
    } catch (error) {
      // Older systems retain the existing GL defaults / Vulkan SDR10 path.
      this.hasPublished = false;
      this.lastPublishedValid = false;
      this.port.UpdateDisplayBrightness(0, 0, 0, 0);
      this.warn(error);
    }
  }

  destroy(): void {
    this.clearPendingPublish();
    this.displayId = -1;
    this.hasPublished = false;
    this.lastPublishedValid = false;
    if (this.brightnessListening) {
      try {
        display.off('brightnessInfoChange', this.onBrightness);
      } catch (error) {
        this.warn(error);
      }
      this.brightnessListening = false;
    }
    if (this.displayListening) {
      try {
        display.off('change', this.onDisplay);
      } catch (error) {
        this.warn(error);
      }
      this.displayListening = false;
    }
  }

  private clearPendingPublish(): void {
    if (this.publishTimer >= 0) {
      clearTimeout(this.publishTimer);
      this.publishTimer = -1;
    }
    this.pendingInfo = null;
  }

  private isValidInfo(info: display.BrightnessInfo): boolean {
    return Number.isFinite(info.sdrNits) &&
      Number.isFinite(info.currentHeadroom) &&
      Number.isFinite(info.maxHeadroom) &&
      info.sdrNits > 0 &&
      info.currentHeadroom > 0 &&
      info.maxHeadroom > 0;
  }

  private effectiveHeadroom(info: display.BrightnessInfo): number {
    return Math.max(1.0, Math.min(info.currentHeadroom, info.maxHeadroom));
  }

  private contentPeakNits(headroom: number): number {
    return Math.min(REFERENCE_WHITE_NITS * headroom, 10000.0);
  }

  private isDuplicateOfPublished(info: display.BrightnessInfo): boolean {
    if (!this.hasPublished || this.displayId !== this.lastPublishedDisplayId) {
      return false;
    }
    const valid = this.isValidInfo(info);
    if (valid !== this.lastPublishedValid) {
      return false;
    }
    if (!valid) {
      return true;
    }
    const nextHeadroom = this.effectiveHeadroom(info);
    const prevHdr = this.lastPublishedEffectiveHeadroom > HDR_ACTIVE_THRESHOLD;
    const nextHdr = nextHeadroom > HDR_ACTIVE_THRESHOLD;
    if (prevHdr !== nextHdr) {
      return false;
    }
    return Math.abs(
      this.contentPeakNits(nextHeadroom) -
      this.contentPeakNits(this.lastPublishedEffectiveHeadroom)
    ) < CONTENT_PEAK_EPSILON_NITS;
  }

  private shouldPublishImmediately(info: display.BrightnessInfo, nowMs: number): boolean {
    if (!this.hasPublished || this.displayId !== this.lastPublishedDisplayId) {
      return true;
    }
    const valid = this.isValidInfo(info);
    if (valid !== this.lastPublishedValid) {
      return true;
    }
    if (nowMs - this.lastPublishAtMs >= MIN_PUBLISH_INTERVAL_MS) {
      return true;
    }
    if (!valid) {
      return false;
    }
    const nextHeadroom = this.effectiveHeadroom(info);
    const enteringOrLeavingHdr =
      (nextHeadroom > HDR_ACTIVE_THRESHOLD) !==
      (this.lastPublishedEffectiveHeadroom > HDR_ACTIVE_THRESHOLD);
    if (enteringOrLeavingHdr) {
      return true;
    }
    const reachedCeiling =
      (info.maxHeadroom - nextHeadroom) <= HEADROOM_CEILING_EPSILON &&
      (this.lastPublishedMaxHeadroom - this.lastPublishedEffectiveHeadroom) > HEADROOM_CEILING_EPSILON;
    if (reachedCeiling) {
      return true;
    }
    return Math.abs(nextHeadroom - this.lastPublishedEffectiveHeadroom) >= HEADROOM_IMMEDIATE_DELTA;
  }

  private schedulePublish(info: display.BrightnessInfo): void {
    if (this.isDuplicateOfPublished(info)) {
      this.clearPendingPublish();
      return;
    }
    const nowMs = Date.now();
    if (this.shouldPublishImmediately(info, nowMs)) {
      this.clearPendingPublish();
      this.publishNow(info);
      return;
    }
    this.pendingInfo = info;
    if (this.publishTimer < 0) {
      const delay = Math.max(1, MIN_PUBLISH_INTERVAL_MS - (nowMs - this.lastPublishAtMs));
      this.publishTimer = setTimeout(() => {
        this.publishTimer = -1;
        const next = this.pendingInfo;
        this.pendingInfo = null;
        if (next && this.displayId >= 0 && !this.isDuplicateOfPublished(next)) {
          this.publishNow(next);
        }
      }, delay);
    }
  }

  private publishNow(info: display.BrightnessInfo): void {
    const signature = `${this.displayId}:${info.sdrNits}:${info.currentHeadroom}:${info.maxHeadroom}`;
    if (signature !== this.lastReported) {
      this.report('changed', info);
    }
    this.hasPublished = true;
    this.lastPublishedDisplayId = this.displayId;
    this.lastPublishedValid = this.isValidInfo(info);
    this.lastPublishedEffectiveHeadroom =
      this.lastPublishedValid ? this.effectiveHeadroom(info) : 0;
    this.lastPublishedMaxHeadroom = info.maxHeadroom;
    this.lastPublishAtMs = Date.now();
    this.port.UpdateDisplayBrightness(this.displayId, info.sdrNits,
      info.currentHeadroom, info.maxHeadroom);
  }

  private report(source: string, info: display.BrightnessInfo): void {
    this.lastReported = `${this.displayId}:${info.sdrNits}:${info.currentHeadroom}:${info.maxHeadroom}`;
    // Chromium's hilog handler is not installed yet during the initial query.
    console.info(`OHOS brightness bridge: source=${source} display=${this.displayId}` +
      ` sdr_nits=${info.sdrNits} current_headroom=${info.currentHeadroom}` +
      ` max_headroom=${info.maxHeadroom}`);
  }

  private warn(error: Object): void {
    if (!this.warned) {
      console.warn('OHOS brightness: system query/listener unavailable:', error);
      this.warned = true;
    }
  }
}
