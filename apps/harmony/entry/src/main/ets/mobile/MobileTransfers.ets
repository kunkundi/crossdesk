import { tr } from './Localization';

export interface SelectedFile { uri: string; name: string; }

export enum TransferState { Queued, Reading, Transferring, Completed, Failed, Saving, Saved, SaveFailed }

@Observed
export class TransferItem {
  readonly number: number;
  name: string;
  readonly sending: boolean;
  uri: string;
  path: string = '';
  fileId: number = 0;
  percent: number = 0;
  state: TransferState;

  constructor(number: number, name: string, uri: string = '') {
    this.number = number;
    this.name = name;
    this.uri = uri;
    this.sending = uri.length > 0;
    this.state = this.sending ? TransferState.Queued : TransferState.Transferring;
  }

  canSave(): boolean {
    return this.path.length > 0 && this.state !== TransferState.Saving;
  }

  prefix(): string {
    const direction = this.sending ? tr("发送") : tr("接收");
    return `#${this.number}  ${direction}  ·  `;
  }

  caption(): string {
    return this.prefix() + this.status();
  }

  status(): string {
    switch (this.state) {
      case TransferState.Queued: return tr("等待发送");
      case TransferState.Reading: return tr("正在读取所选文件…");
      case TransferState.Transferring: return `${this.percent}%`;
      case TransferState.Completed: return tr("已完成");
      case TransferState.Failed: return tr("失败");
      case TransferState.Saving: return tr("正在保存…");
      case TransferState.Saved: return tr("文件已保存");
      case TransferState.SaveFailed: return tr("文件保存失败，请重试");
    }
  }
}

// One instance per connection. A row keeps its number across retries, but
// every send attempt has its own wire ID, independent of incoming IDs.
@Observed
export class MobileTransfers {
  items: TransferItem[] = [];
  sendCount: number = 0;
  sent: number = 0;
  failed: number = 0;
  lastSend?: TransferItem;
  lastReceive?: TransferItem;
  private pending: TransferItem[] = [];
  private active?: TransferItem;
  private nextId: number = 0;
  private incoming: Map<number, TransferItem> = new Map();
  private exportNames: Set<string> = new Set();

  counts(): string {
    if (!this.sendCount) return '';
    const result = tr("已处理 {0}/{1} 项", [String(this.sent + this.failed), String(this.sendCount)]);
    return this.failed ? result + ' · ' + tr("{0} 项失败", [String(this.failed)]) : result;
  }

  enqueue(files: SelectedFile[]): void {
    const batch: TransferItem[] = [];
    for (const file of files) {
      const item = new TransferItem(this.items.length + batch.length + 1, file.name, file.uri);
      batch.push(item);
      this.pending.push(item);
    }
    this.items = this.items.concat(batch);
    this.sendCount += batch.length;
  }

  retry(item: TransferItem): void {
    if (this.items[item.number - 1] !== item || !item.sending || item.state !== TransferState.Failed) return;
    this.failed--;
    item.percent = 0;
    item.state = TransferState.Queued;
    this.pending.push(item);
  }

  next(): TransferItem | undefined {
    if (this.active) return undefined;
    const item = this.pending.shift();
    if (!item) return undefined;
    this.nextId = this.nextId % 0xffffffff + 1;
    item.fileId = this.nextId;
    item.state = TransferState.Reading;
    this.active = item;
    this.lastSend = item;
    return item;
  }

  deferReading(item: TransferItem): void {
    if (this.active !== item || item.state !== TransferState.Reading) return;
    this.active = undefined;
    item.state = TransferState.Queued;
    this.pending.unshift(item);
  }

  sentProgress(id: number, progress: number): boolean {
    const item = this.active;
    if (!item || item.fileId !== id) return false;
    if (progress >= 0 && progress < 1) {
      item.percent = Math.floor(progress * 100);
      return false;
    }
    this.active = undefined;
    if (progress >= 1) {
      item.state = TransferState.Completed;
      item.percent = 100;
      item.uri = '';
      this.sent++;
    } else {
      item.state = TransferState.Failed;
      this.failed++;
    }
    return true;
  }

  receivedProgress(id: number, name: string, progress: number, path: string): void {
    let item = this.incoming.get(id);
    if (!item) {
      item = new TransferItem(this.items.length + 1, name);
      item.fileId = id;
      this.incoming.set(id, item);
      this.items = this.items.concat([item]);
    }
    // A later chunk can arrive before the first chunk containing the name.
    item.name = name;
    this.lastReceive = item;
    if (progress >= 0 && progress < 1) {
      item.percent = Math.floor(progress * 100);
      return;
    }
    this.incoming.delete(id);
    if (progress >= 1 && path) {
      item.name = this.uniqueName(name);
      item.path = path;
      item.percent = 100;
      item.state = TransferState.Completed;
    } else {
      item.state = TransferState.Failed;
    }
  }

  // Received files already have separate private directories. Also suggest
  // distinct names when the user exports them all to the same public folder.
  private uniqueName(name: string): string {
    const dot = name.lastIndexOf('.');
    const stem = dot > 0 ? name.substring(0, dot) : name;
    const ext = dot > 0 ? name.substring(dot) : '';
    let candidate = name;
    let suffix = 1;
    while (this.exportNames.has(candidate)) candidate = `${stem} (${++suffix})${ext}`;
    this.exportNames.add(candidate);
    return candidate;
  }
}

export interface RemoteEntry { name: string; directory: boolean; size: number; }
export interface BrowserRequest { path: string; folder?: string; names?: string[]; close?: boolean; }
export interface BrowserEvent {
  state: string;
  path?: string;
  parent?: string;
  entries?: RemoteEntry[];
  more?: boolean;
  append?: boolean;
}

@Observed
export class RemoteFiles {
  path: string = '';
  parent: string = '@roots';
  entries: RemoteEntry[] = [];
  selected: string[] = [];
  state: string = '';
  pending: boolean = false;
  last: BrowserRequest = { path: '' };

  request(command: BrowserRequest): void {
    if (command.close) {
      if (!this.pending) {
        this.selected = [];
        this.entries = [];
      }
    } else if (command.names) {
      this.pending = true;
    } else {
      this.last = command;
      this.state = 'loading';
      this.entries = [];
      this.selected = [];
    }
  }

  toggle(name: string): void {
    if (this.selected.includes(name)) this.selected = this.selected.filter((file: string) => file !== name);
    else if (this.selected.length < 256) this.selected = this.selected.concat([name]);
  }

  receive(event: BrowserEvent): void {
    if (event.state === 'page') {
      if (!event.append) {
        this.path = event.path ?? '';
        this.parent = event.parent ?? '@roots';
        this.selected = [];
        this.entries = [];
      }
      this.entries = this.entries.concat(event.entries ?? []);
      this.state = event.more ? 'loading' : 'page';
    } else {
      this.pending = false;
      if (event.state === 'queued') this.selected = [];
      this.state = event.state;
    }
  }
}
