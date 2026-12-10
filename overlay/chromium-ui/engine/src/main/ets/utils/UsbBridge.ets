/*
 * Copyright 2026 The Chromium Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

import {
  BusinessError,
  commonEventManager,
  serialManager as serial,
  usbManager as usb
} from '@kit.BasicServicesKit';

export interface UsbNativePort {
  SetUsbEventCallback(componentId: string, callback: (commandJson: string) => void): void;
  CompleteUsbMessage(componentId: string, messageJson: string): void;
}

interface UsbCommand {
  id: number;
  method: string;
  deviceName?: string;
  pipeId?: number;
  connectionId?: number;
  platformId?: string;
  reportId?: number;
  size?: number;
  data?: number[];
  portId?: number;
  baudRate?: number;
  dataBits?: number;
  parity?: number;
  stopBits?: number;
}

interface UsbEndpointInfo {
  address: number;
  attributes: number;
  maximumPacketSize: number;
  pollingInterval: number;
}

interface UsbInterfaceInfo {
  interfaceNumber: number;
  alternateSetting: number;
  classCode: number;
  subclassCode: number;
  protocolCode: number;
  interfaceName: string;
  endpoints: UsbEndpointInfo[];
}

interface UsbConfigurationInfo {
  configurationValue: number;
  configurationName: string;
  selfPowered: boolean;
  remoteWakeup: boolean;
  maximumPower: number;
  interfaces: UsbInterfaceInfo[];
}

interface UsbDeviceInfo {
  name: string;
  busNumber: number;
  deviceAddress: number;
  vendorId: number;
  productId: number;
  classCode: number;
  subclassCode: number;
  protocolCode: number;
  usbVersionMajor: number;
  usbVersionMinor: number;
  usbVersionSubminor: number;
  deviceVersionMajor: number;
  deviceVersionMinor: number;
  deviceVersionSubminor: number;
  manufacturerName: string;
  productName: string;
  serialNumber: string;
  permissionGranted: boolean;
  configurations: UsbConfigurationInfo[];
}

interface UsbDescriptorMetadata {
  usbVersionMajor?: number;
  usbVersionMinor?: number;
  usbVersionSubminor?: number;
  deviceVersionMajor?: number;
  deviceVersionMinor?: number;
  deviceVersionSubminor?: number;
  serialNumber?: string;
}

interface UsbReply {
  id: number;
  ok: boolean;
  error?: string;
  errorCode?: number;
  granted?: boolean;
  fileDescriptor?: number;
  pipeId?: number;
  devices?: UsbDeviceInfo[];
  hidDevices?: HidDeviceInfo[];
  connectionId?: number;
  data?: number[];
  ports?: SerialPortInfo[];
  bytesTransferred?: number;
  usbVersionMajor?: number;
  usbVersionMinor?: number;
  usbVersionSubminor?: number;
  deviceVersionMajor?: number;
  deviceVersionMinor?: number;
  deviceVersionSubminor?: number;
  serialNumber?: string;
}

interface UsbEvent {
  event: string;
  connectionId?: number;
  data?: number[];
}

interface HidDeviceInfo {
  platformId: string;
  physicalDeviceId: string;
  vendorId: number;
  productId: number;
  productName: string;
  serialNumber: string;
  reportDescriptor: number[];
}

interface HidConnectionState {
  connectionId: number;
  pipe: usb.USBDevicePipe;
  iface: usb.USBInterface;
  inputEndpoint: usb.USBEndpoint | undefined;
  outputEndpoint: usb.USBEndpoint | undefined;
  activeInputTransfer: usb.UsbDataTransferParams | undefined;
  inputReportSize: number;
  active: boolean;
}

interface SerialPortInfo {
  portId: number;
  deviceName: string;
  vendorId?: number;
  productId?: number;
  productName?: string;
  serialNumber?: string;
}

const USB_ERROR_CODE_FLOOR = 88080000;
const USB_TRANSFER_ENDPOINT_TYPE_MASK = 0x03;
const USB_ENDPOINT_TYPE_INTERRUPT = 3;
const MAX_HID_CONSECUTIVE_ERRORS = 5;

/**
 * Owns HarmonyOS USBDevicePipe, HID connections, serial ports, and hotplug
 * state shared across browser windows inside the same app process.
 */
export class UsbBridge {
  private readonly componentId: string;
  private readonly nativePort: UsbNativePort;
  private destroyed: boolean = false;

  // Native usbfs/HID/serial handles outlive individual WebWindow instances.
  private static readonly activeInstances: Set<UsbBridge> = new Set();
  private static readonly pipes: Map<number, usb.USBDevicePipe | null> = new Map();
  private static readonly hidConnections: Map<number, HidConnectionState> = new Map();
  private static readonly hidDescriptorCache: Map<string, number[]> = new Map();
  private static readonly openSerialPorts: Set<number> = new Set();
  private static readonly serialPendingRx: Map<number, number[]> = new Map();
  private static readonly serialReadQueues: Map<number, Promise<void>> = new Map();
  private static sharedSubscriber: commonEventManager.CommonEventSubscriber | undefined = undefined;
  private static subscriberCreating: boolean = false;
  private static nextHidConnectionId: number = 1;

