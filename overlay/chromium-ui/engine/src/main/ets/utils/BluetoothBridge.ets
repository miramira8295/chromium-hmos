/*
 * Copyright 2026 The Chromium Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

import { abilityAccessCtrl, common, Permissions } from '@kit.AbilityKit';
import { BusinessError } from '@kit.BasicServicesKit';
import access from '@ohos.bluetooth.access';
import ble from '@ohos.bluetooth.ble';
import constant from '@ohos.bluetooth.constant';

export interface BluetoothNativePort {
  SetBluetoothEventCallback(componentId: string, callback: (commandJson: string) => void): void;
  CompleteBluetoothMessage(componentId: string, messageJson: string): void;
}

interface BluetoothCommand {
  id: number;
  method: string;
  address?: string;
  characteristicId?: string;
  descriptorId?: string;
  enabled?: boolean;
  useIndication?: boolean;
  withResponse?: boolean;
  value?: number[];
}

interface DescriptorInfo {
  identifier: string;
  uuid: string;
}

interface CharacteristicInfo {
  identifier: string;
  uuid: string;
  properties: number;
  descriptors: DescriptorInfo[];
}

interface ServiceInfo {
  identifier: string;
  uuid: string;
  primary: boolean;
  characteristics: CharacteristicInfo[];
}

interface BluetoothReply {
  id: number;
  ok: boolean;
  present?: boolean;
  error?: string;
  errorCode?: number;
  powered?: boolean;
  services?: ServiceInfo[];
  value?: number[];
}

interface ServiceDataInfo {
  uuid: string;
  value: number[];
}

interface ManufacturerDataInfo {
  id: number;
  value: number[];
}

interface ScanAdvertisement {
  flags?: number;
  txPower?: number;
  name?: string;
  uuids: string[];
  serviceData: ServiceDataInfo[];
  manufacturerData: ManufacturerDataInfo[];
}

interface BluetoothEvent {
  event: string;
  address?: string;
  connected?: boolean;
  powered?: boolean;
  discovering?: boolean;
  name?: string;
  rssi?: number;
  connectable?: boolean;
  flags?: number;
  txPower?: number;
  uuids?: string[];
  serviceData?: ServiceDataInfo[];
  manufacturerData?: ManufacturerDataInfo[];
  characteristicId?: string;
  value?: number[];
}

interface RegisteredBridgePort {
  componentId: string;
  context: common.UIAbilityContext;
  nativePort: BluetoothNativePort;
}

type ScanCallback = (results: ble.ScanResult[]) => void;
type ConnectionCallback = (state: ble.BLEConnectionChangeState) => void;
type CharacteristicCallback = (characteristic: ble.BLECharacteristic) => void;

const ACCESS_BLUETOOTH = 'ohos.permission.ACCESS_BLUETOOTH' as Permissions;

function decodeUtf8Bytes(bytes: Uint8Array): string {
  let out = '';
  let i = 0;
  while (i < bytes.length) {
    const b = bytes[i];
    let cp = 0xfffd;
    let size = 1;
    if (b < 0x80) {
      cp = b;
    } else if ((b & 0xe0) === 0xc0 && i + 1 < bytes.length) {
      cp = ((b & 0x1f) << 6) | (bytes[i + 1] & 0x3f);
      size = 2;
    } else if ((b & 0xf0) === 0xe0 && i + 2 < bytes.length) {
      cp = ((b & 0x0f) << 12) | ((bytes[i + 1] & 0x3f) << 6) | (bytes[i + 2] & 0x3f);
      size = 3;
    } else if ((b & 0xf8) === 0xf0 && i + 3 < bytes.length) {
      cp = ((b & 0x07) << 18) | ((bytes[i + 1] & 0x3f) << 12) | ((bytes[i + 2] & 0x3f) << 6) | (bytes[i + 3] & 0x3f);
      size = 4;
    }
    if (cp >= 0x10000) {
      const v = cp - 0x10000;
      out += String.fromCharCode(0xd800 + (v >> 10), 0xdc00 + (v & 0x3ff));
    } else {
      out += String.fromCharCode(cp);
    }
    i += size;
  }
  return out;
}

class SharedBluetoothRuntime {
  private readonly ports: Map<string, RegisteredBridgePort> = new Map();
  private readonly devices: Map<string, ble.GattClientDevice> = new Map();
  private readonly characteristics: Map<string, ble.BLECharacteristic> = new Map();
  private readonly descriptors: Map<string, ble.BLEDescriptor> = new Map();
  private readonly connectionCallbacks: Map<string, ConnectionCallback> = new Map();
  private readonly characteristicCallbacks: Map<string, CharacteristicCallback> = new Map();
  private readonly notifying: Set<string> = new Set();
  // Maps characteristicId -> true if enabled with indication, false for notification.
  private readonly notifyingIndication: Map<string, boolean> = new Map();
  private readonly deviceQueues: Map<string, Promise<void>> = new Map();
  private scanCallback: ScanCallback | undefined = undefined;
  private scanning: boolean = false;
  private stateSubscribed: boolean = false;

  private readonly stateCallback = (state: access.BluetoothState): void => {
    const powered = state === access.BluetoothState.STATE_ON ||
      state === access.BluetoothState.STATE_BLE_ON;
    const turningOff = state === access.BluetoothState.STATE_OFF ||
      state === access.BluetoothState.STATE_TURNING_OFF;
    if (turningOff) {
      this.scanning = false;
    }
    this.sendEvent({
      event: 'adapterState',
      powered: powered,
      discovering: turningOff ? false : this.scanning
    });
  };

  attach(context: common.UIAbilityContext, componentId: string, nativePort: BluetoothNativePort): void {
    this.ports.set(componentId, { componentId, context, nativePort });
    nativePort.SetBluetoothEventCallback(
      componentId,
      (commandJson: string): void => this.onCommand(componentId, commandJson)
    );
    if (!this.stateSubscribed && this.hasBluetoothCapability()) {
      try {
        access.on('stateChange', this.stateCallback);
        this.stateSubscribed = true;
      } catch (error) {
        console.error(`Bluetooth state monitor failed: ${String(error)}`);
      }
    }
  }

  detach(componentId: string): void {
    this.ports.delete(componentId);
    if (this.ports.size > 0) {
      return;
    }
    if (this.scanning) {
      try {
        ble.stopBLEScan();
      } catch (_error) {
      }
      this.scanning = false;
    }
    if (this.scanCallback) {
      try {
        ble.off('BLEDeviceFind', this.scanCallback);
      } catch (_error) {
      }
      this.scanCallback = undefined;
    }
    if (this.stateSubscribed) {
      try {
        access.off('stateChange', this.stateCallback);
      } catch (_error) {
      }
      this.stateSubscribed = false;
    }
    this.devices.forEach((device: ble.GattClientDevice, address: string): void => {
      const connCb = this.connectionCallbacks.get(address);
      if (connCb) {
        try {
          device.off('BLEConnectionStateChange', connCb);
        } catch (_error) {
        }
      }
      const charCb = this.characteristicCallbacks.get(address);
      if (charCb) {
        try {
          device.off('BLECharacteristicChange', charCb);
        } catch (_error) {
        }
      }
      try {
        device.disconnect();
      } catch (_error) {
      }
      try {
        device.close();
      } catch (_error) {
      }
    });
    this.devices.clear();
    this.characteristics.clear();
    this.descriptors.clear();
    this.connectionCallbacks.clear();
    this.characteristicCallbacks.clear();
    this.notifying.clear();
    this.notifyingIndication.clear();
    this.deviceQueues.clear();
  }

  private onCommand(componentId: string, commandJson: string): void {
    let command: BluetoothCommand;
    try {
      command = JSON.parse(commandJson) as BluetoothCommand;
    } catch (error) {
      console.error(`Invalid Bluetooth command: ${String(error)}`);
      return;
    }
    this.execute(command, componentId).catch((error: Error): void => {
      this.sendError(componentId, command.id, error);
    });
  }

  private async execute(command: BluetoothCommand, componentId: string): Promise<void> {
    switch (command.method) {
      case 'getAdapterState':
        this.getAdapterState(componentId, command.id);
        return;
      case 'startScan':
        await this.startScan(componentId, command.id);
        return;
      case 'stopScan':
        this.stopScan(componentId, command.id);
        return;
      case 'connect':
        this.connect(componentId, command.id, this.normalizeAddress(command.address ?? ''));
        return;
      case 'disconnect':
        this.disconnect(componentId, command.id, this.normalizeAddress(command.address ?? ''));
        return;
      case 'getServices':
        await this.getServices(componentId, command.id, this.normalizeAddress(command.address ?? ''));
        return;
      case 'readCharacteristic':
        await this.readCharacteristic(componentId, command.id, command.characteristicId ?? '');
        return;
      case 'writeCharacteristic':
        await this.writeCharacteristic(componentId, command);
        return;
      case 'readDescriptor':
        await this.readDescriptor(componentId, command.id, command.descriptorId ?? '');
        return;
      case 'writeDescriptor':
        await this.writeDescriptor(componentId, command);
        return;
      case 'setNotify':
        await this.setNotify(componentId, command);
        return;
      default:
        throw new Error(`Unknown Bluetooth method: ${command.method}`);
    }
  }

  private hasBluetoothCapability(): boolean {
    try {
      return canIUse('SystemCapability.Communication.Bluetooth.Core');
    } catch (_error) {
      return false;
    }
  }

  /**
   * Checks adapter availability without prompting for ACCESS_BLUETOOTH; user
   * permission is requested lazily only on explicit startScan().
   */
  private getAdapterState(componentId: string, id: number): void {
    if (!this.hasBluetoothCapability()) {
      this.sendReply(componentId, { id: id, ok: true, present: false, powered: false });
      return;
    }
    try {
      const state = access.getState();
      const powered = state === access.BluetoothState.STATE_ON ||
        state === access.BluetoothState.STATE_BLE_ON;
      this.sendReply(componentId, { id: id, ok: true, present: true, powered: powered });
    } catch (error) {
      const businessError = error as BusinessError;
      if (businessError && businessError.code === 201) {
        // Without ACCESS_BLUETOOTH yet, keep the adapter marked present/powered
        // so the browser chooser opens and startScan() can request permission.
        this.sendReply(componentId, { id: id, ok: true, present: true, powered: true });
        return;
      }
      this.sendReply(componentId, { id: id, ok: true, present: true, powered: false });
    }
  }

  private async startScan(componentId: string, id: number): Promise<void> {
    if (!this.hasBluetoothCapability()) {
      this.sendReply(componentId, { id: id, ok: false, error: 'Bluetooth unsupported', errorCode: 801 });
      return;
    }
    if (!await this.ensurePermission(componentId)) {
      this.sendReply(componentId, { id: id, ok: false, error: 'Bluetooth permission denied', errorCode: 201 });
      return;
    }
    if (!this.scanCallback) {
      this.scanCallback = (results: ble.ScanResult[]): void => {
        results.forEach((result: ble.ScanResult): void => this.onScanResult(result));
      };
      ble.on('BLEDeviceFind', this.scanCallback);
    }
    if (!this.scanning) {
      const filter: ble.ScanFilter = {};
      const options: ble.ScanOptions = {
        interval: 0,
        dutyMode: ble.ScanDuty.SCAN_MODE_LOW_LATENCY,
        matchMode: ble.MatchMode.MATCH_MODE_AGGRESSIVE
      };
      ble.startBLEScan([filter], options);
      this.scanning = true;
    }
    this.sendReply(componentId, { id: id, ok: true });
  }

  private stopScan(componentId: string, id: number): void {
    if (this.scanning) {
      try {
        ble.stopBLEScan();
      } catch (_error) {
      }
      this.scanning = false;
    }
    this.sendReply(componentId, { id: id, ok: true });
  }

  private connect(componentId: string, id: number, address: string): void {
    if (!address) {
      throw new Error('Missing Bluetooth address');
    }
    let device = this.devices.get(address);
    let created = false;
    if (!device) {
      device = ble.createGattClientDevice(address);
      const callback: ConnectionCallback =
        (state: ble.BLEConnectionChangeState): void => {
          if (state.state === constant.ProfileConnectionState.STATE_CONNECTED) {
            try {
              device?.setBLEMtuSize(517);
            } catch (_error) {
            }
            this.sendEvent({ event: 'connectionState', address: address, connected: true });
          } else if (state.state === constant.ProfileConnectionState.STATE_DISCONNECTED) {
            this.cleanupClosedDevice(address);
            this.sendEvent({ event: 'connectionState', address: address, connected: false });
          }
        };
      device.on('BLEConnectionStateChange', callback);
      this.connectionCallbacks.set(address, callback);
      this.devices.set(address, device);
      created = true;
    }
    try {
      device.connect();
    } catch (error) {
      if (created) {
        this.cleanupClosedDevice(address);
      }
      throw (error instanceof Error ? error : new Error(String(error)));
    }
    this.sendReply(componentId, { id: id, ok: true });
  }

  private disconnect(componentId: string, id: number, address: string): void {
    const device = this.devices.get(address);
    if (!device) {
      this.sendReply(componentId, { id: id, ok: true });
      return;
    }
    try {
      device.disconnect();
    } catch (_error) {
      this.cleanupClosedDevice(address);
    }
    this.sendReply(componentId, { id: id, ok: true });
  }

  private enqueueDeviceOp<T>(address: string, task: () => Promise<T>): Promise<T> {
    const previous = this.deviceQueues.get(address) ?? Promise.resolve();
    const run = previous.then(task, task);
    const tail = run.then((): void => {
      if (this.deviceQueues.get(address) === tail) {
        this.deviceQueues.delete(address);
      }
    }, (): void => {
      if (this.deviceQueues.get(address) === tail) {
        this.deviceQueues.delete(address);
      }
    });
    this.deviceQueues.set(address, tail);
    return run;
  }

  private getServices(componentId: string, id: number, address: string): Promise<void> {
    return this.enqueueDeviceOp(address, async (): Promise<void> => {
      const device = this.requireDevice(address);
      const services = await device.getServices();
      this.clearDeviceAttributes(address);
      const serviceInfos: ServiceInfo[] = [];
      services.forEach((service: ble.GattService, serviceIndex: number): void => {
        const serviceId = `${address}/service/${serviceIndex}/${service.serviceUuid}`;
        const characteristicInfos: CharacteristicInfo[] = [];
        service.characteristics.forEach(
          (characteristic: ble.BLECharacteristic, characteristicIndex: number): void => {
            const characteristicId =
              `${serviceId}/characteristic/${characteristicIndex}/${characteristic.characteristicUuid}`;
            this.characteristics.set(characteristicId, characteristic);
            const descriptorInfos: DescriptorInfo[] = [];
            characteristic.descriptors.forEach(
              (descriptor: ble.BLEDescriptor, descriptorIndex: number): void => {
                const descriptorId =
                  `${characteristicId}/descriptor/${descriptorIndex}/${descriptor.descriptorUuid}`;
                this.descriptors.set(descriptorId, descriptor);
                descriptorInfos.push({ identifier: descriptorId, uuid: descriptor.descriptorUuid });
              });
            characteristicInfos.push({
              identifier: characteristicId,
              uuid: characteristic.characteristicUuid,
              properties: this.properties(characteristic.properties),
              descriptors: descriptorInfos
            });
          });
        serviceInfos.push({
          identifier: serviceId,
          uuid: service.serviceUuid,
          primary: service.isPrimary,
          characteristics: characteristicInfos
        });
      });
      this.sendReply(componentId, { id: id, ok: true, services: serviceInfos });
    });
  }

  private readCharacteristic(componentId: string, id: number, characteristicId: string): Promise<void> {
    const address = this.addressFromIdentifier(characteristicId);
    return this.enqueueDeviceOp(address, async (): Promise<void> => {
      const characteristic = this.requireCharacteristic(characteristicId);
      const device = this.requireDevice(address);
      const result = await device.readCharacteristicValue(characteristic);
      characteristic.characteristicValue = result.characteristicValue;
      this.sendReply(componentId, {
        id: id,
        ok: true,
        value: this.bufferToNumbers(result.characteristicValue)
      });
    });
  }

  private writeCharacteristic(componentId: string, command: BluetoothCommand): Promise<void> {
    const characteristicId = command.characteristicId ?? '';
    const address = this.addressFromIdentifier(characteristicId);
    return this.enqueueDeviceOp(address, async (): Promise<void> => {
      const characteristic = this.requireCharacteristic(characteristicId);
      const device = this.requireDevice(address);
      characteristic.characteristicValue = this.numbersToBuffer(command.value ?? []);
      const writeType = command.withResponse === false ?
        ble.GattWriteType.WRITE_NO_RESPONSE : ble.GattWriteType.WRITE;
      await device.writeCharacteristicValue(characteristic, writeType);
      this.sendReply(componentId, { id: command.id, ok: true });
    });
  }

  private readDescriptor(componentId: string, id: number, descriptorId: string): Promise<void> {
    const address = this.addressFromIdentifier(descriptorId);
    return this.enqueueDeviceOp(address, async (): Promise<void> => {
      const descriptor = this.requireDescriptor(descriptorId);
      const device = this.requireDevice(address);
      const result = await device.readDescriptorValue(descriptor);
      descriptor.descriptorValue = result.descriptorValue;
      this.sendReply(componentId, {
        id: id,
        ok: true,
        value: this.bufferToNumbers(result.descriptorValue)
      });
    });
  }

  private writeDescriptor(componentId: string, command: BluetoothCommand): Promise<void> {
    const descriptorId = command.descriptorId ?? '';
    const address = this.addressFromIdentifier(descriptorId);
    return this.enqueueDeviceOp(address, async (): Promise<void> => {
      const descriptor = this.requireDescriptor(descriptorId);
      const device = this.requireDevice(address);
      descriptor.descriptorValue = this.numbersToBuffer(command.value ?? []);
      await device.writeDescriptorValue(descriptor);
      this.sendReply(componentId, { id: command.id, ok: true });
    });
  }

  private setNotify(componentId: string, command: BluetoothCommand): Promise<void> {
    const characteristicId = command.characteristicId ?? '';
    const address = this.addressFromIdentifier(characteristicId);
    return this.enqueueDeviceOp(address, async (): Promise<void> => {
      const characteristic = this.requireCharacteristic(characteristicId);
      const device = this.requireDevice(address);
      const enabled = command.enabled === true;
      const useIndication = enabled ?
        (command.useIndication === true ||
          (characteristic.properties?.indicate === true && characteristic.properties?.notify !== true)) :
        (this.notifyingIndication.get(characteristicId) ??
          (command.useIndication === true ||
            (characteristic.properties?.indicate === true && characteristic.properties?.notify !== true)));

      if (enabled) {
        this.notifying.add(characteristicId);
        this.notifyingIndication.set(characteristicId, useIndication);
        if (!this.characteristicCallbacks.has(address)) {
          const callback: CharacteristicCallback =
            (changed: ble.BLECharacteristic): void => {
              const id = this.findCharacteristicId(address, changed);
              if (id && this.notifying.has(id)) {
                this.sendEvent({
                  event: 'characteristicValue',
                  address: address,
                  characteristicId: id,
                  value: this.bufferToNumbers(changed.characteristicValue)
                });
              }
            };
          device.on('BLECharacteristicChange', callback);
          this.characteristicCallbacks.set(address, callback);
        }
        try {
          if (useIndication) {
            await device.setCharacteristicChangeIndication(characteristic, true);
          } else {
            await device.setCharacteristicChangeNotification(characteristic, true);
          }
        } catch (error) {
          this.notifying.delete(characteristicId);
          this.notifyingIndication.delete(characteristicId);
          if (!this.hasNotificationForAddress(address)) {
            const cb = this.characteristicCallbacks.get(address);
            if (cb) {
              try {
                device.off('BLECharacteristicChange', cb);
              } catch (_e) {
              }
              this.characteristicCallbacks.delete(address);
            }
          }
          throw (error instanceof Error ? error : new Error(String(error)));
        }
      } else {
        try {
          if (useIndication) {
            await device.setCharacteristicChangeIndication(characteristic, false);
          } else {
            await device.setCharacteristicChangeNotification(characteristic, false);
          }
        } finally {
          this.notifying.delete(characteristicId);
          this.notifyingIndication.delete(characteristicId);
          if (!this.hasNotificationForAddress(address)) {
            const callback = this.characteristicCallbacks.get(address);
            if (callback) {
              try {
                device.off('BLECharacteristicChange', callback);
              } catch (_e) {
              }
              this.characteristicCallbacks.delete(address);
            }
          }
        }
      }
      this.sendReply(componentId, { id: command.id, ok: true });
    });
  }

  private onScanResult(result: ble.ScanResult): void {
    const parsed = this.parseAdvertisement(new Uint8Array(result.data));
    const deviceName = (result.deviceName && result.deviceName.length > 0) ?
      result.deviceName : (parsed.name ?? '');
    this.sendEvent({
      event: 'scanResult',
      address: this.normalizeAddress(result.deviceId ?? ''),
      name: deviceName,
      rssi: result.rssi,
      connectable: result.connectable,
      flags: parsed.flags,
      txPower: parsed.txPower,
      uuids: parsed.uuids,
      serviceData: parsed.serviceData,
      manufacturerData: parsed.manufacturerData
    });
  }

  private parseAdvertisement(raw: Uint8Array): ScanAdvertisement {
    let parsed = this.parseAdvertisementAt(raw, 0);
    const hasFields = parsed.uuids.length > 0 || parsed.serviceData.length > 0 ||
      parsed.manufacturerData.length > 0 || parsed.flags !== undefined ||
      parsed.txPower !== undefined || parsed.name !== undefined;
    if (!hasFields && raw.length > 5) {
      parsed = this.parseAdvertisementAt(raw, 5);
    }
    return parsed;
  }

  private parseAdvertisementAt(raw: Uint8Array, start: number): ScanAdvertisement {
    const parsed: ScanAdvertisement = { uuids: [], serviceData: [], manufacturerData: [] };
    let offset = start;
    while (offset < raw.length) {
      const length = raw[offset];
      if (length === 0) {
        break;
      }
      const end = offset + length + 1;
      if (end > raw.length || length < 1) {
        break;
      }
      const type = raw[offset + 1];
      const data = raw.slice(offset + 2, end);
      if (type === 0x01 && data.length > 0) {
        parsed.flags = data[0];
      } else if (type === 0x0a && data.length > 0) {
        parsed.txPower = data[0] > 127 ? data[0] - 256 : data[0];
      } else if (type === 0x09 && data.length > 0) {
        parsed.name = decodeUtf8Bytes(data);
      } else if (type === 0x08 && data.length > 0 && parsed.name === undefined) {
        parsed.name = decodeUtf8Bytes(data);
      } else if (type === 0x02 || type === 0x03) {
        this.appendUuids(parsed.uuids, data, 2);
      } else if (type === 0x04 || type === 0x05) {
        this.appendUuids(parsed.uuids, data, 4);
      } else if (type === 0x06 || type === 0x07) {
        this.appendUuids(parsed.uuids, data, 16);
      } else if (type === 0x16 && data.length >= 2) {
        parsed.serviceData.push({ uuid: this.uuid(data.slice(0, 2)), value: Array.from(data.slice(2)) });
      } else if (type === 0x20 && data.length >= 4) {
        parsed.serviceData.push({ uuid: this.uuid(data.slice(0, 4)), value: Array.from(data.slice(4)) });
      } else if (type === 0x21 && data.length >= 16) {
        parsed.serviceData.push({ uuid: this.uuid(data.slice(0, 16)), value: Array.from(data.slice(16)) });
      } else if (type === 0xff && data.length >= 2) {
        parsed.manufacturerData.push({
          id: data[0] | (data[1] << 8),
          value: Array.from(data.slice(2))
        });
      }
      offset = end;
    }
    return parsed;
  }

  private appendUuids(output: string[], bytes: Uint8Array, width: number): void {
    for (let offset = 0; offset + width <= bytes.length; offset += width) {
      output.push(this.uuid(bytes.slice(offset, offset + width)));
    }
  }

  private uuid(littleEndian: Uint8Array): string {
    if (littleEndian.length === 2) {
      const value = littleEndian[0] | (littleEndian[1] << 8);
      return `0000${value.toString(16).padStart(4, '0')}-0000-1000-8000-00805f9b34fb`;
    }
    if (littleEndian.length === 4) {
      const value = (littleEndian[0] | (littleEndian[1] << 8) |
        (littleEndian[2] << 16) | (littleEndian[3] << 24)) >>> 0;
      return `${value.toString(16).padStart(8, '0')}-0000-1000-8000-00805f9b34fb`;
    }
    const hex = Array.from(littleEndian).reverse()
      .map((value: number): string => value.toString(16).padStart(2, '0')).join('');
    return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-` +
      `${hex.slice(16, 20)}-${hex.slice(20)}`;
  }

  private properties(value: ble.GattProperties | undefined): number {
    if (!value) {
      return 0;
    }
    let result = 0;
    if (value.broadcast) result |= 1 << 0;
    if (value.read) result |= 1 << 1;
    if (value.writeNoResponse) result |= 1 << 2;
    if (value.write) result |= 1 << 3;
    if (value.notify) result |= 1 << 4;
    if (value.indicate) result |= 1 << 5;
    if (value.authenticatedSignedWrite) result |= 1 << 6;
    if (value.extendedProperties) result |= 1 << 7;
    return result;
  }

  private async ensurePermission(componentId: string): Promise<boolean> {
    const port = this.ports.get(componentId) ?? this.pickPort();
    if (!port) {
      return false;
    }
    try {
      const manager = abilityAccessCtrl.createAtManager();
      const status = manager.getSelfPermissionStatus(ACCESS_BLUETOOTH);
      if (status === abilityAccessCtrl.PermissionStatus.GRANTED) {
        return true;
      }
      const result = await manager.requestPermissionsFromUser(port.context, [ACCESS_BLUETOOTH]);
      return (result.authResults ?? [])[0] === 0;
    } catch (_error) {
      return false;
    }
  }

  private requireDevice(address: string): ble.GattClientDevice {
    const normalized = this.normalizeAddress(address);
    const device = this.devices.get(normalized);
    if (!device) throw new Error(`Unknown Bluetooth device: ${address}`);
    return device;
  }

  private requireCharacteristic(identifier: string): ble.BLECharacteristic {
    const characteristic = this.characteristics.get(identifier);
    if (!characteristic) throw new Error(`Unknown GATT characteristic: ${identifier}`);
    return characteristic;
  }

  private requireDescriptor(identifier: string): ble.BLEDescriptor {
    const descriptor = this.descriptors.get(identifier);
    if (!descriptor) throw new Error(`Unknown GATT descriptor: ${identifier}`);
    return descriptor;
  }

  private normalizeAddress(address: string): string {
    return address.toUpperCase();
  }

  private addressFromIdentifier(identifier: string): string {
    const marker = '/service/';
    const end = identifier.indexOf(marker);
    if (end <= 0) throw new Error(`Invalid GATT identifier: ${identifier}`);
    return this.normalizeAddress(identifier.slice(0, end));
  }

  private cleanupClosedDevice(address: string): void {
    const normalized = this.normalizeAddress(address);
    const device = this.devices.get(normalized);
    this.clearDeviceAttributes(normalized);
    const connCb = this.connectionCallbacks.get(normalized);
    if (device && connCb) {
      try {
        device.off('BLEConnectionStateChange', connCb);
      } catch (_error) {
      }
    }
    this.connectionCallbacks.delete(normalized);
    if (device) {
      try {
        device.close();
      } catch (_error) {
      }
    }
    this.devices.delete(normalized);
  }

  private clearDeviceAttributes(address: string): void {
    const normalized = this.normalizeAddress(address);
    const prefix = `${normalized}/`;
    this.deleteKeysWithPrefix(this.characteristics, prefix);
    this.deleteKeysWithPrefix(this.descriptors, prefix);
    const callback = this.characteristicCallbacks.get(normalized);
    const device = this.devices.get(normalized);
    if (callback && device) {
      try {
        device.off('BLECharacteristicChange', callback);
      } catch (_error) {
      }
    }
    this.characteristicCallbacks.delete(normalized);
    Array.from(this.notifying).forEach((identifier: string): void => {
      if (identifier.startsWith(prefix)) {
        this.notifying.delete(identifier);
        this.notifyingIndication.delete(identifier);
      }
    });
  }

  private deleteKeysWithPrefix<T>(values: Map<string, T>, prefix: string): void {
    Array.from(values.keys()).forEach((key: string): void => {
      if (key.startsWith(prefix)) values.delete(key);
    });
  }

  private findCharacteristicId(address: string, changed: ble.BLECharacteristic): string | undefined {
    const normalized = this.normalizeAddress(address);
    const prefix = `${normalized}/`;
    if (changed.characteristicValueHandle !== undefined) {
      for (const identifier of this.characteristics.keys()) {
        const characteristic = this.characteristics.get(identifier);
        if (characteristic && identifier.startsWith(prefix) &&
          characteristic.characteristicValueHandle === changed.characteristicValueHandle) {
          return identifier;
        }
      }
    }
    let fallback: string | undefined = undefined;
    for (const identifier of this.characteristics.keys()) {
      const characteristic = this.characteristics.get(identifier);
      if (!characteristic) {
        continue;
      }
      if (identifier.startsWith(prefix) &&
        characteristic.serviceUuid === changed.serviceUuid &&
        characteristic.characteristicUuid === changed.characteristicUuid) {
        if (this.notifying.has(identifier)) {
          return identifier;
        }
        if (fallback === undefined) {
          fallback = identifier;
        }
      }
    }
    return fallback;
  }

  private hasNotificationForAddress(address: string): boolean {
    const prefix = `${this.normalizeAddress(address)}/`;
    for (const identifier of this.notifying) {
      if (identifier.startsWith(prefix)) return true;
    }
    return false;
  }

  private bufferToNumbers(value: ArrayBuffer): number[] {
    return Array.from(new Uint8Array(value));
  }

  private numbersToBuffer(value: number[]): ArrayBuffer {
    return new Uint8Array(value).buffer;
  }

  private pickPort(): RegisteredBridgePort | undefined {
    const main = this.ports.get('aura_shell');
    if (main) {
      return main;
    }
    for (const port of this.ports.values()) {
      return port;
    }
    return undefined;
  }

  private sendReply(componentId: string, reply: BluetoothReply): void {
    const port = this.ports.get(componentId) ?? this.pickPort();
    if (!port) {
      return;
    }
    port.nativePort.CompleteBluetoothMessage(port.componentId, JSON.stringify(reply));
  }

  private sendEvent(event: BluetoothEvent): void {
    const port = this.pickPort();
    if (!port) {
      return;
    }
    port.nativePort.CompleteBluetoothMessage(port.componentId, JSON.stringify(event));
  }

  private sendError(componentId: string, id: number, error: Error): void {
    const businessError = error as BusinessError;
    this.sendReply(componentId, {
      id: id,
      ok: false,
      error: businessError.message ?? String(error),
      errorCode: businessError.code ?? 0
    });
  }
}

/** Executes BLE operations on the ArkTS Ability thread for Chromium's backend. */
export class BluetoothBridge {
  private static readonly sharedRuntime = new SharedBluetoothRuntime();
  private readonly componentId: string;

  constructor(
    context: common.UIAbilityContext,
    componentId: string,
    nativePort: BluetoothNativePort
  ) {
    this.componentId = componentId;
    BluetoothBridge.sharedRuntime.attach(context, componentId, nativePort);
  }

  destroy(): void {
    BluetoothBridge.sharedRuntime.detach(this.componentId);
  }
}
