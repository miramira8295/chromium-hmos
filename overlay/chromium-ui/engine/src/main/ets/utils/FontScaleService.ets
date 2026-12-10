/*
 * Copyright (c) 2026 The Chromium Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

// The system font size (Settings > Display > Font size), so that web text
// follows it the way the shell's own text does.
//
// Chromium asks once with the method
//   get -> { scale: number }
// and is then sent every change as the event
//   scale { scale: number }
// (see OhosSystemFontScaleWatcher in aura_shell_runtime_bridge.cc, which
// forwards it to Blink's accessibility font scale, independently of page
// zoom). The scale is Configuration.fontSizeScale: 1 is the standard size.
//
// Like the memory level, the font size belongs to the application, so the
// callback is registered once however many windows there are.

import { AbilityConstant, Configuration, EnvironmentCallback, common } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { SystemServiceEmitter, SystemServiceHandler } from './SystemServiceBridge';

const DOMAIN: number = 0x0000;
const TAG: string = 'FontScale';

const emitScales: Set<SystemServiceEmitter> = new Set();
let currentScale: number = 1;
let currentWeightScale: number = 1;
let watching: boolean = false;
let watchingContext: common.ApplicationContext | undefined = undefined;
let callbackId: number = -1;

function validScale(scale: number | undefined): number | undefined {
  return typeof scale === 'number' && isFinite(scale) && scale > 0 ? scale : undefined;
}

class FontScaleWatcher extends EnvironmentCallback {
  onConfigurationUpdated(config: Configuration): void {
    const scale = validScale(config.fontSizeScale);
    const weightScale = validScale(config.fontWeightScale);
    const scaleChanged = scale !== undefined && scale !== currentScale;
    const weightChanged = weightScale !== undefined && weightScale !== currentWeightScale;
    if (!scaleChanged && !weightChanged) {
      return;
    }
    if (scale !== undefined) {
      currentScale = scale;
    }
    if (weightScale !== undefined) {
      currentWeightScale = weightScale;
    }
    hilog.info(DOMAIN, TAG, 'system font scale %{public}f weight %{public}f',
      currentScale, currentWeightScale);
    const data: Record<string, Object> = {
      'scale': currentScale,
      'fontWeightScale': currentWeightScale,
    };
    const primary = emitScales.values().next().value as SystemServiceEmitter | undefined;
    if (primary) {
      try {
        primary('scale', data);
      } catch {
      }
    }
  }

  onMemoryLevel(_level: AbilityConstant.MemoryLevel): void {
  }
}

export class FontScaleService implements SystemServiceHandler {
  private readonly context: common.UIAbilityContext;
  private readonly emitter: SystemServiceEmitter;

  constructor(context: common.UIAbilityContext, emit: SystemServiceEmitter) {
    this.context = context;
    this.emitter = emit;
    emitScales.add(emit);
    currentScale = validScale(context.config.fontSizeScale) ?? currentScale;
    currentWeightScale = validScale(context.config.fontWeightScale) ?? currentWeightScale;
    if (watching) {
      return;
    }
    try {
      const appContext = context.getApplicationContext();
      callbackId = appContext.on('environment', new FontScaleWatcher());
      watchingContext = appContext;
      watching = true;
    } catch (error) {
      hilog.warn(DOMAIN, TAG, 'cannot watch the font scale: %{public}s', String(error));
    }
  }

  dispose(): void {
    emitScales.delete(this.emitter);
    if (emitScales.size === 0 && watching && watchingContext && callbackId >= 0) {
      try {
        watchingContext.off('environment', callbackId);
      } catch {
      }
      watching = false;
      watchingContext = undefined;
      callbackId = -1;
    }
  }

  async handle(method: string, _args: Record<string, Object>): Promise<Object | undefined> {
    if (method !== 'get') {
      throw new Error(`fontscale has no method ${method}`);
    }
    currentScale = validScale(this.context.config.fontSizeScale) ?? currentScale;
    currentWeightScale = validScale(this.context.config.fontWeightScale) ?? currentWeightScale;
    const result: Record<string, Object> = {
      'scale': currentScale,
      'fontWeightScale': currentWeightScale,
    };
    return result;
  }
}