  constructor(componentId: string, nativePort: UsbNativePort) {
    this.componentId = componentId;
    this.nativePort = nativePort;
    UsbBridge.activeInstances.add(this);
    this.nativePort.SetUsbEventCallback(
      this.componentId,
      (commandJson: string): void => this.onCommand(commandJson)
    );
    UsbBridge.ensureHotplugSubscription().catch((error: Error): void => {
      console.error(`USB hotplug subscription failed: ${String(error)}`);
    });
  }

  destroy(): void {
    this.destroyed = true;
    UsbBridge.activeInstances.delete(this);
    if (UsbBridge.activeInstances.size > 0) {
      return;
    }

    if (UsbBridge.isSerialSupported()) {
      UsbBridge.openSerialPorts.forEach((portId: number): void => {
        try {
          serial.close(portId);
        } catch (_error) {
        }
      });
    }
    UsbBridge.openSerialPorts.clear();
    UsbBridge.serialPendingRx.clear();
    UsbBridge.serialReadQueues.clear();

    if (UsbBridge.isUsbSupported()) {
      UsbBridge.hidConnections.forEach((connection: HidConnectionState): void => {
        UsbBridge.closeHidConnection(connection);
      });
    }
    UsbBridge.hidConnections.clear();
    UsbBridge.hidDescriptorCache.clear();

    if (UsbBridge.sharedSubscriber) {
      try {
        commonEventManager.unsubscribe(UsbBridge.sharedSubscriber);
      } catch (_error) {
      }
      UsbBridge.sharedSubscriber = undefined;
    }
  }

  private static isUsbSupported(): boolean {
    try {
      return canIUse('SystemCapability.USB.USBManager') && usb !== undefined;
    } catch {
      return false;
    }
  }

  private static isSerialSupported(): boolean {
    try {
      return canIUse('SystemCapability.USB.USBManager.Serial') && serial !== undefined;
    } catch {
      return false;
    }
  }

  private static broadcastEvent(event: UsbEvent): void {
    const payload = JSON.stringify(event);
    UsbBridge.activeInstances.forEach((instance: UsbBridge): void => {
      if (!instance.destroyed) {
        try {
          instance.nativePort.CompleteUsbMessage(instance.componentId, payload);
        } catch {
        }
      }
    });
  }

  private static async ensureHotplugSubscription(): Promise<void> {
    if (UsbBridge.sharedSubscriber || UsbBridge.subscriberCreating ||
        UsbBridge.activeInstances.size === 0) {
      return;
    }
    UsbBridge.subscriberCreating = true;
    try {
      const subscribeInfo: commonEventManager.CommonEventSubscribeInfo = {
        events: [
          commonEventManager.Support.COMMON_EVENT_USB_DEVICE_ATTACHED,
          commonEventManager.Support.COMMON_EVENT_USB_DEVICE_DETACHED
        ]
      };
      const subscriber = await commonEventManager.createSubscriber(subscribeInfo);
      if (UsbBridge.activeInstances.size === 0) {
        return;
      }
      UsbBridge.sharedSubscriber = subscriber;
      commonEventManager.subscribe(
        subscriber,
        (error: BusinessError, data: commonEventManager.CommonEventData): void => {
          if (error) {
            console.error(`USB hotplug event failed: ${error.message}`);
            return;
          }
          if (data?.event === commonEventManager.Support.COMMON_EVENT_USB_DEVICE_DETACHED) {
            UsbBridge.hidDescriptorCache.clear();
          }
          UsbBridge.broadcastEvent({ event: 'devicesChanged' });
        }
      );
    } finally {
      UsbBridge.subscriberCreating = false;
    }
  }

  private onCommand(commandJson: string): void {
    if (this.destroyed) {
      return;
    }
    let command: UsbCommand;
    try {
      command = JSON.parse(commandJson) as UsbCommand;
    } catch (error) {
      console.error(`Invalid USB command: ${String(error)}`);
      return;
    }
    this.execute(command).catch((error: Error): void => {
      this.sendError(command.id, error);
    });
  }

  private async execute(command: UsbCommand): Promise<void> {
    switch (command.method) {
      case 'enumerate':
        await this.enumerate(command.id);
        return;
      case 'requestPermission':
        await this.requestPermission(command.id, command.deviceName ?? '');
        return;
      case 'open':
        this.open(command.id, command.deviceName ?? '');
        return;
      case 'close':
        this.close(command.id, command.pipeId ?? 0);
        return;
      case 'hidEnumerate':
        await this.hidEnumerate(command.id);
        return;
      case 'hidOpen':
        this.hidOpen(command.id, command.platformId ?? '', command.size ?? 0);
        return;
      case 'hidClose':
        this.hidClose(command.id, command.connectionId ?? 0);
        return;
      case 'hidWrite':
        await this.hidWrite(command.id, command.connectionId ?? 0,
          command.data ?? [], command.reportId ?? 0);
        return;
      case 'hidGetFeature':
        await this.hidGetFeature(command.id, command.connectionId ?? 0,
          command.reportId ?? 0, command.size ?? 0);
        return;
      case 'hidSendFeature':
        await this.hidSendFeature(command.id, command.connectionId ?? 0,
          command.data ?? [], command.reportId ?? 0);
        return;
      case 'serialEnumerate':
        this.serialEnumerate(command.id);
        return;
      case 'serialOpen':
        await this.serialOpen(command);
        return;
      case 'serialConfigure':
        this.serialConfigure(command);
        return;
      case 'serialRead':
        await this.serialRead(command.id, command.portId ?? -1, command.size ?? 0);
        return;
      case 'serialWrite':
        await this.serialWrite(command.id, command.portId ?? -1, command.data ?? []);
        return;
      case 'serialFlush':
        this.serialFlush(command.id, command.portId ?? -1);
        return;
      case 'serialClose':
        this.serialClose(command.id, command.portId ?? -1);
        return;
      default:
        throw new Error(`Unknown USB method: ${command.method}`);
    }
  }

