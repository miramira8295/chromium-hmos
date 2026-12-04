/* Copyright 2026. Licensed under the Apache License, Version 2.0. */
import display from '@ohos.display';

export interface DisplayBrightnessNativePort {
  UpdateDisplayBrightness(displayId: number, sdrNits: number,
    currentHeadroom: number, maxHeadroom: number): void;
}

const MIN_PUBLISH_INTERVAL_MS: number = 80;
const HEADROOM_EPSILON: number = 0.001;
const HEADROOM_IMMEDIATE_DELTA: number = 0.15;
const SDR_NITS_EPSILON: number = 0.05;
const SDR_NITS_IMMEDIATE_ABS: number = 5.0;
const SDR_NITS_IMMEDIATE_RATIO: number = 0.05;
const HDR_ACTIVE_THRESHOLD: number = 1.001;
const HEADROOM_CEILING_EPSILON: number = 0.005;

// Public API 22. Query before Chromium startup; keep all backends up to date
// using system events, with no per-frame calls into the display service.
// Continuous HDR brightness ramps fire at display refresh rate (~120 Hz);
// coalesce intermediate ramp steps while keeping startup, display changes,
// HDR boundary transitions, and the final steady-state value immediate/exact.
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
  private lastPublishedSdrNits: number = 0;
  private lastPublishedHeadroom: number = 0;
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
      this.port.UpdateDisplayBrightness(0, 0, 0, 0);
      this.warn(error);
    }
  }

  destroy(): void {
    this.clearPendingPublish();
    this.displayId = -1;
    this.hasPublished = false;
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

  private isDuplicateOfPublished(info: display.BrightnessInfo): boolean {
    return this.hasPublished &&
      this.displayId === this.lastPublishedDisplayId &&
      Math.abs(info.sdrNits - this.lastPublishedSdrNits) < SDR_NITS_EPSILON &&
      Math.abs(info.currentHeadroom - this.lastPublishedHeadroom) < HEADROOM_EPSILON &&
      Math.abs(info.maxHeadroom - this.lastPublishedMaxHeadroom) < HEADROOM_EPSILON;
  }

  private shouldPublishImmediately(info: display.BrightnessInfo, nowMs: number): boolean {
    if (!this.hasPublished || this.displayId !== this.lastPublishedDisplayId) {
      return true;
    }
    if (nowMs - this.lastPublishAtMs >= MIN_PUBLISH_INTERVAL_MS) {
      return true;
    }
    const enteringOrLeavingHdr =
      (info.currentHeadroom > HDR_ACTIVE_THRESHOLD) !==
      (this.lastPublishedHeadroom > HDR_ACTIVE_THRESHOLD);
    if (enteringOrLeavingHdr) {
      return true;
    }
    const reachedCeiling =
      (info.maxHeadroom - info.currentHeadroom) <= HEADROOM_CEILING_EPSILON &&
      (this.lastPublishedMaxHeadroom - this.lastPublishedHeadroom) > HEADROOM_CEILING_EPSILON;
    if (reachedCeiling) {
      return true;
    }
    if (Math.abs(info.currentHeadroom - this.lastPublishedHeadroom) >= HEADROOM_IMMEDIATE_DELTA ||
      Math.abs(info.maxHeadroom - this.lastPublishedMaxHeadroom) >= HEADROOM_IMMEDIATE_DELTA) {
      return true;
    }
    const sdrJumpThreshold = Math.max(
      SDR_NITS_IMMEDIATE_ABS,
      this.lastPublishedSdrNits * SDR_NITS_IMMEDIATE_RATIO);
    return Math.abs(info.sdrNits - this.lastPublishedSdrNits) >= sdrJumpThreshold;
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
    this.lastPublishedSdrNits = info.sdrNits;
    this.lastPublishedHeadroom = info.currentHeadroom;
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
