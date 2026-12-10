import { common } from '@kit.AbilityKit';
import { print } from '@kit.BasicServicesKit';
import { fileIo, fileUri } from '@kit.CoreFileKit';

function unlinkQuietly(filePath: string): void {
  if (!filePath || filePath.startsWith('file://')) {
    return;
  }
  fileIo.unlink(filePath).catch(() => {
  });
}

export class SystemPrintAdapter {
  static async printPdf(context: common.UIAbilityContext, filePath: string,
    rawFilePath?: string): Promise<void> {
    if (!filePath || filePath.trim().length === 0) {
      return;
    }
    if (!canIUse('SystemCapability.Print.PrintFramework')) {
      unlinkQuietly(rawFilePath ?? filePath);
      throw new Error('System printing is not supported on this device');
    }
    // The print service reads the file from its own process and only accepts a
    // file:// URI; a sandbox path makes its preview say the format is unsupported.
    const uri = filePath.startsWith('/') ? fileUri.getUriFromPath(filePath) : filePath;
    const cleanupPath = rawFilePath ?? (filePath.startsWith('/') ? filePath : '');
    try {
      const task = await print.print([uri], context);
      const cleanup = (): void => unlinkQuietly(cleanupPath);
      task.on('succeed', cleanup);
      task.on('fail', cleanup);
      task.on('cancel', cleanup);
    } catch (error) {
      unlinkQuietly(cleanupPath);
      throw (error instanceof Error ? error : new Error(String(error)));
    }
  }
}