  private async enumerate(id: number): Promise<void> {
    if (!UsbBridge.isUsbSupported()) {
      this.sendReply({ id: id, ok: true, devices: [] });
      return;
    }
    const rawDevices = usb.getDevices();
    const devices: UsbDeviceInfo[] = [];
    for (const device of rawDevices) {
      const info = this.toDeviceInfo(device);
      if (info.permissionGranted &&
          (info.serialNumber.length === 0 || info.usbVersionMajor === 0)) {
        const metadata = await this.readUsbDescriptorMetadata(device);
        this.applyDescriptorMetadata(info, metadata);
      }
      devices.push(info);
    }
    this.sendReply({ id: id, ok: true, devices: devices });
  }

  private async requestPermission(id: number, deviceName: string): Promise<void> {
    if (!UsbBridge.isUsbSupported()) {
      this.sendReply({ id: id, ok: true, granted: false });
      return;
    }
    if (!deviceName) {
      throw new Error('Missing USB device name');
    }
    const granted = usb.hasRight(deviceName) || await usb.requestRight(deviceName);
    const reply: UsbReply = { id: id, ok: true, granted: granted };
    if (granted) {
      try {
        const device = this.findDevice(deviceName);
        const metadata = await this.readUsbDescriptorMetadata(device);
        reply.usbVersionMajor = metadata.usbVersionMajor;
        reply.usbVersionMinor = metadata.usbVersionMinor;
        reply.usbVersionSubminor = metadata.usbVersionSubminor;
        reply.deviceVersionMajor = metadata.deviceVersionMajor;
        reply.deviceVersionMinor = metadata.deviceVersionMinor;
        reply.deviceVersionSubminor = metadata.deviceVersionSubminor;
        reply.serialNumber = metadata.serialNumber ?? (device.serial || undefined);
      } catch {
      }
    }
    this.sendReply(reply);
  }

  private open(id: number, deviceName: string): void {
    if (!UsbBridge.isUsbSupported()) {
      throw new Error('USB capability not supported');
    }
    const device = this.findDevice(deviceName);
    if (!usb.hasRight(deviceName)) {
      throw new Error('USB device permission has not been granted');
    }
    const pipe = usb.connectDevice(device);
    if (!pipe) {
      throw new Error('Could not connect to USB device');
    }
    const fileDescriptor = usb.getFileDescriptor(pipe);
    // OpenHarmony returns positive error codes (e.g. 88080486/88080488) as well as -1.
    if (fileDescriptor < 0 || fileDescriptor >= USB_ERROR_CODE_FLOOR) {
      try {
        usb.closePipe(pipe);
      } catch {
      }
      throw new Error(`Could not obtain USB device file descriptor: ${fileDescriptor}`);
    }
    UsbBridge.pipes.set(id, pipe);
    this.sendReply({
      id: id,
      ok: true,
      fileDescriptor: fileDescriptor,
      pipeId: id
    });
  }

  private close(id: number, pipeId: number): void {
    const pipe = UsbBridge.pipes.get(pipeId);
    if (pipe === undefined) {
      this.sendReply({ id: id, ok: false, error: 'Unknown WebUSB pipe', errorCode: 22 });
      return;
    }
    if (pipe !== null && UsbBridge.isUsbSupported()) {
      const result = usb.closePipe(pipe);
      if (result !== 0) {
        if (result === 22 || result === -1) {
          UsbBridge.pipes.delete(pipeId);
        }
        this.sendReply({ id: id, ok: false, error: 'Failed to close WebUSB pipe', errorCode: result });
        return;
      }
      UsbBridge.pipes.set(pipeId, null);
    }
    this.sendReply({ id: id, ok: true });
    UsbBridge.pipes.delete(pipeId);
  }

  private async hidEnumerate(id: number): Promise<void> {
    if (!UsbBridge.isUsbSupported()) {
      this.sendReply({ id: id, ok: true, hidDevices: [] });
      return;
    }
    const hidDevices: HidDeviceInfo[] = [];
    for (const device of usb.getDevices()) {
      const hidInterfaces = this.getHidInterfaces(device);
      if (hidInterfaces.length === 0) {
        continue;
      }
      // Never prompt usb.requestRight() unconditionally during background
      // enumeration or unrelated hotplugs; only inspect already-permitted devices.
      if (!usb.hasRight(device.name)) {
        continue;
      }

      let pipe: usb.USBDevicePipe | undefined = undefined;
      try {
        for (const iface of hidInterfaces) {
          const cacheKey = `${device.name}#${iface.id}`;
          let descriptor = UsbBridge.hidDescriptorCache.get(cacheKey);
          if (!descriptor) {
            if (!pipe) {
              pipe = usb.connectDevice(device);
              if (!pipe) {
                break;
              }
            }
            descriptor = await this.readHidReportDescriptor(pipe, iface.id);
            if (descriptor.length > 0) {
              UsbBridge.hidDescriptorCache.set(cacheKey, descriptor);
            }
          }
          if (!descriptor || descriptor.length === 0) {
            continue;
          }
          hidDevices.push({
            platformId: cacheKey,
            physicalDeviceId: device.name,
            vendorId: device.vendorId,
            productId: device.productId,
            productName: device.productName,
            serialNumber: device.serial,
            reportDescriptor: descriptor
          });
        }
      } finally {
        if (pipe) {
          try {
            usb.closePipe(pipe);
          } catch {
          }
        }
      }
    }
    this.sendReply({ id: id, ok: true, hidDevices: hidDevices });
  }

