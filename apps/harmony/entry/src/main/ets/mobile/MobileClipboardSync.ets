import { abilityAccessCtrl, common } from '@kit.AbilityKit';
import { pasteboard } from '@kit.BasicServicesKit';
import { tr } from './Localization';

const REMOTE_COPY = 'com.chunkdash.crossdesk.mobile.remote';

export class MobileClipboardSync {
  private context: common.UIAbilityContext;
  private send: (text: string) => void;
  private report: (message: string) => void;
  private board?: pasteboard.SystemPasteboard;
  private lastChange?: number;
  private generation: number = 0;
  private reading: boolean = false;
  private writing: boolean = false;
  private changed: () => void = () => { if (!this.writing) this.checkLocal(); };

  constructor(context: common.UIAbilityContext, send: (text: string) => void, report: (message: string) => void) {
    this.context = context;
    this.send = send;
    this.report = report;
  }

  update(enabled: boolean, visible: boolean): void {
    if (!enabled || !visible) {
      this.generation++;
      try { this.board?.off('update', this.changed); } catch {}
      this.board = undefined;
      // Retain only the change counter while away from the app. Starting a
      // connection or restoring control must never send pre-existing text.
      if (!enabled) this.lastChange = undefined;
      return;
    }
    if (this.board) return;
    try {
      const board = pasteboard.getSystemPasteboard();
      if (this.lastChange === undefined) {
        const count = board.getChangeCount();
        // Zero can also mean a failed query. Avoid treating old text as new.
        if (count || !board.hasDataType(pasteboard.MIMETYPE_TEXT_PLAIN)) this.lastChange = count;
      }
      board.on('update', this.changed);
      this.board = board;
      this.checkLocal();
    } catch { this.report(tr("无法访问剪贴板，请重试。")); }
  }

  // Give a pending local copy priority over an incoming remote update.
  private checkLocal(): boolean {
    const board = this.board;
    if (!board) return false;
    if (this.reading) return true;
    try {
      const count = board.getChangeCount();
      if (!count || count === this.lastChange) return false;
      if (this.lastChange === undefined || !board.hasDataType(pasteboard.MIMETYPE_TEXT_PLAIN)) {
        this.lastChange = count;
      } else {
        this.readLocal(board, count, this.generation);
      }
    } catch { this.report(tr("无法访问剪贴板，请重试。")); }
    return true;
  }

  private async readLocal(board: pasteboard.SystemPasteboard, count: number, generation: number): Promise<void> {
    this.reading = true;
    const current = (): boolean => generation === this.generation && count === board.getChangeCount();
    try {
      const manager = abilityAccessCtrl.createAtManager();
      const permission = (): abilityAccessCtrl.PermissionStatus => manager.getSelfPermissionStatus('ohos.permission.READ_PASTEBOARD');
      let status = permission();
      if (status === abilityAccessCtrl.PermissionStatus.NOT_DETERMINED) {
        await manager.requestPermissionsFromUser(this.context, ['ohos.permission.READ_PASTEBOARD']);
        if (!current()) return;
        status = permission();
      }
      // Leave any one-time PasteButton authorization for the manual action.
      if (status !== abilityAccessCtrl.PermissionStatus.GRANTED) {
        this.report(tr("未获剪贴板读取权限，仍可手动粘贴。"));
        return;
      }
      const data = await board.getData();
      if (!current() || permission() !== abilityAccessCtrl.PermissionStatus.GRANTED || data.getProperty().tag === REMOTE_COPY) return;
      const text = data.getPrimaryText();
      if (text) this.send(text);
    } catch {
      if (generation === this.generation) this.report(tr("无法访问剪贴板，请重试。"));
    } finally {
      if (generation === this.generation) this.lastChange = count;
      this.reading = false;
      // Coalesce copies made during permission prompts or asynchronous reads.
      this.checkLocal();
    }
  }

  copyRemote(text: string, manual: boolean): void {
    if (!manual && (!this.board || this.checkLocal())) return;
    try {
      const board = this.board ?? pasteboard.getSystemPasteboard();
      const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, text);
      const property = data.getProperty();
      property.tag = REMOTE_COPY;
      property.shareOption = pasteboard.ShareOption.LOCALDEVICE;
      data.setProperty(property);
      this.writing = true;
      board.setDataSync(data);
      if (this.board) {
        this.generation++;
        this.lastChange = board.getChangeCount();
      }
      if (manual) this.report(tr("已复制远端文本"));
    } catch { this.report(tr("复制失败，请重试")); }
    finally { this.writing = false; }
  }
}