  private hidOpen(id: number, platformId: string, inputReportSize: number): void {
    if (!UsbBridge.isUsbSupported()) {
      throw new Error('USB capability not supported');
    }
    const separator = platformId.lastIndexOf('#');
    if (separator <= 0) {
      throw new Error('Invalid HID platform device ID');
    }
    const deviceName = platformId.substring(0, separator);
    const interfaceNumber = Number(platformId.substring(separator + 1));
    const device = this.findDevice(deviceName);
    if (!usb.hasRight(deviceName)) {
      throw new Error('USB device permission has not been granted');
    }
    const iface = this.getHidInterfaces(device).find(
      (candidate: usb.USBInterface): boolean => candidate.id === interfaceNumber
    );
    if (!iface) {
      throw new Error('HID interface is no longer available');
    }

    const pipe = usb.connectDevice(device);
    if (!pipe) {
      throw new Error('Could not connect to HID device');
    }
    const result = usb.claimInterface(pipe, iface, true);
    if (result !== 0) {
      try {
        usb.closePipe(pipe);
      } catch {
      }
      throw new Error(`Could not claim HID interface: ${result}`);
    }
    const connectionId = UsbBridge.nextHidConnectionId++;
    const connection: HidConnectionState = {
      connectionId: connectionId,
      pipe: pipe,
      iface: iface,
      inputEndpoint: iface.endpoints.find(
        (endpoint: usb.USBEndpoint): boolean =>
          endpoint.direction === usb.USBRequestDirection.USB_REQUEST_DIR_FROM_DEVICE &&
          this.isInterruptEndpoint(endpoint)
      ),
      outputEndpoint: iface.endpoints.find(
        (endpoint: usb.USBEndpoint): boolean =>
          endpoint.direction === usb.USBRequestDirection.USB_REQUEST_DIR_TO_DEVICE &&
          this.isInterruptEndpoint(endpoint)
      ),
      activeInputTransfer: undefined,
      inputReportSize: inputReportSize,
      active: true
    };
    UsbBridge.hidConnections.set(connectionId, connection);
    this.sendReply({ id: id, ok: true, connectionId: connectionId });
    this.readHidInput(connection).catch((error: Error): void => {
      if (connection.active) {
        console.error(`HID input loop failed: ${String(error)}`);
      }
    });
  }

  private hidClose(id: number, connectionId: number): void {
    const connection = UsbBridge.hidConnections.get(connectionId);
    if (connection) {
      UsbBridge.hidConnections.delete(connectionId);
      UsbBridge.closeHidConnection(connection);
    }
    this.sendReply({ id: id, ok: true });
  }

  private static closeHidConnection(connection: HidConnectionState): void {
    connection.active = false;
    if (connection.activeInputTransfer) {
      try {
        usb.usbCancelTransfer(connection.activeInputTransfer);
      } catch {
      }
      connection.activeInputTransfer = undefined;
    }
    try {
      usb.releaseInterface(connection.pipe, connection.iface);
    } catch {
    }
    try {
      usb.closePipe(connection.pipe);
    } catch {
    }
  }

  private async hidWrite(id: number, connectionId: number, data: number[],
    reportId: number): Promise<void> {
    const connection = this.requireHidConnection(connectionId);
    const buffer = new Uint8Array(data);
    let ok = false;
    if (connection.outputEndpoint) {
      const outcome = await this.submitInterruptTransfer(
        connection.pipe, connection.outputEndpoint.address, buffer, 5000);
      ok = outcome.status === usb.UsbTransferStatus.TRANSFER_COMPLETED;
    } else {
      const transferred = await this.hidSetReport(connection, 2, reportId, buffer);
      ok = transferred >= 0;
    }
    this.sendReply({ id: id, ok: ok });
  }

  private async hidGetFeature(id: number, connectionId: number,
    reportId: number, size: number): Promise<void> {
    const connection = this.requireHidConnection(connectionId);
    const buffer = new Uint8Array(Math.max(size, 1));
    if (reportId !== 0) {
      buffer[0] = reportId;
    }
    const params: usb.USBDeviceRequestParams = {
      bmRequestType: 0xA1,
      bRequest: 0x01,
      wValue: (3 << 8) | reportId,
      wIndex: connection.iface.id,
      wLength: buffer.length,
      data: buffer
    };
    const transferred = await usb.usbControlTransfer(connection.pipe, params, 5000);
    if (transferred < 0) {
      throw new Error('Could not read HID feature report');
    }
    this.sendReply({
      id: id,
      ok: true,
      data: this.toNumberArray(buffer, transferred)
    });
  }

  private async hidSendFeature(id: number, connectionId: number, data: number[],
    reportId: number): Promise<void> {
    const connection = this.requireHidConnection(connectionId);
    const transferred = await this.hidSetReport(
      connection, 3, reportId, new Uint8Array(data));
    this.sendReply({ id: id, ok: transferred >= 0 });
  }

  private async hidSetReport(connection: HidConnectionState, reportType: number,
    reportId: number, buffer: Uint8Array): Promise<number> {
    const params: usb.USBDeviceRequestParams = {
      bmRequestType: 0x21,
      bRequest: 0x09,
      wValue: (reportType << 8) | reportId,
      wIndex: connection.iface.id,
      wLength: buffer.length,
      data: buffer
    };
    return await usb.usbControlTransfer(connection.pipe, params, 5000);
  }

  private submitInterruptTransfer(
    pipe: usb.USBDevicePipe,
    endpointAddress: number,
    buffer: Uint8Array,
    timeoutMs: number,
    connection?: HidConnectionState
  ): Promise<usb.SubmitTransferCallback> {
    return new Promise<usb.SubmitTransferCallback>((resolve, reject) => {
      const params: usb.UsbDataTransferParams = {
        devPipe: pipe,
        flags: usb.UsbTransferFlags.USB_TRANSFER_SHORT_NOT_OK,
        endpoint: endpointAddress,
        type: usb.UsbEndpointTransferType.TRANSFER_TYPE_INTERRUPT,
        timeout: timeoutMs,
        length: buffer.length,
        callback: (error: BusinessError, callbackData: usb.SubmitTransferCallback): void => {
          if (connection && connection.activeInputTransfer === params) {
            connection.activeInputTransfer = undefined;
          }
          if (error) {
            reject(error);
            return;
          }
          resolve(callbackData);
        },
        userData: new Uint8Array(0),
        buffer: buffer,
        isoPacketCount: 0
      };
      if (connection) {
        connection.activeInputTransfer = params;
      }
      try {
        usb.usbSubmitTransfer(params);
      } catch (error) {
        if (connection && connection.activeInputTransfer === params) {
          connection.activeInputTransfer = undefined;
        }
        reject(error as Error);
      }
    });
  }

  private async readHidInput(connection: HidConnectionState): Promise<void> {
    const endpoint = connection.inputEndpoint;
    if (!endpoint) {
      return;
    }
    const bufferSize = Math.max(endpoint.maxPacketSize,
      connection.inputReportSize, 1);
    let consecutiveErrors = 0;
    while (connection.active) {
      const buffer = new Uint8Array(bufferSize);
      let result: usb.SubmitTransferCallback;
      try {
        result = await this.submitInterruptTransfer(
          connection.pipe, endpoint.address, buffer, 1000, connection);
      } catch (error) {
        if (!connection.active) {
          return;
        }
        const businessError = error as BusinessError;
        if (businessError.code === 14400008) {
          // Device detached.
          connection.active = false;
          return;
        }
        ++consecutiveErrors;
        if (consecutiveErrors >= MAX_HID_CONSECUTIVE_ERRORS) {
          connection.active = false;
          throw new Error(businessError.message ?? String(error));
        }
        await UsbBridge.delay(25 * consecutiveErrors);
        continue;
      }

      if (!connection.active) {
        return;
      }
      if (result.status === usb.UsbTransferStatus.TRANSFER_COMPLETED) {
        consecutiveErrors = 0;
        if (result.actualLength > 0) {
          UsbBridge.broadcastEvent({
            event: 'hidInput',
            connectionId: connection.connectionId,
            data: this.toNumberArray(buffer, result.actualLength)
          });
        }
        continue;
      }
      if (result.status === usb.UsbTransferStatus.TRANSFER_TIMED_OUT) {
        consecutiveErrors = 0;
        continue;
      }
      if (result.status === usb.UsbTransferStatus.TRANSFER_NO_DEVICE ||
          result.status === usb.UsbTransferStatus.TRANSFER_CANCELED) {
        connection.active = false;
        return;
      }
      ++consecutiveErrors;
      if (consecutiveErrors >= MAX_HID_CONSECUTIVE_ERRORS) {
        connection.active = false;
        return;
      }
      await UsbBridge.delay(25 * consecutiveErrors);
    }
  }

  private serialEnumerate(id: number): void {
    if (!UsbBridge.isSerialSupported()) {
      this.sendReply({ id: id, ok: true, ports: [] });
      return;
    }
    const usbDevices = UsbBridge.isUsbSupported() ? usb.getDevices() : [];
    const ports = serial.getPortList().map((port: serial.SerialPort): SerialPortInfo => {
      const matched = this.matchUsbDeviceForSerialPort(port.deviceName, usbDevices);
      return {
        portId: port.portId,
        deviceName: port.deviceName,
        vendorId: matched?.vendorId,
        productId: matched?.productId,
        productName: matched?.productName,
        serialNumber: matched && usb.hasRight(matched.name) ? matched.serial : undefined
      };
    });
    this.sendReply({ id: id, ok: true, ports: ports });
  }

  private async serialOpen(command: UsbCommand): Promise<void> {
    if (!UsbBridge.isSerialSupported()) {
      throw new Error('Serial capability not supported');
    }
    const portId = this.requireSerialPort(command.portId ?? -1);
    const granted = serial.hasSerialRight(portId) ||
      await serial.requestSerialRight(portId);
    if (!granted) {
      this.sendReply({ id: command.id, ok: false, error: 'Serial port permission denied' });
      return;
    }
    serial.open(portId);
    try {
      serial.setAttribute(portId, this.toSerialAttribute(command));
      UsbBridge.openSerialPorts.add(portId);
      this.sendReply({ id: command.id, ok: true });
    } catch (error) {
      try {
        serial.close(portId);
      } catch {
      }
      const businessError = error as BusinessError;
      throw new Error(businessError.message ?? String(error));
    }
  }

  private serialConfigure(command: UsbCommand): void {
    if (!UsbBridge.isSerialSupported()) {
      throw new Error('Serial capability not supported');
    }
    const portId = this.requireOpenSerialPort(command.portId ?? -1);
    serial.setAttribute(portId, this.toSerialAttribute(command));
    this.sendReply({ id: command.id, ok: true });
  }

  private async serialRead(id: number, portIdValue: number, size: number): Promise<void> {
    if (!UsbBridge.isSerialSupported()) {
      throw new Error('Serial capability not supported');
    }
    const portId = this.requireOpenSerialPort(portIdValue);
    const maxBytes = Math.min(Math.max(size, 1), 8192);
    const previous = UsbBridge.serialReadQueues.get(portId) ?? Promise.resolve();
    let resolveTurn!: () => void;
    const currentTurn = new Promise<void>((resolve) => {
      resolveTurn = resolve;
    });
    UsbBridge.serialReadQueues.set(portId, previous.then(() => currentTurn));
    try {
      await previous;
      if (!UsbBridge.openSerialPorts.has(portId)) {
        throw new Error(`Serial port is not open: ${portId}`);
      }
      const pending = UsbBridge.serialPendingRx.get(portId);
      if (pending && pending.length > 0) {
        const slice = pending.splice(0, maxBytes);
        if (pending.length === 0) {
          UsbBridge.serialPendingRx.delete(portId);
        }
        this.sendReply({
          id: id,
          ok: true,
          data: slice,
          bytesTransferred: slice.length
        });
        return;
      }

      const buffer = new Uint8Array(maxBytes);
      try {
        const transferred = await serial.read(portId, buffer, 1000);
        const bytes = this.toNumberArray(buffer, transferred);
        if (!UsbBridge.openSerialPorts.has(portId)) {
          throw new Error(`Serial port closed: ${portId}`);
        }
        if (this.destroyed && bytes.length > 0) {
          // Surviving window bridge will pick up buffered bytes cleanly.
          const leftover = UsbBridge.serialPendingRx.get(portId) ?? [];
          leftover.push(...bytes);
          UsbBridge.serialPendingRx.set(portId, leftover);
          return;
        }
        this.sendReply({
          id: id,
          ok: true,
          data: bytes,
          bytesTransferred: bytes.length
        });
      } catch (error) {
        const businessError = error as BusinessError;
        if (businessError.code === 31400006) {
          this.sendReply({ id: id, ok: true, data: [], bytesTransferred: 0 });
          return;
        }
        throw new Error(businessError.message ?? String(error));
      }
    } finally {
      resolveTurn();
    }
  }

  private async serialWrite(id: number, portIdValue: number,
    data: number[]): Promise<void> {
    if (!UsbBridge.isSerialSupported()) {
      throw new Error('Serial capability not supported');
    }
    const portId = this.requireOpenSerialPort(portIdValue);
    const buffer = new Uint8Array(data.slice(0, 4096));
    try {
      const transferred = await serial.write(portId, buffer, 5000);
      this.sendReply({ id: id, ok: true, bytesTransferred: transferred });
    } catch (error) {
      const businessError = error as BusinessError;
      if (businessError.code === 31400006) {
        this.sendReply({ id: id, ok: true, bytesTransferred: 0 });
        return;
      }
      throw new Error(businessError.message ?? String(error));
    }
  }

  private serialFlush(id: number, portIdValue: number): void {
    UsbBridge.serialPendingRx.delete(portIdValue);
    this.sendReply({ id: id, ok: true });
  }

  private serialClose(id: number, portIdValue: number): void {
    if (UsbBridge.openSerialPorts.has(portIdValue)) {
      try {
        if (UsbBridge.isSerialSupported()) {
          serial.close(portIdValue);
        }
      } catch (error) {
        const businessError = error as BusinessError;
        // 31400003 (PortId does not exist) / 31400005 (not opened) mean already closed.
        if (businessError.code !== 31400003 && businessError.code !== 31400005) {
          UsbBridge.openSerialPorts.delete(portIdValue);
          UsbBridge.serialPendingRx.delete(portIdValue);
          UsbBridge.serialReadQueues.delete(portIdValue);
          throw new Error(businessError.message ?? String(error));
        }
      } finally {
        UsbBridge.openSerialPorts.delete(portIdValue);
        UsbBridge.serialPendingRx.delete(portIdValue);
        UsbBridge.serialReadQueues.delete(portIdValue);
      }
    }
    this.sendReply({ id: id, ok: true });
  }

  private toSerialAttribute(command: UsbCommand): serial.SerialAttribute {
    return {
      baudRate: command.baudRate as serial.BaudRates,
      dataBits: command.dataBits as serial.DataBits,
      parity: command.parity as serial.Parity,
      stopBits: command.stopBits as serial.StopBits
    };
  }

  private requireSerialPort(portId: number): number {
    const exists = serial.getPortList().some(
      (port: serial.SerialPort): boolean => port.portId === portId
    );
    if (!exists) {
      throw new Error(`Unknown serial port: ${portId}`);
    }
    return portId;
  }

  private requireOpenSerialPort(portId: number): number {
    if (!UsbBridge.openSerialPorts.has(portId)) {
      throw new Error(`Serial port is not open: ${portId}`);
    }
    return portId;
  }

  private matchUsbDeviceForSerialPort(
    portDeviceName: string,
    usbDevices: usb.USBDevice[]
  ): usb.USBDevice | undefined {
    if (!portDeviceName || usbDevices.length === 0) {
      return undefined;
    }
    const exact = usbDevices.find(
      (d: usb.USBDevice): boolean => d.name === portDeviceName
    );
    if (exact) {
      return exact;
    }
    // HarmonyOS serial port deviceName often carries "<bus>-<dev>" or "/dev/bus/usb/BBB/DDD"
    // or matches an active CDC/vendor-serial interface device.
    for (const d of usbDevices) {
      const busDevSuffix = `${d.busNum}-${d.devAddress}`;
      if (portDeviceName.includes(d.name) || portDeviceName.includes(busDevSuffix)) {
        return d;
      }
    }
    return undefined;
  }

  private async readUsbDescriptorMetadata(device: usb.USBDevice): Promise<UsbDescriptorMetadata> {
    const metadata: UsbDescriptorMetadata = {};
    if (!UsbBridge.isUsbSupported() || !usb.hasRight(device.name)) {
      return metadata;
    }
    const pipe = usb.connectDevice(device);
    if (!pipe) {
      return metadata;
    }
    try {
      const devDesc = new Uint8Array(18);
      const devReq: usb.USBDeviceRequestParams = {
        bmRequestType: 0x80,
        bRequest: 0x06,
        wValue: 0x0100,
        wIndex: 0,
        wLength: devDesc.length,
        data: devDesc
      };
      const devLen = await usb.usbControlTransfer(pipe, devReq, 2000);
      let serialIndex = 0;
      if (devLen >= 18) {
        const bcdUsb = devDesc[2] | (devDesc[3] << 8);
        const bcdDev = devDesc[12] | (devDesc[13] << 8);
        metadata.usbVersionMajor = (bcdUsb >> 8) & 0xFF;
        metadata.usbVersionMinor = (bcdUsb >> 4) & 0x0F;
        metadata.usbVersionSubminor = bcdUsb & 0x0F;
        metadata.deviceVersionMajor = (bcdDev >> 8) & 0xFF;
        metadata.deviceVersionMinor = (bcdDev >> 4) & 0x0F;
        metadata.deviceVersionSubminor = bcdDev & 0x0F;
        serialIndex = devDesc[16];
      }
      if (device.serial && device.serial.length > 0) {
        metadata.serialNumber = device.serial;
      } else if (serialIndex > 0) {
        let langId = 0x0409;
        const langBuf = new Uint8Array(255);
        const langReq: usb.USBDeviceRequestParams = {
          bmRequestType: 0x80,
          bRequest: 0x06,
          wValue: 0x0300,
          wIndex: 0,
          wLength: langBuf.length,
          data: langBuf
        };
        const langLen = await usb.usbControlTransfer(pipe, langReq, 2000);
        if (langLen >= 4) {
          langId = langBuf[2] | (langBuf[3] << 8);
        }
        const strBuf = new Uint8Array(255);
        const strReq: usb.USBDeviceRequestParams = {
          bmRequestType: 0x80,
          bRequest: 0x06,
          wValue: (0x03 << 8) | serialIndex,
          wIndex: langId,
          wLength: strBuf.length,
          data: strBuf
        };
        const strLen = await usb.usbControlTransfer(pipe, strReq, 2000);
        if (strLen >= 4) {
          const byteLen = Math.min(strLen, strBuf[0]);
          let serialText = '';
          for (let i = 2; i + 1 < byteLen; i += 2) {
            const codeUnit = strBuf[i] | (strBuf[i + 1] << 8);
            if (codeUnit === 0) {
              break;
            }
            serialText += String.fromCharCode(codeUnit);
          }
          if (serialText.length > 0) {
            metadata.serialNumber = serialText;
          }
        }
      }
    } catch {
    } finally {
      try {
        usb.closePipe(pipe);
      } catch {
      }
    }
    return metadata;
  }

  private applyDescriptorMetadata(info: UsbDeviceInfo, metadata: UsbDescriptorMetadata): void {
    if (metadata.usbVersionMajor !== undefined) {
      info.usbVersionMajor = metadata.usbVersionMajor;
    }
    if (metadata.usbVersionMinor !== undefined) {
      info.usbVersionMinor = metadata.usbVersionMinor;
    }
    if (metadata.usbVersionSubminor !== undefined) {
      info.usbVersionSubminor = metadata.usbVersionSubminor;
    }
    if (metadata.deviceVersionMajor !== undefined) {
      info.deviceVersionMajor = metadata.deviceVersionMajor;
    }
    if (metadata.deviceVersionMinor !== undefined) {
      info.deviceVersionMinor = metadata.deviceVersionMinor;
    }
    if (metadata.deviceVersionSubminor !== undefined) {
      info.deviceVersionSubminor = metadata.deviceVersionSubminor;
    }
    if (metadata.serialNumber && metadata.serialNumber.length > 0) {
      info.serialNumber = metadata.serialNumber;
    }
  }

  private async readHidReportDescriptor(pipe: usb.USBDevicePipe,
    interfaceNumber: number): Promise<number[]> {
    const buffer = new Uint8Array(4096);
    const params: usb.USBDeviceRequestParams = {
      bmRequestType: 0x81,
      bRequest: 0x06,
      wValue: 0x2200,
      wIndex: interfaceNumber,
      wLength: buffer.length,
      data: buffer
    };
    try {
      const transferred = await usb.usbControlTransfer(pipe, params, 5000);
      return transferred > 0 ? this.toNumberArray(buffer, transferred) : [];
    } catch (error) {
      console.error(`Could not read HID report descriptor: ${String(error)}`);
      return [];
    }
  }

  private getHidInterfaces(device: usb.USBDevice): usb.USBInterface[] {
    const result: usb.USBInterface[] = [];
    if (device.configs.length === 0) {
      return result;
    }
    for (const iface of device.configs[0].interfaces) {
      if (iface.clazz === 3 && iface.alternateSetting === 0) {
        result.push(iface);
      }
    }
    return result;
  }

  private isInterruptEndpoint(endpoint: usb.USBEndpoint): boolean {
    if (endpoint.type !== undefined) {
      return endpoint.type === usb.UsbEndpointTransferType.TRANSFER_TYPE_INTERRUPT;
    }
    return (endpoint.attributes & USB_TRANSFER_ENDPOINT_TYPE_MASK) ===
      USB_ENDPOINT_TYPE_INTERRUPT;
  }

  private requireHidConnection(connectionId: number): HidConnectionState {
    const connection = UsbBridge.hidConnections.get(connectionId);
    if (!connection || !connection.active) {
      throw new Error('HID connection is closed');
    }
    return connection;
  }

  private toNumberArray(buffer: Uint8Array, length: number): number[] {
    const result: number[] = [];
    const count = Math.min(Math.max(length, 0), buffer.length);
    for (let index = 0; index < count; ++index) {
      result.push(buffer[index]);
    }
    return result;
  }

  private findDevice(deviceName: string): usb.USBDevice {
    const device = usb.getDevices().find((candidate: usb.USBDevice): boolean => {
      return candidate.name === deviceName;
    });
    if (!device) {
      throw new Error(`Unknown USB device: ${deviceName}`);
    }
    return device;
  }

  private parseBcdVersion(version: string): number[] {
    const parsed = Number.parseFloat(version);
    if (!Number.isFinite(parsed) || parsed <= 0) {
      return [2, 0, 0];
    }
    const major = Math.floor(parsed);
    const remainder = Math.round((parsed - major) * 100);
    return [major, Math.floor(remainder / 10), remainder % 10];
  }

  private toDeviceInfo(device: usb.USBDevice): UsbDeviceInfo {
    const permissionGranted = usb.hasRight(device.name);
    const usbVer = this.parseBcdVersion(device.version ?? '');
    return {
      name: device.name,
      busNumber: device.busNum,
      deviceAddress: device.devAddress,
      vendorId: device.vendorId,
      productId: device.productId,
      classCode: device.clazz,
      subclassCode: device.subClass,
      protocolCode: device.protocol,
      usbVersionMajor: usbVer[0],
      usbVersionMinor: usbVer[1],
      usbVersionSubminor: usbVer[2],
      deviceVersionMajor: 1,
      deviceVersionMinor: 0,
      deviceVersionSubminor: 0,
      manufacturerName: device.manufacturerName,
      productName: device.productName,
      serialNumber: permissionGranted ? device.serial : '',
      permissionGranted: permissionGranted,
      configurations: device.configs.map(
        (config: usb.USBConfiguration): UsbConfigurationInfo => {
          return {
            configurationValue: config.id,
            configurationName: config.name,
            selfPowered: config.isSelfPowered,
            remoteWakeup: config.isRemoteWakeup,
            maximumPower: config.maxPower,
            interfaces: config.interfaces.map(
              (iface: usb.USBInterface): UsbInterfaceInfo => {
                return {
                  interfaceNumber: iface.id,
                  alternateSetting: iface.alternateSetting,
                  classCode: iface.clazz,
                  subclassCode: iface.subClass,
                  protocolCode: iface.protocol,
                  interfaceName: iface.name,
                  endpoints: iface.endpoints.map(
                    (endpoint: usb.USBEndpoint): UsbEndpointInfo => {
                      return {
                        address: endpoint.address,
                        attributes: endpoint.attributes,
                        maximumPacketSize: endpoint.maxPacketSize,
                        pollingInterval: endpoint.interval
                      };
                    })
                };
              })
          };
        })
    };
  }

  private static delay(ms: number): Promise<void> {
    return new Promise<void>((resolve) => {
      setTimeout(() => resolve(), ms);
    });
  }

  private sendReply(reply: UsbReply): void {
    if (this.destroyed) {
      return;
    }
    this.nativePort.CompleteUsbMessage(this.componentId, JSON.stringify(reply));
  }

  private sendError(id: number, error: Error): void {
    const businessError = error as BusinessError;
    this.sendReply({
      id: id,
      ok: false,
      error: businessError.message ?? String(error),
      errorCode: businessError.code ?? 0
    });
  }
}
